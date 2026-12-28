#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

"""Pision: visionOS on the headset for the better part of an hour with nobody wearing it, and what became of it.

  tools/vision_long_run.py run OUT [--minutes 45] [--put-back APK]
  tools/vision_long_run.py read OUT          # the table, from what is in OUT; no headset needed

One round after the other until the time is up: some of the firmware's apps opened and closed, White Sands opened and
closed with the crown, Safari on two neutral pages, everything left alone, the display off and on. Beside that a line
goes into OUT/samples.jsonl every 10 seconds: memory, GPU memory, the processes, threads and connections of the
compositors, pictures a second and the GPU's time, the battery. OUT also gets the logs and what Android says of ended
processes and of the GPU. All of it stays on this computer.

The run looks at the Home View's pages first, to know them again; --refs DIR takes them from an earlier OUT.

A system question ("Calendar" Would Like to Send You Notifications) is known by its text, which macOS reads from the
panel's picture (tools/read_text.swift; on another system, or without swiftc, questions are left alone). It is
photographed, counted, and closed with the button that refuses. Nothing else in it is ever pressed: one without such
a button stays, and the run goes on.

It ends by itself at --battery percent (20), below --min-free MB of memory (1300) twice in a row, when backboardd or
wakeboardd has more than --max-threads threads (400; a process can have 512), when the headset is hot, and when
visionOS is gone. If the app itself ended, the last line has the reason Android gives. However it ends, it closes the
apps, ends Pision, puts its files back as they were, installs APK where one is given, and turns the display off.

The headset is ANDROID_SERIAL's, through `adb`. It must be free: this ends Pision and starts it.
"""
import argparse
import collections
import json
import os
import re
import shlex
import shutil
import signal
import statistics
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import vision_tour as vt  # noqa: E402
import panel  # noqa: E402

EVERY, SLOW_EVERY = 10, 60  # seconds: a sample, and the parts of one that cost the headset something
WATCHED = ("backboardd", "wakeboardd")  # their threads and connections
# In the Home View: the lowest of the tabs at its left edge, and White Sands on the page behind it.
APPS_TAB, ENVIRONMENTS, WHITE_SANDS = (0.264, 0.539), "pinch 0.264 0.597", "pinch 0.540 0.690"
PAGES = ("example.com", "apple.com")
APPS = [a for a in vt.APPS if a != "Safari"]
APP_NAME = vt.APP[-15:]  # as the kernel has it
APPS_A_ROUND = 6
# What a system question says, and the buttons that refuse, as visionOS has them in English.
QUESTION = re.compile(r"\bwould like to\b|^allow \S.*(\?| to )", re.I)
REFUSALS = ("don't allow", "ask app not to track", "don't share", "not now", "deny", "cancel")

# A sample, in one shell on the headset: as the shell, then as the app, whose processes nobody else may look into.
SHELL_PART = "echo =mem; cat /proc/meminfo; echo =uptime; cat /proc/uptime"
SLOW_PART = "echo =battery; dumpsys battery; echo =gpumem; dumpsys gpu --gpumem"
# The list of processes first: a walk over all of /proc takes the app seconds.
APP_PART = r"""me=$(id -u); L=$(ps -A -o PID,UID | while read p u; do [ "$u" = "$me" ] && echo $p; done)
echo =status; for p in $L; do echo /proc/$p/status; done | xargs grep -hE "^(Name|Pid|Threads|VmRSS|VmSwap):" 2>/dev/null
echo =fds; for p in $L; do case "$(cat /proc/$p/comm 2>/dev/null)" in %s)
echo "$p $(ls /proc/$p/fd | wc -l) $(ls -l /proc/$p/fd | grep -c socket:)";; esac; done"""

GPU_LINE = re.compile(r"the GPU: \d+ (\S.*?): (\d+) command buffers in ([\d.]+) s, ([\d.]+) ms of the GPU's time "
                      r"\(longest ([\d.]+)\)")
STARTED = re.compile(r"\bexec (/[^:\n]+): fd0 ")  # the first of two lines a start has
ANDROID_LOG = {  # what is asked of logcat, and in which file it goes; a buffer that is refused leaves its refusal there
    "android.log": ["-b", "main,system,crash,events", "lowmemorykiller:I", "ActivityManager:I", "am_kill:I", "killinfo:I",
                    "am_proc_died:I", "am_crash:I", "PisionXR:I", "iDroid:W", "DEBUG:F", "libc:F", "Adreno-GSL:W", "*:S"],
    "kernel.log": ["-b", "kernel"],
}


def watch(what, since):
    """The command that follows a buffer from a time on, in seconds since 1970; without the point -T takes a count."""
    return ["adb", "logcat", "-v", "threadtime", "-T", f"{since}.000", *what]


def whole(watcher, file):
    """A log whose follower ended by itself, as with a lost connection, from the headset's buffers once more."""
    if watcher.poll() is not None:
        words = list(watcher.args[1:])
        words.insert(1, "-d")
        with open(file, "wb") as f:
            f.write(vt.adb(*words, binary=True, timeout=120))


def parts(text):
    """{name: lines} of a sample's output, each part after a line "=name"."""
    out, now = {}, None
    for row in text.splitlines():
        if re.fullmatch(r"=\w+", row):
            now = out.setdefault(row[1:], [])
        elif now is not None:
            now.append(row)
    return out


def number(rows, name):
    for row in rows:
        m = re.match(rf"\s*{re.escape(name)}:\s+(\d+)", row)
        if m:
            return int(m.group(1))
    return None


def gpu_memory(rows, pids):
    """MB of GPU memory of the processes `pids`: `dumpsys gpu --gpumem` has a line for each, in bytes."""
    total = None
    for row in rows:
        m = re.match(r"Proc (\d+) total: (\d+)", row.strip())
        if m and int(m.group(1)) in pids:
            total = (total or 0) + int(m.group(2))
    return None if total is None else total >> 20


def sample_of(text):
    """What a sample's output says, as one flat dictionary."""
    p = parts(text)
    s = {}
    mem = p.get("mem", [])
    if mem and number(mem, "MemAvailable"):
        s["available_mb"] = number(mem, "MemAvailable") // 1024
        s["swap_mb"] = (number(mem, "SwapTotal") - number(mem, "SwapFree")) // 1024
    procs, one = {}, None
    for row in p.get("status", []):
        name, _, value = row.partition(":")
        if name == "Name":
            one = {"Name": value.strip()}
        elif one is not None and value.split():
            one[name] = int(value.split()[0])
            if name == "Pid":
                procs[one[name]] = one
    if procs:
        host = [one for one in procs.values() if one["Name"].startswith("gpu-host")]
        s["processes"] = len(procs)
        s["resident_mb"] = sum(one.get("VmRSS", 0) for one in procs.values()) // 1024
        fds = {int(row.split()[0]): row.split()[1:] for row in p.get("fds", []) if len(row.split()) == 3}
        for pid, one in procs.items():
            if one["Name"] in WATCHED:
                s[one["Name"]] = {"threads": one.get("Threads"),
                                  "mb": (one.get("VmRSS", 0) + one.get("VmSwap", 0)) // 1024}
                if pid in fds:
                    s[one["Name"]].update(fds=int(fds[pid][0]), sockets=int(fds[pid][1]))
        s["pids"] = {one["Name"]: pid for pid, one in procs.items() if one["Name"] in (*vt.SHELL, "launchd", APP_NAME)}
        s["host_mb"] = sum(one.get("VmRSS", 0) for one in host) // 1024
        s["host_threads"] = sum(one.get("Threads", 0) for one in host)
        if "gpumem" in p:
            s["gpu_mb"] = gpu_memory(p["gpumem"], set(procs))
    if "battery" in p:
        s["battery"] = number(p["battery"], "level")
        warm = number(p["battery"], "temperature")
        s["celsius"] = warm / 10 if warm else None
    return s


def frames_of(text):
    """Of gpu-host's lines, one a second and a program: how many pictures wakeboardd made, and the GPU's work."""
    pictures, busy, longest = [], [], 0.0
    for name, n, seconds, ms, most in GPU_LINE.findall(text):
        seconds = float(seconds)
        if name == "wakeboardd" and seconds:
            pictures.append(round(int(n) / seconds, 1))
        elif name == "backboardd" and seconds:
            busy.append(round(float(ms) / seconds))
            longest = max(longest, float(most))
    out = {}
    if pictures:
        out["pictures"] = pictures
    if busy:
        out["gpu_ms"], out["longest_ms"] = busy, longest
    return out


def android_end(text, since):
    """How Pision's app first ended after `since` ("2026-12-23 12:00:00"), from `dumpsys activity exit-info`, or None.
    Not an end somebody asked for (reasons 10 and 11), as this script does at its start."""
    for one in reversed(text.split("ApplicationExitInfo #")[1:]):  # the newest is first
        at = re.search(r"timestamp=(\S+) ([\d:]+)", one)
        why = re.search(rf"process={re.escape(vt.APP)} reason=(\d+) \((.*?)\) subreason=\d+ \((.*?)\) status=(\d+)", one)
        if at and why and f"{at[1]} {at[2]}" >= since and why[1] not in ("10", "11"):
            more = "" if why[3] == "UNKNOWN" else f", {why[3]}"
            return f"Pision's app ended at {at[2]}, Android says: {why[2]}{more}, status {why[4]}"
    return None


def plain(text):
    return text.replace("\u2019", "'").replace("\u2018", "'").strip().lower()


def refusal(line):
    """Where the refusing button is that a line of text begins with, or None. Two buttons beside each other can be
    read as one line, "Don't Allow Allow": only the refusing words' own middle counts."""
    words = [plain(w[0]) for w in line["words"]]
    for label in REFUSALS:
        n = len(label.split())
        rest = " ".join(words[n:])
        if " ".join(words[:n]) == label and (not rest or rest.startswith(("allow", "ok"))):
            at = line["words"][:n]
            return sum(w[1] for w in at) / n, sum(w[2] for w in at) / n
    return None


def question_of(lines):
    """(what the system asks, where its refusing button is or None) of a picture's lines of text; None: no question."""
    lines = sorted((one for one in lines if one["words"]), key=lambda one: one["words"][0][2])

    def text(some):
        return " ".join(one["text"].strip() for one in some)
    for line in lines:
        at = refusal(line)
        if at is None:
            continue
        # The question is above its buttons, no wider than a window of the system's.
        above = [one for one in lines if 0 < at[1] - one["words"][0][2] < 0.25
                 and all(abs(w[1] - at[0]) < 0.15 for w in one["words"])]
        for n in (1, 2):  # the words that make it a question can be on two lines
            for i in range(len(above)):
                if QUESTION.search(text(above[i:i + n])):
                    return text(above[i:i + 2]), at
    for i, line in enumerate(lines):
        if QUESTION.search(line["text"]):
            return line["text"].strip(), None
    return None


def pinch_place(at):
    """Where to pinch for a point of the picture. That is one of the left eye's half, which looks past the middle:
    measured on the Home View's icons, whose places are known (vt.ROWS)."""
    return 1.0836 * at[0] - 0.1037, 1.6769 * at[1] - 0.3376


class Reader:
    """The text of a picture, by macOS; `ready` is False where there is none."""

    def __init__(self):
        self.ready = False
        self.dir = tempfile.TemporaryDirectory()
        self.tool, self.picture = os.path.join(self.dir.name, "read_text"), os.path.join(self.dir.name, "panel.png")
        source = os.path.join(os.path.dirname(os.path.abspath(__file__)), "read_text.swift")
        try:
            subprocess.run(["xcrun", "swiftc", "-O", source, "-o", self.tool], check=True, capture_output=True, timeout=120)
            # The first use after the tool is built loads macOS's model, which takes up to a minute.
            self.lines((64, 64, 0, bytes(64 * 64 * 4)), 180)
            self.ready = True
        except (OSError, subprocess.SubprocessError, ValueError) as e:
            print(f"system questions are not looked for: {e}", flush=True)

    def lines(self, frame, timeout=20):
        panel.write_png(self.picture, frame[0], frame[1], frame[3])
        r = subprocess.run([self.tool, self.picture, "left"], check=True,
                           capture_output=True, text=True, timeout=timeout)
        return [json.loads(row) for row in r.stdout.splitlines()]


class Run(vt.Tour):
    reader = None

    def __init__(self, o):
        super().__init__(o)
        self.least = 1 << 20
        self.phase, self.begun = "start", time.monotonic()
        self.files_lock = threading.Lock()
        self.logs = {}
        self.missed = 0
        self.gone = self.silent = 0
        self.round = 0
        self.watcher = None
        self.asked = []  # the questions so far

    # -- what is written down --

    def write(self, file, record):
        record = {"t": round(time.monotonic() - self.begun, 1), "at": time.strftime("%H:%M:%S"), **record}
        with self.files_lock, open(self.path(file), "a") as f:
            f.write(json.dumps(record) + "\n")

    def say(self, text, **more):
        print(f"[{(time.monotonic() - self.begun) / 60:5.1f} min] {text}", flush=True)
        self.write("events.jsonl", {"phase": self.phase, "event": text, **more})

    def new_logs(self):
        """What the two logs have got since the last look, kept in OUT."""
        out = {}
        for name in ("ikernel", "gpu-host"):
            if name not in self.logs:
                self.logs[name] = vt.Log(f"{name}.log")
                self.logs[name].at = 0
            out[name] = self.logs[name].more()
            with open(self.path(f"{name}.log"), "a") as f:
                f.write(out[name])
        return out

    def look(self, slow):
        script = "; ".join([SHELL_PART, *([SLOW_PART] if slow else []),
                            f"run-as {vt.APP} sh -c {shlex.quote(APP_PART % '|'.join(WATCHED))}"])
        s = sample_of(vt.adb("shell", script, timeout=40))
        logs = self.new_logs()
        s.update(frames_of(logs["gpu-host"]))
        started = collections.Counter(STARTED.findall(logs["ikernel"]))
        if started:
            s["started"] = dict(started)
        bad = [row.strip()[:200] for row in logs["ikernel"].splitlines() if vt.BAD.search(row)]
        if bad:
            s["bad"] = bad
        self.write("samples.jsonl", {"phase": self.phase, "round": self.round, **s})
        return s

    def guard(self):
        """In place of the tour's: samples, and whether to go on."""
        n, pids, low = 0, {}, 0
        while self.stop is None:
            at = time.monotonic()
            try:
                s = self.look(n % (SLOW_EVERY // EVERY) == 0)
            except (vt.Stop, OSError, ValueError) as e:
                s = {}
                self.say(f"no sample: {e}")
            now = s.get("pids", {})
            free = s.get("available_mb")
            for name, pid in pids.items():
                if name in now and now[name] != pid:
                    self.say(f"{name} was started again")
                    if name in ("launchd", APP_NAME):  # another visionOS than the one that is looked at
                        self.stop = f"{name} was started again"
            missing = [name for name in ("launchd", APP_NAME) if name in pids and name not in now]
            if free is None:  # adb did not answer: says nothing of visionOS
                self.silent += 1
                if self.silent > 5:
                    self.stop = "the headset does not answer"
            elif missing:
                self.silent, self.gone = 0, self.gone + 1
                if self.gone > 1:
                    self.stop = "visionOS is gone" if "launchd" in missing else "Pision's app is gone"
            else:
                self.silent = self.gone = 0
                pids = now or pids
            for name in WATCHED:
                threads = s.get(name, {}).get("threads") or 0
                if threads > self.o.max_threads:
                    self.stop = f"{name} has {threads} threads, and 512 is the most a process can have"
            if free is not None:
                self.least = min(self.least, free)
                low = low + 1 if free < self.o.min_free else 0
                if low > 1:
                    self.stop = f"only {free} MB of memory left"
            if s.get("battery") is not None and s["battery"] <= self.o.battery:
                self.stop = f"battery {s['battery']} %"
            if s.get("celsius") and s["celsius"] > 44:
                self.stop = f"{s['celsius']} C"
            n += 1
            while self.stop is None and time.monotonic() - at < EVERY:
                time.sleep(0.2)

    # -- the phases --

    def part(self, name, what, *more):
        """One phase. What fails in it is written down and the run goes on; three in a row end it."""
        self.check()
        if self.over():
            return
        self.phase = name
        self.say(name)
        try:
            what(*more)
            self.missed = 0
        except (vt.Failed, OSError, EOFError) as e:
            self.missed += 1
            self.say(f"failed: {e}")
            try:
                self.step(f"shot failed-{self.round}-{name.replace(' ', '-')}")
            except (vt.Failed, OSError, EOFError):
                pass
            if self.missed > 2:
                raise vt.Stop(f"three phases in a row failed, the last: {e}")

    def question(self):
        """Closes the system's questions on the panel, each with its refusing button."""
        last = None
        for _ in range(4):  # one can be behind another
            if not self.reader or not self.reader.ready:
                return
            try:
                found = question_of(self.reader.lines(self.settle(0.5, 3)))
            except (subprocess.SubprocessError, ValueError) as e:
                self.say(f"the panel's text was not read: {e}")
                return
            if not found or found[1] is None and found[0] in self.asked:  # seen before, and it cannot be refused
                return
            if found[0] != last:
                self.asked.append(found[0])
                self.step(f"shot question-{len(self.asked)}")
                self.say(f"a system question, {'refused' if found[1] else 'left as it is, as no button refuses'}: "
                         f"{found[0]}", question=found[0])
            if found[1] is None:
                return
            last = found[0]
            self.pinch(*pinch_place(found[1]))
            self.settle(0.8, 4)
        self.say("a system question did not go")

    def go_home(self, page=None):
        if not self.until(self.where, 1.5):
            self.question()
        return super().go_home(page)

    def over(self):
        return time.monotonic() - self.begun > self.o.minutes * 60

    def steps(self, *texts):
        for text in texts:
            self.step(text)

    def one_app(self, app):
        self.go_home(self.place(app)[0])
        self.pinch(*self.place(app)[1])
        came = self.until(lambda: self.pids(app), 15)
        self.rest(12)
        if not came:
            self.say(f"{app}: no process")
        elif not self.pids(app):
            self.say(f"{app}: its process ended")
        self.question()  # an app asks as it opens, and its question stays over the Home View
        self.steps("scroll up", "wait 3", "scroll down", "wait 2")
        self.go_home("page1")

    def apps(self, names):
        """Each opened over the one before, as a wearer leaves them; then all closed."""
        for app in names:
            self.part(f"app {app}", self.one_app, app)
        self.phase = "closing apps"
        for app in names:
            self.kill(app)

    def crown(self, notches):
        for _ in range(abs(notches)):
            self.link.send(panel.struct.pack("<If3I", panel.WHEEL, 1 if notches > 0 else -1, 0, 1, 0))
            time.sleep(0.05)

    def white_sands(self):
        try:
            self.go_home("page1")
            self.steps(ENVIRONMENTS, "wait 4", WHITE_SANDS, "wait 15")
            self.crown(24)
            self.steps("wait 45", "head 0 40", "wait 5", "head 0 0", "wait 5")
        finally:
            self.crown(-30)
            self.rest(6)
            self.apps_tab()
        self.go_home("page1")

    def apps_tab(self):
        """After an environment the Home View opens at the environments, which are none of the pages known."""
        for _ in range(3):
            if self.until(self.where, 1.5):
                return
            self.pinch(*APPS_TAB)
            if self.until(self.where, 4):
                return
            self.home_key()
            self.settle(0.8, 4)

    def safari(self):
        self.go_home(self.place("Safari")[0])
        self.pinch(*self.place("Safari")[1])
        if not self.until(lambda: self.pids("Safari"), 15):
            raise vt.Failed("Safari has no process")
        self.rest(6)
        for page in PAGES:
            self.steps("press cmd+l", f"type {page}\\n", "wait 15", "scroll up", "wait 5", "scroll down", "wait 5")
        self.steps("unplug")
        self.go_home("page1")
        self.kill("Safari")

    def display(self):
        vt.adb("shell", "input keyevent KEYCODE_SLEEP")
        self.rest(60)
        vt.adb("shell", "input keyevent KEYCODE_WAKEUP")
        vt.adb("shell", vt.OPEN)
        self.rest(10)
        self.go_home("page1")

    def pages(self):
        """The Home View's pages, to know them again: those of --refs if it shows one of them."""
        if {"page1", "page2", "folder", "folder2"} <= set(self.refs) and self.until(self.where, 30):
            return
        self.say("looks at the Home View's pages")
        self.refs = {}
        self.map_pages()

    def run(self):
        self.begun = time.monotonic()
        self.watcher = threading.Thread(target=self.guard, daemon=True)
        self.watcher.start()
        self.link.open()
        self.pages()
        at = 0
        while not self.over():
            self.round += 1
            names = [APPS[(at + i) % len(APPS)] for i in range(APPS_A_ROUND)]
            at += APPS_A_ROUND
            self.apps(names)
            self.part("White Sands", self.white_sands)
            self.part("Safari", self.safari)
            self.part("idle", self.rest, 120)
            self.part("display off and on", self.display)
        self.say("the time is up")


def interrupt(*_):
    raise KeyboardInterrupt


def run(o):
    os.makedirs(o.out, exist_ok=True)
    for name in ("samples.jsonl", "events.jsonl", "ikernel.log", "gpu-host.log"):
        if os.path.exists(os.path.join(o.out, name)):
            raise vt.Stop(f"{o.out} has a run already")
    if o.refs:
        shutil.copyfile(os.path.join(o.refs, "refs.json"), os.path.join(o.out, "refs.json"))
    version = re.search(r"versionCode=(\d+)", vt.adb("shell", f"dumpsys package {vt.APP}"))
    level, _ = vt.battery()
    if level is not None and level <= o.battery:
        raise vt.Stop(f"battery {level} %")
    print(f"build {version.group(1) if version else '?'}, battery {level} %", flush=True)
    vt.ready()
    # The headset's log is not cleared: its lines from before may be the only trace of a hang.
    since, clock = vt.adb("shell", "date '+%s %Y-%m-%d %H:%M:%S'", check=True).strip().split(" ", 1)
    signal.signal(signal.SIGTERM, interrupt)  # whoever ends it: the headset is put back
    watchers, t, ended = [], Run(o), "ended early"
    t.reader = Reader()
    try:
        for file, what in ANDROID_LOG.items():
            with open(os.path.join(o.out, file), "w") as f:
                watchers.append(subprocess.Popen(watch(what, since), stdout=f, stderr=subprocess.STDOUT))
        vt.start(o, ["--log", "load"])  # which programs are started
        t.run()
        ended = "whole"
    except (vt.Stop, vt.Failed) as e:
        ended = str(e)
    except KeyboardInterrupt:
        ended = "interrupted"
    finally:
        for kind in (signal.SIGTERM, signal.SIGINT):  # not in the middle of putting back
            signal.signal(kind, signal.SIG_IGN)
        t.stop = t.stop or "done"
        if t.watcher:
            t.watcher.join(60)
        exits = vt.adb("shell", f"dumpsys activity exit-info {vt.APP}")
        with open(t.path("exit-info.txt"), "w") as f:
            f.write(exits)
        android = android_end(exits, clock)
        if android:
            ended = f"{android} (what the run saw: {ended})"
        t.say(f"the end: {ended}")
        try:
            t.look(True)
        except (vt.Stop, OSError, ValueError):
            pass
        t.link.close()
        for w, file in zip(watchers, ANDROID_LOG):
            whole(w, t.path(file))
            w.terminate()
        put_back(o, version.group(1) if version else None)
    return 0 if ended == "whole" else 1


def put_back(o, version):
    for file, at in (("memory.log", "root/private/var/idroid/memory.log"), ("android-exits.log", "android-exits.log")):
        with open(os.path.join(o.out, file), "wb") as f:
            f.write(vt.adb("exec-out", f"run-as {vt.APP} cat {vt.HOME}/{at}", binary=True, timeout=60))
    for again in (True, False):
        try:
            vt.end(o)
            break
        except (vt.Stop, vt.Failed) as e:
            if again:
                time.sleep(5)
                continue
            vt.display_off()
            print(f"NOT PUT BACK: {e}. Run: tools/vision_tour.py stop {o.out}", flush=True)
            return
    if o.put_back:
        print(vt.adb("install", "-r", "-d", o.put_back, timeout=300).strip().splitlines()[-1:], flush=True)
    now = re.search(r"versionCode=(\d+)", vt.adb("shell", f"dumpsys package {vt.APP}"))
    vt.display_off()  # up to five minutes
    level, _ = vt.battery()
    print(f"build {now.group(1) if now else '?'} is on it (before: {version}), battery {level} %, display off", flush=True)


# ---- the reader ----

def records(file):
    try:
        with open(file) as f:
            return [json.loads(row) for row in f if row.strip()]
    except FileNotFoundError:
        return []


def pick(samples, *path):
    out = []
    for s in samples:
        for key in path:
            s = s.get(key) if isinstance(s, dict) else None
        if s is not None:
            out.append(s)
    return out


def table(samples, minutes=5):
    """Rows of text, one for each `minutes`."""
    head = ["min", "free least", "swap", "GPU mem", "progs", "in mem", "host thr",
            "backb. MB", "thr", "sock", "wakeb. MB", "thr", "sock", "pict/s", "GPU ms/s", "longest", "ends", "starts", "bat", "C"]
    rows = [head]
    last = max((s["t"] for s in samples), default=0)
    for k in range(int(last // (minutes * 60)) + 1):
        part = [s for s in samples if k * minutes * 60 <= s["t"] < (k + 1) * minutes * 60]
        if not part:
            continue

        def end(*path):
            v = pick(part, *path)
            return f"{v[-1]:g}" if v else "-"

        def middle(name):
            v = [x for one in pick(part, name) for x in one]
            return f"{statistics.median(v):.0f}" if v else "-"
        least, longest = pick(part, "available_mb"), pick(part, "longest_ms")
        rows.append([f"{k * minutes}", f"{min(least)}" if least else "-", end("swap_mb"), end("gpu_mb"),
                     end("processes"), end("resident_mb"), end("host_threads"),
                     *(end(name, what) for name in WATCHED for what in ("mb", "threads", "sockets")),
                     middle("pictures"), middle("gpu_ms"), f"{max(longest):.0f}" if longest else "-",
                     str(sum(len(b) for b in pick(part, "bad"))), str(sum(sum(b.values()) for b in pick(part, "started"))),
                     end("battery"), end("celsius")])
    wide = [max(len(r[i]) for r in rows) for i in range(len(head))]
    return ["  ".join(c.rjust(w) for c, w in zip(r, wide)) for r in rows]


def rounds(samples):
    """Rows of text, one for each round: the compositors' threads at its end and how many more than at its begin."""
    head = ["round", "min", "backb. thr", "more", "wakeb. thr", "more", "free least"]
    rows = [head]
    for k in sorted({s.get("round", 0) for s in samples} - {0}):
        part = [s for s in samples if s.get("round") == k]
        before = next((s for s in reversed(samples[:samples.index(part[0])]) if s.get("backboardd")), None) or part[0]
        row = [f"{k}", f"{part[0]['t'] / 60:.0f}-{part[-1]['t'] / 60:.0f}"]
        for name in WATCHED:
            last = next((s for s in reversed(part) if s.get(name)), {})
            now, then = (s.get(name, {}).get("threads") for s in (last, before))
            same = last.get("pids", {}).get(name) == before.get("pids", {}).get(name)
            row += [f"{now}" if now else "-", "-" if None in (now, then) else f"{now - then:+d}" if same else "new one"]
        least = pick(part, "available_mb")
        rows.append([*row, f"{min(least)}" if least else "-"])
    wide = [max(len(r[i]) for r in rows) for i in range(len(head))]
    return ["  ".join(c.rjust(w) for c, w in zip(r, wide)) for r in rows]


def again_and_again(samples, times=5, within=60):
    """{program: most starts in `within` seconds}, of those started at least `times` in that time."""
    starts = collections.defaultdict(list)
    for s in samples:
        for name, n in s.get("started", {}).items():
            starts[name].append((s["t"], n))
    out = {}
    for name, seen in starts.items():
        most = max(sum(n for t, n in seen if at <= t < at + within) for at, _ in seen)
        if most >= times:
            out[name] = most
    return out


def read(o):
    samples, events = records(os.path.join(o.out, "samples.jsonl")), records(os.path.join(o.out, "events.jsonl"))
    if not samples:
        raise vt.Stop(f"no samples in {o.out}")
    print("\n".join(table(samples)))
    print("\nMB; free: the least of the five minutes; threads, connections and sizes: at their end; "
          "pictures and GPU: the median second.\n")
    print("\n".join(rounds(samples)) + "\n")
    ends = collections.Counter()
    for s in samples:
        for row in s.get("bad", []):
            m = re.search(r"\((/[^() ]+)|(/\S+?)[ ,:]", row)
            ends[os.path.basename((m.group(1) or m.group(2)) if m else row[:60])] += 1
    print("ended badly: " + (", ".join(f"{n} x{c}" for n, c in ends.most_common()) or "nothing"))
    often = again_and_again(samples)
    print("started again and again: " + (", ".join(f"{os.path.basename(n)} ({c} in a minute)"
                                                    for n, c in sorted(often.items(), key=lambda i: -i[1])) or "nothing"))
    asked = [e["question"] for e in events if "question" in e]
    print(f"system questions: {len(asked)}" + "".join(f"\n  {q}" for q in asked))
    for e in events:
        if re.search(r"failed|started again|no process|ended|the end|no sample", e["event"]):
            print(f"  {e['t'] / 60:5.1f} min  {e['phase']}: {e['event']}")
    for file, what in (("android.log", r"lowmemorykiller.*[Kk]ill|am_kill|am_proc_died|am_crash|Adreno|gpu fault"),
                       ("kernel.log", r"kgsl|oom|lowmemory|Killed process|not permitted|denied")):
        try:
            with open(os.path.join(o.out, file), errors="replace") as f:
                rows = [row.strip() for row in f if re.search(what, row)]
        except FileNotFoundError:
            continue
        print(f"{file}: {len(rows)} lines of note" + "".join("\n  " + r[:180] for r in rows[:15]))
    return 0


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("command", choices=("run", "read"))
    p.add_argument("out")
    p.add_argument("--refs")
    p.add_argument("--max-threads", type=int, default=400, help="of backboardd or wakeboardd")
    p.add_argument("--plan", help="places, as tools/vision_tour.py takes them")
    p.add_argument("--minutes", type=float, default=45)
    p.add_argument("--battery", type=int, default=20, help="percent; the run ends there")
    p.add_argument("--min-free", type=int, default=1300, help="MB")
    p.add_argument("--put-back", metavar="APK", help="installed at the end, over whatever build ran")
    p.add_argument("--boot-wait", type=float, default=300)
    o = p.parse_args()
    if o.put_back and not os.path.isfile(o.put_back):
        p.error(f"no file {o.put_back}")
    try:
        return run(o) if o.command == "run" else read(o)
    except (vt.Stop, vt.Failed) as e:
        print(f"STOPPED: {e}", flush=True)
        return 1


if __name__ == "__main__":
    sys.exit(main())
