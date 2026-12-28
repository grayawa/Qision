#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""scripts/check-release.sh after: a package for others has what visionOS needs, and nothing of another system's.

The packages here are made up: files with one word in them, and an aapt2 that says what a manifest of ours would.
"""
import concurrent.futures
import os
import pathlib
import re
import subprocess
import tempfile
import zipfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
CHECK = ROOT / "scripts/check-release.sh"
LISTS = [m.splitlines() for m in re.findall(r"<<'PARTS'\n(.*?)\nPARTS\n", CHECK.read_text(encoding="utf-8"), re.S)]
NEEDED, NOTICES = LISTS
USED = ("android.permission.INTERNET", "android.permission.FOREGROUND_SERVICE", "android.permission.POST_NOTIFICATIONS",
        "org.khronos.openxr.permission.OPENXR", "com.picovr.permission.EYE_TRACKING", "com.picovr.permission.HAND_TRACKING")
ID = (ROOT / "app/release-id").read_text(encoding="utf-8").strip()
LAST = int((ROOT / "app/last-release").read_text(encoding="utf-8").split()[0])
BADGING = (f"package: name='{ID}' versionCode='{LAST + 1}' versionName='9'\n"
           "launchable-activity: name='dev.pision.app.XrActivity'  label='Pision' icon=''\n"
           "locales: '--_--' 'zh' 'zh-Hant'\n"
           + "".join(f"uses-permission: name='{name}'\n" for name in USED))
TREE = """  E: manifest (line=2)
      E: application (line=9)
          E: activity (line=10)
            A: http://schemas.android.com/apk/res/android:name(0x01010003)="dev.pision.app.XrActivity" (Raw: "x")
            A: http://schemas.android.com/apk/res/android:exported(0x01010010)=true
          E: activity (line=20)
            A: http://schemas.android.com/apk/res/android:name(0x01010003)="dev.pision.app.VisionAppsActivity" (Raw: "x")
            A: http://schemas.android.com/apk/res/android:exported(0x01010010)=true
          E: provider (line=30)
            A: http://schemas.android.com/apk/res/android:authorities(0x01010018)="%s.logs" (Raw: "x")
""" % ID


def check(without=(), more=(), badging=BADGING, tree=TREE):
    """What check-release.sh says of such a package: its answer and its words."""
    with tempfile.TemporaryDirectory() as at:
        at = pathlib.Path(at)
        (at / "badging").write_text(badging)
        (at / "tree").write_text(tree)
        aapt2 = at / "aapt2"
        aapt2.write_text(f'#!/bin/sh\ncase "$2" in badging) cat "{at}/badging" ;; *) cat "{at}/tree" ;; esac\n')
        aapt2.chmod(0o755)
        with zipfile.ZipFile(at / "p.apk", "w") as apk:
            for part in [p for p in NEEDED if p not in without] + list(more):
                if part.endswith(".ipa"):
                    with zipfile.ZipFile(at / "in.ipa", "w") as ipa:
                        ipa.writestr("Payload/word", "word")
                    apk.write(at / "in.ipa", part)
                else:
                    apk.writestr(part, "".join(f"== {n}\n" for n in NOTICES) if part.endswith("NOTICES.txt") else "word")
        run = subprocess.run(["sh", CHECK, "after", at / "p.apk", aapt2], capture_output=True, text=True)
        return run.returncode, run.stderr


def refused(words, **what):
    code, said = check(**what)
    assert code == 1 and words in said, (what, code, said)


NEEDS = ("lib/arm64-v8a/libgpuhost.so", "lib/arm64-v8a/libreims_vgpu.so", "lib/arm64-v8a/libreims_vgpu_compile.so",
         "assets/gpu-xros/reims-graphics.bundle/reims-graphics", "assets/audio-xros/iDroidAudio.driver/iDroidAudio",
         "assets/daemons-xros/pision-installd", "assets/apps-xros/PisionApps.ipa")
OTHERS = ("gpu", "gpu-mac", "gpu-watch", "audio", "audio-mac", "airplay", "camera", "daemons", "daemons-mac", "gamepad", "share", "pipelines")
assert set(NEEDS) <= set(NEEDED)
assert check()[0] == 0, check()
with concurrent.futures.ThreadPoolExecutor(8) as pool:
    runs = [pool.submit(refused, f"the package lacks {part}", without=[part]) for part in NEEDS]
    runs += [pool.submit(refused, f"assets/{part} is not visionOS's", more=[f"assets/{part}/word"]) for part in OTHERS]
    runs.append(pool.submit(refused, "it is debuggable", badging=BADGING + "application-debuggable\n"))
    for name in ("CAMERA", "RECORD_AUDIO", "ACCESS_FINE_LOCATION", "BLUETOOTH_SCAN"):
        asks = f"uses-permission: name='android.permission.{name}'\n"
        runs.append(pool.submit(refused, f"a permission visionOS does not use: {name}", badging=BADGING + asks))
    runs.append(pool.submit(refused, "it lacks the permission com.picovr.permission.HAND_TRACKING",
                            badging=BADGING.replace(f"uses-permission: name='{USED[-1]}'\n", "")))
    for name in ("dev.pision.panel", ID + ".two"):
        runs.append(pool.submit(refused, f"its application id is {name}, not {ID}", badging=BADGING.replace(f"'{ID}'", f"'{name}'")))
    runs.append(pool.submit(refused, "a provider has not the package's name: dev.pision.panel.logs",
                            tree=TREE.replace(ID, "dev.pision.panel")))
    runs.append(pool.submit(refused, "its languages are '--_--' 'fr' 'zh'", badging=BADGING.replace("'zh' 'zh-Hant'", "'fr' 'zh'")))
    runs.append(pool.submit(refused, f"its version code {LAST} is not above {LAST}",
                            badging=BADGING.replace(f"versionCode='{LAST + 1}'", f"versionCode='{LAST}'")))
    for run in runs:
        run.result()
# Before the build: the id, and a version above the last one published.
LAST_NAME = (ROOT / "app/last-release").read_text(encoding="utf-8").split()[1]
for name, value, words in (("IDROID_APP_ID", "dev.pision.panel", f"a package for others is {ID}"),
                           ("VERSION_CODE", str(LAST), f"the version code is {LAST}, not above {LAST}"),
                           ("VERSION_NAME", LAST_NAME, f"{LAST_NAME} is published already")):
    before = subprocess.run(["sh", CHECK, "before"], capture_output=True, text=True, env={**os.environ, name: value})
    assert before.returncode == 1 and words in before.stderr, before.stderr
print("release_parts_test: ok")
