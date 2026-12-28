# SPDX-License-Identifier: GPL-3.0-or-later

import io
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from frame_chain import busy, late_parts, longest_run, pick, read, report, rounds, ticks

SCRIPT = Path(__file__).with_name("frame_chain.py")
MS = 1_000_000
MAIN = "R2016x1712x2s4/0#155,BGRA8UnormSRGB,Memoryless,Clear+MultisampleResolve>1+0@0=1{clear_all*2:8}"
SMALL = "R124x122s4/0#182,BGRA10XR,Private,Load+Store>0+0@0=1{icon*1:3}"
COMPOSITE = "R4032x1712/0#1,BGRA8UnormSRGB,Private,Clear+Store>1+0@0=1{composite_test*2:6}"
APP = "R4032x1712/0#65519,RGBA8Unorm,Private,DontCare+Store>1+0@0=1{displayPresentFragment*1:4}"


def passes(rec, commit, sched, start, end, text):
    """A command buffer's line; the times in milliseconds."""
    return (f"m2v-passes start={int(start * MS)} ns={int((end - start) * MS)} truncated=false recording={int(rec * MS)} "
            f"commit={int(commit * MS)} scheduled={int(sched * MS)} retiring={int((end + 0.1) * MS)} {text}")


def present(swap, notified, surface=1, state="drawn"):
    stamps = [swap + 0.1, swap + 0.1, swap + 0.1, swap + 0.2, notified, notified + 0.1, notified + 0.1]
    return (f"gpu-host: frame: op=present surface={surface} swap_ns={int(swap * MS)} wait=0:0 release=0:0 seq=7 "
            f"state={state} result=0 ns={','.join(str(int(s * MS)) for s in stamps)}")


def start(count, period, lock, base=1000.0, line=0.0):
    """`count` rounds of `period` ms: a composite, the swap `lock` ms after the GPU drew it, a main pass, the app's."""
    lines = []
    for i in range(count):
        t = base + i * period
        lines.append(passes(t, t + 0.5, t + 0.5, t + 0.5 + line, t + 1.5 + line, COMPOSITE))
        swap = t + 1.5 + line + lock
        lines.append(present(swap, swap + 2, surface=1 + i % 2))
        lines.append(passes(swap, swap + 0.2, swap + 0.2, swap + 1, swap + 1.5, APP))
        lines.append(passes(t + 2, t + 5, t + 5, t + 5, t + 9, MAIN))
        lines.append(passes(t + 3, t + 3.1, t + 3.1, t + 9, t + 9.5, SMALL))
    return lines


class FrameChainTest(unittest.TestCase):
    def test_kinds(self):
        log = read(start(3, 20, 4))
        self.assertEqual([b.kind for b in log.buffers[:4]], ["composite", "main", "other", "app"])
        self.assertEqual(len(log.presents), 3)
        # Without a larger multisampled pass the small one is the main pass: the largest is what counts.
        self.assertEqual(read([passes(0, 1, 1, 1, 2, SMALL)]).buffers[0].kind, "main")

    def test_rounds_and_their_parts(self):
        log = read(start(31, 30, 16, line=2))
        found = rounds(log, 1000, 1000 + 30 * 30)
        self.assertEqual(len(found), 30)
        one = found[4]
        for got, want in ((one.record, 0.5), (one.line, 2), (one.gpu, 1), (one.to_swap, 16), (one.shown, 2),
                          (one.next, 30 - 19.5), (one.whole, 30)):
            self.assertAlmostEqual(got, want, places=3)

    def test_a_composite_without_a_swap_is_no_round(self):
        lines = start(4, 30, 16)
        del lines[6]  # the second round's present
        self.assertEqual(len(rounds(read(lines), 0, 1e9)), 2)

    def test_ticks(self):
        self.assertEqual(ticks([0, 16.7, 50, 75, 141.7], 1000 / 60), {1: 1, 2: 1, 1.5: 1, 4: 1})

    def test_longest_run(self):
        tick = 1000 / 60
        # Three one tick apart, a space of three ticks, then five one tick apart.
        times = [k * tick for k in (0, 1, 2, 5, 6, 7, 8, 9, 12)]
        count, length = longest_run(times, tick)
        self.assertEqual(count, 5)
        self.assertAlmostEqual(length, 4 * tick)
        self.assertEqual(longest_run([0, 50, 100], tick), (0, 0.0))
        self.assertEqual(longest_run([], tick), (0, 0.0))

    def test_backboardd_by_ticks(self):
        # A frame at every tick for 30 ticks, then one every third tick: what visionOS does while something moves, and
        # at rest. Each takes 7 ms, and one of them 20.
        tick, lines, t = 1000 / 60, [], 1000.0
        for i in range(60):
            took = 20 if i == 40 else 7
            lines.append(passes(t, t + 1, t + 1, t + 2, t + took, MAIN))
            t += tick if i < 30 else 3 * tick
        out = io.StringIO()
        report(read(lines), 1000, t, 60, out)
        text = out.getvalue()
        self.assertIn("one to the next in ticks, of 100: 1: 51, 3: 49", text)
        self.assertIn("over a tick from recording to the GPU's end: 2 of 100; "
                      "the longest row with one on every tick: 31 passes, 0.5 s", text)
        out = io.StringIO()
        report(read(lines[40:]), 1000, t, 60, out)
        self.assertIn("no two were one tick apart", out.getvalue())

    def test_late_parts(self):
        # 100 frames on a tick of 10 ms, each recorded in 1 ms, in line 0.5 ms, drawn in 4 ms. Every tenth is late:
        # five by a recording of 8 ms, three by a GPU that took 9 ms, two by both. Four more had the GPU for 8 ms and
        # were still in time, and one stood in line for 3 ms and was.
        lines = []
        for i in range(100):
            t, rec, gpu, line = 1000.0 + 10 * i, 1.0, 4.0, 0.5
            if i % 10 == 0:
                k = i // 10
                rec, gpu = (8.0, 4.0) if k < 5 else (2.4, 9.0) if k < 8 else (8.0, 9.0)
            elif i in (11, 21, 31, 41):
                gpu = 8.0
            elif i == 51:
                line = 3.0
            lines.append(passes(t, t + rec, t + rec, t + rec + line, t + rec + line + gpu, MAIN))
        (late, rest), parts = late_parts(read(lines).buffers, 10.0)
        self.assertEqual((late, rest), (10, 90))
        self.assertEqual(parts["recording"], (70.0, 0.0))
        self.assertEqual(parts["gpu"][0], 50.0)
        self.assertAlmostEqual(parts["gpu"][1], 100 * 4 / 90)
        self.assertAlmostEqual(parts["line"][1], 100 * 1 / 90)
        self.assertEqual(parts["none"][0], 0.0)
        out = io.StringIO()
        report(read(lines), 1000, 2000, 100, out)
        self.assertIn("of the 10 over a tick, of 100 (and of those in time): recorded 1.5 ms over the usual 70 (0), "
                      "the GPU 3 ms over its fastest quarter 50 (4), in line over 2 ms 0 (1), none of the three 0 (94)",
                      out.getvalue())
        out = io.StringIO()
        report(read(lines[1:10]), 1000, 2000, 100, out)  # none is late: the line is left out
        self.assertNotIn("over a tick, of 100", out.getvalue())

    def test_busy_counts_overlaps_once(self):
        log = read([passes(0, 0, 0, 10, 20, MAIN), passes(0, 0, 0, 15, 30, SMALL), passes(0, 0, 0, 90, 120, APP)])
        self.assertAlmostEqual(busy(log.buffers, 0, 100), 0.30)

    def test_pick(self):
        found = rounds(read(start(41, 20, 4) + start(4, 60, 44, base=5000.0)), 0, 1e9)
        typical, slow = pick(found)
        self.assertAlmostEqual(typical.whole, 20, places=3)
        self.assertAlmostEqual(slow.whole, 60, places=3)
        self.assertEqual(pick([]), (None, None))

    def test_report_before_and_after(self):
        # With the lock a round is 30 ms and the swap comes 16 ms after the composite; without it a tick and 0.4 ms.
        note = ("gpu-host: surface locks: wakeboardd: 33 in 1.00 s, 528.0 ms here (longest 24.0); 33 of them wrote the"
                " GPU's copy to the pages, 500.0 ms")
        before = start(101, 30, 16)
        before[200:200] = [note]
        before[400:400] = [note]
        out = io.StringIO()
        report(read(before), 1000, 4000, 60, out, with_timeline=True)
        text = out.getvalue()
        self.assertIn("33.3 main passes, 33.3 composites, 33.3 pictures for the app, 33.3 swaps (100 drawn)", text)
        self.assertIn("swap to swap in ticks, of 100: 2: 100", text)
        self.assertRegex(text, r"from there to SwapEnd \(the swap's own calls\) +16\.0 +16\.0 +16\.0")
        self.assertRegex(text, r"the round +30\.0 +30\.0 +30\.0")
        self.assertIn("GPU busy with traced command buffers: 20 %", text)
        self.assertIn("CPU locks of surfaces by wakeboardd: 22.0 a second, 16.0 ms each (longest 24.0); "
                      "66 of 66 copied the picture off the GPU", text)
        self.assertIn("a typical round, 30.0 ms:", text)
        self.assertIn("SwapEnd, surface 1: drawn, the app's picture passed on 2.0 ms later", text)

        out = io.StringIO()
        report(read(start(181, 1000 / 60, 0.4)), 1000, 4000, 60, out)
        text = out.getvalue()
        self.assertIn("60.0 swaps (180 drawn)", text)
        self.assertIn("swap to swap in ticks, of 100: 1: 100", text)
        self.assertIn("no note in this stretch", text)

    def test_command_line_and_the_callers_clock(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory, "gpu-host.log")
            path.write_text("\n".join(start(101, 30, 16)) + "\n")
            run = lambda *more: subprocess.run([sys.executable, str(SCRIPT), str(path), *more], capture_output=True,
                                               text=True)
            whole = run()
            self.assertEqual(whole.returncode, 0, whole.stderr)
            self.assertIn("(101 drawn)", whole.stdout)
            # The log ends at 4.019 s of its own clock; the caller's clock said 504.019 then.
            part = run("--clock-end", "504.019", "--from", "501.0", "--seconds", "1.5")
            self.assertEqual(part.returncode, 0, part.stderr)
            self.assertIn("1.5 s of the log", part.stdout)
            self.assertIn("(50 drawn)", part.stdout)
            outside = run("--from", "900", "--seconds", "5")
            self.assertNotEqual(outside.returncode, 0)
            self.assertIn("is not in the log", outside.stderr)
            path.write_text("nothing traced\n")
            self.assertIn("no traces", run().stderr)


if __name__ == "__main__":
    unittest.main()
