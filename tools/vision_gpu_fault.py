#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Find completed GPU intervals near KGSL faults in one debug start.

Add --env and PISION_GPU_TRACE=1 as separate lines to gpu-host.args.
Also add --env and PISION_GPU_VA=1 to see driver address binding reports.
Use logcat -b all -v time, including the kernel's [seconds.microseconds].
"""
import argparse
from collections import Counter
import re

CLIENT = re.compile(r"gpu-client ctx=(\d+) name=(.+)")
INTERVAL = re.compile(r"gpu-interval id=(\d+) ctx=(\d+) cb=(\w+) scheduled=\d+ submit=\d+ "
                      r"begin=(\d+) end=(\d+) done=\d+(.*)")
FAULT = re.compile(r"\[\s*(\d+)\.(\d+)\].*kgsl.*GPU PAGE FAULT: addr = (\w+).*group id=\s*(\d+)")
ADDRESS = re.compile(r"gpu-va pid=(\d+) at=(\d+) (bind|unbind) base=(0x[0-9a-f]+) size=(\d+) (.*)")


def address_history(events, pid, address, at):
    # A driver can report overlapping objects (e.g. an image and its memory)
    # or reuse a range. Show observations, not a guessed unique owner.
    if not address or not events:
        return
    matches = [(t, what, base, size, owner) for process, t, what, base, size, owner in events
               if pid == process and base <= address < base + size]
    if not matches:
        print("  no matching address report for this PID")
        return
    matches.sort(key=lambda e: e[0])
    before = sum(t <= at for t, *_ in matches)
    for t, what, base, size, owner in matches[max(0, before - 6):before + 2]:
        print(f"  {what} {(t-at)/1e6:+.3f} ms base={base:#x} size={size} offset={address-base:#x} {owner}")


def correlate(host, logcat, pid=None, margin_ms=0, shift_ms=0):
    clients, runs, events = {}, [], []
    for line in host:
        m = ADDRESS.search(line)
        if m:
            events.append((int(m[1]), int(m[2]), m[3], int(m[4], 16), int(m[5]), m[6].strip()))
            continue
        m = CLIENT.search(line)
        if m:
            clients[m[1]] = m[2].strip()
        m = INTERVAL.search(line)
        if m and 0 < int(m[4]) < int(m[5]):
            runs.append((int(m[4]), int(m[5]), m[1], m[2], m[3], m[6].split()))
    if not runs and not events:
        raise ValueError("no timed completions, check PISION_GPU_TRACE=1")
    margin = round(margin_ms * 1e6)
    counts = Counter()
    total = matched = 0
    for line in logcat:
        m = FAULT.search(line)
        if not m or pid is not None and int(m[4]) != pid:
            continue
        total += 1
        at = int(m[1]) * 10**9 + int(m[2].ljust(9, "0")[:9]) + round(shift_ms * 1e6)
        print(f"fault {m[1]}.{m[2]} pid={m[4]} addr={m[3]}")
        address_history(events, int(m[4]), int(m[3], 16), at)
        tags = set()
        found = False
        for start, end, number, ctx, cb, encoders in runs:
            if start > at + margin or end < at - margin:
                continue
            found = True
            print(f"  #{number} ctx={ctx} {clients.get(ctx, '?')} cb={cb} "
                  f"{(start-at)/1e6:+.3f}..{(end-at)/1e6:+.3f} ms", *encoders)
            tags.update((ctx, tag) for enc in encoders for tag in enc.split(":")[1:]
                        if tag not in ("0", "t0"))
        counts.update(tags)
        if not found:
            print("  no timed completion in range")
        matched += found
    print(f"{matched}/{total} faults overlap a completed interval")
    for (ctx, tag), n in counts.most_common(20):
        print(f"  {n}/{total} ctx={ctx} {clients.get(ctx, '?')} pipeline={tag}")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("host", type=argparse.FileType("r", errors="replace"))
    p.add_argument("logcat", type=argparse.FileType("r", errors="replace"))
    p.add_argument("--pid", type=int, help="only this gpu-host PID")
    p.add_argument("--margin-ms", type=float, default=0, help="extend each end for timing uncertainty")
    p.add_argument("--shift-ms", type=float, default=0, help="add a measured kernel to monotonic offset")
    try:
        correlate(**vars(p.parse_args()))
    except ValueError as e:
        p.error(str(e))
