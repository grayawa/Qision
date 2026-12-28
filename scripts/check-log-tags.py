#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Fails where Pision writes to Android's log under a tag that the shared logs leave out.

    scripts/check-log-tags.py

The ZIP file of "Share logs" holds only the lines of the tags in LogShare.TAGS, for the libraries of the headset's maker write
into the same log. So a new tag of ours has to be in that list, or its lines are missing where they are needed. A tag has to be
a text, or a constant that is one, so that it can be read here.
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
SHARE = "app/src/dev/pision/app/LogShare.java"
JAVA = ("app/src/**/*.java", "app/xr/src/**/*.java", "guest/**/*.java")
NATIVE = ("app/jni/**/*.[ch]", "app/xr/jni/**/*.[ch]", "kernel/**/*.cpp", "kernel/**/*.h", "gpu/**/*.patch", "gpu/**/*.rs",
          "gpu/**/*.c", "tools/*.c")
ANDROIDS = {"AndroidRuntime", "DEBUG", "libc"}  # Android's own, about a crash

JAVA_CALL = re.compile(r"\bLog\.(?:v|d|i|w|e|wtf|println)\(\s*(?:Log\.\w+\s*,\s*)?([^,]+?)\s*,")
NATIVE_CALL = re.compile(r"\b__android_log_(?:print|write|vprint|buf_write|buf_print)\(\s*[^,]+,\s*([^,]+?)\s*,")
JAVA_CONSTANT = r'\bString\s+(?:[^;]*,\s*)?%s\s*=\s*"([^"]*)"'
NATIVE_CONSTANT = r'(?:#\s*define\s+%s\s+|\b%s(?:\[\])?\s*=\s*)"([^"]*)"'
PARENT = re.compile(r"\bclass\s+\w+\s+extends\s+(\w+)")


def java_constant(name, text, by_class):
    """The text of a Java constant: the file's own, one of the class it extends, or Class.NAME."""
    if "." in name:
        owner, name = name.rsplit(".", 1)
        text = by_class.get(owner, "")
    while text:
        found = re.search(JAVA_CONSTANT % re.escape(name), text)
        if found:
            return found[1]
        parent = PARENT.search(text)
        text = by_class.get(parent[1], "") if parent else ""
    return None


def tags(java, native):
    """(tag or None, file, line) of every call, from {file name: text}."""
    by_class = {pathlib.PurePath(name).stem: text for name, text in java.items()}
    for name, text in java.items():
        for m in JAVA_CALL.finditer(text):
            said = m[1]
            tag = said[1:-1] if re.fullmatch(r'"[^"]*"', said) else (
                java_constant(said, text, by_class) if re.fullmatch(r"[\w.]+", said) else None)
            yield tag, name, text.count("\n", 0, m.start()) + 1
    for name, text in native.items():
        for m in NATIVE_CALL.finditer(text):
            said = m[1]
            if re.fullmatch(r'"[^"]*"', said):
                tag = said[1:-1]
            else:
                found = re.search(NATIVE_CONSTANT % (re.escape(said), re.escape(said)), text)
                tag = found[1] if found else None
            yield tag, name, text.count("\n", 0, m.start()) + 1


def shared(text):
    """LogShare's list."""
    found = re.search(r"String\[\]\s+TAGS\s*=\s*\{(.*?)\}", text, re.S)
    return set(re.findall(r'"([^"]*)"', found[1])) if found else set()


def problems(java, native, listed):
    used, wrong = set(), []
    for tag, name, line in tags(java, native):
        used.add(tag)
        if tag is None:
            wrong.append(f"{name}:{line}: the tag of a log line has to be a text or a constant that is one")
        elif tag not in listed:
            wrong.append(f"{name}:{line}: the tag {tag} is not in LogShare.TAGS: its lines would be missing in the shared logs")
    for tag in sorted(listed - used - ANDROIDS):
        wrong.append(f"{SHARE}: nothing of ours writes under the tag {tag}")
    return used, wrong


def read(patterns):
    return {str(f.relative_to(ROOT)): f.read_text(encoding="utf-8", errors="replace")
            for pattern in patterns for f in sorted(ROOT.glob(pattern)) if "/tests/" not in str(f.relative_to(ROOT))}


def main():
    used, wrong = problems(read(JAVA), read(NATIVE), shared((ROOT / SHARE).read_text(encoding="utf-8")))
    for line in wrong:
        print(line, file=sys.stderr)
    if len(used) < 2:
        sys.exit("check-log-tags: hardly a log line found: the patterns are out of date")
    print(f"check-log-tags: {len(used)} tags, {len(wrong)} problems")
    return bool(wrong)


if __name__ == "__main__":
    sys.exit(main())
