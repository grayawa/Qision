# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of the keyboard tools/panel.py plugs in (the 'IDKB' and 'IDKK' records of kernel/hostlink.h)."""

import importlib.util
from pathlib import Path
import struct
import unittest

spec = importlib.util.spec_from_file_location(
    "panel", Path(__file__).resolve().parent.parent / "tools" / "panel.py")
panel = importlib.util.module_from_spec(spec)
spec.loader.exec_module(panel)


class Keyboard(unittest.TestCase):
    def test_device_record(self):
        record = panel.keyboard_device()
        self.assertEqual(len(record), 188)  # kDeviceRecordSize
        magic, slot, _, _, flags = struct.unpack_from("<5I", record)
        self.assertEqual((magic, slot), (0x424B4449, 7))
        self.assertTrue(flags & 1)
        self.assertEqual(len(record[20:60].rstrip(b"\0")), 36)

    def test_characters(self):
        self.assertEqual(panel.characters("a1.\n"), [[0x04], [0x1E], [0x37], [0x28]])
        self.assertEqual(panel.characters("Z:/?"), [[0xE1, 0x1D], [0xE1, 0x33], [0x38], [0xE1, 0x38]])
        self.assertIsNone(panel.characters("\u00e9"))
        self.assertIsNone(panel.characters(""))
        every = "".join(map(chr, range(0x20, 0x7F)))
        self.assertEqual(len({tuple(k) for k in panel.characters(every)}), len(every))

    def test_chords(self):
        self.assertEqual(panel.chord("cmd+l"), [0xE3, 0x0F])
        self.assertEqual(panel.chord("return"), [0x28])
        self.assertIsNone(panel.chord("super+l"))
        self.assertIsNone(panel.chord("cmd+"))

    def test_key_records(self):
        records = [struct.unpack("<5I", r) for r in panel.key_records([0xE3, 0x0F])]
        self.assertEqual({r[:3] for r in records}, {(0x4B4B4449, 7, 7)})
        self.assertEqual([r[3:] for r in records], [(0xE3, 1), (0x0F, 1), (0x0F, 0), (0xE3, 0)])


if __name__ == "__main__":
    unittest.main()
