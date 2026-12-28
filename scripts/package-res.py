#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

"""Pision: the app's resources as they go into the package, for scripts/build-apk.sh.

Android takes the texts that a language lacks from English, so that one page is in two languages. So the package has
the languages the app offers (AppLanguage.OFFERED) and no other, and this fails where one of them lacks a text.
iDroid's other translations stay in app/res. Without a directory it only checks.

Android does not take Simplified Chinese for a headset set to Traditional: until our own translation has every text,
the package has the Simplified one under both names."""

import argparse
import contextlib
import importlib.util
import io
from pathlib import Path
import re
import shutil
import sys

ROOT = Path(__file__).resolve().parents[1]
SIMPLIFIED, TRADITIONAL = 'values-zh', 'values-b+zh+Hant'

spec = importlib.util.spec_from_file_location('check_translations', ROOT / 'scripts/check-translations.py')
translations = importlib.util.module_from_spec(spec)
spec.loader.exec_module(translations)


def offered(java):
    """The resource directories of AppLanguage.OFFERED; English is values itself."""
    line = re.search(r'String\[\] OFFERED = \{([^}]*)\}', java.read_text(encoding='utf-8'))
    if not line:
        raise ValueError(f'{java}: no OFFERED')
    languages = [tag.split('-')[0] for tag in re.findall(r'"([^"]*)"', line[1]) if tag]
    return [f'values-{language}' for language in languages if language != 'en']


def whole(res, folder):
    """Raises ValueError with the texts that the folder lacks."""
    said = io.StringIO()
    try:
        with contextlib.redirect_stdout(said):
            translations.check(res, None, [folder])
    except ValueError as error:
        lacks = [line.strip() for line in said.getvalue().splitlines() if line.startswith('  ')]
        raise ValueError(f'{error}\n' + '\n'.join(lacks)) from None


def package(res, java, out):
    languages = offered(java)
    for folder in languages:
        whole(res, folder)
    if not out:
        return languages
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    for folder in sorted(res.iterdir()):
        if folder.is_dir() and (folder.name in languages or not translations.LOCALE.fullmatch(folder.name)):
            shutil.copytree(folder, out / folder.name)
    if SIMPLIFIED in languages and TRADITIONAL not in languages:
        try:
            whole(res, TRADITIONAL)
            shutil.copytree(res / TRADITIONAL, out / TRADITIONAL)
        except ValueError:
            shutil.copytree(res / SIMPLIFIED, out / TRADITIONAL)
        languages.append(TRADITIONAL)
    return languages


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('out', nargs='?', type=Path)
    parser.add_argument('--res', type=Path, default=ROOT / 'app/res')
    parser.add_argument('--java', type=Path, default=ROOT / 'app/src/dev/pision/app/AppLanguage.java')
    options = parser.parse_args()
    try:
        print('package-res.py: values', *package(options.res, options.java, options.out))
    except (OSError, ValueError) as error:
        sys.exit(f'package-res.py: {error}')
