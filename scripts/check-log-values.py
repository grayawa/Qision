#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Fails where a log line of Pision's own code could tell a value of the hands, the gaze or the head.

    scripts/check-log-values.py [FILE ...]    (without files: all of Pision's own code that runs in a wearer's build)

Such lines say counts, yes or no, and times, and nothing else. So in a log call's format a number with a point (%f, %g, %e)
has to be a time, a rate or a share, by the unit that follows it, and no number at all may be a length or an angle. What is
a constant of ours or of the device's, and no one's hand or eye, is in OURS. It reads the sources only, so it sees also the
lines that app/xr/tests/host_test.c never gets to print; that test in turn sees a value that came in as text (%s).
scripts/build-xr.sh runs both.
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
FILES = ("app/xr/jni/*.[ch]", "app/xr/src/**/*.java", "app/src/dev/pision/app/VisionCrown.java",
         "app/src/dev/pision/app/MotionSensors.java", "app/src/dev/pision/app/PanelLink.java", "kernel/vision*.cpp",
         "kernel/vision*.h", "kernel/vision*.inc", "guest/arkit/*.m")
NOT = re.compile(r"guest/arkit/probe")  # programs we start by hand, which no build carries

CALL = re.compile(r"\b(LOG[IWED]|logf|ILOG|os_log\w*|snprintf|xgaze_print|Log\.[vdiwe])\s*\(")
STRING = re.compile(r'"((?:[^"\\]|\\.)*)"')
NUMBER = re.compile(r"%[-+ #0-9.*]*(?:hh|h|ll|l|z|j)?([diufgeE])")
TIME = re.compile(r"\s?(ms|us|s|fps|Hz|%%|records a second|a second|new|samples a second|arrived|copied|of a step)(?![A-Za-z])")
LENGTH = re.compile(r"\s?(mm|cm|m|metres|deg|degrees?|radians|rad|units)(?![A-Za-z])")
JAVA_VALUES = re.compile(r"\b(heading|notches|offset|noise|places|u|v)\b(?!\s*\()|\b(cm|f|values|pose|eyes)\s*\[")
OURS = (
    "visionOS: a screen of ",  # the big screen's own size
    "the inertial sensor (node ",  # where the headset has it
    "refresh rates: ", " %.0f",  # the display's; and a row of shares or rates, whose line says of what
    " %+.0f/%.0f%%",  # milliseconds, and the share of answers that changed by then
    "pacing: ",  # "p50 %.2f p95 %.2f ... ms": the unit comes once, at the end
)


def call(text, at):
    """The text between a call's parentheses."""
    depth, i, quoted = 1, at, False
    while i < len(text) and depth:
        c = text[i]
        if c == "\\" and quoted:
            i += 1
        elif c == '"':
            quoted = not quoted
        elif not quoted:
            depth += (c == "(") - (c == ")")
        i += 1
    return text[at:i - 1]


def wrong(name, inside, java):
    said = "\n".join(m[1] for m in STRING.finditer(re.sub(r'(?<!\\)"\s*\n\s*"', "", inside)))
    if said.startswith(OURS):
        return None
    for m in NUMBER.finditer(said):
        rest = said[m.end():]
        if LENGTH.match(rest):
            return "a length or an angle"
        if m[1] in "fgeE" and not TIME.match(rest):
            return "a number that is no time, rate or share"
    if java and name.startswith("Log") and JAVA_VALUES.search(STRING.sub("", inside)):
        return "a value of a sensor, a hand or an eye"
    return None


def main(files):
    files = [pathlib.Path(f).resolve() for f in files] or sorted(
        f for pattern in FILES for f in ROOT.glob(pattern) if not NOT.search(str(f)))
    bad = calls = 0
    for f in files:
        text = f.read_text(encoding="utf-8")
        for m in CALL.finditer(text):
            calls += 1
            why = wrong(m[1], call(text, m.end()), f.suffix == ".java")
            if why:
                bad += 1
                at = f.relative_to(ROOT) if f.is_relative_to(ROOT) else f
                print(f"{at}:{text.count(chr(10), 0, m.start()) + 1}: {why} in a log line", file=sys.stderr)
    if not calls:
        sys.exit("check-log-values: no log line found: the patterns are out of date")
    print(f"check-log-values: {calls} log lines, {bad} with a value")
    return bad != 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
