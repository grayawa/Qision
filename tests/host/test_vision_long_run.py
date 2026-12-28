#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/vision_long_run.py without a headset: what it makes of a sample, and the reader's table."""

import contextlib
import io
import json
import os
import sys
import tempfile
import types
import unittest
from unittest import mock

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../tools"))
import vision_long_run as lr  # noqa: E402

SAMPLE = """=mem
MemTotal:       15800000 kB
MemAvailable:    5120000 kB
SwapTotal:       8388608 kB
SwapFree:        8286208 kB
=uptime
100.00 200.00
=battery
Current Battery Service state:
  level: 81
  temperature: 312
=gpumem
Memory snapshot for GPU 0:
Global total: 3000000000
Proc 77 total: 1073741824
Proc 900 total: 500000000
=status
Name:\tlaunchd
Pid:\t50
VmRSS:\t   10240 kB
VmSwap:\t       0 kB
Threads:\t4
Name:\tbackboardd
Pid:\t60
VmRSS:\t  307200 kB
VmSwap:\t  102400 kB
Threads:\t51
Name:\tImage Playgroun
Pid:\t61
VmRSS:\t  102400 kB
VmSwap:\t       0 kB
Threads:\t9
Name:\tgpu-host
Pid:\t77
VmRSS:\t  204800 kB
VmSwap:\t       0 kB
Threads:\t130
=fds
60 210 44
"""


EXITS = """ACTIVITY MANAGER PROCESS EXIT INFO (dumpsys activity exit-info)
  package: dev.pision.panel
    Historical Process Exit for uid=10160
""" + "".join(f"""        ApplicationExitInfo #{i}:
          timestamp=2026-12-23 {at}.123 pid=29201 realUid=10160 packageUid=10160 definingUid=10160 user=0
          process=dev.pision.panel{of} reason={why} status={status}
          importance=400 pss=0.00 rss=289MB description=null state=empty trace=null
""" for i, (at, of, why, status) in enumerate((
    ("12:40:00", "", "2 (SIGNALED) subreason=0 (UNKNOWN)", 9), ("12:30:00", "", "3 (LOW_MEMORY) subreason=0 (UNKNOWN)", 0),
    ("12:20:00", ":other", "4 (CRASH) subreason=0 (UNKNOWN)", 0),
    ("12:00:01", "", "10 (USER REQUESTED) subreason=21 (FORCE STOP)", 0),
    ("11:00:00", "", "3 (LOW_MEMORY) subreason=0 (UNKNOWN)", 0))))


def guarded(*samples, **options):
    """Why the guard ends a run that sees these samples, the last of them again and again."""
    o = types.SimpleNamespace(**{"min_free": 1300, "max_threads": 400, "battery": 20, **options})
    run = types.SimpleNamespace(stop=None, o=o, gone=0, silent=0, least=1 << 20, said=[], n=0)
    run.say = run.said.append

    def look(slow):
        run.n += 1
        if run.n > 40:
            run.stop = "nothing"
        return samples[min(run.n, len(samples)) - 1]
    run.look = look
    real, now = lr.time, iter(range(0, 1 << 30, 5))  # a clock that runs with each look at it
    lr.time = types.SimpleNamespace(monotonic=lambda: next(now), sleep=lambda s: None)
    try:
        lr.Run.guard(run)
    finally:
        lr.time = real
    return run.stop


def seen(free=3000, threads=60, **pids):
    pids = {"launchd": 50, lr.APP_NAME: 40, "backboardd": 60, **pids}
    return {"available_mb": free, "backboardd": {"threads": threads}, "pids": {n: p for n, p in pids.items() if p}}


def second(name, n, ms, longest):
    return (f"gpu-host: the GPU: 1 {name}: {n} command buffers in 1.00 s, {ms} ms of the GPU's time "
            f"(longest {longest}); posted 3 (1 KiB)\n")


class LongRun(unittest.TestCase):
    def test_the_log_is_followed_from_a_time_and_never_cleared(self):
        words = lr.watch(lr.ANDROID_LOG["kernel.log"], 1766460000)
        self.assertEqual(words[words.index("-T") + 1], "1766460000.000")  # a number without a point would be a count
        self.assertNotIn("-c", words)
        with open(lr.__file__) as f:
            self.assertNotIn('"logcat", "-c"', f.read())

    def test_when_the_guard_ends_a_run(self):
        self.assertEqual(guarded(seen()), "nothing")
        self.assertEqual(guarded(seen(), seen(1200), seen()), "nothing")  # once is not enough
        self.assertEqual(guarded(seen(), seen(1300), seen(1299), seen(1250)), "only 1250 MB of memory left")
        self.assertEqual(guarded(seen(threads=400)), "nothing")
        self.assertIn("backboardd has 401 threads", guarded(seen(), seen(threads=401)))
        self.assertEqual(guarded(seen(), {"available_mb": 5000}), "visionOS is gone")
        self.assertEqual(guarded(seen(), seen(**{lr.APP_NAME: None})), "Pision's app is gone")
        self.assertEqual(guarded(seen(), seen(launchd=99)), "launchd was started again")
        self.assertEqual(guarded(seen(), seen(backboardd=99)), "nothing")  # written down, and the run goes on
        self.assertEqual(guarded(seen(), {}, {}, seen()), "nothing")
        self.assertEqual(guarded(seen(), {}), "the headset does not answer")

    def test_the_end_as_android_says_it(self):
        self.assertEqual(lr.android_end(EXITS, "2026-12-23 12:00:00"),
                         "Pision's app ended at 12:30:00, Android says: LOW_MEMORY, status 0")  # the first since
        self.assertIn("12:40:00, Android says: SIGNALED, status 9", lr.android_end(EXITS, "2026-12-23 12:35:00"))
        self.assertIsNone(lr.android_end(EXITS, "2026-12-23 12:41:00"))
        self.assertIsNone(lr.android_end("", "2026-12-23 12:00:00"))

    def test_rounds(self):
        def at(t, k, back, wake, pid=60):
            return {"t": t, "round": k, "available_mb": 3000 - t, "pids": {"backboardd": pid, "wakeboardd": 61},
                    "backboardd": {"threads": back}, "wakeboardd": {"threads": wake}}
        rows = [r.split() for r in lr.rounds([at(0, 0, 50, 18), at(10, 0, 58, 18), at(20, 1, 60, 19), at(600, 1, 85, 19),
                                              {"t": 605, "round": 1}, at(610, 2, 86, 18), at(1200, 2, 104, 18),
                                              at(1210, 3, 40, 18, 99)])]
        self.assertEqual(rows[1], ["1", "0-10", "85", "+27", "19", "+1", "2400"])
        self.assertEqual(rows[2], ["2", "10-20", "104", "+19", "18", "-1", "1800"])
        self.assertEqual(rows[3][2:6], ["40", "new", "one", "18"])
        self.assertEqual(len(lr.rounds([{"t": 0}])), 1)

    def test_sample(self):
        s = lr.sample_of(SAMPLE)
        self.assertEqual((s["available_mb"], s["swap_mb"], s["battery"], s["celsius"]), (5000, 100, 81, 31.2))
        self.assertEqual(s["backboardd"], {"threads": 51, "mb": 400, "fds": 210, "sockets": 44})
        self.assertEqual((s["processes"], s["resident_mb"], s["host_mb"], s["host_threads"]), (4, 610, 200, 130))
        self.assertEqual(s["gpu_mb"], 1024)  # not the other app's
        self.assertEqual(s["pids"], {"launchd": 50, "backboardd": 60})
        self.assertNotIn("wakeboardd", s)
        self.assertEqual(lr.sample_of(""), {})  # adb did not answer

    def test_frames(self):
        f = lr.frames_of(second("wakeboardd", 45, 9.0, 0.3) + second("backboardd", 160, 333.2, 13.2) + "else\n" +
                         second("backboardd", 160, 400.0, 208.4))
        self.assertEqual(f, {"pictures": [45.0], "gpu_ms": [333, 400], "longest_ms": 208.4})

    def test_started(self):
        names = lr.STARTED.findall("exec /usr/libexec/a: fd0 open\n  posix_spawn /x\n[1.2] exec /b/c d: fd0 closed\n")
        self.assertEqual(names[0], "/usr/libexec/a")

    def test_again_and_again(self):
        samples = [{"t": t, "started": {"/a": 3, "/b": 1}} for t in range(0, 60, 10)]
        self.assertEqual(lr.again_and_again(samples), {"/a": 18, "/b": 6})
        self.assertEqual(lr.again_and_again([{"t": t * 60, "started": {"/a": 1}} for t in range(9)]), {})

    def test_read(self):
        with tempfile.TemporaryDirectory() as d:
            with open(os.path.join(d, "samples.jsonl"), "w") as f:
                for t in range(0, 620, 10):
                    f.write(json.dumps({"t": t, "phase": "idle", "available_mb": 5000 - t, "pictures": [45, 44],
                                        "backboardd": {"threads": 50 + t // 10, "mb": 300, "sockets": 40},
                                        **({"bad": ["guest process ends on signal 5 (/usr/libexec/x pid 5, host 7)"]}
                                           if t == 400 else {})}) + "\n")
            with open(os.path.join(d, "events.jsonl"), "w") as f:
                f.write(json.dumps({"t": 5, "phase": "app Notes", "event": "failed: no"}) + "\n")
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                self.assertEqual(lr.read(types.SimpleNamespace(out=d)), 0)
        text = out.getvalue()
        rows = text.splitlines()
        self.assertEqual([r.split()[0] for r in rows[1:4]], ["0", "5", "10"])
        self.assertEqual(rows[2].split()[1], "4410")  # the least of its five minutes
        self.assertEqual(len({len(r) for r in rows[:4]}), 1)
        self.assertIn("ended badly: x x1", text)
        self.assertIn("app Notes: failed: no", text)

    def end_of_a_turn(self, asleep, *logs):
        """What display_off answers, and the keys it pressed; each look at the log gives the next of `logs`."""
        logs, keys, clock = list(logs), [], [0.0]

        def adb(*words, **_):
            line = words[-1]
            if "keyevent" in line:
                keys.append(line.split("_")[-1])
            if line.startswith("logcat"):
                return logs.pop(0) if len(logs) > 1 else logs[0]
            return {"date +%s": "1000\n", "dumpsys power": f"mWakefulness={'Asleep' if asleep else 'Awake'}"}.get(line, "")

        def sleep(s):
            clock[0] += s

        with mock.patch.object(lr.vt, "adb", adb), mock.patch.object(lr.vt.time, "sleep", sleep), \
                mock.patch.object(lr.vt.time, "monotonic", lambda: clock[0]):
            return lr.vt.display_off(say=lambda _: None), keys

    def test_the_end_of_a_turn(self):
        ends = "   1178.0  2889  3239 I PvrTrackingService: close 6dof by sleep done\n"
        woken = "   1190.0  4170  4266 I PowerManagerService: Waking up from Asleep (uid=1000)\n"

        def battery(at, c):
            return f"   {at}  0  0 I healthd : battery l=23 v=7382 t=28.0 h=2 st=2 c={c} fc=7151000 cc=8\n"
        early = battery("1060.0", -300000)  # the tracking still draws: that says nothing
        self.assertEqual(self.end_of_a_turn(False, "", early, early + ends, early + ends + battery("1200.0", 619000)), (True, ["SLEEP"]))
        self.assertEqual(self.end_of_a_turn(False, ends + battery("1200.0", -5000)), (False, ["SLEEP"]))
        self.assertEqual(self.end_of_a_turn(False, ends), (None, ["SLEEP"]))
        self.assertEqual(self.end_of_a_turn(False, early), (None, ["SLEEP", "WAKEUP", "SLEEP"]))
        self.assertEqual(self.end_of_a_turn(True, ends + battery("1185.0", 619000) + woken), (None, ["SLEEP", "WAKEUP", "SLEEP"]))
        self.assertEqual(self.end_of_a_turn(True, ends + battery("1185.0", 619000)), (True, ["SLEEP"]))

    def test_a_connection_is_lost(self):
        """Over Wi-Fi it is made again, with its forwards, and the question asked again; over USB nothing is tried."""
        for serial, wanted in (("192.0.2.1:5555", "level: 80"), ("ABC", "")):
            done, there = [], [False]

            def run(words, **_):
                words = words[1:]
                done.append(words[0] + (" " + words[1] if words[0] == "forward" else ""))
                if words[0] == "connect":
                    there[0] = True
                    return types.SimpleNamespace(returncode=0, stdout=b"connected to 192.0.2.1:5555", stderr=b"")
                if words[0] == "forward" or there[0]:
                    return types.SimpleNamespace(returncode=0, stdout=b"level: 80", stderr=b"")
                return types.SimpleNamespace(returncode=1, stdout=b"", stderr=b"adb: device '192.0.2.1:5555' not found")

            with mock.patch.dict(os.environ, ANDROID_SERIAL=serial), mock.patch.object(lr.vt.subprocess, "run", run), \
                    mock.patch.dict(lr.vt.WIRES, clear=True):
                lr.vt.adb("forward", "tcp:1", "tcp:2")
                self.assertEqual(lr.vt.adb("shell", "dumpsys battery"), wanted)
            self.assertEqual(done, ["forward tcp:1", "shell", "connect", "forward tcp:1", "shell"] if wanted else ["forward tcp:1", "shell"])


if __name__ == "__main__":
    unittest.main()
