<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# What stays once a package is out

From 0.1.0 on, somebody's headset has what Pision wrote, under the names of that version. An update finds all of it:
Android keeps an app's files and preferences and changes only the package. So a name below is changed only together with code
that reads the old one, and a file's form only so that both versions of it are understood.

`tests/host/UpdateTest.java` writes a store with today's code, checks these names, and reads it as a later version:
nothing is asked anew, nothing is prepared twice. `tools/fwprep/vision_required_test.go` does the same for the marks in the root.

## The package itself

| What | Value | If it changed |
| --- | --- | --- |
| Application id | `io.github.hicane0.pision` (`app/release-id`; `scripts/check-release.sh` refuses a release with any other) | another app beside the old one, with another 21 GB of visionOS |
| Signing key | the one of the first release; its fingerprint is on the release page | Android refuses the update; only deleting Pision, and visionOS with it, helps |
| Version code | `code` in `app/VERSION`; above the last one published, `app/last-release` | the same refusal |
| Version name | `name` in `app/VERSION`; a release's tag is `pision-v` and that name | only shown |
| `dev.pision.app.XrActivity` | the icon | PICO's library and what the user pinned lose it |
| `dev.pision.app.VisionAppsActivity` | takes `SEND`, `SEND_MULTIPLE` and `VIEW` of a file | file managers that remember it for ipa files |
| Shortcut `settings` | on the icon | a pinned one is dead |
| Provider `<id>.logs` | the shared logs | nothing: a permission to read lasts as long as the sharing. `<id>.privilege` and `<id>.shizuku` are for a running process |
| Notification channels `running`, `vision-ended`, `download` | | what the user set for a channel hangs on its id. A new id is a new channel, with sound and all; the name may change |
| Notifications 1 (download), 2 (running), 41 (ended) | | an old one stays beside the new until it is swept away |

### Two packages on one headset

`dev.pision.panel` is the developer's build, and `scripts/`, `tools/` and the notes mean it where they name an id. Android takes it for
another app than the public one: each has its own visionOS of 21 GB, settings, permissions and, on PICO OS, volume
([sound.md](sound.md), "Volume"). Nothing goes from one to the other. The names both would need are made for
each: providers, task affinities and the shortcut follow the id (`scripts/build-apk.sh`), sockets have the app's user id or a random
part, all else lies in the app's own folder. No code of ours names an id (`tests/host/test_app_id.py`). Both icons say "Pision",
and a file manager offers "Pision Apps" twice; `PISION_LABEL` gives a build a name of its own.

**They are not made to run at the same time.** Nothing stops it, since an app cannot see another's processes. If the second is opened
while visionOS runs in the first, this follows from the code:

- PICO shows the second. The visionOS of the first runs on behind it (`BackgroundService`), as when one goes to PICO's home.
- The memory is not enough for both. Android ends one of them, most likely the one behind, or the second does not get through its start.
  Its data is then as after a power cut. That Pision says so with a notification or at its next start (`VisionEnded`).
- The second gets none of the four TCP ports of `launchd` that the first has; Pision uses none
  ([starting.md](starting.md), "When a start fails").
- The limit of child processes is the headset's: taking it back in the developer options can end either.

So shut one down first, in visionOS: Settings, General, Shut Down.

## Preferences

| File, key | What | No value |
| --- | --- | --- |
| `panel`: `language` | the app's language, a tag of `AppLanguage.OFFERED` | follows Android. One no longer offered does too |
| `panel`: `ui_mode`, `ui_monet` | light or dark, a developer's | follows Android |
| `xr`: `room` | the wearer's switch for the room | on |
| `xr`: `room_offered`, `eye_across`, `eyes` | what PICO's runtime said last: whether it shows the room, the pixels an eye, the eyes' fields of view and places | asked at each session |
| `xr`: `apps_warned` | the warning about apps from outside was read | shown once |
| `xr`: `hang_ended` | when a hanging visionOS was ended last, in the headset's uptime | never |
| `setup`: `phantom-adb` | the limit of child processes was lifted from a computer (Android 12) | asked |

There is no other question whose answer is kept. Android keeps the permissions, PICO its boundary.

## Files, below `files/`

| Path | What | What a later version does with it |
| --- | --- | --- |
| `vision/root` | visionOS and all the user has in it | starts it, after `fwprep job` and `fwprep registry` |
| `vision/disks/disk0s1` | the disk visionOS believes to have; the data is in `root` | takes it as it is when it is formatted |
| `vision/root.new` | an installation that was interrupted | begins anew, and deletes it |
| `vision/firmware/` | the download: whole members, `NAME.part` with `NAME.part.chunks` | goes on, by the members' names. Another firmware's members it does not know: the version that moves to one has to delete these |
| `vision/firmware/.pision-original-<UUID>-<address>` | verified bytes from the user's cache at long patch sites | ignored by download progress and kept when clearing a download or a staged install. Deleting visionOS removes them with the firmware folder |
| `vision/vision-started` | the eyes of the last start | rewritten at each start |
| `vision/vision-home-seen` | empty; its time is when the Home View last came up. Older than the update, or missing: this start may take longer | written anew each time |
| `vision/vision-90hz` | empty; there while the wearer's switch "90 frames per second" is on | the switch stays as it was. Deleting visionOS deletes it |
| `vision/vision-panel`, `vision-eye-distance`, `vision-running`, `ikernel.reboot`, `network-v4`, `serial` | of the last start; the serial number, where a developer set one | the same |
| `vision/gpu/` | the driver's pipelines and what is needed to make them again. `.cache-version` (`v2`) has a digest of the GPU's part and the system's version | keeps them while both are the same. Another GPU part: the driver's own stay, the rest is made again once |
| `vision/*.log`, `vision/starts/` | logs, of the last five starts too | nothing reads them |
| `vision/pending-shares/`, `folder-provider` | iDroid's | nothing |
| `bundle-stamps/` | what of the package lies in the root as it should (`v2`) | with another package each file is compared, and written only where it differs |
| `deleting/` | a deletion that was interrupted | goes on |

Files a developer makes (`ikernel.args`, `ikernel.run`, `gpu-host.args`, `vision-keep-apps`, `setup-by-script`,
`setup-ignore-space`, `no-gpu`) can be made only in a package that is debuggable. They count in every package.

## Marks in the root

They lie in the root and go with it. Each says what is done, and `fwprep` does the rest.

| Path in the root | What it says |
| --- | --- |
| `System/Library/Caches/idroid/cache-patches.version` | the version of the shared cache's patches (`all sites: ` and, today, `vision-29`), written once every one of them is in the cache. A patch that changes gets a new version, and the list then has to know its former words too (below) |
| `System/Library/Caches/com.apple.dyld/.pision-patch-*` | a patch that was interrupted |
| `System/Library/Caches/idroid/registry.version`, `DeviceTree` | the registry's version, and what it is made from |
| `System/Library/Caches/idroid/identity`, `firmware-apps` | which headset visionOS is; which apps are its own |
| `System/Library/xpc/launchd.plist.orig`, the kept copy of `wakeboardd`'s Metal library | the firmware's files, which each run starts from. Without them there is no way back |
| `System/Library/Caches/idroid/pision-versions` | which Pision installed this visionOS (code, name, firmware) and which started it last (`VisionStore`). `fwprep` sets some of visionOS's settings once and then leaves them, as they may be the user's (`seedPreference`); by this file a later version knows which values its predecessor had set |
| `System/Library/CoreServices/SystemVersion.plist` | which visionOS it is: Apple's own file |
| `private/var/idroid/apps-entry` | the version of "Pision Apps" that was left, its job, the tries, whether it was ever there. Fewer lines are an earlier form |
| `private/var/mobile/Media/iDroidInbox/`, `private/var/mobile/Library/iDroidInstallTransactions/`, `private/var/idroid/install-jobs/` | apps on their way in or out. An update can come between the app's half and the installer's: a new form needs to take the old one |
| `private/var/mobile/Media/PisionApps/open` | "Pision Apps" asks for its page. The entry in visionOS can be older than the app, until it is replaced |
| `private/var/idroid/home-ready` | the Home View is there; of the last start |

`wakeboardd` and `cvcalibrationd` need no mark: their patches recognise the file by its digest, whichever version patched it. So **from
0.1.0 on every place that was ever patched stays in the list** (`tools/fwprep/filepatch.go`; `everPatched` in `vision_files_test.go` checks
it).

For the shared cache, keep the same addresses and lengths too. A replacement that changes after release needs the old **replacement** in
`codePatch.was` for every released version, including ones a user might skip, and a bump of `visionCachePatchVersion`. The first release
needs no entries in `was`. For a site that goes back to the firmware's own code, use `expect` for a short site. For a checksum site, read
`pendingPatch.firmwareWords` before writing anything. It checks the saved bytes against the pinned length and SHA-256. Use those verified
words as the target, keeping all earlier replacements in `was`. A cache already patched by a build that saved no original can still be
updated. Restoring such a site needs a fresh copy from the user's same firmware build, verified against the same digest.

## What the version that brings another visionOS has to do

`SystemVersion.plist` says which visionOS is there. The case to handle is a new Pision with an old root: `fwprep job` refuses a shared cache
that is not the one its patches are for, and the start then stops with "could not be made ready", which "Try again" does not cure. So that
version has to ask first and install anew, keep the user's data or say that it goes, and delete the old members in `firmware/`.
