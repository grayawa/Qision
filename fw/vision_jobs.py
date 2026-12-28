#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Sorts a booted root's eager launchd jobs by what became of them (docs/vision/starting.md).

    fw/vision_jobs.py ROOT PS LOG

ROOT is the root the system booted from; PS is a list of the guest processes' names, one a line,
as Linux's /proc/PID/comm shows them (at most 15 characters), taken while it runs; LOG is
ikernel's log of the boot. An eager job is one with RunAtLoad or KeepAlive in
System/Library/xpc/launchd.plist. Each is printed with one of:

    running      a process of the job's program is alive
    crashing     not alive, and the log has its program ending on a signal or aborting with a
                 reason (with the count)
    exited       not alive, and nothing of it in the log: it ended of its own accord or is
                 waiting for a launch event
    disabled     in launchd.plist.orig but not in launchd.plist (fwprep's vision list)
"""

import collections
import os
import plistlib
import re
import sys


def program(job):
    p = job.get("Program") or (job.get("ProgramArguments") or [""])[0]
    return p


def eager(job):
    return bool(job.get("RunAtLoad") or job.get("KeepAlive"))


def load(path):
    with open(path, "rb") as f:
        return plistlib.load(f).get("LaunchDaemons", {})


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    root, ps_path, log_path = sys.argv[1:]
    xpc = os.path.join(root, "System/Library/xpc")
    live = load(os.path.join(xpc, "launchd.plist"))
    orig_path = os.path.join(xpc, "launchd.plist.orig")
    orig = load(orig_path) if os.path.exists(orig_path) else live
    with open(ps_path) as f:
        alive = {line.strip() for line in f if line.strip()}
    ends = collections.Counter()
    # A crash (ikernel names the program) or an abort with a reason.
    end_re = re.compile(r"ends on signal \d+ \((\S+) pid \d+\)|abort_with_payload \(pid \d+ (\S+)\)")
    with open(log_path, errors="replace") as f:
        for line in f:
            m = end_re.search(line)
            if m:
                ends[m.group(1) or m.group(2)] += 1
    live_labels = {j.get("Label") for j in live.values()}
    rows = []
    for job in orig.values():
        if not eager(job):
            continue
        label, prog = job.get("Label", "?"), program(job)
        if label not in live_labels:
            state = "disabled"
        elif os.path.basename(prog)[:15] in alive:
            state = "running"
        elif ends[prog]:
            state = f"crashing ({ends[prog]}x)"
        else:
            state = "exited"
        rows.append((state.split()[0], label, prog, state))
    order = {"crashing": 0, "disabled": 1, "exited": 2, "running": 3}
    rows.sort(key=lambda r: (order[r[0]], r[1]))
    counts = collections.Counter(r[0] for r in rows)
    print(f"# {len(rows)} eager jobs: " + ", ".join(f"{k} {counts[k]}" for k in order if counts[k]))
    for _, label, prog, state in rows:
        print(f"{state}\t{label}\t{prog}")


if __name__ == "__main__":
    main()
