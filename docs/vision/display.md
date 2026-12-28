<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# From the shell to the display

How visionOS's compositor runs without the headset's displays, how each picture gets its two eyes and its pose, and what a black
picture can come from. visionOS 27.3 (24N311) for `RealityDevice14,1`. Addresses are unslid. Marks: **[M]** measured,
**[C]** read in code or firmware, **[I]** inferred. How often pictures come is in [frames.md](frames.md), how Metal runs on Vulkan
in [gpu.md](gpu.md).

## The two programs

- **`backboardd`** holds the shell's scene (RealitySimulation, RealityKit's renderer CoreRE) and draws it for the head's pose into
  a layer.
- **`wakeboardd`** (WakeBoard) is the compositor. It takes the layers of all clients, puts them together and hands the result to
  the display. It also decides whether the display is on, and it ends a renderer that does not answer.

On a Vision Pro `wakeboardd` drives two panels through the R1 chip. None of that is here. But it has a second way for a
development board, called **V201**: one ordinary framebuffer (`IOMobileFramebuffer`), with swaps as on an iPhone. That one is
used.

## What makes V201 run

`tools/fwprep` prepares it; each change has its reason beside it (`vision.go`, `vision_wakeboard.go`).

| Change | Why |
| --- | --- |
| `wakeboardd` takes HMD type 2 (0x1000BEE9C) | the type comes from the product's name alone, and the other one asks for the R1's display driver |
| `arm-io/disp0` in the device tree | the headset's tree has no such node, and `IOMobileFramebufferShim` hangs from it |
| The panel is as wide as both eyes | V201 composites to one picture, and the left eye gets the left half |
| `WB_ALLOW_METAL_COMPILATION=1` for `wakeboardd` | its precompiled shaders are for Apple's GPU; this is its own switch for others |
| The limit after which it ends a silent renderer: 60 s, not 2 | a pipeline that is made for the first time can take 20 s, and the shell does not come back from being ended |
| No rate maps: it asks Metal and gets a no (0x1000B78F4 to 0x1000B7990) | V201 has no table for them; see [picture.md](picture.md), "Foveated rendering" |
| Black instead of the logo at the start | memory ([memory.md](memory.md)) |
| `IOSurfaceLock` around a swap left out | speed ([frames.md](frames.md)) |

Also: `polarisd` is told that the product has no sensor coprocessor (0x25DF41248), and `backboardd`'s brightness control does not
ask `makod` for its state (0x1CEF6ED4C). Both would wait for good. `polarisd`, `makod` and `cvcalibrationd`'s hardware side
restart or end now and then; nothing waits for them any more.

**States.** `wakeboardd` goes Config → Pulse → RealTimeStarting → Run. It leaves Pulse only when SurfBoard asks, and SurfBoard
asks only when it believes that somebody wears the headset ([tracking.md](tracking.md), "Worn"). A picture that stays black with
all programs alive is most often this.

**"A user is active".** With nobody present the display goes off after 30 s. `powerd` counts events with a translation or rotation
as activity, and SurfBoard holds an assertion "User Present" while the headset is worn.

## A picture for each eye

`--vision-eyes` tells `ikernel` the size and the fields of view of the two eyes, as PICO's runtime gives them; the app always
passes it. The two programs ask `ikernel` at a few places instead of their own constants (calls with x16 = 0x56510000 to
0x56530000).

- **Layout.** A drawable is one texture with two layers, one for each eye, as on a real headset; the panel gets them beside each other. CoreRE
  draws both in one pass with vertex amplification.
- **Fields of view** may be asymmetric. **[M]** Icons lie within 1.3 pixels of the calculated place, with the head turned too.
- A made-up touch on the panel belongs to the eye on whose half it is.

## The pose of a picture

PICO's compositor turns a picture by how the head has moved since it was drawn. So the pose must travel with the picture:

1. Each drawable carries the device anchor it was drawn with.
2. Between composite and swap, `wakeboardd` makes a call (x16 = 0x56540000) with its descriptor of up to five layers. `ikernel`
   takes the first anchor in the room, turns it into the axes of the host's room, and keeps it for the swap that follows.
3. It goes on with the frame: `kernel/gpu_link.h`, `gpu-host`, and `IXVP`/`IXVQ` on the display link. The app gets it right before
   the frame.

A picture's kind is *none*, *head-locked* (visionOS's first seconds, a menu that goes with the head) or *room*. The number `room`
changes whenever the axes were laid anew, so an old picture is not shown in new axes. More on the app's side is in
[full-vr.md](full-vr.md).

## Sharing pictures between processes

- **Shared textures.** The layers cross from `wakeboardd` to `backboardd` as Metal's shared texture handles. `gpu-host` names and
  opens them; `ikernel` lets only a process open one that holds its token surface.
- **`IOSurfaceSharedEvent`.** Read from the framework: method 36 makes one, 38 opens it, trap 6 waits, trap 7 sets. The value lies
  in a page that the framework reads without a call. So each process has a thread that keeps the page up to date; without it
  `wakeboardd` never sees a frame as finished.
- **`CreationProperties`.** Metal finds a shared texture's device in the surface's creation dictionary, so `ikernel` keeps that
  one as a value of the surface.
- When a peer closes a socket with unread data, Linux answers ECONNRESET where XNU answers the end of the file.

## Black pictures, and what causes them

| Seen | Cause |
| --- | --- |
| No picture on the panel link | the process that swaps is not the one that serves the link; the front surface is published in shared state |
| Swaps, all bytes zero | the shared event's `signaledValue` does not move (above) |
| Render passes, no draw | textures in a Shared heap are refused: Adreno's optimal images take device memory only |
| Layers without pixels | the pipeline's reflection is refused for one argument only declared, so CoreRE binds no buffer |
| Layers in black | a buffer's `gpuAddress` is not where the memory lies; Adreno reads 0 from an empty address |
| Icons with red and blue exchanged | Qualcomm's driver and format lists ([gpu.md](gpu.md)) |
| No layer ever becomes dirty | shell programs that are told a real headset wait for tracking; it has to say "normal" from the first moment |
| `backboardd` aborts in its frame loop | a pose with state 0 after a good one ([tracking.md](tracking.md)) |
| `backboardd` ends as an app opens | QuartzCore ends its process if a pipeline is refused |

**How to look.** `scripts/boot-gpu.sh` starts visionOS from the shell; `tools/panel.py shot` takes a picture; `--only PROGRAM
--probe ADDRESS:HITS` prints registers at an address. An address outside the shared cache can hit in two programs, as all of them
load at the same place.
