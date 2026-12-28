#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""visionOS in full VR: how often a new picture comes and where a frame's time goes.

Reads gpu-host's log of a start with `-v --trace-frames --env M2V_TRACE_PASSES=1` (docs/vision/frames.md).
Counts and times only: the traces carry no pose and no pixel.

The chain: backboardd draws its picture (the main pass), wakeboardd composites it and swaps, gpu-host draws the
picture for the XR app from the swap. A round is wakeboardd's: from one composite's recording to the next one's.
"""

import argparse
import re
import statistics
import sys
from collections import Counter, namedtuple

PRESENT = re.compile(r"frame: op=present surface=(\d+) swap_ns=(\d+) .*?state=(\w+) .*?ns=([\d,]+)")
PASSES = re.compile(r"m2v-passes start=(\d+) ns=(\d+) truncated=\w+ recording=(\d+) commit=(\d+) scheduled=(\d+)"
                    r" retiring=(\d+) ?(.*)")
LOCKS = re.compile(r"surface locks: (.+): (\d+) in ([\d.]+) s, ([\d.]+) ms here \(longest ([\d.]+)\); (\d+) of them"
                   r" wrote the GPU's copy to the pages, ([\d.]+) ms")
TARGET = re.compile(r"R(\d+)x(\d+)(?:x\d+)?(s\d+)?/")
NOTIFIED = 4  # of a present's stamps: Start, Ready, Locked, Posted, Notified, Returned, End (frame_trace.hpp)

# Times are milliseconds on the log's clock.
Present = namedtuple("Present", "swap surface state stamps")
Buffer = namedtuple("Buffer", "rec commit sched start end kind")
Locks = namedtuple("Locks", "at name locks seconds ms longest copies copy_ms")
Round = namedtuple("Round", "rec record line gpu to_swap shown next whole swap")
Log = namedtuple("Log", "presents buffers locks")
PARTS = (("record", "the composite is recorded (CPU)"), ("line", "it stands in line for the GPU"),
         ("gpu", "the GPU draws it"), ("to_swap", "from there to SwapEnd (the swap's own calls)"),
         ("shown", "SwapEnd until the app's picture is passed on"), ("next", "SwapEnd until the next round begins"),
         ("whole", "the round"))


def read(lines, composite=r"\{composite", app=r"\{displayPresentFragment"):
    """The presents, the command buffers by kind (main, composite, app, other) and the lock notes of a log."""
    presents, raw, locks, now = [], [], [], 0.0
    for line in lines:
        m = PRESENT.search(line)
        if m:
            stamps = [int(x) / 1e6 for x in m[4].split(",")]
            presents.append(Present(int(m[2]) / 1e6, int(m[1]), m[3], stamps))
            now = max(now, presents[-1].swap)
            continue
        m = PASSES.search(line)
        if m:
            start, ns, rec, commit, sched = (int(x) / 1e6 for x in m.groups()[:5])
            raw.append((rec, commit, sched, start, start + ns, m[7]))
            now = max(now, start + ns)
            continue
        m = LOCKS.search(line)
        if m:
            locks.append(Locks(now, m[1], int(m[2]), float(m[3]), float(m[4]), float(m[5]), int(m[6]), float(m[7])))

    def sampled(text):  # the pixels of the largest multisampled pass
        return max((int(t[1]) * int(t[2]) for t in TARGET.finditer(text) if t[3]), default=0)

    most = max((sampled(r[5]) for r in raw), default=0)
    buffers = []
    for rec, commit, sched, start, end, text in raw:
        kind = ("composite" if re.search(composite, text) else "app" if re.search(app, text)
                else "main" if most and sampled(text) == most else "other")
        buffers.append(Buffer(rec, commit, sched, start, end, kind))
    presents.sort()
    buffers.sort()
    return Log(presents, buffers, locks)


def rounds(log, begin, end):
    """wakeboardd's rounds that begin in [begin, end): each composite with the swap that followed it."""
    composites = [b for b in log.buffers if b.kind == "composite"]
    out, i = [], 0
    for c, n in zip(composites, composites[1:]):
        if not begin <= c.rec < end:
            continue
        while i < len(log.presents) and log.presents[i].swap < c.end:
            i += 1
        if i == len(log.presents) or log.presents[i].swap >= n.end:
            continue  # a composite that was not swapped
        p = log.presents[i]
        shown = p.stamps[NOTIFIED] - p.swap if len(p.stamps) > NOTIFIED and p.stamps[NOTIFIED] else None
        out.append(Round(c.rec, c.commit - c.rec, c.start - c.sched, c.end - c.start, p.swap - c.end, shown,
                         n.rec - p.swap, n.rec - c.rec, p))
    return out


def tenths(values):
    """(median, fastest tenth, slowest tenth) of some milliseconds."""
    v = sorted(values)
    at = lambda share: v[min(len(v) - 1, int(share * (len(v) - 1) + 0.5))]
    return statistics.median(v), at(0.1), at(0.9)


def busy(buffers, begin, end):
    """The share of [begin, end) in which the GPU worked on a traced command buffer."""
    total, upto = 0.0, begin
    for b in sorted(buffers, key=lambda b: b.start):
        start, stop = max(b.start, upto), min(b.end, end)
        if stop > start:
            total += stop - start
            upto = stop
    return total / (end - begin) if end > begin else 0.0


def ticks(times, tick):
    """How many intervals between successive times are how many half ticks long."""
    return Counter(round((b - a) / tick * 2) / 2 for a, b in zip(times, times[1:]))


def longest_run(times, tick):
    """The longest row of successive times that are one tick apart: how many, and from the first to the last in ms."""
    best, first = (0, 0.0), 0
    for i in range(1, len(times) + 1):
        if i == len(times) or round((times[i] - times[i - 1]) / tick * 2) != 2:
            if i - first > max(1, best[0]):
                best = (i - first, times[i - 1] - times[first])
            first = i
    return best


def pick(found):
    """A typical round (nearest to every part's median) and a slow one (the 95th of 100 by length)."""
    if not found:
        return None, None
    keys = ("record", "line", "gpu", "to_swap", "next", "whole")
    middle = {k: statistics.median(getattr(r, k) for r in found) for k in keys}
    typical = min(found, key=lambda r: sum(abs(getattr(r, k) - middle[k]) for k in keys))
    by_length = sorted(found, key=lambda r: r.whole)
    return typical, by_length[min(len(by_length) - 1, int(0.95 * (len(by_length) - 1) + 0.5))]


def timeline(log, one, out):
    """What happened from a round's beginning to the next one's, in milliseconds from its beginning."""
    begin, end = one.rec, one.rec + one.whole
    rows = []
    for b in log.buffers:
        if b.kind != "other" and b.rec < end and b.end > begin:
            rows.append((b.rec - begin, f"{b.kind:9s} recorded, {b.commit - b.rec:.1f} ms (CPU); in line "
                         f"{b.start - b.sched:.1f} ms; GPU {b.start - begin:.1f} to {b.end - begin:.1f}"))
    for p in log.presents:
        if begin <= p.swap < end:
            shown = p.stamps[NOTIFIED] - p.swap if len(p.stamps) > NOTIFIED and p.stamps[NOTIFIED] else None
            rows.append((p.swap - begin, f"SwapEnd, surface {p.surface}: {p.state}"
                         + ("" if shown is None else f", the app's picture passed on {shown:.1f} ms later")))
    rows.append((one.whole, "the next round begins"))
    for at, text in sorted(rows):
        print(f"  {at:7.1f}  {text}", file=out)


SLOW_RECORDING_MS, SLOW_GPU_MS, LONG_LINE_MS = 1.5, 3.0, 2.0


def late_parts(mains, tick):
    """What the main passes over a tick have that the others have not: ((late, in time), {part: (of 100 late, of 100
    in time)}). A recording is slow SLOW_RECORDING_MS over the median one. The GPU was slow SLOW_GPU_MS over the
    fastest quarter's time, which on a GPU shared with another user is that user's turn, not a heavier frame. A line
    is long from LONG_LINE_MS."""
    recorded = sorted(b.commit - b.rec for b in mains)
    drawn = sorted(b.end - b.start for b in mains)
    usual, alone = recorded[len(recorded) // 2], drawn[len(drawn) // 4]
    tests = {"recording": lambda b: b.commit - b.rec > usual + SLOW_RECORDING_MS,
             "gpu": lambda b: b.end - b.start > alone + SLOW_GPU_MS,
             "line": lambda b: b.start - b.sched > LONG_LINE_MS}
    tests["none"] = lambda b: not any(tests[k](b) for k in ("recording", "gpu", "line"))
    late = [b for b in mains if b.end - b.rec > tick]
    rest = [b for b in mains if b.end - b.rec <= tick]
    share = lambda group, test: 100 * sum(1 for b in group if test(b)) / len(group) if group else 0.0
    return (len(late), len(rest)), {k: (share(late, t), share(rest, t)) for k, t in tests.items()}


def report(log, begin, end, hz, out=sys.stdout, with_timeline=False):
    tick, seconds = 1000.0 / hz, (end - begin) / 1000.0
    inside = lambda t: begin <= t < end
    print(f"{seconds:.1f} s of the log, a tick of {tick:.1f} ms", file=out)
    swaps = [p for p in log.presents if inside(p.swap)]
    states = Counter(p.state for p in swaps)
    print("a second: " + ", ".join(
        f"{sum(1 for b in log.buffers if b.kind == kind and inside(b.rec)) / seconds:.1f} {name}"
        for kind, name in (("main", "main passes"), ("composite", "composites"), ("app", "pictures for the app")))
          + f", {len(swaps) / seconds:.1f} swaps ({', '.join(f'{n} {s}' for s, n in sorted(states.items()))})", file=out)
    hist = ticks([p.swap for p in swaps], tick)
    if hist:
        n = sum(hist.values())
        print("swap to swap in ticks, of 100: " + ", ".join(
            f"{k:g}: {100 * v / n:.0f}" for k, v in sorted(hist.items()) if 100 * v / n >= 0.5), file=out)
    found = rounds(log, begin, end)
    print(f"wakeboardd's {len(found)} rounds, ms: median, fastest tenth, slowest tenth", file=out)
    for key, name in PARTS:
        values = [getattr(r, key) for r in found if getattr(r, key) is not None]
        if values:
            print(f"  {name:48s} {'%6.1f %6.1f %6.1f' % tenths(values)}", file=out)
    mains = [b for b in log.buffers if b.kind == "main" and inside(b.rec)]
    if mains:
        print(f"backboardd's {len(mains)} main passes, ms: median, fastest tenth, slowest tenth", file=out)
        for name, values in (("recorded (CPU)", [b.commit - b.rec for b in mains]),
                             ("in line for the GPU", [b.start - b.sched for b in mains]),
                             ("the GPU draws it", [b.end - b.start for b in mains]),
                             ("from recording to the GPU's end", [b.end - b.rec for b in mains])):
            print(f"  {name:48s} {'%6.1f %6.1f %6.1f' % tenths(values)}", file=out)
        # visionOS draws no frame for a scene at rest and a head that keeps still (its own rule), so the spaces
        # between its frames say what it wanted, and the frames over a tick say what it could not have.
        starts = [b.rec for b in mains]
        hist = ticks(starts, tick)
        if hist:
            n = sum(hist.values())
            print("  one to the next in ticks, of 100: " + ", ".join(
                f"{k:g}: {100 * v / n:.0f}" for k, v in sorted(hist.items()) if 100 * v / n >= 0.5), file=out)
        late = sum(1 for b in mains if b.end - b.rec > tick)
        count, length = longest_run(starts, tick)
        print(f"  over a tick from recording to the GPU's end: {100 * late / len(mains):.0f} of 100; "
              + (f"the longest row with one on every tick: {count} passes, {length / 1000:.1f} s" if count
                 else "no two were one tick apart"), file=out)
        (n_late, n_rest), parts = late_parts(mains, tick)
        if n_late:
            print(f"  of the {n_late} over a tick, of 100 (and of those in time): "
                  + ", ".join(f"{name} {parts[k][0]:.0f} ({parts[k][1]:.0f})" for k, name in (
                      ("recording", f"recorded {SLOW_RECORDING_MS:g} ms over the usual"),
                      ("gpu", f"the GPU {SLOW_GPU_MS:g} ms over its fastest quarter"),
                      ("line", f"in line over {LONG_LINE_MS:g} ms"), ("none", "none of the three"))), file=out)
    print(f"GPU busy with traced command buffers: {100 * busy(log.buffers, begin, end):.0f} %", file=out)
    names = sorted({note.name for note in log.locks if inside(note.at)})
    for name in names:
        notes = [note for note in log.locks if note.name == name and inside(note.at)]
        count, copies = sum(n.locks for n in notes), sum(n.copies for n in notes)
        print(f"CPU locks of surfaces by {name}: {count / seconds:.1f} a second, {sum(n.ms for n in notes) / count:.1f} ms"
              f" each (longest {max(n.longest for n in notes):.1f}); {copies} of {count} copied the picture off the GPU",
              file=out)
    if not names:
        print("CPU locks of surfaces: no note in this stretch (none made, or a gpu-host without the notes)", file=out)
    if with_timeline:
        for name, one in zip(("a typical round", "a slow round"), pick(found)):
            if one:
                print(f"{name}, {one.whole:.1f} ms:", file=out)
                timeline(log, one, out)
    return found


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("log", help="gpu-host's log")
    parser.add_argument("--from", dest="begin", type=float, help="seconds on the caller's clock (default: the log's start)")
    parser.add_argument("--seconds", type=float, help="how long (default: to the log's end)")
    parser.add_argument("--clock-end", type=float,
                        help="what the caller's clock said when the log ended, if it is not the log's own clock")
    parser.add_argument("--hz", type=float, default=60, help="wakeboardd's clock (default 60)")
    parser.add_argument("--timeline", action="store_true", help="also a typical and a slow round, event by event")
    args = parser.parse_args()
    with open(args.log, errors="replace") as f:
        log = read(f)
    if not log.presents and not log.buffers:
        sys.exit("no traces: start gpu-host with -v --trace-frames --env M2V_TRACE_PASSES=1")
    first = min([p.swap for p in log.presents] + [b.rec for b in log.buffers])
    last = max([p.swap for p in log.presents] + [b.end for b in log.buffers])
    shift = last - args.clock_end * 1000 if args.clock_end is not None else 0.0
    begin = first if args.begin is None else args.begin * 1000 + shift
    end = last if args.seconds is None else begin + args.seconds * 1000
    if not first <= begin < end <= last + 1000:
        sys.exit(f"the stretch {begin / 1000:.2f} to {end / 1000:.2f} s is not in the log, which has "
                 f"{first / 1000:.2f} to {last / 1000:.2f} s")
    report(log, begin, end, args.hz, with_timeline=args.timeline)


if __name__ == "__main__":
    main()
