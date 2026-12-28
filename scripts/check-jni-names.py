#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Pision: every native method of the app has its function in a library of the package, and every such function its method.

A name that does not fit is told by nothing until the method is called on the headset (UnsatisfiedLinkError).

    scripts/check-jni-names.py CLASSES LIBRARIES NM      (scripts/build-apk.sh: its classes, lib/arm64-v8a, the NDK's llvm-nm)
"""
import pathlib
import re
import subprocess
import sys


def mangled(name):
    """A class or method as JNI writes it into a symbol."""
    return ''.join('_' if c in './' else '_1' if c == '_' else c if c.isascii() and c.isalnum() else f'_0{ord(c):04x}'
                   for c in name)


def methods(javap):
    """The symbols that the native methods in javap's output want."""
    wanted, of = set(), None
    for line in javap.splitlines():
        begins = re.match(r'(?:[a-z]+ )*(?:class|interface|enum) ([\w.$]+)', line)
        if begins:
            of = begins[1]
        native = re.match(r'  (?:[a-z]+ )*native .*?([\w$]+)\(', line)
        if native:
            wanted.add(f'Java_{mangled(of)}_{mangled(native[1])}')
    return wanted


def main(classes, libraries, nm):
    files = sorted(str(p) for p in pathlib.Path(classes).rglob('*.class'))
    wanted = methods(subprocess.run(['javap', '-p', *files], check=True, capture_output=True, text=True).stdout)
    there = set()
    for library in sorted(pathlib.Path(libraries).glob('*.so')):
        names = subprocess.run([nm, '-D', '--defined-only', str(library)], capture_output=True, text=True).stdout
        there |= set(re.findall(r' T (Java_\w+)', names))
    for name in sorted(wanted - there):
        print(f'check-jni-names.py: no library has {name}', file=sys.stderr)
    for name in sorted(there - wanted):
        print(f'check-jni-names.py: no class has a method for {name}', file=sys.stderr)
    if wanted != there or not wanted:
        return 1
    print(f'check-jni-names.py: {len(wanted)} native methods, each with its function')
    return 0


if __name__ == '__main__':
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    sys.exit(main(*sys.argv[1:]))
