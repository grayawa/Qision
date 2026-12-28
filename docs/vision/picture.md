<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# The picture: sharpness, colours, environments, foveation

**[M]** was measured, **[R]** read in the firmware, **[C]** calculated or simulated, **[I]** inferred. Measurements were made on the
PICO Space Pro without a wearer, mostly one start for each value: they give the order, not a few percent.

## Size

Each eye's picture has **2016 x 1712** pixels (`VisionStart.ACROSS` is the one place). PICO's runtime reports 95 x 86 degrees for an
eye, a recommended picture of 2592 x 2400, and a display of 3840 x 3552.

| An eye's picture | Pixels a degree in the middle | gpu-host's graphics memory |
| --- | --- | --- |
| 1680 x 1680 | 13.4 x 15.7 | |
| **2016 x 1712** | 16.1 x 16.0 | 1402 MiB |
| 2592 x 2208 | 20.7 x 20.7 | 1877 MiB |

With the head turning and the GPU at 726 MHz **[M]**:

| | White Sands, 2016 | White Sands, 2592 | Safari, one window, 2016 |
| --- | --- | --- | --- |
| New pictures a second | 56.7 | 30.3 | 34.6 |
| The picture's command buffer | 9.9 ms | 15.6 ms | 5.2 ms |
| wakeboardd's composite | 1.2 ms | 1.95 ms | 0.4 ms |

- **Why 2016.** 2592 shows windows sharper and has the time for them, but an environment falls to half the pictures.
- **Not square.** The view is wider than high; 2016 x 1712 has as many pixels a degree down as across.
- The rest of the way loses nothing: the copy is one to one, and PICO's compositor enlarges the picture once, by about 1.9 times.
- The size is fixed at visionOS's start. For another one put `--panel` and `WxH@264` (both eyes, `5184x2208`) on two lines of
  `ikernel.args`.
- The compositor's own sharpening, `XR_FB_composition_layer_settings`, is not used.

## The layer's mip levels

visionOS draws a window into a layer that is much finer than the picture, 3.3 texels for a pixel at 2016 **[M]**, and reads it with a
trilinear filter between two mip levels. The coarser of the two is coarser than the picture, so small text loses contrast. CoreRE adds
a bias to the level, from `CARELodBiasStartValue` (the whole picture) to `CARELodBiasEndValue` (where a rate map leaves pixels out).

fwprep sets both to **-0.5** in backboardd's managed preferences (`tools/fwprep/vision_render.go`).

| Picture and bias | Contrast of small text **[C]** | Shimmer **[C]** |
| --- | --- | --- |
| 2016, 0 | 33 % | 0.031 |
| **2016, -0.5** | 44 % | 0.050 |
| 2016, -1 | 53 % | 0.066 |
| 2016, the best filter there is (Lanczos) | 47 % | 0.046 |
| 2592, 0 | 45 % | 0.031 |

On the headset the names in the Home View got about the fine detail they have at 2592, for about a tenth more GPU work **[M]**. It
works for layers only, not for environments.

## Colours

**visionOS draws for a Display P3 display**, with sRGB's curve, and its surfaces do not say so. Taken for sRGB, red, green and skin come
out too pale; greys are the same. So the host tells PICO's runtime P3 with `XR_FB_color_space` (`app/xr/jni/xr_colour.h`). A
runtime that does not list P3 is told nothing.

The way: an app's layer in 10 bits, RealityKit in linear light, the eye's picture in `BGRA8Unorm_sRGB`, wakeboardd's composite, a
32-bit surface, our swapchain in `R8G8B8A8_SRGB`. Nothing is converted twice.

What is not right:

- **Highlights above 1 are cut**, with no tone map before it: bright glass edges and HDR video are flat white.
- **Edges in 10-bit windows.** `metal2vulkan` mixes two texels of an `_sRGB` format as codes, not as light: half way between black and
  white it gives 127 where Metal gives 188. Light text on dark is a little thin.
- **Night Shift** has no effect: its matrix does not reach the picture for the eyes.
- visionOS's white point and dimming are not applied. The brightness is PICO's.

`tools/colour-chart/` has 145 patches with computed bytes ([README](../../tools/colour-chart/README.md)). Through the translator on a
computer each is right to 1 of 255 **[M]**. On the headset: open `chart.html` in visionOS's Safari and take `tools/panel.py shot`;
sRGB red must be 234, 51, 35.

## Environments

They are opened from the lowest of the three tabs at the left of the Home View. They are MobileAssets of the type
`com.apple.MobileAsset.SystemEnvironmentAsset`. The firmware brings White Sands, Cinema, Morning Light and Fall Light; visionOS
downloads the others from Apple when they are chosen, without an account **[M]**. How far one surrounds the wearer is set with the
crown's dial ([full-vr.md](full-vr.md)).

What had to be made for them:

| Seen | Cause | Repair |
| --- | --- | --- |
| no landscape | RealityKit shares meshes through a Metal buffer over an IOSurface, and ours gave none | `newBufferWithIOSurface:` in the Metal bundle |
| right eye black, square blocks at the edge | the mask is drawn for both eyes by vertex amplification, which our device denied | vertex amplification in the runtime |
| purple glass over an environment | the size of a pass's tiles was not sent to the host, which took 32 for 16 | the message carries it |
| blue glass in the right eye | both eyes in one texture | a layer for each eye ([display.md](display.md)) |
| materials refused | their functions ask for barycentric coordinates, which the Adreno 840 does not offer, only to see whether one is below zero | the translator answers that itself |

`fsMRLighting` is refused; by its name it lights the real room.

Downloaded environments are large: Bora Bora over three app windows leaves 1.75 GB of memory **[M]**.

## Light for objects

visionOS lights an app's 3D objects by what its cameras see. There are none here, and it would take the room for nearly dark: the
multiplier of the image-based light is between 0.01 and 0.25 in the shared space **[M]**, and 0.104 by the firmware's own rule for a
brightness that no camera corrects. Objects would look black.

- **What is there.** fwprep sets `EnableDynamicIBLLighting = false` for `com.apple.RealitySimulation` (`tools/fwprep/vision_render.go`). The
  system then uses its reference light, the same in every room. An explicit value already there wins. An environment brings its
  own light.
- **What is missing.** The light of the real room. PICO gives an app no camera pictures; an estimate of the light would have to come
  from its runtime and go to visionOS in the place of the camera's. ARKit's `environmentLightEstimation` is not among the services that
  `arkitd` opens here.
- **Where to begin.** The extensions that the runtime offers (`PisionXR` in the log, "runtime extensions"), then an algorithm in `arkitd` as for
  the gaze ([tracking.md](tracking.md), "The bundle in arkitd"). A brightness alone is not enough: CoreRE also wants the camera's tone curve.

## Foveated rendering

Not supported yet: every eye's picture has the same density everywhere.

- **What is there.** The gaze in `arkitd` ([tracking.md](tracking.md), "The gaze") and a layer for each eye, which visionOS's own foveation
  needs. A first implementation was taken out again: a fixed map gave time in White Sands only, and with visionOS's own policy the text
  beside the look was soft. What it showed is below.
- **What is missing.** Rate maps in the Metal bundle and the two GPU sources, a policy table for V201, a composite that straightens the picture,
  and a middle that is sharp enough at less than the cost of 2016 x 1712.
- **Where to begin.** The answer of Metal to wakeboardd, next paragraph; `tools/fwprep/shaders/composite.metal` and `vision_composite.go` for
  the composite; `reims-vgpu` and `metal2vulkan` for the maps ([gpu/README.md](../../gpu/README.md)). PICO's own foveation does not
  help (below).

**What every start still uses.** wakeboardd asks Metal whether there are rate maps (four words at 0x1000B78F4 to 0x1000B7990), gets a
no, and draws without them. The environment's temporal anti-aliasing follows that answer (0x263300010 and 0x2633034C8). **[C]** Whoever
lets Metal say yes again has to give V201 a policy table first (`hmd.gaze-display-manager.state.short-loss-growth-policy-table-file`).
It has an empty one, and wakeboardd reads its last row at the first client all the same, 20 bytes times 2^32 away.

### How visionOS does it

- The program that draws makes a Metal rasterization rate map for each picture: a smaller target, drawn denser where the eye looks
  (CompositorServices, with sizes from DisplayWarpSupport). The gaze comes from ARKit, the policy from a table of wakeboardd's
  (`hmd.gaze-display-manager.state.*`), and the map's data goes to wakeboardd with the picture.
- V201's composite does not straighten such a picture. Ours did, with the map's data as a second binding for each eye.
- Two eyes in one texture have no maps: CompositorServices refuses the layer (error -6). So it needs a layer for each
  eye, which visionOS has here.
- Vulkan has no curved viewport. A map was drawn as rectangles, one or three pieces an axis, and each draw repeated for each.
- A map belongs to its picture. A reset while a picture still uses it has to make a new one, or a picture is straightened with
  the next one's map.

### What a sharp middle takes

The first maps were softer than 2016 without a map, also where one looks. The middle has to be copied pixel by pixel: in a simulation
of small text a middle half a percent too small keeps 51 % of the detail, no better than 2016 everywhere **[C]**. Three things stood in
the way and were changed:

1. **Our cut** put coarser tiles into the middle's piece. The longest run of whole or nearly whole tiles became a piece of its own.
2. **The screen.** visionOS makes its maps for the largest screen that wakeboardd names, 6528 x 5120, where a tile of 32 pixels does not
   fall on whole pixels of ours. fwprep named 2592 x 2208.
3. **The mip levels** were read coarser under a map; see above.

**The densest value of the policy must fit the screen.** Above about 20.6 pixels a degree DisplayWarpSupport ends backboardd at its
first picture, again and again **[M]**.

### What it gave

visionOS's own policy on a screen of 2592 x 2208, the Home View with the head turning **[M]**:

| | 2016, no map | the map | 2592, no map |
| --- | --- | --- | --- |
| New pictures a second | 31.6 | 34.4 | 32.1 |
| The main pass | 2.29 ms | 2.80 ms | 3.78 ms |
| The composite | 0.48 ms | 0.91 ms | 0.76 ms |
| Picture, composite and copy | 3.08 ms | 4.55 ms | 5.85 ms |
| gpu-host's graphics memory, head still | 1037 MiB | 1412 MiB | 1696 MiB |

- **A map that does not follow the gaze is not worth it.** One density everywhere needs 61 % of the pixels **[C]**, but it was blurrier
  than 2016 without a map and cost more in windows **[M]**: the vertices are drawn once for each rectangle (344,000 in the Home View).
  Only White Sands, where the pixels are the cost, gained.
- **Beside the look it was soft:** names had 13 % of the detail of 2592, where 2016 has 62 % **[M]**.
- **The delay.** A jump of the eyes is seen late by the whole chain ([frames.md](frames.md)). A sharp area that covers what the
  uncertainty of the gaze and a following eye need is enough for a slow eye, not for a jump.
- **PICO's own foveation** (`XR_FB_foveation`) works on the app's swapchain, into which we only copy. There is nothing to gain.
- With maps visionOS turns on the environment's temporal anti-aliasing, which costs GPU time as well.
