# SPDX-License-Identifier: GPL-3.0-or-later

import io
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

import frame_chain
import gpu_account
from gpu_batches import align, read, report, split

SCRIPT = Path(__file__).with_name("gpu_batches.py")
TICKS = 19200  # of the GPU's counter in a millisecond
BOOT = 220_000_000.0  # the trace's clock where the made-up run begins, ms
ASLEEP = 25_000.0  # what the log's clock is behind it
OWN, OTHER = 51, 13


def varint(n):
    out = b""
    while True:
        b = n & 127
        n >>= 7
        if n:
            out += bytes([b | 128])
        else:
            return out + bytes([b])


def number(field, value):
    return varint(field << 3) + varint(value)


def message(field, body):
    return varint(field << 3 | 2) + varint(len(body)) + body


def event(ms, field, values, thread=77):
    """An FtraceEvent at `ms`: its time, the thread it was written in, and the event's numbers under `field`."""
    body = b"".join(number(k + 1, v) for k, v in enumerate(values))
    return message(2, number(1, round(ms * 1e6)) + number(2, thread) + message(field, body))


def ticks(ms):
    return round((ms - BOOT + 1000) * TICKS)


def batch(context, stamp, queued, start, end, active, priority, thread, numbers=(534, 535, 537)):
    """The three events of one batch, as the kernel writes them: handed over, into the ring, done."""
    ring = queued + 0.05
    kernel = ring - ASLEEP  # the kernel's own seconds stand while the device sleeps, as the log's clock does
    return [event(queued, numbers[0], [context, stamp, 1, 24, priority], thread),
            event(ring, numbers[1], [context, stamp, 1, 24, ticks(ring), int(kernel // 1000), int(kernel % 1000 * 1000),
                                     priority, 0, 0, 0, 0, 0], thread),
            event(end + 0.02, numbers[2], [context, stamp, 0, 0, 24, ticks(start), ticks(end), priority, 0, 0, 0, 0, 0,
                                           0, ticks(ring), ticks(end), round(active * TICKS)], 9)]


def trace(*events):
    return message(1, message(1, number(1, 0) + b"".join(events)))


def pass_line(rec, commit, start, end, text):
    """A line of gpu-host's log for one command buffer, its times on the log's clock."""
    ns = lambda ms: round((ms - ASLEEP) * 1e6)
    return (f"m2v-passes start={ns(start)} ns={round((end - start) * 1e6)} truncated=false recording={ns(rec)} "
            f"commit={ns(commit)} scheduled={ns(commit)} retiring={ns(end)} {text}\n")


MAIN = "R2016x1712x2s4/0#7,BGRA8UnormSRGB,Memoryless,Clear+MultisampleResolve>1+0@0=5000000{fsCALayer*14:61320}"
COMPOSITE = "R4032x1712/0#1,BGRA8UnormSRGB,Private,Clear+Store>1+0@0=300000{composite_1_layers_frag_func*2:6}"


def made_up(passes=45, numbers=(534, 535, 537)):
    """A run of main passes 11.111 ms apart. Each is recorded for 1 ms and on the GPU from 1.5 to 9.5 ms: a first
    batch of 1.5 ms, then one of 6.3 ms that is handed over 0.1 ms after the first has ended and waits 1.3 ms of its
    time for a batch of 1 ms of a context of the highest priority. A composite of 0.3 ms follows each."""
    events, lines, stamp = [], [], 0
    for k in range(passes):
        t = BOOT + k * 11.111
        stamp += 4
        events += batch(OWN, stamp, t + 1.45, t + 1.5, t + 3.0, 1.5, 8, 15979, numbers)
        events += batch(OWN, stamp + 1, t + 3.1, t + 3.2, t + 9.5, 5.0, 8, 15979, numbers)
        events += batch(OTHER, stamp, t + 3.9, t + 4.0, t + 5.3, 1.0, 0, 7129, numbers)
        events += batch(OWN, stamp + 2, t + 9.6, t + 9.7, t + 10.0, 0.3, 8, 15979, numbers)
        lines.append(pass_line(t, t + 1.0, t + 1.5, t + 9.5, MAIN))
        lines.append(pass_line(t + 9.0, t + 9.5, t + 9.7, t + 10.0, COMPOSITE))
    return trace(*events), "".join(lines)


class GpuBatchesTest(unittest.TestCase):
    def setUp(self):
        self.trace, self.text = made_up()
        self.log = frame_chain.read(io.StringIO(self.text))

    def test_read(self):
        t = read(self.trace)
        self.assertEqual(len(t.batches), 180)
        first = t.batches[0]
        self.assertEqual((first.context, first.priority, first.thread), (OWN, 8, 15979))
        self.assertAlmostEqual(first.start, BOOT + 1.5, places=2)
        self.assertAlmostEqual(first.end, BOOT + 3.0, places=2)
        self.assertAlmostEqual(first.active, 1.5, places=3)
        self.assertAlmostEqual(first.queued, BOOT + 1.45, places=3)
        # another perfetto's field numbers change nothing
        self.assertEqual(len(read(made_up(numbers=(71, 72, 73))[0]).batches), 180)

    def test_the_two_clocks(self):
        t = read(self.trace)
        own, shift = align([b for b in self.log.buffers if b.kind == "main"], t)
        self.assertEqual(own, OWN)
        self.assertAlmostEqual(shift, ASLEEP, delta=0.06)
        # a log of another time meets no context's retires
        late = frame_chain.read(io.StringIO("".join(pass_line(BOOT + 5e6 + k * 11.111, BOOT + 5e6 + k * 11.111 + 1,
                                                              BOOT + 5e6 + k * 11.111 + 1.5, BOOT + 5e6 + k * 11.111 + 9.5,
                                                              MAIN) for k in range(30))))
        self.assertIsNone(align(late.buffers, t))
        self.assertIsNone(align([], t))

    def test_split(self):
        t = read(self.trace)
        mains = [b for b in self.log.buffers if b.kind == "main"]
        own, shift = align(mains, t)
        splits = split(mains, t.batches, own, shift)
        self.assertEqual(len(splits), 45)
        for s in splits[1:-1]:
            self.assertEqual(len(s.parts), 2)  # the composite's batch after it is not the pass's
            self.assertAlmostEqual(s.work, 6.5, places=2)
            self.assertAlmostEqual(s.waited, 1.3, places=2)
            self.assertEqual(list(s.others), [OTHER])
            self.assertAlmostEqual(s.others[OTHER], 1.0, places=2)
            self.assertAlmostEqual(s.handed[0], 0.1, places=2)

    def test_report(self):
        out = io.StringIO()
        self.assertTrue(report(self.log, read(self.trace), BOOT / 1000, 0.5, out, timeline=True))
        text = out.getvalue()
        self.assertIn("gpu-host's context is 51 (priority 8); its log's clock is 25.000 s behind the trace's", text)
        self.assertIn("gpu-host 61 %; context 13 (priority 0) 9 %; all 70 % of the time", text)
        self.assertIn("45 main passes, 90.0 a second; from recording to the GPU's end 9.5 ms", text)
        self.assertIn("recorded 1.00; until the GPU begins 0.50; on the GPU 8.00 = our work 6.50 + waited while on the "
                      "GPU 1.30 + between its parts 0.20", text)
        self.assertIn("other contexts' work inside a main pass (mean, ms): context 13 (priority 0) 1.00", text)
        self.assertIn("2 in 45; the next was handed to the kernel 0.10 ms after the one before had ended (median; "
                      "100 of 100 after its end)", text)
        self.assertIn("a typical main pass, ms from the beginning of its recording: committed 1.00, on the GPU from "
                      "1.50 to 9.50", text)
        self.assertIn("gpu-host: handed over +3.10, on the GPU +3.20 to +9.50, active 5.00, waited 1.30", text)
        self.assertIn("context 13 (priority 0): handed over +3.90, on the GPU +4.00 to +5.30, active 1.00, waited 0.30",
                      text)

    def test_nothing_to_read(self):
        self.assertEqual(read(b"").batches, [])
        out = io.StringIO()
        self.assertFalse(report(self.log, read(b""), BOOT / 1000, 0.3, out))
        self.assertIn("no context's batches end where gpu-host's main passes end", out.getvalue())
        # a cut tail loses its last events only
        self.assertEqual(len(read(self.trace[:-9]).batches), 179)

    def test_the_account_beside_it(self):
        """The same trace has the GPU's clock and its work by user: a batch's hand-over has five numbers as a work
        period has, and is none."""
        both = trace(event(BOOT, 332, [0, 726_000]),
                     event(BOOT + 1000, 488, [0, 10123, round(BOOT * 1e6), round((BOOT + 1000) * 1e6), 400_000_000]),
                     *batch(OWN, 4, BOOT + 1.45, BOOT + 1.5, BOOT + 3.0, 1.5, 8, 15979),
                     *batch(OWN, 5, BOOT + 3.1, BOOT + 3.2, BOOT + 9.5, 5.0, 8, 15979))
        clocks, periods = gpu_account.read(both)
        self.assertEqual(clocks, [(BOOT / 1000, 726.0)])
        self.assertEqual(periods, [(BOOT / 1000, BOOT / 1000 + 1, 10123, 0.4)])
        self.assertEqual(len(read(both).batches), 2)

    def test_command_line(self):
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / "t.pf").write_bytes(self.trace)
            (Path(d) / "gpu-host.log").write_text(self.text)
            run = subprocess.run([sys.executable, str(SCRIPT), str(Path(d) / "t.pf"), str(Path(d) / "gpu-host.log"),
                                  "--stretch", str(BOOT / 1000), "0.5"], capture_output=True, text=True, check=True)
            self.assertIn("our work 6.50 + waited while on the GPU 1.30", run.stdout)
            self.assertNotIn("a typical main pass", run.stdout)
            (Path(d) / "empty.pf").write_bytes(b"")
            none = subprocess.run([sys.executable, str(SCRIPT), str(Path(d) / "empty.pf"), str(Path(d) / "gpu-host.log")],
                                  capture_output=True, text=True)
            self.assertNotEqual(none.returncode, 0)
            self.assertIn("no kgsl/adreno_cmdbatch event in the trace", none.stderr)


if __name__ == "__main__":
    unittest.main()
