#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

"""scripts/package-res.py: a page of the app is in one language. python3 tests/host/package_res_test.py"""

from pathlib import Path
import subprocess
import sys
import tempfile

SCRIPT = Path(__file__).resolve().parents[2] / 'scripts/package-res.py'
OURS = '<string name="a">%s</string><string name="b">%s</string>'


def write(res, folder, body):
    (res / folder).mkdir(parents=True, exist_ok=True)
    (res / folder / 'strings.xml').write_text(f'<resources>{body}</resources>', encoding='utf-8')


def run(tmp, offered):
    java = tmp / 'AppLanguage.java'
    java.write_text('static final String[] OFFERED = {%s};' % ', '.join(f'"{tag}"' for tag in offered))
    return subprocess.run([sys.executable, SCRIPT, '--res', tmp / 'res', '--java', java, tmp / 'out'],
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)


with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    res, out = tmp / 'res', tmp / 'out'
    write(res, 'values', OURS % ('one', 'two'))
    write(res, 'values-zh', OURS % ('yi', 'er'))
    write(res, 'values-b+zh+Hant', '<string name="a">yi, Hant</string>')
    write(res, 'values-de', '<string name="a">eins</string>')
    write(res, 'values-v31', '')
    write(res, 'xml', '')

    # Offered and whole. German lacks a text and is not in the package; Traditional Chinese lacks one and is the
    # Simplified in it, for Android would take English there.
    ran = run(tmp, ['', 'en-US', 'zh-CN'])
    assert ran.returncode == 0, ran.stdout
    assert sorted(f.name for f in out.iterdir()) == ['values', 'values-b+zh+Hant', 'values-v31', 'values-zh', 'xml']
    assert 'er' in (out / 'values-b+zh+Hant/strings.xml').read_text(encoding='utf-8')

    # Once every text is there, it is its own.
    write(res, 'values-b+zh+Hant', OURS % ('yi, Hant', 'er, Hant'))
    assert run(tmp, ['', 'en-US', 'zh-CN']).returncode == 0
    assert 'er, Hant' in (out / 'values-b+zh+Hant/strings.xml').read_text(encoding='utf-8')

    # Offered, and a text is missing: no package, and the text is named.
    ran = run(tmp, ['', 'en-US', 'de-DE', 'zh-CN'])
    assert ran.returncode != 0 and 'strings.xml: b' in ran.stdout, ran.stdout
    write(res, 'values', OURS % ('one', 'two') + '<string name="new">three</string>')
    ran = run(tmp, ['', 'en-US', 'zh-CN'])
    assert ran.returncode != 0 and 'strings.xml: new' in ran.stdout, ran.stdout

print('package_res_test: ok')
