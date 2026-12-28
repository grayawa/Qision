#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

"""The app is installed under two ids, the developer's and the public one, and nothing in it takes one for granted: no
source names an id, and the sockets in the app's folder, whose path has the id in it, fit into Linux's 108 bytes."""

import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
PUBLIC = (ROOT / 'app/release-id').read_text(encoding='utf-8').strip()
IDS = ('dev.pision.panel', PUBLIC)
DIRS = ('app/src', 'app/xr', 'app/res', 'gpu/host', 'kernel', 'guest/vision', 'guest/arkit', 'tools/fwprep')
# Pision Test, an app inside visionOS, has an identifier of its own that begins with the public id. It stays: with another, its next
# version would be a second app.
TEST_APP = ('guest/vision/test-app/Info.plist', f'<key>CFBundleIdentifier</key><string>{PUBLIC}.test</string>')
SUN_PATH = 108  # with the zero at its end


def sources():
    for d in DIRS:
        for p in (ROOT / d).rglob('*'):
            if p.suffix in ('.c', '.cpp', '.h', '.hpp', '.m', '.java', '.go', '.xml', '.plist') and p.is_file():
                yield p.relative_to(ROOT).as_posix(), p.read_text(encoding='utf-8', errors='replace')


class AppIdTest(unittest.TestCase):
    def test_no_source_names_an_id(self):
        for path, text in sources():
            if path == TEST_APP[0]:
                self.assertEqual(text.count(TEST_APP[1]), 1, path)
                text = text.replace(TEST_APP[1], '')
            for name in IDS:
                self.assertNotIn(name, text, path)

    def test_the_sockets_fit(self):
        names = set()
        for path, text in sources():
            if path.endswith('.java'):
                names |= set(re.findall(r'"([\w./-]*\.sock)"', text))
        # FirmwareInstall puts twelve characters before its ending.
        self.assertIn('.sock', names)
        names = (names - {'.sock'}) | {'ipsw-' + 12 * 'x' + '.sock'}
        self.assertGreaterEqual(names, {'volume.sock', 'root/private/var/run/pision-installd.sock'})
        for name in IDS:
            for sock in names:
                at = f'/data/user/0/{name}/files/vision/{sock}'
                self.assertLess(len(at), SUN_PATH, at)


if __name__ == '__main__':
    unittest.main()
