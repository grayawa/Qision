#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/vision_long_run.py's system questions and counts, without a headset."""
import subprocess
import sys
import tempfile
import types
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import vision_long_run as run  # noqa: E402


def line(text, x, y, step=0.02):
    return {"text": text, "words": [[w, x + i * step, y] for i, w in enumerate(text.split())]}


ASKED = [line("December 2026", 0.38, 0.405), line("Mon 21", 0.5, 0.42), line('"Example" Would Like to Send', 0.526, 0.521),
         line("You Notifications", 0.512, 0.531), line("Alerts, sounds and badges.", 0.52, 0.55),
         line("No Events", 0.68, 0.56)]


class Questions(unittest.TestCase):
    def test_the_refusing_button(self):
        text, at = run.question_of([*ASKED, line("Don\u2019t Allow", 0.52, 0.589), line("Allow", 0.588, 0.589)])
        self.assertEqual(text, '"Example" Would Like to Send You Notifications')
        self.assertAlmostEqual(at[0], 0.53)
        # Both buttons read as one line: still the middle of the refusing one.
        _, at = run.question_of([*ASKED, line("Don't Allow Allow", 0.52, 0.589, 0.02)])
        self.assertAlmostEqual(at[0], 0.53)

    def test_a_question_over_two_lines(self):
        text, _ = run.question_of([line('"A Long Name" Would Like', 0.5, 0.52), line("to Access the Camera", 0.5, 0.53),
                                   line("Don't Allow", 0.52, 0.589)])
        self.assertEqual(text, '"A Long Name" Would Like to Access the Camera')

    def test_never_the_allowing_button(self):
        for labels in (["Allow"], ["Allow Once", "Allow While Using App"], ["OK"], ["Allow Don't"]):
            found = run.question_of([*ASKED, *(line(t, 0.52, 0.589 + i * 0.02) for i, t in enumerate(labels))])
            self.assertIsNotNone(found, labels)
            self.assertIsNone(found[1], labels)

    def test_no_question(self):
        self.assertIsNone(run.question_of([line("Notes", 0.59, 0.647), line("More Apps", 0.66, 0.65)]))
        self.assertIsNone(run.question_of([line("New Event", 0.5, 0.4), line("Cancel", 0.5, 0.45)]))  # an app's own
        self.assertIsNone(run.question_of([line("Cancel the event if you would rather not go", 0.4, 0.5)]))

    def test_the_place(self):
        # Safari's and App Store's icons in a picture with two eyes, and where the Home View has them.
        for at, place in (((336 / 700, 321 / 594), (0.4195, 0.567)), ((494 / 700, 322 / 594), (0.661, 0.567))):
            for a, b in zip(run.pinch_place(at), place):
                self.assertAlmostEqual(a, b, delta=0.01)

    def closed(self, *screens):
        """What a run does with these pictures' text, one after the other as it pinches."""
        with tempfile.TemporaryDirectory() as out:
            r = run.Run(types.SimpleNamespace(out=out, plan=None))
            shown, r.pinched, r.shots, r.said = list(screens), [], [], []
            r.reader = types.SimpleNamespace(ready=True, lines=lambda _: shown[0])
            r.settle = lambda *_: None
            r.step = r.shots.append
            r.say = lambda text, **more: r.said.append(more.get("question"))
            r.pinch = lambda x, y: (r.pinched.append((round(x, 3), round(y, 3))), shown.pop(0) if len(shown) > 1 else None)
            r.question()
            r.question()
            return r

    def test_closed_and_counted(self):
        asked = [*ASKED, line("Don't Allow", 0.52, 0.589), line("Allow", 0.588, 0.589)]
        r = self.closed(asked, [line("Notes", 0.59, 0.647)])
        self.assertEqual((r.pinched, r.shots, len(r.said)), ([(0.471, 0.65)], ["shot question-1"], 1))
        r = self.closed(asked, asked, [line("Notes", 0.59, 0.647)])  # the first pinch did nothing: one question still
        self.assertEqual((len(r.pinched), len(r.said)), (2, 1))
        r = self.closed([*ASKED, line("Allow", 0.588, 0.589)])
        self.assertEqual((r.pinched, len(r.asked)), ([], 1))

    @unittest.skipUnless(sys.platform == "darwin", "macOS reads the text")
    def test_it_compiles(self):
        subprocess.run(["xcrun", "swiftc", "-typecheck", str(ROOT / "tools/read_text.swift")], check=True)

    def test_a_start_is_counted_once(self):
        log = "exec /usr/libexec/x y: fd0 open\nexec /usr/libexec/x y: dyld 0x1 sp 0x2\nexec /bin/z: fd0 closed\n"
        self.assertEqual(run.STARTED.findall(log), ["/usr/libexec/x y", "/bin/z"])


if __name__ == "__main__":
    unittest.main()
