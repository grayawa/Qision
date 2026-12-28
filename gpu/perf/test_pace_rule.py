# SPDX-License-Identifier: GPL-3.0-or-later

import io
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

import frame_chain
from pace_rule import (FULL, HALF, HALF_FRAMES, OVER, TEST, TEST_FRAMES, TEST_HALF, Estimate, Pace, bounds, decide,
                       report, waits)

SCRIPT = Path(__file__).with_name("pace_rule.py")
T90 = 1 / 90
MAIN = "R2016x1712x2s4/0#7,BGRA8UnormSRGB,Memoryless,Clear+MultisampleResolve>1+0@0=5000000{fsCALayer*14:61320}"
COMPOSITE = "R4032x1712/0#1,BGRA8UnormSRGB,Private,Clear+Store>1+0@0=300000{composite_1_layers_frag_func*2:6}"
# As kernel/wait_trace.cpp writes it.
WAITS_LINE = ("waits: backboardd thread 4711: 45 asks in 1004 ms, 2 late, 45 measured; ms least middle most: "
              "left 0.00 10.61 11.92; apart 22.21 22.22 22.24; busy 9.87 11.60 23.05; ran 3.10 4.25 6.00\n")


def pass_line(commit, gpu_ms, text=MAIN):
    """A line of gpu-host's log for a command buffer whose recording begins 1.2 ms before its commit at `commit` ms
    and whose GPU work ends `gpu_ms` after it."""
    ns = lambda ms: round(ms * 1e6)
    return (f"m2v-passes start={ns(commit + 0.4)} ns={ns(gpu_ms - 0.4)} truncated=false recording={ns(commit - 1.2)} "
            f"commit={ns(commit)} scheduled={ns(commit)} retiring={ns(commit + gpu_ms)} {text}\n")


def made_up(gpu_ms, frames=270, tick=1000 / 90, begin=5_000_000.0):
    lines = []
    for k in range(frames):
        at = begin + k * tick
        lines.append(pass_line(at, gpu_ms(k) if callable(gpu_ms) else gpu_ms))
        lines.append(pass_line(at + 2.0, 0.5, COMPOSITE))
    return lines


def settle(pace, frames, upper, lower, interval=T90):
    for _ in range(frames):
        pace.step(upper, lower, interval)
    return pace.state


class EstimateTest(unittest.TestCase):
    def test_steady_samples_are_followed_and_the_bound_is_two_deviations_of_the_filters_own_noise(self):
        e = Estimate(T90)
        for _ in range(40):
            e.observe(0.0085)
        self.assertAlmostEqual(e.value, 0.0085, places=6)
        self.assertAlmostEqual(e.bound(+1), 0.0085 + 2 * 50e-6, places=6)
        self.assertAlmostEqual(e.bound(-1), 0.0085 - 2 * 50e-6, places=6)

    def test_it_begins_at_half_an_interval_and_trusts_its_first_samples_little(self):
        e = Estimate(T90)
        self.assertAlmostEqual(e.value, T90 / 2)
        e.observe(0.020)
        self.assertLess(e.value, T90 / 2 + 0.002)  # one sample of 20 ms moves it by less than 2 ms

    def test_samples_that_scatter_widen_the_bound(self):
        calm, wild = Estimate(T90), Estimate(T90)
        for k in range(60):
            calm.observe(0.0085)
            wild.observe(0.0085 + (0.002 if k % 2 else -0.002))
        self.assertGreater(wild.bound(+1) - wild.value, 2 * (calm.bound(+1) - calm.value))

    def test_one_long_sample_among_steady_ones_is_noise_to_it(self):
        e = Estimate(T90)
        for _ in range(60):
            e.observe(0.0085)
        e.observe(0.0185)  # 10 ms more, once: the last 4 samples scatter, so the sample is trusted little
        self.assertLess(e.bound(+1), 0.0088)


class PaceTest(unittest.TestCase):
    def test_a_loop_begins_with_a_test_and_goes_to_full_rate_when_the_gpu_time_fits(self):
        p = Pace()
        self.assertEqual(settle(p, TEST_FRAMES, 0.009, 0.004), TEST)
        self.assertEqual(settle(p, 1, 0.009, 0.004), FULL)
        self.assertEqual(settle(p, 500, 0.011, 0.0001), FULL)  # under the interval: no wait is asked for

    def test_full_rate_is_left_for_half_rate_when_the_wait_does_not_cover_the_excess(self):
        p = Pace()
        settle(p, TEST_FRAMES + 1, 0.009, 0.004)
        self.assertTrue(p.step(0.0120, 0.0005, T90))  # 0.9 ms over, 0.5 ms of wait
        self.assertEqual(p.state, HALF)

    def test_full_rate_is_left_for_an_earlier_start_when_the_wait_covers_the_excess(self):
        p = Pace()
        settle(p, TEST_FRAMES + 1, 0.009, 0.004)
        self.assertFalse(p.step(0.0120, 0.0030, T90))  # the pace stays: a frame on every tick
        self.assertEqual(p.state, OVER)
        self.assertAlmostEqual(p.early, 0.0120 - T90)
        self.assertEqual(settle(p, 3, 0.0100, 0.0030), FULL)  # and back when it fits again
        self.assertEqual(p.early, 0.0)

    def test_a_wait_whose_lower_bound_is_negative_counts_as_gpu_time(self):
        p = Pace()
        settle(p, TEST_FRAMES + 1, 0.009, 0.004)
        p.step(0.0100, -0.0020, T90)  # 10 ms would fit, but the loop is 2 ms late for its own start
        self.assertEqual(p.state, HALF)

    def test_half_rate_is_kept_while_the_wait_is_not_over_a_whole_interval_however_short_the_gpu_time(self):
        p = Pace()
        settle(p, TEST_FRAMES + 1, 0.009, 0.004)
        p.step(0.0130, 0.0, T90)
        self.assertEqual(settle(p, HALF_FRAMES, 0.0040, T90 - 0.0002), HALF)
        self.assertEqual(settle(p, 1, 0.0040, T90 - 0.0002), TEST_HALF)  # looked at anew after 225 frames
        self.assertEqual(settle(p, TEST_FRAMES + 1, 0.0040, T90 - 0.0002), HALF)  # and kept
        self.assertEqual(settle(p, 3 * (HALF_FRAMES + TEST_FRAMES + 2), 0.0040, T90 - 0.0002) in (HALF, TEST_HALF), True)

    def test_half_rate_is_left_at_once_when_both_fit_and_full_rate_follows_a_test(self):
        p = Pace()
        settle(p, TEST_FRAMES + 1, 0.009, 0.004)
        p.step(0.0130, 0.0, T90)
        settle(p, 10, 0.0090, 0.0100)
        self.assertEqual(p.state, HALF)
        self.assertTrue(p.step(0.0090, T90 + 0.0005, T90))
        self.assertEqual(p.state, TEST)
        self.assertEqual(settle(p, TEST_FRAMES + 1, 0.0090, 0.0020), FULL)

    def test_a_test_at_full_rate_that_does_not_fit_ends_at_half_rate_again(self):
        p = Pace()
        settle(p, TEST_FRAMES + 1, 0.009, 0.004)
        p.step(0.0130, 0.0, T90)
        p.step(0.0090, T90 + 0.0005, T90)
        self.assertEqual(settle(p, TEST_FRAMES, 0.0125, 0.0001), TEST)
        self.assertTrue(p.step(0.0125, 0.0001, T90))
        self.assertEqual(p.state, HALF)

    def test_an_earlier_start_ends_at_half_rate_when_the_wait_no_longer_covers_it(self):
        p = Pace()
        settle(p, TEST_FRAMES + 1, 0.009, 0.004)
        p.step(0.0120, 0.0030, T90)
        self.assertTrue(p.step(0.0150, 0.0030, T90))
        self.assertEqual(p.state, HALF)
        self.assertEqual(p.early, 0.0)


class DecideTest(unittest.TestCase):
    """A loop at clock 90 whose GPU time is 8.5 ms but for a run of long passes, with the wait it would measure."""
    LONG = [0.0085] * 100 + [0.0125] * 80 + [0.0085] * 700

    def states(self, busy, gpu=None, interval=T90):
        """The wait is what a pace of one or two intervals leaves of `busy` seconds; the pace is the rule's own."""
        gpu, pace, out = gpu or self.LONG, Pace(), []
        a, b = Estimate(interval), Estimate(interval)
        for sample in gpu:
            if pace.step(a.bound(+1), b.bound(-1), interval):
                a, b = Estimate(interval), Estimate(interval)
            out.append(pace.state)
            a.observe(sample)
            b.observe((2 if pace.half() else 1) * interval - busy)
        return out

    def test_decide_is_the_rule_over_the_two_times_as_measured(self):
        found = decide([0.0085] * 60, [0.006] * 60, T90)
        self.assertEqual([s for s, _, _ in found[:TEST_FRAMES]], [TEST] * TEST_FRAMES)
        self.assertEqual({s for s, _, _ in found[TEST_FRAMES:]}, {FULL})
        self.assertAlmostEqual(found[-1][1], 0.0086, places=5)
        self.assertAlmostEqual(found[-1][2], 0.0059, places=5)

    def test_steady_passes_under_the_interval_stay_at_full_rate(self):
        self.assertEqual(set(self.states(0.005, [0.0085] * 400)[TEST_FRAMES + 1:]), {FULL})
        self.assertLess(max(bounds([0.0085] * 400, T90)[10:]), 0.0090)

    def test_one_long_pass_is_not_followed(self):
        one = [0.0085 + 0.0003 * (k % 3) for k in range(100)] + [0.0186] + [0.0085 + 0.0003 * (k % 3) for k in range(100)]
        self.assertLess(max(bounds(one, T90)[10:]), 0.0095)

    def test_long_passes_make_a_loop_with_time_to_spare_begin_earlier_and_not_slower(self):
        states = self.states(0.005)
        self.assertIn(OVER, states)
        self.assertNotIn(HALF, states)
        self.assertEqual(states[-1], FULL)

    def test_long_passes_send_a_loop_with_little_to_spare_to_half_rate_and_it_comes_back(self):
        states = self.states(0.0105)  # 0.6 ms left on every tick, 11.7 on every second one
        self.assertIn(HALF, states)
        self.assertEqual(states[-1], FULL)

    def test_the_same_passes_keep_a_busier_loop_at_half_rate_though_its_gpu_time_fits_again(self):
        states = self.states(0.01105)  # on every second tick 11.17 ms are left: over an interval, but not by the margin
        self.assertEqual(states[90], FULL)
        self.assertEqual(states[-1] in (HALF, TEST_HALF), True)
        self.assertGreater(sum(s in (HALF, TEST_HALF) for s in states), 600)

    def test_a_loop_much_busier_than_an_interval_goes_to_half_rate_without_a_long_pass(self):
        states = self.states(0.0140, [0.0085] * 400)  # 2.9 ms late for each start: with 8.6 ms that is over 11.1
        self.assertEqual(states[-1] in (HALF, TEST_HALF), True)

    def test_at_clock_60_the_same_passes_change_nothing(self):
        self.assertEqual(set(self.states(0.01105, interval=1 / 60)[TEST_FRAMES + 1:]), {FULL})


class ReportTest(unittest.TestCase):
    def text(self, lines, **more):
        out = io.StringIO()
        log = frame_chain.read(lines)
        ok = report(log, 5_000_000.0, 5_003_000.0, 90, out=out, **more)
        return ok, out.getvalue()

    def test_passes_that_fit(self):
        ok, text = self.text(made_up(8.5))
        self.assertTrue(ok)
        self.assertIn("270 main passes in 3.0 s; an interval is 11.11 ms", text)
        self.assertIn("the GPU time (the recording's begin to the GPU's end, and 0.50 for the answer), ms: 10.20 at "
                      "the middle, 10.20 at most; 0 of 270 passes took longer than an interval", text)
        self.assertIn("over the interval after 0 of 270 passes", text)
        self.assertIn("has no reason to leave full rate", text)
        self.assertRegex(text, r"\n     1      90        10.20           10.30     0\n")

    def test_passes_that_do_not_fit_are_counted_in_their_second(self):
        ok, text = self.text(made_up(lambda k: 10.5 if 100 <= k < 160 else 8.5))
        self.assertTrue(ok)
        self.assertIn("60 of 270 passes took longer than an interval", text)
        self.assertIn("has a reason to leave full rate", text)
        rows = [line.split() for line in text.splitlines() if line[:7].strip().isdigit()]
        self.assertEqual([int(r[4]) > 0 for r in rows], [False, True, False])

    def test_the_kernels_waits_are_read_against_the_rule(self):
        late = WAITS_LINE.replace("apart 22.21 22.22 22.24", "apart 11.10 11.11 11.13").replace("thread 4711", "thread 7")
        back = WAITS_LINE.replace("left 0.00 10.61", "left 11.60 12.61").replace("thread 4711", "thread 8")
        calm = late.replace("2 late", "0 late").replace("thread 7", "thread 9")
        ok, text = self.text(made_up(8.5), wait_lines=waits([WAITS_LINE, "something else\n", late, back, calm]))
        self.assertIn("waits of backboardd, thread 4711: 45 asks in 1004 ms, 22.22 ms apart; left 0.00 at least and "
                      "10.61 at the middle; busy 11.60 of which 4.25 on a CPU (most 23.05): on every second tick; its "
                      "wait is not over an interval at the least: the rule keeps it there", text)
        self.assertIn("thread 7: 45 asks in 1004 ms, 11.11 ms apart", text)
        self.assertIn("on every tick; 2 asks came late, which the rule counts as GPU time", text)
        self.assertIn("on every second tick; its wait is over an interval at the least: the rule lets it back", text)
        self.assertIn("on every tick; no ask came late", text)

    def test_the_answers_way_back_counts(self):
        """A pass of 9.6 ms after its commit fits with the answer's usual 0.5 ms and does not with 1 ms."""
        ok, text = self.text(made_up(9.3))
        self.assertIn("11.00 at the middle", text)
        self.assertIn("has no reason to leave full rate", text)
        ok, text = self.text(made_up(9.3), answer=0.001)
        self.assertIn("and 1.00 for the answer), ms: 11.50 at the middle", text)
        self.assertIn("it stays there while the bound is over the interval", text)

    def test_a_stretch_without_passes(self):
        out = io.StringIO()
        self.assertFalse(report(frame_chain.read(made_up(8.5)), 9_000_000.0, 9_001_000.0, 90, out=out))
        self.assertIn("fewer than three main passes", out.getvalue())

    def test_command_line(self):
        with tempfile.TemporaryDirectory() as d:
            log, kernel = Path(d, "gpu-host.log"), Path(d, "ikernel.log")
            log.write_text("".join(made_up(8.5)))
            kernel.write_text(WAITS_LINE)
            done = subprocess.run([sys.executable, str(SCRIPT), str(log), "--seconds", "3", "--waits", str(kernel)],
                                  capture_output=True, text=True)
            self.assertEqual(done.returncode, 0, done.stderr)
            self.assertIn("270 main passes in 3.0 s", done.stdout)
            self.assertIn("waits of backboardd", done.stdout)
            empty = Path(d, "empty.log")
            empty.write_text("nothing\n")
            done = subprocess.run([sys.executable, str(SCRIPT), str(empty)], capture_output=True, text=True)
            self.assertEqual(done.returncode, 1)
            self.assertIn("no main passes in the log", done.stderr)


if __name__ == "__main__":
    unittest.main()
