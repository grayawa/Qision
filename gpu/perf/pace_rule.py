#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""visionOS's choice between a frame on every tick and one on every second tick, replayed from the logs.

RealitySimulation's render loop (visionOS 27.3, 24N311) keeps a pace of its own, read in the firmware and written
down in docs/vision/frames.md ("What sets the pace"). At the beginning of each frame it has two times:

  the GPU time   the frame's last command buffer: its GPUEndTime less the moment its encoding ended
  the wait       how long was left when the loop asked to sleep until the next frame's encoding is to begin

Each goes through a filter (a scalar Kalman filter whose measurement noise is the variance of the last 4 samples).
The loop takes the GPU time's estimate plus 2 standard deviations (the upper bound) and the wait's estimate less 2
(the lower bound); a wait whose lower bound is negative is added to the upper bound. Against one display interval:

  full rate       left when the upper bound is over the interval: to "overcommitted" (encoding begins earlier by
                  the excess) where the wait's lower bound covers the excess, else to half rate
  half rate       left only when the upper bound is under the interval AND the wait's lower bound is over a whole
                  interval; looked at anew after 225 frames
  between them    23 frames of a test at the new pace before the next decision

This replays the GPU time's part over the main passes of a gpu-host log (`-v --trace-frames --env
M2V_TRACE_PASSES=1`). The guest's command buffer is committed before the host begins to record it, and its
GPUEndTime is the moment the guest takes the answer, so the loop's GPU time is the host's recording, the wait for
the GPU, the GPU's run and the answer's way back: here from the recording's begin to the GPU's end, and `--answer`
(0.5 ms, as measured from the GPU's end to the CPU of the guest's thread that the host wakes) on top. It says
whether the GPU time alone gave the loop a reason to leave full rate or to stay at half rate. The wait is in no log
of the host's; ikernel's `--trace-waits backboardd` gives it by the second ("waits:" lines, kernel/wait_trace.h),
and `--waits IKERNEL_LOG` reads them against the same rule: a loop whose wait is not over a whole interval is kept
at half rate however short its GPU time is, and one that asks late has its lateness counted as GPU time.

  python3 gpu/perf/pace_rule.py GPU_HOST_LOG [--from S --seconds N] [--hz 60] [--answer MS] [--waits IKERNEL_LOG]

Times are seconds here, as the firmware counts them. The filter's numbers are the firmware's defaults; the three
preferences of com.apple.RealitySimulation that change them are named beside each.
"""

import argparse
import math
import re
import sys

import frame_chain

BIAS = 2.0                # FrameTimingBias: standard deviations between an estimate and its bound
INNOVATION = 50e-6        # ExpectedGPUTimeInnovation and ExpectedPacingWaitInnovation: the filters' own noise
FIRST_VARIANCE = 1e-6     # of an estimate that has seen nothing
WINDOW = 4                # samples the measurement's variance is taken from
HALF_FRAMES = 225         # at half rate, or overcommitted, before the loop looks anew
TEST_FRAMES = 23          # of a test
ANSWER = 0.5e-3           # from the GPU's end to the guest's thread that takes the answer (measured: 0.48 ms, 0.84 a tenth)

FULL, OVER, HALF, TEST, TEST_HALF = "full rate", "overcommitted", "half rate", "test at full rate", "test at half rate"
WAITS = re.compile(r"waits: (\S+) thread (\d+): (\d+) asks in (\d+) ms, (\d+) late, (\d+) measured; ms least middle "
                   r"most: left ([\d.-]+) ([\d.-]+) ([\d.-]+); apart ([\d.-]+) ([\d.-]+) ([\d.-]+); "
                   r"busy ([\d.-]+) ([\d.-]+) ([\d.-]+); ran ([\d.-]+) ([\d.-]+) ([\d.-]+)")


class Estimate:
    """The loop's filter of one time. It begins at half an interval, and a pace that changes begins it anew."""

    def __init__(self, interval):
        self.value, self.ahead = interval / 2, FIRST_VARIANCE + INNOVATION ** 2
        self.first, self.seen, self.last = 100 * (interval / 4) ** 2, 0, []

    def observe(self, sample):
        self.last = (self.last + [sample])[-WINDOW:]
        self.seen += 1
        if self.seen > WINDOW:
            mean = sum(self.last) / WINDOW
            noise = sum((mean - x) ** 2 for x in self.last) / WINDOW
        else:
            noise = self.first
        gain = self.ahead / (self.ahead + noise) if self.ahead + noise else 1.0
        self.value += gain * (sample - self.value)
        self.ahead = (1 - gain) * self.ahead + INNOVATION ** 2

    def bound(self, sign):
        return self.value + sign * BIAS * math.sqrt(self.ahead)


class Pace:
    """The loop's state. `step` is one frame's decision from the two bounds; it says whether the pace changed."""

    def __init__(self):
        self.state, self.test, self.hold, self.early = TEST, TEST_FRAMES, 0, 0.0

    def half(self):
        return self.state in (HALF, TEST_HALF)

    def _to(self, state):
        was = self.half()
        self.state = state
        if state in (TEST, TEST_HALF):
            self.test = TEST_FRAMES
        if state in (OVER, HALF):
            self.hold = HALF_FRAMES
        return was != self.half()

    def step(self, upper, lower, interval):
        if lower < 0:
            upper -= lower
        excess, self.early = upper - interval, 0.0
        if self.state == FULL:
            if excess > 0:
                if lower > excess:
                    self.early = excess
                    return self._to(OVER)
                return self._to(HALF)
        elif self.state == TEST:
            if self.test:
                self.test -= 1
            elif excess < 0:
                return self._to(FULL)
            else:
                return self._to(OVER if lower > excess else HALF)
        elif self.state == HALF:
            if not self.hold:
                return self._to(TEST_HALF)
            if excess < 0 and lower > interval:
                return self._to(TEST)
            self.hold -= 1
        elif self.state == TEST_HALF:
            if self.test:
                self.test -= 1
            elif excess < 0 and lower > interval:
                return self._to(FULL)
            elif lower <= interval or lower - interval <= excess:
                return self._to(HALF)
            else:
                return self._to(OVER)
        elif self.state == OVER:
            changed = False
            if self.hold:
                self.hold -= 1
            else:
                changed = self._to(TEST)
            if excess < 0:
                return self._to(FULL) or changed
            if lower <= excess:
                return self._to(HALF) or changed
            self.early = excess
            return changed
        return False


def gpu_times(log, begin, end, answer=ANSWER):
    """(when, seconds) of each main pass of the stretch: from the host's recording's begin to its end on the GPU, and
    the answer's way back to the guest."""
    return [(b.commit, (b.end - b.rec) / 1000 + answer) for b in log.buffers
            if b.kind == "main" and begin <= b.commit < end]


def bounds(samples, interval):
    """The GPU time's upper bound after each sample, with one filter over them all: what the passes alone say."""
    estimate, out = Estimate(interval), []
    for sample in samples:
        estimate.observe(sample)
        out.append(estimate.bound(+1))
    return out


def decide(gpu, wait, interval):
    """The pace frame by frame for the two times as the loop measured them, a pair a frame: (state, upper, lower)."""
    pace, out = Pace(), []
    a, b = Estimate(interval), Estimate(interval)
    for gpu_time, left in zip(gpu, wait):
        upper, lower = a.bound(+1), b.bound(-1)
        if pace.step(upper, lower, interval):
            a, b = Estimate(interval), Estimate(interval)
        out.append((pace.state, upper, lower))
        a.observe(gpu_time)
        b.observe(left)
    return out


def waits(lines):
    """The "waits:" lines of an ikernel log: (program, thread, asks, ms, late, left, apart, busy, ran), spans in ms."""
    out = []
    for line in lines:
        m = WAITS.search(line)
        if m:
            v = [float(x) for x in m.groups()[6:]]
            out.append((m[1], int(m[2]), int(m[3]), int(m[4]), int(m[5]), v[0:3], v[3:6], v[6:9], v[9:12]))
    return out


def median(values):
    return sorted(values)[len(values) // 2]


def report(log, begin, end, hz, wait_lines=(), answer=ANSWER, out=sys.stdout):
    interval = 1.0 / hz
    found = gpu_times(log, begin, end, answer)
    if len(found) < 3:
        print("fewer than three main passes in the stretch", file=out)
        return False
    samples = [s for _, s in found]
    upper = bounds(samples, interval)
    over = sum(u > interval for u in upper)
    print(f"{len(found)} main passes in {(end - begin) / 1000:.1f} s; an interval is {interval * 1000:.2f} ms", file=out)
    longer = sum(s > interval for s in samples)
    print(f"the GPU time (the recording's begin to the GPU's end, and {answer * 1000:.2f} for the answer), ms: "
          f"{median(samples) * 1000:.2f} at the middle, {max(samples) * 1000:.2f} at most; {longer} of {len(samples)} "
          f"passes took longer than an interval", file=out)
    print(f"its upper bound, ms: {median(upper) * 1000:.2f} at the middle, {max(upper) * 1000:.2f} at most; over the "
          f"interval after {over} of {len(upper)} passes", file=out)
    print("  by the GPU time alone the loop " + (
        "has no reason to leave full rate, and none to stay at half rate" if not over else
        "has a reason to leave full rate (for an earlier start where its wait covers the excess), and at half rate "
        "it stays there while the bound is over the interval"), file=out)
    print("second  passes  GPU time ms  upper bound ms  over", file=out)
    rows = {}
    for (when, sample), bound in zip(found, upper):
        rows.setdefault(int((when - begin) / 1000), []).append((sample, bound))
    for second in sorted(rows):
        row = rows[second]
        print(f"{second:6d} {len(row):7d} {median([s for s, _ in row]) * 1000:12.2f} "
              f"{max(b for _, b in row) * 1000:15.2f} {sum(b > interval for _, b in row):5d}", file=out)
    tick = interval * 1000
    for program, thread, asks, ms, late, left, apart, was_busy, ran in wait_lines:
        half = apart[1] > 1.5 * tick
        says = ("on every second tick; " + ("its wait is over an interval at the least: the rule lets it back"
                                             if left[0] > tick else
                                             "its wait is not over an interval at the least: the rule keeps it there")
                if half else
                "on every tick; " + (f"{late} asks came late, which the rule counts as GPU time" if late else
                                     "no ask came late"))
        print(f"waits of {program}, thread {thread}: {asks} asks in {ms} ms, {apart[1]:.2f} ms apart; left "
              f"{left[0]:.2f} at least and {left[1]:.2f} at the middle; busy {was_busy[1]:.2f} of which {ran[1]:.2f} "
              f"on a CPU (most {was_busy[2]:.2f}): {says}", file=out)
    return True


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("log", help="gpu-host's log")
    ap.add_argument("--from", dest="begin", type=float, help="seconds on the log's clock (default: its first main pass)")
    ap.add_argument("--seconds", type=float, default=10.0)
    ap.add_argument("--hz", type=float, default=60.0, help="visionOS's clock (default 60)")
    ap.add_argument("--answer", type=float, default=ANSWER * 1000, metavar="MS",
                    help="from the GPU's end to the guest's thread that takes the answer (default 0.5)")
    ap.add_argument("--waits", help="an ikernel log with --trace-waits lines")
    args = ap.parse_args()
    with open(args.log, errors="replace") as f:
        log = frame_chain.read(f)
    mains = [b for b in log.buffers if b.kind == "main"]
    if not mains:
        sys.exit("no main passes in the log: was gpu-host started with -v --trace-frames --env M2V_TRACE_PASSES=1?")
    begin = args.begin * 1000 if args.begin is not None else mains[0].commit
    lines = []
    if args.waits:
        with open(args.waits, errors="replace") as f:
            lines = waits(f)
    sys.exit(0 if report(log, begin, begin + args.seconds * 1000, args.hz, lines, args.answer / 1000) else 1)


if __name__ == "__main__":
    main()
