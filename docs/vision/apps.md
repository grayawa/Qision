<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Apps: Apple's, added ones, typing, external devices

**[M]** was measured, on the headset where it does not say otherwise, **[R]** read in the firmware, **[I]** inferred.

## Apple's apps

Without an Apple Account **[M]**:

| | |
| --- | --- |
| Work | Safari (video with sound too), Settings, Notes, Reminders, Files, Photos, Calendar, Clock, Widgets, Maps, Shortcuts, Books, Tips |
| Ask for an account | Mail, Messages, Home |
| Open, with parts missing | Music, Podcasts, TV, Freeform, Stocks, Voice Memos (there is no microphone) |
| Not supported | App Store, Playground, Siri, News |

Store pages and protected films want requests signed by FairPlay, which needs the Secure Enclave of a real device. Playground asks Apple's
servers, and they refuse this device. `fairplayd` is taken out of the jobs, so that such a request fails at once and does not wait
for ever ([starting.md](starting.md)).

`tools/vision_tour.py` opens the apps one after another on a headset; `scripts/test_vision_tour.py` rehearses it without one.

## Network

ikernel shows visionOS one Ethernet interface, `en0`, and carries its sockets on Android's. Names are resolved by `idroid-dns`
(`guest/dns/`), iDroid's daemon in a build for visionOS: without it every page is "offline". That Settings shows Wi-Fi as off is right.
TLS works and `trustd` checks certificates **[M]**.

## Typing

- **visionOS's own keyboard** stands low, its keys 42 to 52 degrees below a level head. A look and a pinch press a key.
  To place it, visionOS asks ARKit for the head's pose.
- **Chinese:** Pinyin is added in visionOS's Settings, General, Keyboard. The globe at the keyboard's top right changes the language.
- A finger that pokes the keys is not sent. PICO's own keyboard is not used.

## External keyboards

Not supported yet.

- **What is there.** iDroid's `Keyboard.java` turns Android's keys into records of the panel link, and `kernel/iokit.cpp` gives visionOS a
  HID keyboard from them. visionOS takes its keys and hides its own keyboard meanwhile **[M]**: `tools/panel.py type` and `press` use
  this way.
- **What is missing.** `XrActivity` does not hand the headset's keys on.
- **Where to begin.** `dispatchKeyEvent` in `XrActivity.java`. `MainActivity` shows the calls to `link.keyboard`: `key`, `devicesChanged`
  and `focus`. The keys of PICO's crown and volume stay PICO's.

## Game controllers

Not supported yet. PICO's own controllers point and press, but visionOS does not see them as game controllers
([tracking.md](tracking.md), "Controllers and tests").

- **What is there.** iDroid's `Gamepad.java` reads a controller, the panel link carries it, and `kernel/iokit.cpp` publishes a HID
  device for it. `guest/gamepad` brings vibration, light and motion back to the controller; it is built for iOS only.
- **What is missing.** `XrActivity` does not hand the events on, and `guest/gamepad` has no build for visionOS.
- **Where to begin.** `dispatchKeyEvent` and `dispatchGenericMotionEvent` in `XrActivity.java`, with the calls to `gamepad` in
  `MainActivity`; then `scripts/build-gamepad.sh`.

## Added apps: how one gets in

"Pision Apps" on the Home View (`guest/vision/apps`) opens a page of the Android app, `VisionAppsActivity`. It copies the chosen `.ipa`
into the inbox of the root, and a small daemon of ours in visionOS does the rest (`guest/vision/installer/pision-installd.m`).

1. The page writes a job, `/private/var/mobile/Media/iDroidInbox/JOB`, as `JOB.part` first. It holds `Payload/NAME.app`, or a packed
   `.ipa`, or a file `Remove` with an identifier.
2. It connects to `/private/var/run/pision-installd.sock`. `launchd` holds the socket and starts the daemon. A start of visionOS never
   waits for an app: jobs left from before are called only when the Home View has been up for 5 s.
3. The daemon works through the jobs and writes each result into `.results/JOB`: `installed`, `removed`, `invalid` (refused, nothing
   touched), `failed`, `restored` (an update failed, the old app is back), `recovery` (it will be tried again).
4. After 12 s without a job it ends.

An install takes 15 to 17 s on the headset. If it is interrupted, a journal brings back the old app or finishes the new one **[M]** (the
daemon was ended at each step, in a container).

**Apple's `installd` is not used for installing,** as it wants a provisioning profile, and that check is not patched away.
It removes apps, as for the Home View.

**What is checked** (`install_check.h`), before anything is touched: names in the archive that lead outside, links, checksums and room;
one app with a readable `Info.plist`; a program for 64-bit ARM and for visionOS, iPhone or iPad; no newer system than this one; no
identifier or group of Apple's or of one of the firmware's apps; no older version over a newer one. **An app encrypted by the App Store
is refused**, and nothing is ever decrypted. A program without a signature gets an ad hoc one.

## Added apps are not confined

The page says so before the first app is added.

- **ikernel does not evaluate Apple's sandbox profiles.** An added app can list the other apps' data folders, read the data of Messages,
  Safari and the photo library, and write into the shared settings **[M]**.
- **ikernel lives in the memory of the process it serves**, so an app made to break out reaches everything that Pision's Android
  app can.
- Any Android app can hand an `.ipa` to the page. So the page asks each time, with the file's name.
- An app's settings land in the shared folder, not in its container. The daemon deletes them when it removes the app; the Home
  View's own "Remove App" leaves them behind.
- Which entitlements ikernel believes from an added app: [tracking.md](tracking.md), "Privacy".

**What is there.** `kernel/sandbox.h` (iDroid's) has one rule for files: a process with a data container is refused the inside of another app's
container and the keychains, unless it holds an extension for the path. `kernel/vision_services.cpp` has the rule for services.

**What is missing.** The folders outside containers, `/private/var/mobile/Library` and `Media` first; the shared settings; and a border
against code that breaks out of `ikernel`, which has to stand outside the guest's process.

**Where to begin.** `target_requires_extension` in `kernel/sandbox.h`, with its test `tests/host/sandboxtest.cpp`. `Asker` in
`kernel/vision_services_asker.cpp` shows how an installed app is told from the firmware's programs.

## The test app

`scripts/build-test-app.sh` builds "Pision Test" (`guest/vision/test-app`). Each page uses one thing that an app from outside
needs and says so when it fails: Metal, drawing, keyboard and controls, sound, files, a volume with RealityKit, the hands, and a
note that stays over a restart. Its `.ipa` lies beside each release, to try the installer with.

- **The page for the hands** asks for the permission, opens an immersive space in the mixed style and draws every joint that ARKit
  reports, grey where ARKit says that it did not see it (the two of the forearm, [tracking.md](tracking.md), "The hands"). Five balls
  give way to the fingertips. The head's position, for where the balls go, needs no permission **[R]**.
- It says "Waiting for visionOS" while ARKit holds the hands back: an app gets them only in front and with its space open.
- **It writes no place of a joint anywhere.** Its log, `Documents/pision-test.log`, has states, rates and the number of pinches.
- **[M]** 27 joints and about 90 updates a second for each hand, and none after the end (in Docker, with made-up hands). There is no
  shell in Docker, so visionOS's question, the page and the space cannot open there.
- `scripts/build-test-app.sh test` checks the pinch counter and the balls on a Mac.
- **Its identifier** is `io.github.hicane0.pision.test` and stays: with another, an update would be a second app.

`scripts/build-vision-installer.sh test` checks the installer on a Mac with made-up archives and damaged programs.

## File pickers and share sheets

They are interfaces of another process, shown as hosted scenes in the app **[R]**: PlugInKit finds the extension through `pkd` and
LaunchServices' database, `launchd` starts the service, and UIKit puts its scene into the app's.

- The picker opens in Notes in about 4 s and takes a pinch **[M]**. In some apps from outside, vkQuake for one, it does not
  appear **[M]**; the cause is open.
- ikernel must not take the first container that a daemon opens for the daemon's own (`proc::issue_container`). LaunchServices then holds
  `pkd` for an app and refuses it its database, and no extension is found.
- **Checks:** `scripts/test-view-service.sh` in a container, `scripts/vision-view-service.sh` on the headset. The second one's
  last line says how far a plain program gets: `connected`, all the way, so what fails lies in what an app adds, its container or
  its scene; `no answer in 45 s`, UIKit's hosting stops for everybody, and the frames of the threads above it say where;
  `refused`, the line before it says by whom; `no extension`, `pkd` was refused again.

## Alerts

An alert takes a look and a pinch **[M]**. visionOS gives the focus to one exclusive scene, the one brought to the front last **[R]**: with
Control Centre open, an alert behind it does not answer **[I]**. A pinch held for longer than half a second can be refused as an
accident. An alert outlives its app and takes the input until it is answered.
