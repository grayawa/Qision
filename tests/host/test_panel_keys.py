#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

"""The keyboard of tools/panel.py: what its keys are on the link."""
import pathlib
import struct
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2] / "tools"))
import panel  # noqa: E402


def sent(name):
    return [struct.unpack("<5I", r)[2:] for r in panel.key_records(panel.chord(name))]


class Keys(unittest.TestCase):
    def test_chord_goes_down_in_order_and_up_in_reverse(self):
        self.assertEqual(sent("cmd+l"), [(7, 0xE3, 1), (7, 0x0F, 1), (7, 0x0F, 0), (7, 0xE3, 0)])

    def test_globe_is_on_the_consumer_page(self):
        self.assertEqual(sent("globe"), [(0x0C, 0x29D, 1), (0x0C, 0x29D, 0)])

    def test_keyboard_says_it_has_a_globe_key(self):
        record = panel.keyboard_device()
        self.assertEqual(len(record), 188)
        self.assertEqual(struct.unpack_from("<5I", record)[4] & 3, 3)

    def test_unknown_key(self):
        self.assertIsNone(panel.chord("hyper+l"))
        self.assertIsNone(panel.characters("你好"))


if __name__ == "__main__":
    unittest.main()
