#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""scripts/same-code.py: moved functions compare equal, a changed one does not."""
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

TOOL = pathlib.Path(__file__).resolve().parent / "same-code.py"
FIRST = 'const char* name() { return "first"; }\n'
SECOND = "static int g_count;\nint count(int by) { g_count += by; return g_count; }\n"
THIRD = 'extern "C" int puts(const char*);\nint say() { return puts("third") + count(2); }\n'


def compile_to(directory, name, source):
    path = pathlib.Path(directory) / (name + ".cpp")
    path.write_text(source)
    out = path.with_suffix(".o")
    r = subprocess.run(["clang++", "--target=aarch64-linux-android33", "-O2", "-g", "-ffunction-sections", "-fno-exceptions",
                        "-fno-rtti", "-c", str(path), "-o", str(out)], capture_output=True, text=True)
    return out if r.returncode == 0 else None


@unittest.skipUnless(shutil.which("clang++"), "requires clang++")
class SameCodeTest(unittest.TestCase):
    def compare(self, before, after):
        with tempfile.TemporaryDirectory() as d:
            a, b = compile_to(d, "before", before), compile_to(d, "after", after)
            if not a or not b:
                self.skipTest("this clang++ makes no arm64 ELF objects")
            return subprocess.run([sys.executable, str(TOOL), str(a), str(b)], capture_output=True, text=True)

    def test_another_order_is_the_same(self):
        r = self.compare(FIRST + SECOND + THIRD, SECOND + "\n\n// moved\n" + THIRD + FIRST)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("3 functions the same", r.stdout)

    def test_a_changed_function_is_named(self):
        r = self.compare(FIRST + SECOND + THIRD, FIRST + SECOND.replace("+= by", "+= by + 1") + THIRD)
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn("differs:     function _Z5counti", r.stdout)

    def test_a_changed_string_is_named(self):
        r = self.compare(FIRST + SECOND + THIRD, FIRST.replace("first", "1st") + SECOND + THIRD)
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn("string b'1st'", r.stdout)

    def test_a_missing_function_is_named(self):
        r = self.compare(FIRST + SECOND + THIRD, SECOND + THIRD)
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn("only before: function _Z4namev", r.stdout)


if __name__ == "__main__":
    unittest.main()
