# SPDX-License-Identifier: GPL-3.0-or-later

import gzip
import io
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

import frame_chain
from frame_sched import lives, owners, read, report, runs

SCRIPT = Path(__file__).with_name("frame_sched.py")
MS = 1_000_000
OFFSET = 5_000 * MS  # the boot clock is 5 s ahead of the monotonic one: the headset has slept
MAIN = "R2016x1712x2s4/0#155,BGRA8UnormSRGB,Memoryless,Clear+MultisampleResolve>1+0@0=1{clear_all*2:8}"
THREADS = """  PID   TID COMM
  500   500 libikernel.so
  500   501 libikernel.so
  700   700 libgpuhost.so
  700   701 libgpuhost.so
"""
RECORDS, ANSWERS, OTHER = 501, 701, 9001  # backboardd's thread that records, gpu-host's that answers it, a stranger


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


NAMES = {0: b"swapper", RECORDS: b"backboardd", ANSWERS: b"gpu-client-1", OTHER: b"somebody"}


def switch(ms, cpu, left, state, came, field=4):
    """(cpu, an FtraceEvent): `left` leaves the CPU, runnable (state 0) or to sleep (1), and `came` gets it."""
    body = (message(1, NAMES[left]) + number(2, left) + number(3, 120) + number(4, state)
            + message(5, NAMES[came]) + number(6, came) + number(7, 120))
    return cpu, message(2, number(1, int(ms * MS) + OFFSET) + number(2, left) + message(field, body))


def waking(ms, waker, woken, field=42):
    body = message(1, NAMES[woken]) + number(2, woken) + number(3, 120) + number(4, 1) + number(5, 0)
    return 0, message(2, number(1, int(ms * MS) + OFFSET) + number(2, waker) + message(field, body))


def trace(events, snapshot=True):
    """A Trace: a clock snapshot, and one packet for each CPU's bundle of events."""
    clocks = message(6, message(1, number(1, 6) + number(2, 1000 * MS + OFFSET))
                     + message(1, number(1, 3) + number(2, 1000 * MS)))
    by = {}
    for cpu, event in events:
        by[cpu] = by.get(cpu, b"") + event
    return ((message(1, clocks) if snapshot else b"")
            + b"".join(message(1, message(1, number(1, cpu) + body)) for cpu, body in sorted(by.items())))


def passes(rec, commit, start, end, text=MAIN):
    """gpu-host's line of a command buffer; the times in milliseconds of the monotonic clock."""
    return (f"m2v-passes start={int(start * MS)} ns={int((end - start) * MS)} truncated=false recording={int(rec * MS)} "
            f"commit={int(commit * MS)} scheduled={int(commit * MS)} retiring={int((end + 0.1) * MS)} {text}")


def start(frames=60, every=5, **more):
    """`frames` main frames 20 ms apart, from 1000 ms on. A usual one is recorded for 2 ms, the thread on CPU 0 all the
    time. Every fifth takes 5 ms: 1 ms on CPU 0, asleep for 2 ms until gpu-host's thread, 0.1 ms on that CPU itself,
    wakes it, ready for 0.6 ms while a stranger has CPU 1, and 1.4 ms on CPU 1."""
    events, lines = [switch(500, 0, OTHER, 1, 0), switch(500, 1, 0, 0, OTHER)], []
    for i in range(frames):
        t = 1000 + 20 * i
        events += [waking(t - 0.05, ANSWERS, RECORDS), switch(t, 0, 0, 0, RECORDS)]
        if i % every:
            events.append(switch(t + 2, 0, RECORDS, 1, 0))
            lines.append(passes(t, t + 2, t + 3, t + 6))
        else:
            events += [switch(t + 1, 0, RECORDS, 1, 0), switch(t + 2.9, 0, 0, 0, ANSWERS),
                       waking(t + 3, ANSWERS, RECORDS), switch(t + 3, 0, ANSWERS, 1, 0),
                       switch(t + 3.6, 1, OTHER, 0, RECORDS), switch(t + 5, 1, RECORDS, 1, OTHER)]
            lines.append(passes(t, t + 5, t + 6, t + 9))
    events += [switch(1000 + 20 * frames + 500, 1, OTHER, 1, 0)]
    return trace(events, **more), lines


class FrameSchedTest(unittest.TestCase):
    def setUp(self):
        self.data, self.lines = start()
        self.trace = read(self.data)
        self.owner = owners(THREADS.splitlines(), self.trace.names)
        self.log = frame_chain.read(self.lines)

    def test_read_by_shape(self):
        t = self.trace
        self.assertEqual(t.offset, OFFSET)
        self.assertEqual(len(t.switches), 3 + 48 * 2 + 12 * 6)
        self.assertEqual(len(t.wakings), 60 + 12)
        self.assertEqual(t.switches[2], (1000 * MS + OFFSET, 0, 0, 0, RECORDS))
        self.assertEqual(t.wakings[0], (int(999.95 * MS) + OFFSET, ANSWERS, RECORDS))  # the waker is the event's pid
        self.assertEqual(t.names[RECORDS], "backboardd")
        # another perfetto's field numbers change nothing
        other = read(trace([switch(1, 0, 0, 0, RECORDS, field=77), waking(2, ANSWERS, RECORDS, field=78)]))
        self.assertEqual((len(other.switches), len(other.wakings)), (1, 1))

    def test_owners(self):
        # backboardd's process is ikernel's by name: a thread of it carries the program's name in the trace
        self.assertEqual(self.owner[RECORDS], "backboardd")
        self.assertEqual(self.owner[500], "backboardd")
        self.assertEqual(self.owner[ANSWERS], "libgpuhost.so")
        self.assertNotIn(OTHER, self.owner)

    def test_lives(self):
        life = lives(self.trace, self.trace.switches[-1][0])[RECORDS]
        at = lambda ms: int(ms * MS) + OFFSET
        # the first frame is a slow one: on a CPU, asleep until gpu-host's thread wakes it, ready, on a CPU
        self.assertEqual(life[1:5], [(at(1000), at(1001), "cpu", None), (at(1001), at(1003), "asleep", ANSWERS),
                                     (at(1003), at(1003.6), "ready", None), (at(1003.6), at(1005), "cpu", None)])
        self.assertEqual(runs(self.trace, RECORDS)[:2], [(at(1000), at(1001), 0), (at(1003.6), at(1005), 1)])

    def test_report(self):
        out = io.StringIO()
        self.assertTrue(report(self.trace, self.owner, self.log, out=out))
        text = out.getvalue()
        self.assertIn("171 switches, 72 wake-ups, 3 threads, 2 CPUs", text)
        self.assertIn("60 main frames in the trace, 50.8 a second; the usual recording 2.0 ms; slow (over the usual"
                      " + 1.5 ms) 12, median 5.0 ms", text)
        self.assertRegex(text, r"backboardd/backboardd +\| usual 100 /  0 /  0 \| slow  48 / 12 / 40")
        self.assertIn("in a usual recording: on a CPU 2.0 ms (median), 0.00 changes of CPU; its time by CPU, in 100:"
                      " cpu0 100", text)
        self.assertIn("in a slow recording: on a CPU 2.4 ms (median), 1.00 changes of CPU; its time by CPU, in 100:"
                      " cpu0 42 cpu1 58", text)
        self.assertIn("in the 12 slow recordings: asleep for 1 ms and more 24 ms in all, ended by:"
                      " libgpuhost.so/gpu-client-1 24 ms; ready without a CPU for 0.5 ms and more: 12 times, 7 ms in all,"
                      " longest 0.6", text)
        # who had the CPUs meanwhile: a thread that is not the app's has no name here
        self.assertIn("(12 spans, 7 ms), on the CPUs were, ms: a thread outside the app 7", text)
        self.assertNotIn("somebody", text)

    def test_clocks_that_do_not_meet(self):
        # without the snapshot the log's clock is taken for the trace's, and no frame lies in it
        data, lines = start(snapshot=False)
        out = io.StringIO()
        self.assertFalse(report(read(data), self.owner, frame_chain.read(lines), out=out))
        self.assertIn("only 0 main frames lie in the trace", out.getvalue())

    def test_empty_cut_and_strange(self):
        out = io.StringIO()
        self.assertFalse(report(read(b""), {}, self.log, out=out))
        self.assertIn("no sched_switch event", out.getvalue())
        self.assertEqual(len(read(self.data[:-9]).switches), len(self.trace.switches) - 1)  # a cut tail loses its event
        out = io.StringIO()  # a thread list of another start: nobody of ours is known
        self.assertFalse(report(self.trace, {}, self.log, out=out))
        self.assertIn("is the thread list this start's?", out.getvalue())

    def test_command_line(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            (d / "t.pf.gz").write_bytes(gzip.compress(self.data))
            (d / "threads.txt").write_text(THREADS)
            (d / "host.log").write_text("\n".join(self.lines) + "\n")
            run = subprocess.run([sys.executable, str(SCRIPT), str(d / "t.pf.gz"), str(d / "threads.txt"),
                                  str(d / "host.log"), "--slow-over", "4"], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn("slow (over the usual + 4 ms) 0", run.stdout)  # nothing is slow by that measure
            self.assertNotIn("slow recordings", run.stdout)


if __name__ == "__main__":
    unittest.main()
