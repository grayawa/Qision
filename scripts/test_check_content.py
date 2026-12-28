#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""scripts/check-content.py and scripts/check-links.py: what they find, what they leave alone, and that no value is told."""
from __future__ import annotations

import importlib.util
import tempfile
import unittest
from pathlib import Path

SCRIPTS = Path(__file__).resolve().parent


def load(name: str):
    spec = importlib.util.spec_from_file_location(name.replace('-', '_'), SCRIPTS / f'{name}.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


content = load('check-content')
links = load('check-links')


def kinds(text: str, patch: bool = False) -> list[str]:
    return [kind for _, kind in content.look(text, patch)]


class Content(unittest.TestCase):
    # Put together here, so that this file holds none of them itself.
    KEY = '-----BEGIN ' + 'PRIVATE KEY-----'
    HOME = '/Us' + 'ers/somebody/pision'
    LAN = '192.' + '168.7.20'
    MAIL = 'somebody' + '@' + 'mail.com'

    def test_finds_each_kind(self):
        for text, kind in ((self.KEY, 'a private key or an access token'),
                           ('token ghp' + '_' + 'a1' * 18, 'a private key or an access token'),
                           (self.HOME, "somebody's home directory"),
                           ('adb connect ' + self.LAN + ':5555', 'a private network address'),
                           ('write to ' + self.MAIL, 'a mail address')):
            with self.subTest(kind=kind):
                self.assertEqual(kinds('first line\n' + text), [kind])

    def test_leaves_alone(self):
        for text in ('/Users/mobile/Library', '/home/runner/work', 'version 10.2.3', '1.10.20.30.40', 'git@github.com:a/b.git',
                     'me@example.com', '13+me@users.noreply.github.com', 'the -----BEGIN CERTIFICATE line', 'x = a@b'):
            with self.subTest(text=text):
                self.assertEqual(kinds(text), [])

    def test_signed_patches_may_name_their_author(self):
        signed = f'From: A <{self.MAIL}>\nSubject: x\n\nSigned-off-by: A <{self.MAIL}>'
        self.assertEqual(kinds(signed, patch=True), [])
        self.assertEqual(kinds(f'+// ask {self.MAIL}', patch=True), ['a mail address'])

    def test_files(self):
        self.assertEqual(content.check_file('a/App.ipa', b'x'), ['a/App.ipa: firmware or an app'])
        self.assertEqual(content.check_file('RULES.local.md', b'x'), ['RULES.local.md: a note for one machine'])
        self.assertEqual(len(content.check_file('tools/new.bin', b'\0\1')), 1)
        self.assertEqual(content.check_file('app/libs/runtime/a.jar', b'\0\1'), [])
        self.assertEqual(content.check_file('kernel/a.cpp', b'int a;\n'), [])

    def test_the_value_is_never_told(self):
        for secret in (self.KEY, self.HOME, self.LAN, self.MAIL):
            place = content.check_file('notes.txt', secret.encode())
            self.assertEqual(len(place), 1)
            self.assertNotIn(secret, place[0])


class Links(unittest.TestCase):
    def check(self, files: dict[str, str]) -> list[str]:
        with tempfile.TemporaryDirectory() as tmp:
            for path, text in files.items():
                file = Path(tmp) / path
                file.parent.mkdir(parents=True, exist_ok=True)
                file.write_text(text, encoding='utf-8')
            return links.check(Path(tmp), list(files))

    def test_links_between_documents(self):
        files = {'README.md': '[a](docs/a.md) [b](docs/a.md#two-words) [c](docs/) [d](https://example.com/x.md)',
                 'docs/a.md': '# Two words\n[up](../README.md)\n```\n[no](link.md)\n```\n'}
        self.assertEqual(self.check(files), [])
        files['README.md'] += '\n[x](docs/gone.md) [y](docs/a.md#gone)'
        self.assertEqual(self.check(files), ['README.md:2: no file docs/gone.md', 'README.md:2: no heading #gone in docs/a.md'])

    def test_documents_named_in_code(self):
        files = {'docs/vision/tracking.md': '# T\n', 'kernel/README.md': '# K\n',
                 'kernel/a.cpp': '// docs/vision/tracking.md, tracking.md, README.md\n'}
        self.assertEqual(self.check(files), [])
        files['kernel/a.cpp'] += '// s4-old.md and docs/old.md\n'
        self.assertEqual(self.check(files), ['kernel/a.cpp:2: no document s4-old.md', 'kernel/a.cpp:2: no document docs/old.md'])


if __name__ == '__main__':
    unittest.main()
