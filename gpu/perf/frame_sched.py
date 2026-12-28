#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""What the threads did while backboardd recorded a frame, from the scheduler's own events.

gpu-host's log has a recording's two ends, a command buffer's first call and its commit, and nothing
between them (frame_chain.py). When a recording takes three times the usual, the thread that records
either worked, or was ready and had no CPU, or slept and waited for somebody. A perfetto trace of
sched/sched_switch and sched/sched_waking tells the three apart: for the usual recordings and for the
slow ones, each busy thread's share of the time on a CPU, ready without one, and asleep; on which CPUs
the busiest ran and how long it was on one in a recording; and for the waits inside slow recordings,
who ended them.

  adb shell perfetto --txt -c - -o /data/misc/perfetto-traces/sched.pf <<'EOF'
  buffers { size_kb: 131072 fill_policy: DISCARD }
  data_sources { config { name: "linux.ftrace" ftrace_config {
    ftrace_events: "sched/sched_switch" ftrace_events: "sched/sched_waking"
    compact_sched { enabled: false } buffer_size_kb: 16384 drain_period_ms: 250 } } }
  duration_ms: 10000
  EOF
  adb shell run-as APP sh -c 'ps -T -u $(id -u) -o PID,TID,COMM' > threads.txt
  frame_sched.py sched.pf threads.txt gpu-host.log

Thread names and times only. A thread that is not the app's user's is "outside the app", without its
name. The trace's protobuf is read here, and an event is known by its shape, as in gpu_account.py: the
layouts are those of perfetto's protos/perfetto/trace/ftrace/sched.proto (SchedSwitchFtraceEvent:
prev_comm, prev_pid, prev_prio, prev_state, next_comm, next_pid, next_prio; SchedWakingFtraceEvent:
comm, pid, prio, success, target_cpu), with the CPU from the bundle and the waker from the event's pid.
"""

import argparse
import bisect
import collections
import gzip
import statistics
import sys

import frame_chain
from gpu_account import fields

Trace = collections.namedtuple("Trace", "switches wakings names offset")
# A guest program's process is ikernel's by name; its threads carry the program's name. These two draw the picture.
GUESTS = ("backboardd", "wakeboardd")
OURS = GUESTS + ("gpuhost", "gpu-host")
BOOTTIME, MONOTONIC = 6, 3


def read(data):
    """Trace: switches (ns, cpu, the tid that left, its state, the tid that came), wakings (ns, the waker's tid, the
    woken tid), the threads' names by tid, and boot clock less monotonic in ns (0 without a clock snapshot)."""
    switches, wakings, names, offset = [], [], {}, None
    for number, packet in fields(data):
        if number != 1 or not isinstance(packet, bytes):  # Trace.packet
            continue
        for number, part in fields(packet):
            if not isinstance(part, bytes):
                continue
            if number == 6 and offset is None:  # TracePacket.clock_snapshot
                clocks = {}
                for n, clock in fields(part):
                    if n == 1 and isinstance(clock, bytes):
                        one = dict(fields(clock))
                        clocks[one.get(1)] = one.get(2)
                if isinstance(clocks.get(BOOTTIME), int) and isinstance(clocks.get(MONOTONIC), int):
                    offset = clocks[BOOTTIME] - clocks[MONOTONIC]
            if number != 1:  # TracePacket.ftrace_events
                continue
            cpu, events = 0, []
            for n, value in fields(part):
                if n == 1 and isinstance(value, int):
                    cpu = value
                elif n == 2 and isinstance(value, bytes):
                    events.append(value)
            for event in events:
                time = pid = inner = None
                for n, value in fields(event):
                    if n == 1:
                        time = value
                    elif n == 2:
                        pid = value
                    elif isinstance(value, bytes):
                        inner = dict(fields(value))
                if time is None or not inner:
                    continue
                text = lambda k: isinstance(inner.get(k), bytes)
                whole = lambda k: isinstance(inner.get(k), int)
                if text(1) and text(5) and whole(2) and whole(6):  # a switch: two names and two tids
                    state = inner.get(4, 0)
                    switches.append((time, cpu, inner[2], state if isinstance(state, int) else 0, inner[6]))
                    names[inner[2]] = inner[1].decode(errors="replace")
                    names[inner[6]] = inner[5].decode(errors="replace")
                elif text(1) and whole(2) and not text(5) and set(inner) <= {1, 2, 3, 4, 5}:  # a waking: one name
                    wakings.append((time, pid or 0, inner[2]))
                    names[inner[2]] = inner[1].decode(errors="replace")
    switches.sort()
    wakings.sort()
    return Trace(switches, wakings, names, offset or 0)


def lives(trace, end):
    """{tid: [(from, to, state, waker)]}: "cpu", "ready" (runnable, no CPU for it) or "asleep", and for a sleep that
    ended the tid that ended it. A thread that leaves its CPU still runnable is ready; one that is woken is ready
    until a CPU takes it."""
    out, now = collections.defaultdict(list), {}  # now: tid -> (state, since)

    def to(tid, state, time, waker=None):
        if tid == 0:  # the idle thread of each CPU
            return
        old = now.get(tid)
        if old and old[0] == state:
            return
        if old:
            out[tid].append((old[1], time, old[0], waker if old[0] == "asleep" else None))
        now[tid] = (state, time)

    i = j = 0
    switches, wakings = trace.switches, trace.wakings
    while i < len(switches) or j < len(wakings):
        # where both have one time, the waking is first: a thread is woken and then given a CPU
        if j >= len(wakings) or (i < len(switches) and switches[i][0] < wakings[j][0]):
            time, _, left, state, came = switches[i]
            i += 1
            to(left, "ready" if state == 0 else "asleep", time)
            to(came, "cpu", time)
        else:
            time, waker, woken = wakings[j]
            j += 1
            if now.get(woken, ("asleep",))[0] == "asleep":
                to(woken, "ready", time, waker)
    for tid, (state, since) in now.items():
        out[tid].append((since, end, state, None))
    return out


def runs(trace, tid):
    """[(from, to, cpu)]: when the thread was on which CPU."""
    out, since = [], {}
    for time, cpu, left, _, came in trace.switches:
        if left == tid and cpu in since:
            out.append((since.pop(cpu), time, cpu))
        if came == tid:
            since[cpu] = time
    return out


def owners(thread_lines, names):
    """{tid: program} from `ps -T -o PID,TID,COMM` of the app's user. A process with a thread named as a guest
    program (the trace's names) is that program."""
    rows = [line.split(None, 2) for line in thread_lines]
    rows = [(r[0], int(r[1]), r[2].strip()) for r in rows if len(r) == 3 and r[0].isdigit() and r[1].isdigit()]
    main = {pid: name for pid, tid, name in rows if int(pid) == tid}
    owner = {tid: main.get(pid, "?") for pid, tid, _ in rows}
    for program in GUESTS:
        pids = {pid for pid, tid, _ in rows if names.get(tid) == program}
        for pid, tid, _ in rows:
            if pid in pids:
                owner[tid] = program
    for _, tid, name in rows:
        names.setdefault(tid, name)
    return owner


class Cache:
    """One thread's life, asked for many windows: the nanoseconds of [begin, end) in each state."""

    def __init__(self, life):
        self.life, self.ends = life, [span[1] for span in life]

    def spent(self, begin, end):
        s = {"cpu": 0, "ready": 0, "asleep": 0}
        for k in range(bisect.bisect_right(self.ends, begin), len(self.life)):
            a, z, state, _ = self.life[k]
            if a >= end:
                break
            s[state] += min(z, end) - max(a, begin)
        return s


def report(trace, owner, log, slow_over=1.5, out=sys.stdout):
    """The report, for the main frames of `log` (frame_chain.read) that lie inside the trace. False if there are too
    few of them to say anything."""
    if not trace.switches:
        print("no sched_switch event in the trace", file=out)
        return False
    begin, end = trace.switches[0][0], trace.switches[-1][0]
    names = trace.names
    seen = {s[2] for s in trace.switches} | {s[4] for s in trace.switches}
    print(f"the scheduler's trace: {(end - begin) / 1e9:.1f} s, {len(trace.switches)} switches, {len(trace.wakings)}"
          f" wake-ups, {len(seen - {0})} threads, {len({s[1] for s in trace.switches})} CPUs", file=out)

    def who(tid):
        if tid == 0:
            return "an interrupt or an idle CPU"
        return f"{owner[tid]}/{names.get(tid, '?')}" if tid in owner else "a thread outside the app"

    # gpu-host's log is on the monotonic clock, the trace on the boot clock
    window = lambda b: (b.rec * 1e6 + trace.offset, b.commit * 1e6 + trace.offset)
    mains = sorted((b for b in log.buffers if b.kind == "main" and begin + 2e8 <= window(b)[0]
                    and b.end * 1e6 + trace.offset <= end - 2e8), key=lambda b: b.rec)
    if len(mains) < 20:
        print(f"only {len(mains)} main frames lie in the trace: the clocks do not meet, or nothing was drawn", file=out)
        return False
    length = lambda b: b.commit - b.rec
    usual = statistics.median(length(b) for b in mains)
    slow = [b for b in mains if length(b) > usual + slow_over]
    fast = [b for b in mains if length(b) <= usual + 0.5]
    seconds = (mains[-1].rec - mains[0].rec) / 1000 or 1
    print(f"{len(mains)} main frames in the trace, {len(mains) / seconds:.1f} a second; the usual recording"
          f" {usual:.1f} ms; slow (over the usual + {slow_over:g} ms) {len(slow)}"
          + (f", median {statistics.median(length(b) for b in slow):.1f} ms" if slow else ""), file=out)

    life = {tid: Cache(spans) for tid, spans in lives(trace, end).items()}
    ours = [t for t in life if any(k in owner.get(t, "") for k in OURS)]

    def total(tid, group):
        s = {"cpu": 0, "ready": 0, "asleep": 0}
        for b in group:
            one = life[tid].spent(*window(b))
            for k in s:
                s[k] += one[k]
        return s

    def whole(group):
        return sum(z - a for a, z in map(window, group)) or 1

    work = {t: total(t, fast)["cpu"] for t in ours}
    top = [t for t in sorted(ours, key=lambda t: -work[t]) if work[t] / whole(fast) >= 0.03][:8]
    if slow:  # a thread that works only in the slow ones belongs to the picture too
        more = {t: total(t, slow)["cpu"] for t in ours}
        top += [t for t in sorted(ours, key=lambda t: -more[t]) if more[t] / whole(slow) >= 0.05 and t not in top][:4]
    if not top:
        print("no thread of backboardd, wakeboardd or gpu-host worked in the recordings: is the thread list this"
              " start's?", file=out)
        return False

    print("threads with work in the recordings; of a recording's time, in 100: on a CPU / ready without one / asleep",
          file=out)
    for t in top:
        line = f"  {who(t):<44}"
        for name, group in (("usual", fast), ("slow", slow)):
            if group:
                s, all_of_it = total(t, group), whole(group)
                line += (f" | {name} {100 * s['cpu'] / all_of_it:3.0f} /{100 * s['ready'] / all_of_it:3.0f}"
                         f" /{100 * s['asleep'] / all_of_it:3.0f}")
        print(line, file=out)

    # the busiest thread: on which CPUs it ran, and how long it was on one in a recording
    busiest = top[0]
    on = runs(trace, busiest)
    starts = [r[0] for r in on]
    for name, group in (("usual", fast), ("slow", slow)):
        if not group:
            continue
        by, each, moves = collections.Counter(), [], 0
        for b in group:
            a, z = window(b)
            mine, last = 0, None
            for k in range(max(0, bisect.bisect_right(starts, a) - 1), len(on)):
                r0, r1, cpu = on[k]
                if r0 >= z:
                    break
                d = min(r1, z) - max(r0, a)
                if d <= 0:
                    continue
                by[cpu] += d
                mine += d
                moves += last is not None and cpu != last
                last = cpu
            each.append(mine / 1e6)
        of = sum(by.values()) or 1
        print(f"  {who(busiest)} in a {name} recording: on a CPU {statistics.median(each):.1f} ms (median),"
              f" {moves / len(group):.2f} changes of CPU; its time by CPU, in 100: "
              + (" ".join(f"cpu{c} {round(100 * by[c] / of)}" for c in sorted(by)) or "none"), file=out)

    # the slow recordings: the long waits inside them and who ended each
    for t in top[:3]:
        waits, ready = collections.Counter(), []
        for b in slow:
            a, z = window(b)
            for s0, s1, state, waker in life[t].life:
                if s1 <= a or s0 >= z:
                    continue
                ms = (min(s1, z) - max(s0, a)) / 1e6
                if state == "asleep" and ms >= 1.0:
                    waits[who(waker) if waker is not None else "nobody inside the recording"] += ms
                if state == "ready" and ms >= 0.5:
                    ready.append(ms)
        if slow:
            print(f"  {who(t)} in the {len(slow)} slow recordings: asleep for 1 ms and more {sum(waits.values()):.0f} ms"
                  " in all, ended by: " + ("; ".join(f"{k} {v:.0f} ms" for k, v in waits.most_common(5)) or "nobody")
                  + f"; ready without a CPU for 0.5 ms and more: {len(ready)} times, {sum(ready):.0f} ms in all,"
                  f" longest {max(ready, default=0):.1f}", file=out)

    # while the busiest thread was ready without a CPU inside a slow recording: who had the CPUs
    spans = []
    for b in slow:
        a, z = window(b)
        spans += [(max(s0, a), min(s1, z)) for s0, s1, state, _ in life[busiest].life
                  if state == "ready" and s1 > a and s0 < z and min(s1, z) - max(s0, a) >= 5e5]
    if spans:
        took = collections.Counter()
        for a, z in spans:
            for other, cache in life.items():
                if other != busiest:
                    got = cache.spent(a, z)["cpu"]
                    if got:
                        took[who(other)] += got / 1e6
        print(f"  while {who(busiest)} was ready without a CPU there ({len(spans)} spans,"
              f" {sum(z - a for a, z in spans) / 1e6:.0f} ms), on the CPUs were, ms: "
              + "; ".join(f"{k} {v:.0f}" for k, v in took.most_common(8)), file=out)
    return True


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("trace", help="a perfetto trace with sched/sched_switch and sched/sched_waking (may be .gz)")
    p.add_argument("threads", help="`ps -T -o PID,TID,COMM` of the app's user, taken in the same start")
    p.add_argument("log", help="gpu-host's log of that start, with --env M2V_TRACE_PASSES=1")
    p.add_argument("--slow-over", type=float, default=1.5, metavar="MS",
                   help="a recording is slow from this much over the usual one (default 1.5)")
    o = p.parse_args()
    with (gzip.open(o.trace, "rb") if o.trace.endswith(".gz") else open(o.trace, "rb")) as f:
        trace = read(f.read())
    with open(o.threads, errors="replace") as f:
        owner = owners(f.read().splitlines(), trace.names)
    with open(o.log, errors="replace") as f:
        log = frame_chain.read(f)
    sys.exit(0 if report(trace, owner, log, o.slow_over) else 1)


if __name__ == "__main__":
    main()
