#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Who had the GPU, and at which clock, from a perfetto trace of two ftrace events.

power/gpu_work_period is the kernel's own account by Android user: a period on the boot clock and how
long the GPU worked for that user in it. power/gpu_frequency is the GPU's clock at each change. Both
come to the shell's perfetto on a retail device, so the trace says how much of the GPU another user
(the headset's own compositor) takes beside the app, which the app's own logs cannot.

The trace's protobuf is read here, and an event is known by its shape, not by its field number in
FtraceEvent, which is not the same in every perfetto: the layouts are those of perfetto's
protos/perfetto/trace/ftrace/power.proto (GpuFrequencyFtraceEvent: gpu_id, state in kHz;
GpuWorkPeriodFtraceEvent: gpu_id, uid, start_time_ns, end_time_ns, total_active_duration_ns).
"""

import argparse
import bisect
import re
import sys

# A work period's times are nanoseconds on the boot clock. Other events have five small numbers in the same places
# (kgsl/adreno_cmdbatch_queued, which gpu_batches.py reads from the same trace): none begins in the first second.
FIRST_SECOND = 1_000_000_000

SYSTEM_USERS = {0: "root", 1000: "system", 1003: "graphics", 1013: "media", 1041: "audioserver",
                1047: "cameraserver", 2000: "shell"}


def varint(b, i):
    value = shift = 0
    while True:
        c = b[i]
        i += 1
        value |= (c & 127) << shift
        shift += 7
        if c < 128:
            return value, i


def fields(b):
    """(number, value) of a protobuf message; a value is an int or the bytes of a nested one."""
    i = 0
    try:
        while i < len(b):
            key, i = varint(b, i)
            kind, number = key & 7, key >> 3
            if kind == 0:
                value, i = varint(b, i)
            elif kind == 2:
                length, i = varint(b, i)
                value = b[i:i + length]
                i += length
            elif kind == 5:
                value = b[i:i + 4]
                i += 4
            elif kind == 1:
                value = b[i:i + 8]
                i += 8
            else:
                return
            yield number, value
    except IndexError:
        return


def events(trace):
    """(time ns, the event's own fields) of every ftrace event in the trace."""
    for number, packet in fields(trace):
        if number != 1 or not isinstance(packet, bytes):  # Trace.packet
            continue
        for number, bundle in fields(packet):
            if number != 1 or not isinstance(bundle, bytes):  # TracePacket.ftrace_events
                continue
            for number, event in fields(bundle):
                if number != 2 or not isinstance(event, bytes):  # FtraceEventBundle.event
                    continue
                time, inner = None, None
                for number, value in fields(event):
                    if number == 1:
                        time = value
                    elif number != 2 and isinstance(value, bytes):
                        inner = dict(fields(value))
                if time is not None and inner:
                    yield time, inner


def read(trace):
    """([(seconds, MHz)] of the first GPU, [(begin s, end s, user, worked s)]), each in time order."""
    clocks, work = [], []
    for time, e in events(trace):
        if not all(isinstance(v, int) for v in e.values()):
            continue
        if set(e) <= {1, 2} and e.get(1, 0) == 0 and 100_000 <= e.get(2, 0) <= 2_000_000:
            clocks.append((time / 1e9, e[2] / 1e3))
        elif set(e) - {1} == {2, 3, 4, 5} and FIRST_SECOND <= e[3] < e[4] and e[5] <= e[4] - e[3]:
            work.append((e[3] / 1e9, e[4] / 1e9, e[2], e[5] / 1e9))
    return sorted(clocks), sorted(work)


def clock_shares(clocks, begin, end):
    """{MHz: seconds} of [begin, end): the clock holds from one change to the next."""
    times = [c[0] for c in clocks]
    i = bisect.bisect_right(times, begin) - 1
    if i < 0:
        return {}
    at, t = {}, begin
    while t < end:
        until = min(end, times[i + 1] if i + 1 < len(times) else end)
        level = round(clocks[i][1])
        at[level] = at.get(level, 0.0) + until - t
        t = until
        i += 1
    return at


def work_shares(work, begin, end):
    """{user: seconds worked} in [begin, end): a period partly inside gives its part, as if spread evenly."""
    by = {}
    for b, e, user, worked in work:
        inside = min(e, end) - max(b, begin)
        if inside > 0:
            by[user] = by.get(user, 0.0) + worked * inside / (e - b)
    return by


def user_names(lines):
    """Names for the users in `pm list packages -U`'s output, beside Android's own."""
    names = dict(SYSTEM_USERS)
    for line in lines:
        m = re.match(r"package:(\S+) uid:(\d+)", line)
        if m:
            names.setdefault(int(m.group(2)), m.group(1))
    return names


def report(clocks, work, names, stretches, out=sys.stdout):
    if clocks:
        print(f"GPU clock: {len(clocks)} changes from {clocks[0][0]:.1f} to {clocks[-1][0]:.1f} s, "
              f"MHz seen {sorted({round(c[1]) for c in clocks})}", file=out)
    else:
        print("GPU clock: no gpu_frequency event in the trace", file=out)
    if work:
        lengths = sorted(e - b for b, e, _, _ in work)
        print(f"GPU work by user: {len(work)} periods from {work[0][0]:.1f} to {max(w[1] for w in work):.1f} s, "
              f"a period lasts {1000 * lengths[len(lengths) // 2]:.0f} ms (median)", file=out)
    else:
        print("GPU work by user: no gpu_work_period event in the trace", file=out)
    for begin, seconds in stretches:
        print(f"{begin:.1f} s + {seconds:g}:", file=out)
        at = clock_shares(clocks, begin, begin + seconds) if clocks else {}
        if at:
            mean = sum(level * s for level, s in at.items()) / seconds
            print(f"  clock: mean {mean:.0f} MHz; of the time "
                  + ", ".join(f"{level} MHz {100 * s / seconds:.0f} %" for level, s in sorted(at.items())), file=out)
        by = work_shares(work, begin, begin + seconds)
        shown = [(user, s) for user, s in sorted(by.items(), key=lambda x: -x[1]) if s / seconds >= 0.005]
        if work:
            print("  the GPU worked for: " + ("; ".join(f"{names.get(u, f'user {u}')} {100 * s / seconds:.0f} %"
                                                       for u, s in shown) or "nobody"), file=out)


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("trace", help="a perfetto trace with power/gpu_work_period and power/gpu_frequency")
    p.add_argument("--users", help="the output of `pm list packages -U`, for the users' names")
    p.add_argument("--stretch", nargs=2, type=float, action="append", default=[], metavar=("FROM", "SECONDS"),
                   help="a stretch on the boot clock (/proc/uptime), seconds; may be given more than once")
    o = p.parse_args()
    with open(o.trace, "rb") as f:
        clocks, work = read(f.read())
    names = dict(SYSTEM_USERS)
    if o.users:
        with open(o.users, errors="replace") as f:
            names = user_names(f)
    stretches = o.stretch
    if not stretches and (clocks or work):  # the whole trace
        begin = min([c[0] for c in clocks[:1]] + [w[0] for w in work[:1]])
        end = max([c[0] for c in clocks[-1:]] + [w[1] for w in work])
        stretches = [(begin, end - begin)]
    report(clocks, work, names, stretches)


if __name__ == "__main__":
    main()
