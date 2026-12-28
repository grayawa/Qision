# SPDX-License-Identifier: GPL-3.0-or-later

import io
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from gpu_account import clock_shares, read, report, user_names, work_shares

SCRIPT = Path(__file__).with_name("gpu_account.py")
S = 1_000_000_000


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


def event(time, field, body):
    """An FtraceEvent: its time, the pid it was written in, and the event itself under `field`."""
    return message(2, number(1, time) + number(2, 77) + message(field, body))


def frequency(time, khz, gpu=0, field=332):
    return event(time, field, number(1, gpu) + number(2, khz))


def work(user, begin, end, worked, field=500):
    return event(end, field, number(1, 0) + number(2, user) + number(3, begin) + number(4, end) + number(5, worked))


def trace(*events):
    """A Trace of one packet with one CPU's bundle of events."""
    return message(1, message(1, number(1, 0) + b"".join(events)))


class GpuAccountTest(unittest.TestCase):
    def setUp(self):
        events = [frequency(100 * S, 600_000), frequency(105 * S, 900_000), frequency(106 * S, 300_000, gpu=1)]
        for k in range(100, 110):  # an app works 40 % of each second, a second user's app 20 %
            events += [work(10123, k * S, (k + 1) * S, 4 * S // 10), work(1_010_200, k * S, (k + 1) * S, 2 * S // 10)]
        self.trace = trace(*events)

    def test_read_by_shape(self):
        clocks, periods = read(self.trace)
        self.assertEqual(clocks, [(100.0, 600.0), (105.0, 900.0)])  # the second GPU's is left out
        self.assertEqual(len(periods), 20)
        # a user above 100000 has the shape of a period, not of a clock
        self.assertIn((100.0, 101.0, 1_010_200, 0.2), periods)
        # another perfetto's field numbers change nothing
        other = trace(frequency(100 * S, 600_000, field=71), work(10123, 100 * S, 101 * S, S // 2, field=72))
        self.assertEqual(read(other), ([(100.0, 600.0)], [(100.0, 101.0, 10123, 0.5)]))

    def test_shares(self):
        clocks, periods = read(self.trace)
        self.assertEqual(clock_shares(clocks, 100, 110), {600: 5.0, 900: 5.0})
        self.assertEqual(clock_shares(clocks, 99, 100), {})  # before the first change nothing is known
        by = work_shares(periods, 100.5, 104.5)
        self.assertAlmostEqual(by[10123], 1.6)
        self.assertAlmostEqual(by[1_010_200], 0.8)
        self.assertAlmostEqual(work_shares(periods, 108, 114)[10123], 0.8)  # two of the six seconds are traced

    def test_report(self):
        clocks, periods = read(self.trace)
        out = io.StringIO()
        report(clocks, periods, user_names(["package:com.example.a uid:10123", "junk"]), [(100.5, 4.0)], out)
        text = out.getvalue()
        self.assertIn("MHz seen [600, 900]", text)
        self.assertIn("20 periods from 100.0 to 110.0 s, a period lasts 1000 ms", text)
        self.assertIn("clock: mean 600 MHz; of the time 600 MHz 100 %", text)
        self.assertIn("the GPU worked for: com.example.a 40 %; user 1010200 20 %", text)

    def test_empty_and_cut_trace(self):
        self.assertEqual(read(b""), ([], []))
        self.assertEqual(read(self.trace[:-7])[0], [(100.0, 600.0), (105.0, 900.0)])  # a cut tail loses its event only
        out = io.StringIO()
        report([], [], {}, [], out)
        self.assertIn("no gpu_frequency event", out.getvalue())
        self.assertIn("no gpu_work_period event", out.getvalue())

    def test_command_line(self):
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / "t.pf").write_bytes(self.trace)
            (Path(d) / "users.txt").write_text("package:com.example.a uid:10123\n")
            run = subprocess.run([sys.executable, str(SCRIPT), str(Path(d) / "t.pf"), "--users", str(Path(d) / "users.txt"),
                                  "--stretch", "100", "10"], capture_output=True, text=True, check=True)
            self.assertIn("mean 750 MHz", run.stdout)
            self.assertIn("com.example.a 40 %", run.stdout)
            whole = subprocess.run([sys.executable, str(SCRIPT), str(Path(d) / "t.pf")], capture_output=True, text=True,
                                   check=True)
            self.assertIn("100.0 s + 10:", whole.stdout)
            self.assertIn("user 10123 40 %", whole.stdout)


if __name__ == "__main__":
    unittest.main()
