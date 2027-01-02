<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Meta Quest 3

Pision was written for the PICO Space Pro. This tree adds an adaptation for the **Meta Quest 3** (Horizon OS).
It is a source-level adaptation: the Android app, the OpenXR host and its host tests are changed and checked on a
computer, and nothing here has been run on a Quest 3 yet. Read "What is not yet known" before expecting a picture.

## The headset

| | |
| --- | --- |
| Device | `eureka`, model "Quest 3", maker "Oculus" (some builds say "Meta") |
| Processor | Qualcomm Snapdragon XR2 Gen 2: 1 Cortex-X3, 4 Cortex-A715, 3 Cortex-A510 (public specifications) |
| Memory | 8 GB, about half of the Space Pro's 16 GB |
| GPU | Adreno 740 |
| Display | 2064 x 2208 an eye |
| Tracking | six degrees of freedom, hands; **no eye tracking** |
| Runtime | Meta's OpenXR runtime (Horizon OS); `runtimeName` holds "Oculus" |

Nothing in that table was measured here. `docs/pico/headset.md` is what was read from the Space Pro itself.

## What differs, and where it lives

| Subject | PICO Space Pro | Meta Quest 3 | Where |
| --- | --- | --- | --- |
| Device | `swan`, maker "Pico" | `eureka`, maker "Oculus" or "Meta" | `app/xr/src/.../Headset.java` |
| OpenXR launch | `com.picovr.intent.category.VR`, `pvr.*` | `com.oculus.intent.category.VR`, `com.oculus.supportedDevices`, `com.oculus.vr.focusaware`, hand tracking V2 | `app/AndroidManifest.xml` |
| Hand permission | `com.picovr.permission.HAND_TRACKING` | `com.oculus.permission.HAND_TRACKING` | `Headset.java`, `XrActivity.java` |
| Eye permission | `com.picovr.permission.EYE_TRACKING` | none asked: the Quest 3 has no eye tracking | `Headset.java`, `XrActivity.java` |
| Controllers | PICO 4 profile | Meta Touch Plus (`/interaction_profiles/meta/touch_controller_plus`) and the Oculus Touch profile | `app/xr/jni/xr_host.c`, `create_actions` |
| Refresh rate | highest offered (90 or less) | highest offered at or below 90 Hz: 72, 80 or 90, not 120 | `app/xr/jni/xr_quest.h`, `create_session` |
| Gaze | the runtime's eye ray | the head's forward direction; a pinch from the tracked hand still selects | `xr_full.h`, `xr_ray.h` (already fell back without eyes) |
| Boundary | PICO's VR boundary | Quest's guardian boundary; the passthrough feature `com.oculus.feature.PASSTHROUGH` is declared optional | manifest, runtime |
| Memory floor | 13 GiB (`MemTotal`) | 6 GiB: the headset has 8 GB in all | `Headset.memoryMinimum()`, `HeadsetCheck.java` |
| Starting picture | 2016 pixels across an eye, PICO's nominal eyes | 1600 pixels across an eye, ikernel's neutral eyes until the runtime's own are known | `Headset.across()`, `VisionStart.java`, `VisionMode.java` |

### What was already portable

- **No runtime SDK.** The host uses only the Khronos loader and standard OpenXR calls. Meta's runtime offers
  `XR_KHR_android_create_instance`, `XR_KHR_vulkan_enable2`, `XR_FB_passthrough`, `XR_EXT_hand_tracking`,
  `XR_FB_display_refresh_rate` and `XR_KHR_composition_layer_color_scale_bias`; each optional extension is already
  checked before it is enabled.
- **Without eyes.** `xray_wearer` and `xray_head_points` already let a head that has never seen eye tracking point and
  click. `XR_EXT_eye_gaze_interaction` is optional; where it is absent or not supported the gaze comes from the head.
  `XR_EXT_user_presence` is enabled only if the runtime offers it and falls back when the instance refuses it; without it
  the moved head and the pinch still count as worn.
- **Passthrough.** A failed passthrough layer falls back to `XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND` or to black.
- **Pictures.** `gpu-host` draws into the runtime's images where it can (`xr_direct.h`) and copies otherwise. The copy
  path uses only `VK_ANDROID_external_memory_android_hardware_buffer` and sync files.
- **Instruction compatibility.** `fwprep` reads `AT_HWCAP` on the device at install and rewrites pointer
  authentication, RCpc and LSE2 where the processor lacks them. Nothing in the firmware patches is tied to the Space
  Pro's SM8850P.
- **Kernel.** `ikernel` needs no root: seccomp, memfd and futexes across processes are what iDroid already uses on
  Android. The memory policy reads `/proc/meminfo`; `GfxTotal` is used only where a kernel has that line.

## Build

The full list is in [dev-setup.md](../dev-setup.md). The guest programs inside visionOS still need an Apple Silicon Mac
with Xcode; `ikernel`, `gpu-host`, the OpenXR host and the app also build on Linux.

```sh
set -e
scripts/gpu-sources.sh
(cd work/src/reims-vgpu && rustup target add aarch64-linux-android)
scripts/build-gpu.sh
(export PATH="$HOME/.local/share/pision-mesa-venv/bin:/opt/homebrew/opt/bison/bin:$PATH"
 PANVK=none scripts/build-gpu.sh driver)     # libidroid_vulkan.so and Mesa's Turnip (Adreno)
scripts/build.sh                            # ikernel
scripts/build-xr.sh                         # OpenXR host: libpisionxr.so, and quest_test among the checks
# inside visionOS, on a Mac: build-audio, build-dns, build-arkit, build-vision-installer, build-vision-apps
scripts/build-apk.sh                        # build/apk/idroid.apk, package dev.pision.panel
```

`build-xr.sh` runs the new checks on the computer: `app/xr/tests/quest_test.c` (runtime name, refresh-rate choice) and
the Meta scenario in `app/xr/tests/host_test.c` (Touch Plus and Oculus Touch bindings suggested, 90 Hz asked of a runtime
that offers 72, 80, 90 and 120). `scripts/test-java.sh HeadsetTest HeadsetCheckTest` checks the device table and the
starting picture. The GPU floors are the ones in [gpu/README.md](../../gpu/README.md); build the adapter and Turnip so
`AUTO` can try the system driver first and then the bundled one.

## Install and first start on a Quest 3

1. Enable Developer Mode for the headset (Meta Horizon app), connect it by USB and allow USB debugging. `adb devices`
   shows the headset.
2. In the headset's settings turn on **Hand tracking**; the Quest must be worn to start an immersive activity. The
   runtime asks for hand-tracking permission on the first start.
3. Lift Android's child-process limit. `SetupActivity` shows the generic Android steps for a Quest (the PICO switch is
   not used). From a computer the same three commands are:

   ```sh
   adb shell device_config set_sync_disabled_for_tests persistent
   adb shell device_config put activity_manager max_phantom_processes 2147483647
   adb shell settings put global settings_enable_monitor_phantom_procs false
   ```

4. Install the APK and open Pision from the library. The guide downloads visionOS 27.3 (24N311) or takes an IPSW
   already on the headset, then installs it. The first start compiles pipelines and takes minutes; keep the headset on.
5. Look at the log while it starts:

   ```sh
   adb logcat -s PisionXR:V
   ```

   Lines that show the adaptation took effect: `runtime: Oculus ...`, `bindings for
   /interaction_profiles/meta/touch_controller_plus: 0`, `refresh rates: ... asked for 90 Hz: 0`, and
   `input: gaze from the eyes 0% of frames, from the head 100%`. `the room can be shown: a passthrough layer` is what
   the room should say; `no, black instead` is the fallback and still shows visionOS's picture.

Select with a tracked hand's pinch while looking with the head, or point a controller and pull its trigger. The left
controller's menu button is "back to the 2D panel". The right controller's system button belongs to Horizon OS.

## Setup and the GPU probe

On the Quest 3 used for bring-up (Horizon OS, Android 14, build `UP1A.231005.007.A1`, 7,943,084 kB of `MemTotal`) the
system froze twice when `SetupActivity` opened and ran its GPU check, before any firmware was unpacked:

- `libgpuhost.so` started at 12:21:33.105 and loaded `/vendor/lib64/hw/vulkan.adreno.so` (AdrenoVK 0837.0.9, API 1.4.0)
  through the `AUTO`/system attempt. It exited around 12:21:34. `MemAvailable` stayed between 2.5 and 3.0 GiB, Pision's
  RSS was 130 to 132 MiB, and `libfwprep.so` never appeared; `files/vision/fwprep.log` stayed 0 bytes from 10:39.
- No `lmkd`/OOM, `Watchdog` or kernel panic text was logged. `logcat` and `dmesg -w` both stopped abruptly (12:21:36.618
  and kernel uptime 1762.1 s) while VRShell was loading its home environment after the setup panel replaced the
  immersive activity. The device came back with boot reason `reboot` (an earlier captured freeze ended the same way
  right after `MrVisionManager pause.`).

`SetupActivity.askGpu()` therefore treats the GPU as usable on the Quest 3 without starting `gpu-host`; PICO keeps its
probe. The driver is still chosen and tried for real when visionOS starts. This is a workaround to let installation be
reached, not a diagnosis of the system freeze.

## What is not yet known

These are the things a first run on a Quest 3 has to establish; none is claimed as working:

- **Whether it boots under Horizon OS.** The real runtime's seccomp, memfd and futex behaviour under Pision's permission
  model, and whether the app can keep several hundred guest processes alive. The host tests use a fake runtime and fake
  Vulkan, not Horizon OS.
- **Memory.** 8 GB is half the Space Pro. The memory policy adapts to what `/proc/meminfo` says, but Android's low
  memory killer may end Pision while visionOS holds its graphics memory. `files/vision/root/private/var/idroid/memory.log`
  and `graphics balance` in `gpu-host.log` are where to look. The 1600-pixel default and the 6 GiB floor are conservative
  choices, not measurements; they may need lowering further or raising.
- **GPU.** Adreno 740 on Vulkan 1.3 has not run `metal2vulkan`. If the system driver is below its floor, select or build the
  bundled Turnip driver (`build-gpu.sh driver`, then the Settings driver choice); the adapter and Turnip paths are the
  ones `AUTO` already tries.
- **Tracking quality.** Head gaze with hand pinch is coarser than Vision Pro's eye gaze. `guest/arkit` still builds
  Apple's ARKit joints from the 26 OpenXR joints; the rig was tuned against PICO's hand poses. Hand tracking must be
  enabled in the headset's settings; controllers work through the suggested Touch Plus bindings.
- **No eye tracking on Quest 3.** `XrEyes.nominal()` gives another headset ikernel's neutral eyes; the runtime's real
  per-eye views are learned in the first session and used from the next start. `EYES_MS`/`EYES_AGAIN_MS` wait for them,
  as on PICO.
- **Passthrough and focus.** Meta's menu takes the front through `com.oculus.vr.focusaware`; `xr_slow.h` and
  `VisionHandoff` are unchanged and were tuned on PICO. If the runtime does not offer `XR_EXT_user_presence`, a headset
  taken off is noticed from the head's movement and gaze alone.
- **Packaging.** Prebuilt releases are still PICO packages. A Quest build is built from this tree with the same
  application id as a developer package (`dev.pision.panel`); the release id and store metadata are unchanged.

## Sources

- Khronos OpenXR: [Meta Touch Plus profile](https://registry.khronos.org/OpenXR/specs/1.1/pdf/xrspec.pdf),
  `XR_META_touch_controller_plus`, path `/interaction_profiles/meta/touch_controller_plus`, and the Oculus Touch profile
  it supersets.
- Meta: [Common Issues and Diagnostics](https://github.com/meta-quest/agentic-tools/blob/main/skills/hz-vr-debug/references/common-issues.md)
  (hand-tracking permission, passthrough feature declaration), read 2027-01-01.
- SDL: [OpenXR / VR Development with SDL](https://raw.githubusercontent.com/libsdl-org/SDL/main/docs/README-xr.md)
  (Quest manifest category, supportedDevices, focusaware, hand-tracking version), read 2027-01-01.
