#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

"""Pision: opens visionOS's apps one after the other on the headset and writes down what happens.

  tools/vision_tour.py start OUT            # Pision, visionOS, the panel link; waits for the Home View
  tools/vision_tour.py map OUT              # pictures of the Home View's pages and of the More Apps folder
  tools/vision_tour.py tour OUT [APP...]    # each app: open, picture, its steps, picture, Home, close
  tools/vision_tour.py do OUT STEP...       # single steps, for a look by hand
  tools/vision_tour.py report OUT           # the table of what is in OUT, again
  tools/vision_tour.py stop OUT             # Home, the app ended, its files as they were
  tools/vision_tour.py off                  # the end of a turn: the display off, and whether the headset charges

OUT gets the pictures (Apple's interface: never into git), the logs' parts and result.json. An app that is
in result.json already is skipped, so `tour` goes on where it ended; name it to have it again.

Steps, each one argument: "shot NAME", "scroll [up|down]", "pinch X Y", "look X Y", "drag X1 Y1 X2 Y2",
"type TEXT", "press cmd+l", "unplug", "head PITCH [YAW]" (degrees; down and right are negative), "wait S",
"home", "icon APP", "kill APP". X and Y are 0..1 across the panel. type and press plug a keyboard in; it stays
until "unplug" or the end of the app.

A plan (--plan FILE, JSON: {"Notes": ["pinch 0.7 0.3", ...]}) gives an app its own steps in place of the
usual ones. It stops by itself when the headset has less than --min-free MB of memory to give, when the
battery is low or hot, and when visionOS has gone. A failure in one app does not end the tour.

The headset is ANDROID_SERIAL's, through `adb`. Where that is an address (Wi-Fi), a lost connection is made again. The headset must be free: this ends Pision and starts it.
"""
import argparse
import json
import math
import os
import re
import shlex
import socket
import struct
import subprocess
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import panel  # noqa: E402  (the panel link's client, beside this file)

APP = os.environ.get("IDROID_APP_ID", "dev.pision.panel")
HOME = "files/vision"
DEVICE_PORT, LOCAL_PORT = 27042, int(os.environ.get("VISION_TOUR_PORT", "27142"))
ARGS, GPU_ARGS = HOME + "/ikernel.args", HOME + "/gpu-host.args"
# Pision, and visionOS counts the headset as worn, whatever PICO says: without a wearer it shows no Home View.
OPEN = f"am start -n {APP}/dev.pision.app.XrActivity --es worn yes"
SAVED = ".before-tour"

# The Home View's places: rows of four, five and four, seen from the head at rest.
ROWS = [(0.443, (0.379, 0.4595, 0.540, 0.6205)),
        (0.567, (0.339, 0.4195, 0.500, 0.5805, 0.661)),
        (0.690, (0.379, 0.4595, 0.540, 0.6205))]
PLACES = [(x, y) for y, xs in ROWS for x in xs]
MORE_APPS = ("page1", 12)
NEXT_PAGE, PAGE_BEFORE = (0.65, 0.505, 0.30, 0.505, 0.4), (0.35, 0.505, 0.70, 0.505, 0.4)  # between two rows

FOLDER_NEXT = (0.50, 0.444, 0.25, 0.444, 0.4)  # inside the folder: beside its icons nothing moves

# Name: (where, its place there, the program's name), as visionOS 27.3 puts them on a fresh Data volume.
# Another order goes in the plan: {"places": {"Files": ["page2", 1]}}; a place can be [x, y] too.
APPS = {
    "TV": ("page1", 0, "AppleTV"), "Music": ("page1", 1, "Music"), "Mindfulness": ("page1", 2, "Mindfulness"),
    "Widgets": ("page1", 3, "RealityWidgets"), "Siri": ("page1", 4, "SiriApp"), "Safari": ("page1", 5, "MobileSafari"),
    "Photos": ("page1", 6, "Photos"), "Spatial Gallery": ("page1", 7, "SpatialGallery"),
    "App Store": ("page1", 8, "AppStore"), "Mail": ("page1", 9, "MobileMail"), "Messages": ("page1", 10, "MobileSMS"),
    "Notes": ("page1", 11, "MobileNotes"),
    "Settings": ("page2", 0, "Preferences"), "Freeform": ("page2", 1, "Freeform"),
    "Files": ("page2", 2, "Files"), "Passwords": ("page2", 3, "Passwords"), "Tips": ("page2", 4, "Tips"),
    "Playground": ("page2", 5, "Image Playgroun"),
    "Books": ("folder", 1, "Books"), "Calendar": ("folder", 2, "MobileCal"), "Clock": ("folder", 5, "MobileTimer"),
    "Home": ("folder", 6, "Home"), "Maps": ("folder", 7, "Maps"), "News": ("folder", 10, "News"),
    "Podcasts": ("folder", 11, "Podcasts"), "Reminders": ("folder2", 1, "Reminders"),
    "Shortcuts": ("folder2", 2, "Shortcuts"), "Stocks": ("folder2", 5, "Stocks"),
    "Voice Memos": ("folder2", 6, "VoiceMemos"),
}
USUAL = ["scroll up", "shot scrolled"]

GRID_W, GRID_H = 128, 72  # the points of a picture that are compared
# What ikernel's log says of a process that did not end well.
BAD = re.compile(r"ends on signal|crashed on signal|abort_with_payload|ended without notice|jetsam: pid|"
                 r"guest (?:breakpoint|fault|crash|abort)|: signal \d+ code")
GPU = re.compile(r"the GPU: (\d+) (.+?): (\d+) command buffers in ([\d.]+) s, ([\d.]+) ms of the GPU's time")
REFUSED = re.compile(r"pipeline refused: client \d+ (.+?), (?:object \S+, )?(\w+) pipeline (.+?): status")
# The programs whose end means that the whole picture went.
SHELL = ("backboardd", "wakeboardd", "SurfBoard", "RealityLauncher")


class Stop(Exception):
    """The tour cannot go on."""


class Failed(Exception):
    """This app cannot go on."""


# ---- the headset ----

LOST = re.compile(rb"^(adb: |error: )*(device '\S+' not found|device offline|no devices/emulators found)", re.M)
WIRES = {}  # what `adb forward` and `adb reverse` were asked for: they end with the connection


def wires():
    """The forwards again, after a connection over Wi-Fi was lost; those that are there are not changed."""
    for words in list(WIRES.values()):
        subprocess.run(["adb", *words], capture_output=True, timeout=10)


def connect():
    """The headset again, where ANDROID_SERIAL is an address. A lost connection says nothing of visionOS."""
    serial = os.environ.get("ANDROID_SERIAL", "")
    if ":" not in serial:
        return False
    try:
        said = subprocess.run(["adb", "connect", serial], capture_output=True, timeout=10).stdout
        if b"connected to" not in said:
            return False
        wires()
    except subprocess.TimeoutExpired:
        return False
    return True


def adb(*words, check=False, binary=False, timeout=30):
    if words[0] in ("forward", "reverse"):
        if words[1] == "--remove":
            WIRES.pop((words[0], words[2]), None)
        else:
            WIRES[words[0], words[1]] = words
    for again in range(4):
        try:
            r = subprocess.run(["adb", *words], capture_output=True, timeout=timeout)
        except subprocess.TimeoutExpired:
            if check:
                raise Stop(f"adb {words[0]} does not answer")
            return b"" if binary else ""
        # Only what never reached the headset is asked again: another end could be the command's own.
        if not r.returncode or again == 3 or not LOST.search(r.stderr):
            break
        if not connect():
            if ":" not in os.environ.get("ANDROID_SERIAL", ""):
                break
            time.sleep(3)
    if check and r.returncode:
        raise Stop(f"adb {' '.join(words)[:80]}: {(r.stderr or r.stdout).decode(errors='replace').strip()[:200]}")
    return r.stdout if binary else r.stdout.decode(errors="replace").replace("\r\n", "\n")


def as_app(script, **options):
    """A line for the shell, run as the app in its data directory."""
    return adb("shell", f"run-as {APP} sh -c {shlex.quote(script)}", **options)


def free_mb():
    m = re.search(r"MemAvailable:\s+(\d+) kB", adb("shell", "cat /proc/meminfo"))
    return int(m.group(1)) // 1024 if m else None


def battery():
    text = adb("shell", "dumpsys battery")
    def number(name):
        m = re.search(rf"^\s*{name}: (\d+)", text, re.M)
        return int(m.group(1)) if m else None
    return number("level"), number("temperature")


TRACKING_ENDS, WOKEN = "close 6dof by sleep done", "PowerManagerService: Waking up from"


def display_off(wait=240, say=print):
    """The display asleep, once, and whether the battery then charges: True, False, or None where no line says it.

    PICO's tracking goes on for up to three minutes after the display went to sleep (measured: 178 s) and draws
    more than the cable gives. Every wake begins that time anew, so nothing is woken to look. Only if the
    tracking does not end in `wait` seconds is the display woken and put to sleep one more time."""
    for again in (False, True):
        since = int(adb("shell", "date +%s", check=True).strip())
        if "mWakefulness=Asleep" in adb("shell", "dumpsys power"):
            since -= 900  # asleep already: its tracking may have ended before
        begun = time.monotonic()
        adb("shell", "input keyevent KEYCODE_SLEEP", check=True)
        ended = charge = None
        # healthd writes about once a minute: the line that counts is the first one after the tracking's end
        while time.monotonic() - begun < wait + (75 if ended else 0):
            time.sleep(5)
            ended = charge = None
            for row in adb("shell", f"logcat -d -b all -v epoch -T {since}.000 2>/dev/null | "
                                    f"grep -aE '{TRACKING_ENDS}|{WOKEN}|battery l='").splitlines():
                at = re.match(r"\s*(\d+\.\d+)", row)
                if WOKEN in row:
                    ended = charge = None
                elif at and TRACKING_ENDS in row:
                    ended = float(at[1])
                elif ended:
                    charge = re.search(r"l=(\d+) .*\bc=(-?\d+)", row) or charge
            if charge:
                good = int(charge[2]) > 0
                say(f"the display is off and the tracking has ended; battery {charge[1]} %, c={charge[2]}: "
                    f"{'it charges' if good else 'IT DOES NOT CHARGE'}")
                return good
        if ended:
            say("the display is off and the tracking has ended; healthd wrote nothing of the battery since")
            return None
        say(f"PICO's tracking did not end within {wait} s" + ("" if again else ": the display on and off once more"))
        if not again:
            adb("shell", "input keyevent KEYCODE_WAKEUP")
            time.sleep(4)
    return None


def processes():
    """{pid: name} of the app's user, visionOS's programs among them."""
    uid = as_app("id -u").strip()
    out = {}
    for line in adb("shell", "ps -A -o PID,UID,CMD").splitlines()[1:]:
        parts = line.split(None, 2)
        if len(parts) == 3 and parts[1] == uid:
            out[int(parts[0])] = parts[2].strip()
    return out


class Log:
    """A log in the app's directory, read from where the last look ended."""

    def __init__(self, name):
        self.path, self.at = f"{HOME}/{name}", 0
        self.at = self.size()

    def size(self):
        text = as_app(f"wc -c < {self.path}").strip()
        return int(text) if text.isdigit() else 0

    def more(self):
        size = self.size()
        if size < self.at:  # begun again
            self.at = 0
        if size == self.at:
            return ""
        data = adb("exec-out", f"run-as {APP} sh -c {shlex.quote(f'tail -c +{self.at + 1} {self.path}')}",
                   binary=True, timeout=60)
        cut = data.rfind(b"\n") + 1
        self.at += cut
        return data[:cut].decode(errors="replace")


# ---- the picture ----

def sample(frame):
    """The colours of GRID_W x GRID_H points of a picture, as three rows of bytes."""
    w, h, _, px = frame
    out = [bytearray(), bytearray(), bytearray()]
    columns = [int((i + 0.5) * w / GRID_W) * 4 for i in range(GRID_W)]
    for j in range(GRID_H):
        start = int((j + 0.5) * h / GRID_H) * w * 4
        row = px[start:start + w * 4]
        for c in range(3):
            out[c] += bytes(row[x + c] for x in columns)
    return tuple(bytes(c) for c in out)


def different(a, b, by=28):
    """The part of the points whose colour is another one."""
    n = sum(1 for p in zip(*a, *b) if abs(p[0] - p[3]) > by or abs(p[1] - p[4]) > by or abs(p[2] - p[5]) > by)
    return n / (GRID_W * GRID_H)


def lit(s, over=12):  # a dark window is no more than 40
    return sum(1 for p in zip(*s) if max(p) > over) / (GRID_W * GRID_H)


def shows(s, reference, by=48):
    """Whether what is lit in the reference is there in the picture (icons under a look are a bit brighter)."""
    points = [i for i, p in enumerate(zip(*reference)) if max(p) > 60]
    if not points:
        return False
    same = sum(1 for i in points if all(abs(s[c][i] - reference[c][i]) <= by for c in range(3)))
    return same / len(points) > 0.75


class Watch(panel.Frames):
    """The panel's frames; keeps when the picture changed, as samples."""

    def __init__(self, sock):
        super().__init__(sock)
        self.history = []  # (time, sample), one for each picture that is another one
        self.record = False

    def run(self):
        threading.Thread(target=self.look, daemon=True).start()
        super().run()

    def look(self):
        seen = 0
        while not self.closed:
            with self.cond:
                self.cond.wait_for(lambda: self.count != seen or self.closed, 1)
                frame, at, seen = self.last, self.at, self.count
            if frame is None or not self.record:
                continue
            s = sample(frame)
            if not self.history or different(self.history[-1][1], s) > 0.004:
                self.history.append((at, s))
            time.sleep(0.05)


class Link:
    """The panel link, made again when it ends."""

    def __init__(self):
        self.sock = self.frames = None
        self.plugged = False

    def open(self, tries=5):
        for i in range(tries):
            try:
                s = socket.create_connection(("127.0.0.1", LOCAL_PORT), timeout=5)
                s.settimeout(None)
                s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                w = Watch(s)
                w.start()
                with w.cond:  # adb takes the connection even when nobody is behind it
                    if w.cond.wait_for(lambda: w.last is not None or w.closed, 8) and not w.closed:
                        self.sock, self.frames, self.plugged = s, w, False
                        return self
                s.close()
            except OSError:
                pass
            wires()
            time.sleep(2)
        raise Stop("the panel link does not answer")

    def live(self):
        if self.sock is None or self.frames.closed:
            self.open()
        return self.frames

    def send(self, *records):
        self.live()
        try:
            for r in records:
                self.sock.sendall(r)
        except OSError as e:
            raise Failed(f"the panel link ended: {e}")

    def now(self):
        f = self.live()
        with f.cond:
            return f.last

    def close(self):
        if self.sock:
            self.sock.close()
        self.sock = None


def head_pose(pitch, yaw):
    """An 'IXHP' record: the head at the origin, turned `yaw` degrees left and then `pitch` up."""
    p, y = math.radians(pitch) / 2, math.radians(yaw) / 2
    q = (math.sin(p) * math.cos(y), math.cos(p) * math.sin(y), -math.sin(p) * math.sin(y), math.cos(p) * math.cos(y))
    return struct.pack("<2IQ13f", panel.HEAD_POSE, 4, 0, 0, 0, 0, *q, *(0.0,) * 6)


class Tour:
    def __init__(self, options):
        self.o, self.out = options, options.out
        os.makedirs(self.out, exist_ok=True)
        self.link, self.stop = Link(), None
        self.plan = json.load(open(options.plan)) if options.plan else {}
        self.places = {**self.load("places.json", {}), **self.plan.get("places", {})}
        self.refs = {k: tuple(bytes.fromhex(c) for c in v) for k, v in self.load("refs.json", {}).items()}
        self.results = self.load("result.json", {})
        self.killed = set()
        self.prefix = "do"

    # -- files --

    def path(self, name):
        return os.path.join(self.out, name)

    def load(self, name, other):
        try:
            with open(self.path(name)) as f:
                return json.load(f)
        except FileNotFoundError:
            return other

    def store(self, name, value):
        with open(self.path(name) + ".new", "w") as f:
            json.dump(value, f, indent=1)
        os.replace(self.path(name) + ".new", self.path(name))

    # -- when to end --

    def guard(self):
        """Watches the headset beside the tour; what it finds ends the tour at the next step."""
        low = 0
        n = 0
        while self.stop is None:
            free = free_mb()
            if free is not None:
                self.least = min(self.least, free)
                if free < self.o.min_free:
                    self.stop = f"only {free} MB of memory left"
            if n % 10 == 0:
                level, warm = battery()
                if level is not None and level < 25 or warm is not None and warm > 440:
                    low += 1
                    if low > 1:
                        self.stop = f"battery {level} %, {(warm or 0) / 10} C"
            n += 1
            time.sleep(self.o.guard_every)

    def check(self):
        if self.stop:
            raise Stop(self.stop)

    def rest(self, seconds):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            self.check()
            time.sleep(min(0.25, max(0, end - time.monotonic())))

    # -- input --

    def play(self, what, *numbers):
        """A look, a pinch or a drag, played on the headset (panel.Hands)."""
        hands = panel.Hands()
        getattr(hands, what)(*numbers)
        adb("get-state")  # makes a lost connection again
        self.link.live()
        try:
            hands.play(panel.behind(LOCAL_PORT), self.link.send)
        except panel.NotPlayed as e:
            raise Failed(f"the {what} does not count: {e}")

    def pinch(self, x, y):
        self.play("pinch", x, y)

    def drag(self, *numbers):
        self.play("drag", *numbers)

    def home_key(self):
        self.link.send(struct.pack("<5I", panel.KEY, 0x0C, 0x40, 1, 0))
        time.sleep(0.08)
        self.link.send(struct.pack("<5I", panel.KEY, 0x0C, 0x40, 0, 0))

    def keys(self, chords, text):
        if not chords or None in chords:
            raise Failed(f"{text!r} is not on a US keyboard")
        self.link.live()
        if not self.link.plugged:
            self.link.send(panel.keyboard_device())
            self.link.plugged = True
            self.rest(2)
        for usages in chords:
            for record in panel.key_records(usages):
                self.link.send(record)
                time.sleep(0.03)
            time.sleep(0.1)

    def unplug(self):
        if self.link.plugged:
            self.link.send(struct.pack("<5I40s128s", panel.KEYBOARD, 7, 0, 0, 0, b"", b""))
            self.link.plugged = False

    # -- the picture --

    def settle(self, quiet=1.5, limit=8.0):
        """The newest picture once it has been still for a while, or at the limit."""
        start = still = time.monotonic()
        last = sample(self.link.now())
        while time.monotonic() - still < quiet and time.monotonic() - start < limit:
            self.rest(0.25)
            s = sample(self.link.now())
            if different(last, s) > 0.004:
                last, still = s, time.monotonic()
        return self.link.now()

    def shot(self, name):
        frame = self.settle()
        file = f"{self.prefix}-{re.sub('[^A-Za-z0-9]+', '-', name)}.png"
        panel.write_png(self.path(file), frame[0], frame[1], frame[3])
        print(f"    {file}", flush=True)
        return frame

    def where(self):
        """The part of the Home View that shows, or None."""
        s = sample(self.link.now())
        return next((name for name, r in self.refs.items() if shows(s, r)), None)

    def go_home(self, page=None):
        """The Home View, at a page or the open folder. Home closes the Home View too, so look first."""
        for _ in range(5):
            self.check()
            at = self.until(self.where, 1.5)  # a page on its way is none yet
            if at is None:
                self.home_key()
                self.until(lambda: self.where(), 5)
                self.settle(0.8, 4)
                continue
            if page is None or at == page:
                return at
            if at == "folder" and page == "folder2":
                self.drag(*FOLDER_NEXT)
            elif at.startswith("folder"):  # Home closes the folder; it opens at its first page
                self.home_key()
            elif page.startswith("folder") and at == "page1":
                self.pinch(*PLACES[MORE_APPS[1]])
            elif at == "page1":
                self.drag(*NEXT_PAGE)
            else:
                self.drag(*PAGE_BEFORE)
            self.until(lambda: self.where() not in (None, at), 4)
            self.settle(0.5, 3)
        raise Failed(f"the Home View did not come to {page or 'the front'}")

    def until(self, test, seconds):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            self.check()
            value = test()
            if value:
                return value
            time.sleep(0.3)
        return None

    # -- the apps --

    def place(self, app):
        where, at, _ = APPS[app]
        where, at = self.places.get(app, (where, at))
        if at is None:
            raise Failed("its place is not known: map, then places in the plan")
        return where, tuple(at) if isinstance(at, (list, tuple)) else PLACES[at]

    def pids(self, app, running=None):
        name = APPS[app][2][:15]
        return [p for p, n in (running or processes()).items() if n == name]

    def kill(self, app):
        """Ends the app, so that it neither keeps its memory nor opens at visionOS's next start."""
        for pid in self.pids(app):
            self.killed.add(pid)
            as_app(f"kill -9 {pid}")

    def step(self, text):
        self.check()
        word, _, rest = text.partition(" ")
        numbers = [float(n) for n in rest.split()] if word in ("pinch", "look", "drag", "head", "wait") else []
        if word == "shot":
            self.shot(rest or "shot")
        elif word == "scroll":
            y1, y2 = (0.62, 0.40) if rest != "down" else (0.40, 0.62)
            self.drag(0.5, y1, 0.5, y2)
        elif word == "pinch":
            self.pinch(*numbers)
        elif word == "look":
            self.play("look", *numbers, 1.0)
        elif word == "drag":
            self.drag(*numbers)
        elif word == "type":
            self.keys(panel.characters(rest.replace("\\n", "\n")), rest)
        elif word == "press":
            self.keys([panel.chord(rest)], rest)
        elif word == "unplug":
            self.unplug()
        elif word == "head":
            self.link.send(head_pose(numbers[0], numbers[1] if len(numbers) > 1 else 0))
        elif word == "wait":
            self.rest(numbers[0])
        elif word == "home":
            self.go_home()
        elif word == "icon":
            where, at = self.place(rest)
            self.go_home(where)
            self.pinch(*at)
        elif word == "kill":
            self.kill(rest)
        else:
            raise Failed(f"no such step: {text}")

    def app(self, app):
        """One app from the Home View and back."""
        r = {"app": app, "opened": False, "notes": []}
        self.prefix = re.sub("[^A-Za-z0-9]+", "-", app)
        kernel, host = Log("ikernel.log"), Log("gpu-host.log")
        before = processes()
        self.least = free_mb() or 1 << 20
        r["free_before_mb"] = self.least
        begun = time.monotonic()
        try:
            where, at = self.place(app)
            self.go_home(where)
            watch = self.link.live()
            watch.history, watch.record = [], True
            home = sample(self.link.now())
            begun, t0 = time.monotonic(), time.time()
            self.pinch(*at)
            tapped = time.time()
            r["process"] = bool(self.until(lambda: self.pids(app), 12))

            def picture():
                s = sample(self.link.now())
                return self.where() is None and lit(s) > 0.008 and different(s, home) > 0.02
            r["opened"] = bool(self.until(picture, self.o.open_wait))
            if r["opened"]:
                self.settle(3.0, 15)
                changes = [(t, s) for t, s in watch.history if t >= t0]
                first = next((t for t, s in changes if not shows(s, self.refs[where]) and lit(s) > 0.008
                              and different(s, home) > 0.02), None)
                r["first_picture_s"] = round(first - tapped, 1) if first else None
                r["settled_s"] = round(changes[-1][0] - tapped, 1) if changes else None
            watch.record = False
            self.shot("1-open")
            if r["opened"]:
                for text in self.plan.get(app, USUAL):
                    try:
                        self.step(text)
                    except (Failed, ValueError, TypeError, IndexError) as e:
                        r["notes"].append(f"{text}: {e}")
        except Failed as e:
            r["notes"].append(str(e))
        except (OSError, EOFError) as e:
            r["notes"].append(f"{type(e).__name__}: {e}")
        finally:
            r["alive"] = bool(self.pids(app))
            r["seconds"] = round(time.monotonic() - begun, 1)
            if self.link.frames:
                self.link.frames.record = False
            self.evidence(r, app, before, kernel, host)
            if self.stop:
                r["notes"].append(f"the tour stopped here: {self.stop}")
            self.results[app] = r
            self.store("result.json", self.results)
            if self.stop:  # give its memory back at once
                self.kill(app)
        self.leave(app, r)
        self.store("result.json", self.results)
        return r

    def leave(self, app, r):
        try:
            self.unplug()
            self.link.send(head_pose(0, 0))
            self.go_home("page1")
            r["home"] = True
        except Failed as e:
            r["home"] = False
            r["notes"].append(f"after it: {e}")
        self.kill(app)
        if not r["home"]:
            try:  # with the app gone it may come
                self.rest(3)
                self.go_home("page1")
            except Failed:
                raise Stop(f"no Home View after {app}")

    def evidence(self, r, app, before, kernel, host):
        """What the logs and the process list say of the time since."""
        try:
            after = processes()
            text, gpu = kernel.more(), host.more()
        except Stop as e:
            r["notes"].append(f"no logs: {e}")
            return
        for name, part in (("ikernel", text), ("gpu-host", gpu)):
            with open(self.path(f"{self.prefix}.{name}.log"), "w") as f:
                f.write(part)
        bad = {}
        for line in text.splitlines():
            if BAD.search(line):
                m = re.search(r"\(?(/[^()]*?)(?: pid \d+|, host \d+|\))", line)
                pid = re.search(r"host (\d+)", line)
                if pid and int(pid.group(1)) in self.killed:
                    continue
                name = os.path.basename(m.group(1)) if m else line[:80]
                bad[name] = bad.get(name, 0) + 1
        r["ended_badly"] = bad
        names = {n: p for p, n in before.items()}
        now = {n: p for p, n in after.items()}
        r["shell_restarted"] = [n for n in SHELL if n in names and now.get(n) != names[n]]
        refused = {}
        for client, kind, name in REFUSED.findall(gpu):
            key = f"{client}: {kind} {name}"
            refused[key] = refused.get(key, 0) + 1
        r["refused"] = refused
        use = {}
        for pid, name, _, seconds, ms in GPU.findall(gpu):
            u = use.setdefault(name, [0.0, 0.0])
            u[0] += float(ms)
            u[1] += float(seconds)
        # The compositor's is the time over its own busy seconds: 1000 ms in a second is all there is.
        r["gpu_ms_per_s"] = {n: round(ms / s) for n, (ms, s) in use.items() if s > 0 and ms > 1}
        r["least_free_mb"] = self.least
        if not self.link.frames or self.link.frames.closed:
            r["notes"].append("the panel link ended")

    # -- the commands --

    def begin(self):
        self.least = free_mb() or 1 << 20
        threading.Thread(target=self.guard, daemon=True).start()
        self.link.open()
        if not self.refs:
            raise Stop("no pictures of the Home View to compare with: map first")

    def tour(self, apps):
        self.begin()
        names = apps or [a for a in APPS if a not in self.results]
        for i, app in enumerate(names, 1):
            if app not in APPS:
                raise Stop(f"no app {app}; there are: {', '.join(APPS)}")
            self.check()
            print(f"[{i}/{len(names)}] {app}", flush=True)
            r = self.app(app)
            print("    " + line(r), flush=True)

    def map(self):
        self.least = free_mb() or 1 << 20
        threading.Thread(target=self.guard, daemon=True).start()
        self.link.open()
        self.map_pages()

    def map_pages(self):
        """Beside two eyes' pictures the second page lights no more than 0.0097 of the points, and nothing 0.0007."""
        self.prefix = "map"
        self.until(lambda: lit(sample(self.link.now())) > 0.008, 60)  # home-ready can be a black picture
        for name in ("page1", "page2", "folder", "folder2"):
            if name == "page2":
                self.drag(*NEXT_PAGE)
            elif name == "folder":
                self.drag(*PAGE_BEFORE)
                self.settle()
                self.pinch(*PLACES[MORE_APPS[1]])
                self.until(lambda: not shows(sample(self.link.now()), self.refs["page1"]), 5)  # it may open late
            elif name == "folder2":
                self.drag(*FOLDER_NEXT)
            s = sample(self.shot(name))
            if lit(s) < 0.004 or any(shows(s, r) for n, r in self.refs.items() if n != name):
                raise Stop(f"{name} does not look like a page of its own: look at map-{name}.png")
            self.refs[name] = s
            self.store("refs.json", {k: [c.hex() for c in v] for k, v in self.refs.items()})
        self.go_home("page1")


# ---- the app around it ----

def ready():
    """Whether a start may begin: raises Stop, with nothing changed, if not."""
    if as_app(f"ls {ARGS}{SAVED} {GPU_ARGS}{SAVED} 2>/dev/null").strip():
        raise Stop("a tour was not ended: stop first")


def start(o, kernel_args=()):
    """Pision with visionOS, and the panel link on TCP for this start only."""
    ready()
    adb("shell", f"am force-stop {APP}", check=True)
    until_gone()
    # What is there is kept beside itself; an empty copy says there was none.
    for file, more in ((ARGS, "\\n".join(["--panel-port", str(DEVICE_PORT), *kernel_args])), (GPU_ARGS, "-v")):  # -v: the GPU's time, each second
        as_app(f"if [ -e {file} ]; then cp -p {file} {file}{SAVED}; else : > {file}{SAVED}; fi; "
               f"printf '%b\\n' '{more}' >> {file}", check=True)
    adb("forward", f"tcp:{LOCAL_PORT}", f"tcp:{DEVICE_PORT}", check=True)
    begun = time.monotonic()
    as_app(f"rm -f {HOME}/root/private/var/idroid/home-ready")
    # With nobody wearing it, PICO OS puts its own page in front, but does not end the app: visionOS and the panel link go on.
    adb("shell", "input keyevent KEYCODE_WAKEUP")
    adb("shell", OPEN, check=True)
    while time.monotonic() - begun < o.boot_wait:
        time.sleep(2)
        if as_app(f"ls {HOME}/root/private/var/idroid/home-ready 2>/dev/null").strip():
            print(f"visionOS's first picture after {time.monotonic() - begun:.0f} s")
            return
    raise Stop(f"no picture of visionOS in {o.boot_wait} s")


def until_gone(seconds=20):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        left = [n for n in processes().values() if n in SHELL or n.startswith("gpu-host") or n == "launchd"]
        if not left:
            return
        time.sleep(0.5)
    raise Stop(f"still there: {', '.join(left)}")


def end(o):
    """Ends visionOS and the app, and puts the app's two files back."""
    try:
        t = Tour(o)
        t.link.open(1)
        t.least = 0
        if t.refs:
            t.go_home("page1")
        for app in APPS:
            t.kill(app)
        time.sleep(2)
    except (Stop, Failed) as e:
        print(f"without a last Home: {e}")
    adb("shell", f"am force-stop {APP}", check=True)
    until_gone()
    for file in (ARGS, GPU_ARGS):
        as_app(f"if [ -s {file}{SAVED} ]; then mv {file}{SAVED} {file}; elif [ -e {file}{SAVED} ]; then rm {file} {file}{SAVED}; fi",
               check=True)
    adb("forward", "--remove", f"tcp:{LOCAL_PORT}")
    left = as_app(f"ls {ARGS}{SAVED} {GPU_ARGS}{SAVED} 2>/dev/null").strip()
    print(f"ended; {'left behind: ' + left if left else 'its files are as they were'}")


def line(r):
    if not r["opened"]:
        state = "did not open" + ("" if r.get("process") else ", no process")
    else:
        state = f"open, picture {r.get('first_picture_s')} s, still {r.get('settled_s')} s"
        if not r.get("alive"):
            state += ", GONE at the end"
    gpu = max(r.get("gpu_ms_per_s", {}).items(), key=lambda i: i[1], default=("-", 0))
    return "; ".join(filter(None, [
        state, f"GPU {gpu[1]} ms/s {gpu[0]}", f"least free {r.get('least_free_mb')} MB",
        "ended badly: " + ", ".join(f"{n} x{c}" for n, c in r["ended_badly"].items()) if r.get("ended_badly") else "",
        "restarted: " + ", ".join(r["shell_restarted"]) if r.get("shell_restarted") else "",
        f"refused pipelines: {len(r['refused'])}" if r.get("refused") else "", *r["notes"]]))


def report(o):
    results = Tour(o).results
    for name, r in results.items():
        print(f"{name}: {line(r)}")
        for p, n in r.get("refused", {}).items():
            print(f"    refused {p} x{n}")
    print(f"{sum(r['opened'] for r in results.values())} of {len(results)} opened")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("command", choices=("start", "map", "tour", "do", "report", "stop", "off"))
    p.add_argument("out", nargs="?")
    p.add_argument("rest", nargs="*")
    p.add_argument("--plan")
    p.add_argument("--min-free", type=int, default=2048, help="MB")
    p.add_argument("--open-wait", type=float, default=25)
    p.add_argument("--boot-wait", type=float, default=300)
    p.add_argument("--guard-every", type=float, default=3)
    # Apps and steps may stand after the options. parse_args() of older Pythons (3.9, Ubuntu's 3.12.3) refuses them there.
    o = p.parse_intermixed_args()
    t = None
    try:
        if o.command == "off":
            return 0 if display_off() else 1
        if o.out is None:
            p.error("OUT is missing")
        if o.command == "start":
            start(o)
        elif o.command == "stop":
            end(o)
        elif o.command == "report":
            report(o)
        else:
            t = Tour(o)
            if o.command == "map":
                t.map()
            elif o.command == "tour":
                t.tour(o.rest)
            else:
                t.begin()
                for text in o.rest:
                    t.step(text)
    except (Stop, Failed) as e:
        print(f"STOPPED: {e}", flush=True)
        return 1
    finally:
        if t:
            t.stop = t.stop or "done"
            t.link.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
