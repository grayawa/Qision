#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""What a main pass's time on the GPU was: gpu-host's own work, or the wait for another context.

gpu-host's log has a command buffer's two ends on the GPU (gpu/perf/frame_chain.py). Between them the GPU may
have worked for somebody else: the headset's compositor interrupts a pass at the display's beat. The Adreno
driver in the kernel says so itself, in three ftrace events of each batch it is given, which the shell's
perfetto may read on a retail device:

  kgsl/adreno_cmdbatch_queued     a context's thread hands a batch to the kernel
  kgsl/adreno_cmdbatch_submitted  the kernel puts it into the GPU's ring; with the GPU's own tick count
  kgsl/adreno_cmdbatch_retired    it is done; with the ticks of its start and end, and how long it was active

So a batch's time from start to end, less its active time, is what it waited for a context of a higher
priority while it was already on the GPU. Counts and times only: the events carry no pose and no pixel.

The trace's protobuf is read here. An event is known by its shape, as in gpu_account.py: the layouts are those
of perfetto's protos/perfetto/trace/ftrace/kgsl.proto (KgslAdrenoCmdbatchQueuedFtraceEvent: id, timestamp,
queued, flags, prio. ...SubmittedFtraceEvent: id, timestamp, inflight, flags, ticks, secs, usecs, prio, rb_id,
rptr, wptr, q_inflight, dispatch_queue. ...RetiredFtraceEvent: id, timestamp, inflight, recovery, flags, start,
retire, prio, rb_id, rptr, wptr, q_inflight, fault_recovery, dispatcher_queue, submitted_to_rb,
retired_on_gmu, active). `id` is the context, and (id, timestamp) names a batch in all three.

Two clocks are set against each other: the events' ticks against the trace's clock by the submits (a submit's
event is written as its ticks are read), and gpu-host's log, whose clock stands while the device sleeps,
against the trace's, which goes on, by the ends of gpu-host's buffers against the retires of its context.
"""

import argparse
import bisect
import statistics
import sys
from collections import Counter, namedtuple

import frame_chain
from gpu_account import fields

# Times are milliseconds on the trace's clock (the boot clock, as /proc/uptime).
Batch = namedtuple("Batch", "context queued ring start end active priority thread")
Split = namedtuple("Split", "buffer parts work waited others handed")
Trace = namedtuple("Trace", "batches walls")


def raw_events(trace):
    """(time ns, the writing thread, the event's own fields) of every ftrace event in the trace."""
    for number, packet in fields(trace):
        if number != 1 or not isinstance(packet, bytes):  # Trace.packet
            continue
        for number, bundle in fields(packet):
            if number != 1 or not isinstance(bundle, bytes):  # TracePacket.ftrace_events
                continue
            for number, event in fields(bundle):
                if number != 2 or not isinstance(event, bytes):  # FtraceEventBundle.event
                    continue
                time, thread, inner = None, 0, None
                for number, value in fields(event):
                    if number == 1:
                        time = value
                    elif number == 2:
                        thread = value
                    elif isinstance(value, bytes):
                        inner = dict(fields(value))
                if time is not None and inner and all(isinstance(v, int) for v in inner.values()):
                    yield time, thread, inner


def read(trace):
    """The batches of every context, by their start, and the submits' two clocks.

    walls: (the trace's ms, the kernel's own ms) of each submit, for the clock gpu-host's log is on."""
    queued, ring, done, walls, ticks = {}, {}, [], [], []
    for time, thread, e in raw_events(trace):
        keys = set(e)
        if {6, 7, 15, 17} <= keys and max(keys) <= 17:  # retired
            if e[6] and e[6] <= e[7]:
                done.append(e)
        elif {5, 6, 7} <= keys and max(keys) <= 13 and e[5]:  # submitted
            name = (e.get(1, 0), e.get(2, 0))
            ring[name] = time / 1e6
            ticks.append((e[5], time / 1e6))
            walls.append((time / 1e6, e[6] * 1e3 + e[7] / 1e3))
        elif keys == {1, 2, 3, 4, 5} and e[3] < 10_000 and e[5] < 64:  # queued; a GPU work period has times here
            queued[(e[1], e[2])] = (time / 1e6, thread, e[5])
    if len(ticks) < 2 or not done:
        return Trace([], walls)
    ticks.sort()
    (t0, m0), (t1, m1) = ticks[0], ticks[-1]
    per_ms = (t1 - t0) / (m1 - m0) if m1 > m0 else 19200.0
    if not 0.9 < per_ms / 19200.0 < 1.1:  # the counter's rate is 19.2 MHz on every Adreno that has these events
        per_ms = 19200.0
    late = sorted(m - t / per_ms for t, m in ticks)
    base = late[len(late) // 20]  # a submit's event is written a little after its ticks: the early ones tell

    def ms(tick):
        return tick / per_ms + base

    batches = []
    for e in done:
        name = (e.get(1, 0), e.get(2, 0))
        start, end = ms(e[6]), ms(e[7])
        q = queued.get(name)
        batches.append(Batch(name[0], q[0] if q else None, ring.get(name), start, end, min(e[17] / per_ms, end - start),
                             e.get(8, 0), q[1] if q else 0))
    return Trace(sorted(batches, key=lambda b: b.start), walls)


def align(buffers, trace):
    """(gpu-host's context, what to add to its log's times): the context whose retires meet the ends of the log's
    buffers most often, within 30 ms of what the submits' own two clocks say. None where nothing meets."""
    if not trace.batches or not buffers:
        return None
    gaps = sorted(here - there for here, there in trace.walls)
    first = gaps[len(gaps) // 2] if gaps else 0.0
    best = None
    for context in {b.context for b in trace.batches}:
        ends = sorted(b.end for b in trace.batches if b.context == context and b.active > 0.05)
        met = Counter()
        for buffer in buffers:
            at = buffer.end + first
            i = bisect.bisect_left(ends, at - 30)
            while i < len(ends) and ends[i] < at + 30:
                met[round((ends[i] - at) * 20)] += 1
                i += 1
        if met:
            # A pass of several batches meets as often at each of their ends: the one nearest to what the submits say.
            most = max(met.values())
            step = min((s for s, n in met.items() if n >= 0.9 * most), key=abs)
            if best is None or met[step] > best[0]:
                best = (met[step], context, first + step / 20.0)
    if best is None or best[0] < max(3, len(buffers) // 10):
        return None
    return best[1], best[2]


def split(buffers, batches, own, shift):
    """Each buffer's time on the GPU by whose it was: Split(buffer on the trace's clock, its parts, our work, what
    they waited while on the GPU, {context: its work meanwhile}, [how long after a part's end the next was handed
    to the kernel])."""
    starts = [b.start for b in batches]
    out = []
    for buffer in buffers:
        buffer = buffer._replace(rec=buffer.rec + shift, commit=buffer.commit + shift, sched=buffer.sched + shift,
                                 start=buffer.start + shift, end=buffer.end + shift)
        parts, others = [], {}
        i = bisect.bisect_left(starts, buffer.rec - 50)
        while i < len(batches) and batches[i].start < buffer.end + 0.05:
            b = batches[i]
            i += 1
            if b.end <= buffer.start - 0.3 or b.end - b.start < 0.001:
                continue
            if b.context == own:
                if b.start >= buffer.start - 0.3 and b.end <= buffer.end + 0.05:
                    parts.append(b)
            elif b.start >= buffer.start - 0.3 and b.end <= buffer.end + 0.3:
                others[b.context] = others.get(b.context, 0.0) + b.active
        large = [p for p in parts if p.active >= 0.1]
        handed = [b.queued - a.end for a, b in zip(large, large[1:]) if b.queued is not None]
        out.append(Split(buffer, parts, sum(p.active for p in parts),
                         sum(p.end - p.start - p.active for p in parts), others, handed))
    return out


def median(values):
    values = list(values)
    return statistics.median(values) if values else 0.0


def priorities(batches):
    """{context: (its priority, the threads that hand it batches)}; 0 is the highest priority."""
    out = {}
    for b in batches:
        p, threads = out.get(b.context, (b.priority, set()))
        if b.thread:
            threads.add(b.thread)
        out[b.context] = (p, threads)
    return out


def report(log, trace, begin, seconds, out=sys.stdout, timeline=False):
    found = align([b for b in log.buffers if b.kind == "main"], trace)
    if not found:
        print("no context's batches end where gpu-host's main passes end: not the trace of this log, or the trace has "
              "no kgsl/adreno_cmdbatch events", file=out)
        return False
    own, shift = found
    lo, hi = begin * 1000, (begin + seconds) * 1000
    mains = [b for b in log.buffers if b.kind == "main" and lo <= b.rec + shift < hi]
    inside = [b for b in trace.batches if lo <= b.end < hi]
    known = priorities(inside)
    print(f"{begin:.1f} s + {seconds:g}: gpu-host's context is {own} (priority {known.get(own, ('?',))[0]}); "
          f"its log's clock is {shift / 1000:.3f} s behind the trace's", file=out)
    active = Counter()
    for b in inside:
        active[b.context] += b.active
    print("  the GPU was active for: " + "; ".join(
        f"{'gpu-host' if c == own else f'context {c} (priority {known[c][0]})'} {100 * ms / (hi - lo):.0f} %"
        for c, ms in active.most_common() if ms / (hi - lo) >= 0.005)
        + f"; all {100 * sum(active.values()) / (hi - lo):.0f} % of the time", file=out)
    if len(mains) < 3:
        print("  fewer than three main passes in the stretch", file=out)
        return True
    splits = split(mains, trace.batches, own, shift)
    whole = sorted(s.buffer.end - s.buffer.rec for s in splits)
    print(f"  {len(mains)} main passes, {len(mains) / seconds:.1f} a second; from recording to the GPU's end "
          f"{median(whole):.1f} ms, slowest tenth {whole[len(whole) * 9 // 10]:.1f} ms", file=out)
    print(f"  of it (median, ms): recorded {median(s.buffer.commit - s.buffer.rec for s in splits):.2f}; "
          f"until the GPU begins {median(s.buffer.start - s.buffer.commit for s in splits):.2f}; "
          f"on the GPU {median(s.buffer.end - s.buffer.start for s in splits):.2f} = our work "
          f"{median(s.work for s in splits):.2f} + waited while on the GPU {median(s.waited for s in splits):.2f} + "
          f"between its parts {median(s.buffer.end - s.buffer.start - sum(p.end - p.start for p in s.parts) for s in splits):.2f}",
          file=out)
    by = Counter()
    for s in splits:
        for context, ms in s.others.items():
            by[context] += ms
    print("  other contexts' work inside a main pass (mean, ms): " + ("; ".join(
        f"context {c} (priority {known.get(c, ('?',))[0]}) {ms / len(splits):.2f}" for c, ms in by.most_common()
        if ms / len(splits) >= 0.005) or "none"), file=out)
    counts = Counter(sum(1 for p in s.parts if p.active >= 0.1) for s in splits)
    handed = [h for s in splits for h in s.handed]
    print("  a main pass's batches of 0.1 ms and more: " + ", ".join(f"{n} in {c}" for n, c in sorted(counts.items()))
          + (f"; the next was handed to the kernel {median(handed):.2f} ms after the one before had ended (median; "
             f"{100 * sum(1 for h in handed if h > 0) // len(handed)} of 100 after its end)" if handed else ""), file=out)
    if timeline:
        ordered = sorted(splits, key=lambda s: s.buffer.end - s.buffer.rec)
        for name, s in (("typical", ordered[len(ordered) // 2]), ("slow", ordered[len(ordered) * 19 // 20])):
            b = s.buffer
            print(f"  a {name} main pass, ms from the beginning of its recording: committed {b.commit - b.rec:.2f}, "
                  f"on the GPU from {b.start - b.rec:.2f} to {b.end - b.rec:.2f}", file=out)
            near = [x for x in trace.batches if x.end > b.rec and x.start < b.end + 0.05 and x.end - x.start >= 0.02]
            for x in near:
                who = "gpu-host" if x.context == own else f"context {x.context} (priority {x.priority})"
                handed_at = f"handed over {x.queued - b.rec:+.2f}, " if x.queued is not None else ""
                print(f"    {who}: {handed_at}on the GPU {x.start - b.rec:+.2f} to {x.end - b.rec:+.2f}, active "
                      f"{x.active:.2f}" + (f", waited {x.end - x.start - x.active:.2f}"
                                           if x.end - x.start - x.active >= 0.1 else ""), file=out)
    return True


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("trace", help="a perfetto trace with kgsl/adreno_cmdbatch_queued, _submitted and _retired")
    p.add_argument("log", help="gpu-host's log of the same time (-v --trace-frames --env M2V_TRACE_PASSES=1)")
    p.add_argument("--stretch", nargs=2, type=float, action="append", default=[], metavar=("FROM", "SECONDS"),
                   help="a stretch on the boot clock (/proc/uptime), seconds; may be given more than once")
    p.add_argument("--timeline", action="store_true", help="a typical and a slow main pass of each stretch, batch by batch")
    o = p.parse_args()
    with open(o.trace, "rb") as f:
        trace = read(f.read())
    with open(o.log, errors="replace") as f:
        log = frame_chain.read(f)
    if not trace.batches:
        sys.exit("no kgsl/adreno_cmdbatch event in the trace: this kernel does not give them to the shell's trace, "
                 "or the trace did not ask for them")
    stretches = o.stretch or [(trace.batches[0].start / 1000, (trace.batches[-1].end - trace.batches[0].start) / 1000)]
    ok = True
    for begin, seconds in stretches:
        ok = report(log, trace, begin, seconds, timeline=o.timeline) and ok
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
