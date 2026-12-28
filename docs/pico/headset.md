<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# What the PICO Space Pro offers

Read from the headset itself: PICO OS 6.3.3, Android 16. How Pision uses it is in [docs/vision](../vision/README.md).

## The machine

| | |
| --- | --- |
| Processor | Qualcomm SM8850P, eight Oryon cores: 0 to 5 up to 3.63 GHz, 6 and 7 up to 4.61 GHz |
| Kernel | 6.12, pages of 4 KiB, 39-bit addresses (its configuration: `adb shell zcat /proc/config.gz`) |
| Memory | 15.0 GiB, and 20 GiB of compressed swap. About 6 GiB available with nothing open |
| GPU | Adreno 840, Qualcomm's driver, Vulkan 1.4.295 (`spikes/vkprobe.c` prints the limits and extensions) |
| Display | 90 Hz. For OpenXR 3840 x 3552 an eye; the runtime recommends 2592 x 2400 |
| Screenshots | `adb screencap` fails, for the display is `FLAG_SECURE`. Use `tools/panel.py shot`, which takes visionOS's own picture |

**Processor.** It has everything that visionOS's code uses without asking: LSE, LSE2, RCpc, pointer authentication, JSCVT, BF16, I8MM.
It has no Apple AMX, no SME and no MTE; `ikernel` says so to the guest, which then does not use them. fwprep therefore rewrites no
instruction for this headset. Pointer authentication is switched off for guest code with `PR_PAC_SET_ENABLED_KEYS`.

**Kernel.** An app may trap system calls with seccomp, map memory that is writable and executable, and use memfds with futexes across
processes. That is all iDroid's way of working needs, without root.

**GPU.** Present: `dynamic_rendering_local_read`, `device_fault`, `mesh_shader`, `fragment_density_map`, `multiview`, and images over
`AHardwareBuffer`. Missing: `fragment_shader_barycentric`, `fragment_shader_interlock`, `external_memory_host`,
`image_drm_format_modifier`, `shader_tile_image`, 64-bit floats.

**Memory of the GPU.** An app opens `/dev/dma_heap/system` and no other heap, and not `/dev/udmabuf`. A linear image over a dma-buf is
refused by the driver's queries and works all the same (measured with `spikes/memprobe`:
[memory.md](../vision/memory.md), "One memory for a surface: tried, not used").

## Android's limits

- **Child processes.** Android ends an app's processes beyond 32, and visionOS needs hundreds. The limit is lifted once from a computer,
  with `adb shell settings put global settings_enable_monitor_phantom_procs false`, or with the switch in the developer options.
- **Immersive activities.** PICO starts one only while the headset is worn, and wants its boundary confirmed
  ([full-vr.md](../vision/full-vr.md), "The boundary").
- **Volume.** Each app has a media volume of its own ([sound.md](../vision/sound.md)).

## OpenXR

PICO's runtime 2.2.0 is found by the Khronos loader through the standard brokers. No SDK of PICO's is needed. The host
writes the extensions that it offers into the log at each start (`PisionXR`, "runtime extensions").

What the immersive activity's manifest needs:

- `<meta-data android:name="pvr.app.type" android:value="vr">` and `pvr.sdk.version` = `OpenXR`;
- the categories `org.khronos.openxr.intent.category.IMMERSIVE_HMD` and `com.picovr.intent.category.VR`;
- the permissions `org.khronos.openxr.permission.OPENXR` and `OPENXR_SYSTEM`, and `<queries>` for the two brokers.

**Hands and eyes** have PICO's own permission names, which the wearer is asked for: `com.picovr.permission.HAND_TRACKING` and
`com.picovr.permission.EYE_TRACKING`. Android XR's names do not exist here. What the runtime then gives, and how good it is:
[tracking.md](../vision/tracking.md).

**An app cannot hand the compositor a buffer of its own.** Swapchain images belong to the runtime. gpu-host draws into them all the same,
by opening the memory they lie in ([frames.md](../vision/frames.md), "Drawn into PICO's images").
