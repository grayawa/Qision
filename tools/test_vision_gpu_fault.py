# SPDX-License-Identifier: GPL-3.0-or-later
import contextlib
import io
import unittest

from vision_gpu_fault import correlate


class Correlation(unittest.TestCase):
    def test_driver_bindings_surround_a_nonzero_read(self):
        def event(pid, at, op, base, handle):
            return (f"gpu-va pid={pid} at={at} {op} base=0xda6fd809{base} size=256 "
                    f"type=8 object=0x{handle} internal=0 free=0x0 thread=test")
        # Deliberately out of order. The lower range ends exactly at the fault.
        host = [event(8, 1001000000, "bind", "0a00", 3),
                event(8, 999000000, "unbind", "0a00", 2),
                event(8, 998000000, "bind", "0a00", 2),
                event(8, 998000000, "bind", "0900", 1),
                event(7, 999000000, "bind", "0a00", 4)]
        lines = ["[1.000000] kgsl GPU PAGE FAULT: addr = DA6FD8090A00 group id= 8"]
        with contextlib.redirect_stdout(io.StringIO()) as out:
            correlate(host, lines)
        result = out.getvalue()
        self.assertLess(result.index("bind -2.000"), result.index("unbind -1.000"))
        self.assertIn("bind +1.000", result)
        self.assertNotIn("object=0x1", result)
        self.assertNotIn("object=0x4", result)

    def test_overlap_counts_each_tag_once_per_fault(self):
        host = ["gpu-client ctx=5 name=example",
                "gpu-interval id=8 ctx=5 cb=0x1 scheduled=1 submit=2 begin=1000000000 end=1003000000 done=1005000000 render:a:tb:a",
                "gpu-interval id=9 ctx=5 cb=0x2 scheduled=3 submit=4 begin=1001000000 end=1002000000 done=1004000000 render:a",
                "gpu-interval id=10 ctx=5 cb=0x3 scheduled=5 submit=6 begin=0 end=0 done=1005000000 compute:d"]
        lines = [f"KERNEL: [  1.{us:06d}] kgsl GPU PAGE FAULT: addr = 0 group id= {pid}"
                 for us, pid in [(1500, 8), (2500, 7), (4000, 8)]]
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            correlate(host, lines, pid=8)
        result = out.getvalue()
        self.assertIn("1/2 faults overlap", result)
        self.assertIn("1/2 ctx=5 example pipeline=a", result)
        self.assertIn("1/2 ctx=5 example pipeline=tb", result)
        self.assertNotIn("compute:d", result)
        self.assertIn("no timed completion in range", result)
        with contextlib.redirect_stdout(io.StringIO()) as out:
            correlate(host, lines, pid=8, margin_ms=1)
        self.assertIn("2/2 faults overlap", out.getvalue())


if __name__ == "__main__":
    unittest.main()
