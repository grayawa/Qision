# AGENTS.md

For coding agents working on **Pision**: Apple's visionOS on the **PICO Space Pro**, as an ordinary Android app. Pision is an
independent project based on [iDroid](https://github.com/tiann/iDroid) and works as iDroid does: `ikernel` stands in for XNU,
the guest's code runs on the headset's own CPU, and Metal runs on Vulkan. visionOS takes the path of a real headset; patches of
`fwprep` and answers of `ikernel` stand in for the hardware that is missing.

[docs/README.md](docs/README.md) lists every other document. Read the one your task touches.

## Rules

- **Never write to `tiann/iDroid`:** no push, pull request, issue, comment or mention. iDroid is read only from here. Always name
  the repository: `gh pr create --repo hicane0/Pision --base dev`.
- **Nothing of Apple's** in the repository: no firmware, no file out of one, whole or in part, no keys, no way around a
  protection. Apple's open sources are for reading only: understand them, then write your own code. Names, numbers and record
  layouts of interfaces are allowed where the file says where they are from ([CONTRIBUTING.md](CONTRIBUTING.md)).
- **Nothing private:** no home paths, network addresses, serial numbers, mail addresses, lists of installed apps, pictures or
  measurements of a person. Notes for one machine go into a file named `*.local.md`, which git ignores.
- **Branches:** `main` is what is released, `dev` is the work. Branch from `dev` as `feat/…`, `fix/…` or `merge/…`; pull requests go
  to `dev`. Agents do not merge them. `upstream`, iDroid with our names, is made in one's own clone for a merge and never pushed.
- **iDroid's releases only,** never its `main` between two of them; code and GPU sources in one go, about once a month. Until the move to
  its next release our GPU patches get repairs only, no new features ([docs/upstream.md](docs/upstream.md)).
- **A pull request says** what it changes, how it was tested, what was not tested, and which AI was used (`unknown` where you
  cannot tell).
- **Commits:** English, `area: what changes`, then why. Signed off (`git commit -s`).
- **Licence line** (`SPDX-License-Identifier:`) in every new source file: `GPL-3.0-or-later`, but
  `GPL-2.0-or-later OR LGPL-3.0-or-later` under `gpu/patches/` and `gpu/bundle/compat/`, `MIT` under `gpu/patches/mesa/` and
  `tools/fwprep/aea/`, `GPL-2.0-or-later` under `tools/fwprep/lzraven/`. Code of another project keeps its copyright and licence notice,
  needs a licence that goes with GPL-3.0, and the commit says where it is from.
- **Languages:** everything is English. Only the README is there in Chinese too (`README.zh.md`) and says the same: change both. The forms,
  the pull request template and the release notes have both languages in one text, English first.
- **Do what the firmware expects.** Behaviour that differs from XNU needs a reason, written down; so does a switch for one device or
  vendor. Say what was measured, what was
  read in code and what is a guess.
- **Logs never carry** the positions of the eyes, hands or head, nor the bytes of messages that hold them. New code that writes a
  log is checked with `scripts/check-log-values.py`.

## Code boundaries

These keep merges from iDroid easy.

- Our work goes into files of its own: `tools/fwprep/vision*.go`, `kernel/vision*`, `app/xr/`, `guest/vision/`, `guest/arkit/`.
  Changes to iDroid's files stay small, and the commit says why they are needed.
- Code of ours that needs what an iDroid source keeps to itself lies in `kernel/vision_NAME.inc`, which that source includes at
  one place; a piece of ours inside one of its functions is one line that calls into it. A change that only moves code shows with
  `scripts/same-code.py` that the objects are the same.
- A repair that is not about visionOS or PICO is a commit of its own.
- **Patches of the shared cache** live in `tools/fwprep` alone, keyed by the cache's UUID. Only visionOS **27.3 (24N311)** for
  `RealityDevice14,1` is supported. `fwprep cache -patch-only DIR` applies them to a cache that is there.
- **GPU patches:** each `.patch` in `gpu/patches/NAME/` is one commit on `idroid` in `work/src/NAME`. For `metal2vulkan` and
  `reims-vgpu`, iDroid's `series` comes first and stays as released. Our commits follow in `series.pision`.
  Change them in the working copy, then run `scripts/gpu-sources.sh save` ([gpu/README.md](gpu/README.md), "The patches").
- iDroid's documents (`docs/architecture.md`, `building.md`, `development.md`, `settings-and-translations.md`, `docs/gpu/`)
  stay as iDroid wrote them. What is ours goes into [docs/vision/](docs/vision/README.md) or
  [docs/dev-setup.md](docs/dev-setup.md).
- **One note for each subject** in `docs/vision/`. Whoever changes how something works changes its note in the same pull request: the result,
  not the way to it. A document states how it is; what is missing is "not supported", and faults go into issues.
- Never commit anything under `work/` or `build/`.

## Where things are

| Path | What |
| --- | --- |
| `kernel/` | `ikernel`, C++20: system calls, Mach messages, memory, IOKit |
| `app/`, `app/xr/` | the Android app (`dev.pision.app`, plain Java and JNI, no Gradle) and the OpenXR host |
| `gpu/` | `gpu-host` and our patches to `reims-vgpu` and `metal2vulkan` |
| `guest/` | our programs that run inside visionOS; most of the others are for iDroid's systems |
| `tools/fwprep/` | prepares the firmware, Go; the app and the scripts use the same program |
| `scripts/`, `tests/`, `docker/` | build and test, tests, a Linux container that boots visionOS without a picture |
| `docs/vision/`, `docs/pico/` | how visionOS runs here, and what the headset does |

## Build and test

Tools and all parts in order: [docs/dev-setup.md](docs/dev-setup.md). One part each:

```sh
scripts/build.sh                                    # ikernel
scripts/build-fwprep.sh                             # fwprep, for Android and this computer
scripts/build-xr.sh                                 # OpenXR host
scripts/build-apk.sh                                # the app, with every part that is built
(cd tools/fwprep && ./with-apfs.sh vet ./... && ./with-apfs.sh test ./...)
python3 -m unittest discover -s tests/host -p 'test_*.py'
scripts/build-vision-installer.sh test              # needs a Mac
python3 scripts/check-pr-hygiene.py --base origin/dev   # licence lines, sign-off, GPU series
python3 scripts/check-translations.py
```

## Traps

- **A package on the headset is replaced only by one with the same key** and a higher version code. Uninstalling deletes visionOS
  and everything in it.
- **An update finds what the version before it stored**, and other apps know our names. Before renaming or changing any of it, read
  [docs/vision/what-stays.md](docs/vision/what-stays.md).
- **Without a wearer** PICO starts no immersive app, and visionOS shows no Home View. See
  [docs/vision/development.md](docs/vision/development.md) for tests without a wearer.
- **`--probe` needs `--only PROGRAM`:** a breakpoint in the shared cache gives each process its own copy of it, and the memory runs out.
- **Android's `grep`:** `a\|b` finds nothing. Use `grep -E`, and `-a` on logs.
- **`launchd` loads jobs only from `/System/Library/xpc/launchd.plist`.** A file in `LaunchDaemons` is ignored: use `fwprep job`.
- **`dyld` refuses unsigned programs** inside the root. `codesign -s -` is enough.
- **A slow start** is mostly a daemon that hangs or ends again and again, not heavy work. Look which one starts anew.
- **Stacks of a guest process:** `adb shell kill -30 PID` writes them to the log and holds the process for some seconds;
  `scripts/sym.sh ADDRESS` gives the names.
- **`stderr` and `os_log` of a guest program** come into the log only with `--log trap` and `--only PROGRAM`, `os_log` also with
  `--guest-env OS_ACTIVITY_DT_MODE=1`.
- **One arena for each system:** `scripts/run.sh` on the `shell` target stops a visionOS that runs there. Beside a running one a
  program needs `--scratch DIR`; `IDROID_TARGET=app` does that by itself ([docs/development.md](docs/development.md)).
- **The app runs only programs packed as `lib/arm64-v8a/lib*.so`.** `adb shell run-as` also runs what lies in `files/dev/`: a quick way to
  try one without a new package.
- **All of `/proc` takes about 8 s** to read as the app's user. Narrow it first: `ps -o pid= -u $(id -u)`.
- **The first GPU build** takes long and some gigabytes. Later ones use `work/src/*/target`.
