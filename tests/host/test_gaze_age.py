# SPDX-License-Identifier: GPL-3.0-or-later
"""How old the gaze in arkitd's memory is (kernel/vision_gaze_age.h): the host test
tests/host/visiongazeagetest.cpp on this computer (scripts/test-host.sh runs it on the device)."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT = Path(__file__).resolve().parents[2]


class GazeAge(unittest.TestCase):
    def test_gaze_age(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = os.path.join(tmp, "visiongazeagetest")
            subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror",
                            str(ROOT / "tests/host/visiongazeagetest.cpp"), "-o", binary], check=True)
            ran = subprocess.run([binary], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
            self.assertNotIn("FAIL", ran.stdout)
            self.assertIn("all passed", ran.stdout)


if __name__ == "__main__":
    unittest.main()
