#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Says from an ikernel log whether visionOS's own natural input runs (docs/vision/tracking.md, "The gaze").

    scripts/natural-input-log.py ikernel.log[.gz] ...

It reads the files and does nothing else: no device, no visionOS. The log has backboardd's own lines only from a start
with these words in ikernel.args, one a line; take them out again afterwards, for the log grows by megabytes a minute:

    --log
    trap,missing
    --only
    backboardd
    --guest-env
    OS_ACTIVITY_DT_MODE=1

The session looks for input in every frame in which powerd says that a user is active, and for as long as nothing comes
it says so every five seconds. So that line is the witness, and a gap in it is a time without an active user.
"""
import datetime
import gzip
import re
import sys

STAMP = re.compile(r"(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d+)([+-]\d{4}) (\w+)\[(\d+):\d+\]")
TEXT = "writev fd 2: "
WAITS = re.compile(r"us without receiving any data from the NIS input queues")
LEVEL = re.compile(r"User activity changed: (0x[0-9a-f]+|0) -> (0x[0-9a-f]+|0)")
ONCE = {  # what is worth its moment, the first time and how often
    "makes the session": re.compile(r"Creating NISInteractionSession"),
    "makes its readers": re.compile(r"Initializing NIS input readers"),
    "has gaze and hands": re.compile(r"UserInteractionReady|[Nn]atural input is ready"),
    "takes ARKit's gaze": re.compile(r"Input ray switched to ARKit gaze ray"),
    "takes the fallback ray": re.compile(r"Input ray switched to RSS primary pose ray"),
    "found no world to look into": re.compile(r"CollisionWorld is null"),
    "got no activity level": re.compile(r"Failed to retrieve user activity level"),
    "asks for a gaze and gets none (RealitySimulation)": re.compile(r"Received failure fetching gaze from ARCGaze"),
}
BEAT = 5.0  # seconds


def lines(path):
    """(seconds, program, pid, text) of each os_log line. The text is on the line after the stamp's, or on the same."""
    with (gzip.open if path.endswith(".gz") else open)(path, "rb") as f:
        head = None
        for raw in f:
            line = raw.decode("utf-8", "replace").rstrip()
            stamp = STAMP.search(line)
            if stamp:
                when = datetime.datetime.strptime(stamp[1] + stamp[2], "%Y-%m-%d %H:%M:%S.%f%z").timestamp()
                head = when, stamp[3], int(stamp[4])
                if stamp.end() < len(line):
                    yield (*head, line[stamp.end():])
            elif head and TEXT in line:
                yield (*head, line.split(TEXT, 1)[1])
                head = None


def spans(times, longest):
    """Runs of moments that are no further apart than `longest`."""
    runs = []
    for t in times:
        if runs and t - runs[-1][1] <= longest:
            runs[-1][1] = t
        else:
            runs.append([t, t])
    return runs


def report(path):
    first = last = None
    waits, levels, once, pids = [], [], {}, []
    for when, program, pid, text in lines(path):
        first = when if first is None else min(first, when)
        last = when if last is None else max(last, when)
        if program != "backboardd":
            continue
        if pid not in pids:
            pids.append(pid)
        if WAITS.search(text):
            waits.append(when)
        level = LEVEL.search(text)
        if level:
            levels.append((when, int(level[2], 16)))
        for what, pattern in ONCE.items():
            if pattern.search(text):
                once.setdefault(what, []).append(when)
    print(path)
    if not pids:
        print("  no line of backboardd's own: the start had no --guest-env OS_ACTIVITY_DT_MODE=1 (see --help)")
        return False
    print(f"  {last - first:.0f} s of lines, backboardd started {len(pids)} time{'s' * (len(pids) > 1)}")
    for what, times in once.items():
        print(f"  {what}: first at {times[0] - first:.1f} s, {len(times)} time{'s' * (len(times) > 1)}")
    for when, level in levels:
        print(f"  user activity {level:#x} at {when - first:.1f} s: {'active' if level & 5 else 'nobody'}")
    if waits:
        runs = spans(sorted(waits), 1.5 * BEAT)
        print("  runs and waits for input: " + ", ".join(f"{a - first - BEAT:.0f} to {b - first:.0f} s" for a, b in runs))
        left = last - runs[-1][1]
        if left > 2 * BEAT:
            print(f"  silent in the last {left:.0f} s: no active user, or input has come")
    else:
        print("  never said that it waits for input: it did not run for five seconds, or it had input all the time")
    return True


def main(argv):
    if not argv or argv[0].startswith("-"):
        print(__doc__.strip())
        return 0 if argv else 2
    return 0 if all([report(path) for path in argv]) else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
