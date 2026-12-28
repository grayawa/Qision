<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# The firmware, and what fwprep does to it

Only **visionOS 27.3 (24N311)** for `RealityDevice14,1` (Vision Pro with M2, board `N301AP`) is supported. This note names files, jobs
and addresses, and has nothing out of the firmware.

## What is downloaded

The app fetches two members of Apple's IPSW by byte ranges, 12.5 of 13.2 GB:

| Member | Size | What |
| --- | ---: | --- |
| `141-78498-077.dmg.aea` | 12,482,248,704 | the System volume. fwprep reads it encrypted as it is, with the key that Apple's server gives out for it |
| `Firmware/all_flash/DeviceTree.n301ap.im4p` | 47,085 | the device tree, from which the registry and the identity are made |

`fwprep install` makes a root of 21 GB from them in one to two minutes on the headset. Unlike iOS there is no cryptex: the shared cache
lies on the System volume. After installation, `fwprep` removes the downloaded image and its key by name. The app counts
only the two named members towards download progress. The [saved originals](what-stays.md#files-below-files) in the same
directory survive download cleanup and cannot trigger a resume prompt.

### From a file

For slow lines the guide has a second way, below Apple's: a full IPSW of exactly this version that the user already has. The system's file
picker hands it over, so no permission is asked, and Pision names no source for such a file.

- **In place.** `fwprep` gets the open file and reads the two members where they lie in the archive. Nothing is copied but the device tree.
- **The same checks.** The archive's size and both members' sizes have to be the known ones, and the device tree's CRC right. The system volume is
  an encrypted Apple Archive with an HMAC for each part, which `fwprep` checks as it reads, for a file as for a download. The CRC over the
  whole volume, which the download checks before it unpacks, is not computed for a file: that would read 12.5 GB twice.
- **Another file, or a cut one,** is told by its size at once (`errWrongIPSW`). **One that goes away while it is read,** as a USB drive that
  is pulled, is told apart from a damaged one (`errLostIPSW`). One that cannot be read in place, as from some network folders, gets the same
  advice: copy it to the headset.
- **Pause** stops `fwprep` where it is. It goes on for as long as the app lives; after that, and after a cancel, the installation begins anew.
- What a download had fetched before is deleted once the installation from the file is done.

## The shared cache

80 files of which 78 are installed. Its UUID is `247B0834-96EF-34C9-B4C5-CB74995CAD9F` (`visionCacheUUID`), and **every patch belongs to
that UUID**: a cache without an entry of its own gets none of ours. fwprep rebases it at slide 0, so an address in a crash line is the
address in the file; `scripts/sym.sh` gives the name.

**Instructions.** The PICO's processor has everything the code uses without asking. Apple's AMX (786,599 places) and SME are asked for
first, and ikernel says that they are absent. The counts are from `fw/isa_census.py` and `fw/isa_risk.py`; a new firmware should be
counted again.

## Kinds of change

| Kind | Where | How it knows its place |
| --- | --- | --- |
| Patches of the shared cache | `visionCodePatches` in `tools/fwprep/vision.go`, `vision_tracking.go`, `vision_swap.go` | the cache's UUID and the expected words or SHA-256 at each site |
| Patches of single programs, as `wakeboardd` and `cvcalibrationd` | `visionFilePatches` | a checksum of the file |
| Functions of ours in wakeboardd's Metal library | `vision_composite.go`, `shaders/composite.metal` | see [display.md](display.md) |
| The list of jobs | `visionDisabledLabels`, `vision_services.go` | the job's label ([starting.md](starting.md)) |
| Preferences | `vision_render.go`, `vision_shell.go`, `vision_wakeboard.go`, `vision_audio.go` | managed preferences; a value somebody set stays where the code says so |
| The registry | `registry.go`, `vision.go` | made from the device tree, version `visionRegistryVersion` |

Each entry says in code what it is for. They all come with `fwprep job` and `fwprep registry` at each start, and nothing is written where
it is right already. How an interrupted patch goes on: [development.md](development.md).

**An older or a newer build on the same root.** For the shared cache, `fwprep` accepts the original, the current replacement
and any complete replacements listed in `was`. It checks every site in a file before writing any of them. For a single
program it checks the whole file with all known sites restored in memory. An unknown file in the pinned build stops the job.
See [what-stays.md](what-stays.md), "Marks in the root", for changing or retiring a patch after release.

**To move to another firmware**, find each address anew for that UUID. For eight or more consecutive original words,
including neighbouring entries, use a SHA-256 of the complete little-endian sequence. The current cache has three such
runs. The longest run in a single program is six words. `TestVisionLongRuns` checks both tables.

## A real headset, or a simulator

visionOS has a second path for virtual machines, chosen by `kern.hv_vmm_present`. **ikernel answers 0: a real headset.** With 1 the shell
draws sooner, but tracking, passthrough and presence then go through a simulator that nothing here feeds. What the real path waits for
is answered one by one:

| Waits for | Answer |
| --- | --- |
| the motors that move the lenses (up to 60 s in SurfBoard) | the preference `EnableDisplayAdjustment` = false |
| somebody wearing the headset | PICO's own word, through `arkitd` ([tracking.md](tracking.md), "Worn") |
| the headset's motion sensor | samples that ikernel makes ([tracking.md](tracking.md)) |
| the sensor coprocessor (`AppleMSGKext`): `polarisd` ends without its watchdog | `polarisd`'s own way without it, one instruction. `makod` is taken out |
| binaries for Apple's GPU in wakeboardd | `WB_ALLOW_METAL_COMPILATION` in the job's environment |

## Calibration

`cvcalibrationd` waits for motors, display and cameras, and then ends. fwprep changes 16 bytes of its data, so that this one process
takes the path of a virtual machine. It then serves the firmware's nominal calibration of a Vision Pro, which does not describe PICO's
lenses. backboardd needs an answer; no program that draws was found to read the numbers.

**The distance of the eyes** is the wearer's: the app writes it in millimetres before each start, and fwprep sets `IPDL` and `IPDR` in the
domain `com.apple.ve.CVCalibration`. Their unit is a motor's step: 0.001876 mm, on a straight line through 65.0002 mm at 19496. Without a
value from the headset it is 65 mm. fwprep's output never has the number.

## The Secure Enclave

There is none. ikernel offers symmetric keys only (`kernel/aks.h`), which is enough for the system to start. What needs a key that only
a real device has does not work, and is not imitated: FairPlay, signing in to a store, proving the device to Apple.

One wait would come from it: at each start backboardd asks for a key to see whether the system was updated, finds none after one to
two seconds, and deletes its shader cache. `visionUpdateCheck` ends the question at once, with the same result.

## Locks across a fork

A thread that opens a file during a fork leaves the child a locked mutex of Android's C library, `__stdio_mutex`. `launchd` then gives
up with `boot task failure: fsck - posix_spawn: 60: Operation timed out`, in about one of forty starts. So ikernel links with
`--wrap=fopen` and holds a lock of its own over both (`kernel/host_stdio.h`). **Whoever adds a thread to ikernel has to think of the locks
that a fork copies.**

## Moving on

`fw/vision_jobs.py ROOT PS LOG` makes a table of all jobs and how they ended, for the first boots of another firmware. It reads the root, a
list of the running programs and ikernel's log.
