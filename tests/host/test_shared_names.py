#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

"""Every app on a device shares the abstract socket namespace. Two installed copies of the app, or Pision and
iDroid, must not meet there: a name of ours has the app's user id in it. Looks through the sources."""

import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
DIRS = ('app', 'gpu/host', 'kernel', 'tools')
# gpu-host and ikernel take a name of a developer's ("@name"), and look at one the kernel gave.
ASKED_FOR = {'gpu/host/gpu-host.cpp', 'kernel/gpu.cpp', 'kernel/bsd_net.cpp'}


def sources():
    for d in DIRS:
        for p in (ROOT / d).rglob('*'):
            if p.suffix in ('.c', '.cpp', '.h', '.hpp', '.java') and p.is_file():
                yield p.relative_to(ROOT).as_posix(), p.read_text(encoding='utf-8', errors='replace')


class SharedNames(unittest.TestCase):
    def test_java(self):
        seen = 0
        for path, text in sources():
            if not path.endswith('.java'):
                continue
            self.assertNotIn('Namespace.ABSTRACT', text, path)
            for name in re.findall(r'new Local(?:ServerSocket|SocketAddress)\((".*?)\);', text):
                seen += 1
                self.assertIn('Process.myUid()', name, f'{path}: {name}')
        self.assertGreaterEqual(seen, 1)

    def test_native(self):
        seen = set()
        for path, text in sources():
            if path.endswith('.java') or path in ASKED_FOR:
                continue
            if re.search(r'sun_path \+ 1,|sun_path\[0\] = (0|\'\\0\')', text):
                seen.add(path)
                self.assertTrue('display_link_name(' in text or re.search(r'%u", getuid\(\)', text)
                                or path == 'gpu/host/display_socket.hpp', path)  # it is handed the name
            self.assertNotRegex(text, r'"idroid-display"', path)
        self.assertGreaterEqual(seen, {'kernel/display_listen.h', 'tools/display-relay.c', 'kernel/bsd_sysctl.cpp'})


if __name__ == '__main__':
    unittest.main()
