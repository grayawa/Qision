<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# How visionOS runs in Pision

An overview for developers, with the way into the notes beside it. What Pision takes over from iDroid (`ikernel`, `fwprep`, the
links between the app and the guest) is in iDroid's [architecture.md](../architecture.md). To build, see
[dev-setup.md](../dev-setup.md); for tests, options and measuring, [development.md](development.md).

**The idea.** visionOS 27.3 (24N311) for the Vision Pro with M2 runs as it is, on the headset's own CPU, as the processes of one
Android app. It believes that it is on a real headset. Where its programs wait for hardware that is not here (the R1 chip,
cameras, motors, the display's own controller), one of three things answers, in this order of preference:

1. `ikernel` offers a device or a service with the interface Apple's code already expects, fed with real data of the PICO.
2. Apple's own path for "this part is missing" is taken.
3. `fwprep` patches a few instructions, in the shared cache or in a single program. Each patch knows its firmware by a UUID or a
   checksum, and is left out where that does not match.

The parts:

| Part | Where | What it does |
| --- | --- | --- |
| The app and its OpenXR host | `app/`, `app/xr/` | installs and starts visionOS, shows its picture in PICO's runtime, reads head, eyes and hands |
| `ikernel` | `kernel/`, ours in `kernel/vision*` | stands in for Apple's kernel |
| `fwprep` | `tools/fwprep/`, ours in `vision*.go` | unpacks the firmware, patches it, makes the list of services |
| `gpu-host` | `gpu/` | carries out visionOS's Metal commands on the headset's Vulkan driver |
| Our programs inside visionOS | `guest/arkit/`, `guest/vision/`, `guest/audio/`, `guest/dns/` | tracking, the app installer, "Pision Apps", sound, name lookups |

## How visionOS starts

1. **Once: the firmware.** The app downloads the parts it needs from Apple, and `fwprep install` unpacks them into the app's data,
   rewrites the shared cache and patches it ([firmware.md](firmware.md)).
2. **At each start** `fwprep job` brings patches, the list of services and our own programs up to date.
3. **`gpu-host`, then `ikernel`.** The app says how large the picture is and where the wearer's eyes are. `ikernel` starts visionOS's
   `launchd`, and that starts the rest, about 200 processes ([starting.md](starting.md)).
4. **The picture's programs.** `backboardd` draws, `wakeboardd` puts the picture together for the display, `SurfBoard` is the shell. The
   Home View shows once somebody wears the headset.

The first start takes up to about four minutes, because the driver makes the GPU's pipelines while visionOS draws ([gpu.md](gpu.md)).
`gpu-host` and `ikernel` belong together, and so do all parts of one build. Do not mix them.

**Without a headset** visionOS also starts in Docker, as far as its services. There is no picture, because its compositor needs a GPU.
Services, tracking with a made-up head and hands, and installing apps can be tested there.

## The way of a frame

1. `backboardd` asks where the head will be, and draws the room for each eye into a layer of its own. Its Metal commands go through a
   bundle in visionOS to `gpu-host`, which turns them into Vulkan ([gpu.md](gpu.md)).
2. `wakeboardd` puts the finished layers together and swaps, by a clock of 60 a second, or 90 with the switch in the settings
   ([frames.md](frames.md)).
3. `gpu-host` draws the result straight into an image of PICO's OpenXR runtime, or copies it where that is not possible.
4. The OpenXR host hands it to PICO together with the head's pose it was drawn for, and PICO's compositor turns it to where the
   head is now ([full-vr.md](full-vr.md)).

From visionOS's question for the head to the display it is about 60 ms. Turning the head is corrected at the end of that, moving
sideways is not. What sets the number of new pictures: [frames.md](frames.md). How sharp they are: [picture.md](picture.md).

Known fault: the GPU can stop while Pision is used ([gpu.md](gpu.md), "Hangs").

## Head, hands and eyes

PICO gives an app finished poses, never camera pictures. So the data cannot enter where Apple's cameras would be. It enters one step
later, in `arkitd`, Apple's tracking service, which has a place for added algorithms. The OpenXR host reads the head, the hands, the
gaze and whether the headset is worn; `ikernel` keeps the newest of each in memory that only `arkitd` may open; our algorithms there
(`guest/arkit/`) put them out in Apple's form. Everything after that is Apple's: prediction, permissions, what a pinch is.

**The gaze goes to visionOS's own input and to no app; the hands go to an app that asked, with visionOS's own dialog.** `ikernel` guards
this. It holds against apps that use Apple's interfaces, not against code written to break out: added apps are not confined
([apps.md](apps.md)). The whole of it: [tracking.md](tracking.md).

## Memory

The headset has 16 GB, and PICO's own system keeps running. visionOS with its Home View takes a large part of the rest, mostly
graphics memory. When little is left, Android ends the app. So `ikernel` warns
programs, ends idle services, takes back what a program has marked as not needed, and moves idle services to swap
early in a start ([memory.md](memory.md)).

## The notes

One for each subject. They say how it works now, why it is so, what was measured, and what was tried and did not work. A comment in the
code names the note that has its reason; `scripts/check-links.py` finds a name that leads nowhere. **Whoever changes how something works
changes its note in the same pull request**, and adds no diary: a result, not the way to it.

| Note | What |
| --- | --- |
| [firmware.md](firmware.md) | what is downloaded, the kinds of patches, calibration, moving to another firmware |
| [starting.md](starting.md) | from the press to the Home View, the list of jobs, failed starts, Docker |
| [full-vr.md](full-vr.md) | the OpenXR host: eyes, frames, recentre, hangs, the boundary, the crown |
| [display.md](display.md) | visionOS's compositors, the V201 display, two eyes, the pose of a picture |
| [gpu.md](gpu.md) | Metal on Vulkan, pipelines, page faults, hangs |
| [frames.md](frames.md) | the pace of the pictures and the delay from the head to the display |
| [picture.md](picture.md) | sharpness, colours, environments, foveated rendering |
| [memory.md](memory.md) | where memory goes and how it is given back |
| [tracking.md](tracking.md) | head, hands, gaze, pinch, worn or not, privacy |
| [sound.md](sound.md) | the speaker, the volume, the limiter, the microphone |
| [apps.md](apps.md) | Apple's apps, typing, keyboards and game controllers, the installer, file pickers |
| [development.md](development.md) | working with a headset: `adb`, options, numbers on the links, measuring, tests |
| [what-stays.md](what-stays.md) | names and files that an update has to find again |
| [../pico/headset.md](../pico/headset.md) | what the headset itself offers |

**Marks** such as **[M]** (measured) and **[I]** (inferred) are explained at the top of each note. Most measurements were made once and
without a wearer; they give the order of a number. For work on a point of the [roadmap](../../README.md#roadmap), its link leads to the
section that says what is there, what is missing and where to begin.
