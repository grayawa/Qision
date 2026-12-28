<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Sound

**[M]** was measured, **[R]** read in the firmware or a log, **[I]** inferred.

## The way of a sound

```
app in visionOS → audiomxd (mix, normalizer, volume, speaker graph) → our driver → /dev/idroid-audio
→ ikernel → files/vision/audio.sock → AudioLink (Android's AudioTrack) → PICO's spatializer → speakers
```

- **The driver** is an `AudioServerPlugIn`, `guest/audio/idroid_audio.c`, iDroid's with a build of its own for visionOS
  (`scripts/build-audio.sh`; an iOS build is not loaded). The app copies it to `/Library/Audio/Plug-Ins/HAL` at each start.
- **On a headset the speaker** has four channels, Float32, and 44.1 or 48 kHz; it starts at 44.1. The link carries stereo.
- **`AudioLink`** plays with a cushion of 25 ms in the low latency mode. PICO puts the track on its spatializer.
- `XrActivity` holds the link while it is in view. visionOS's audio breaks off during its first seconds, so the app keeps it silent
  until the first picture (`AudioQuietStart`).

## What visionOS needed

Without these the speaker is silent or sounds wrong.

| What | Why | Where |
| --- | --- | --- |
| One value for `acoustic-id` (10001) | the firmware's device tree names five, for several builds of the headset; iBoot leaves one. With the list audiomxd finds no tuning and plays to its null device | `tools/fwprep/vision.go` |
| 44.1 kHz offered by the speaker, and first | Virtual Audio builds on its own null device, which runs at 44.1, and keeps only rates that both have. It builds the speaker's graph once, at the rate it finds | `idroid_audio.c` |
| `VADBlockSize` = 480 | the speaker's graph has a fixed slice of 480 frames, the device runs 441 (10 ms at 44.1 kHz) by itself, and the graph refuses every such cycle | a preference, `tools/fwprep/vision_audio.go` |
| Four channels | the tuning's graph has four outputs | `idroid_audio.c` |
| A speaker graph of our own | Apple's is tuned for the Vision Pro's drivers: a crossover and a speaker protection, which put nearly all of a tone on one side | `tools/fwprep/vision_audio.go`; the originals stay beside it as `.orig` |
| `speaker-eq-0` and `-1` | a real unit has its calibration there; ours are flat | `tools/fwprep/vision.go` |

**The four outputs** are left, left, right, right. The driver folds them by side (`guest/audio/downmix.h`). The iPad's fold is another.

**Polaris and the user experience manager are not needed for sound**, although Virtual Audio asks both **[M]**.

## Volume

**Android's media volume is the one control.** visionOS has a volume of its own that starts at 0.5, which is 17.6 dB down: the curve is
60 * (1 - sqrt(v)) dB. So the app sets it to **0.9** once in each start (`VisionVolume.java`); after that it is the wearer's.

- Not 1.0: audiomxd's normalizer lifts a full-scale tone by about 2 dB, which clips there. At 0.9 (-3.1 dB) it does not **[M]**.
- The normalizer is Apple's own and stays. It adds 4.5 dB as a tone begins and 1.3 dB once it is steady, for a tone at -12 dBFS.
- Virtual Audio logs `Final SW Volume = 0.000000 dB`. That is its own volume, not the system's.
- **PICO OS keeps a media volume for each app.** `AudioManager` in an app reads and sets that one, not the one that the headset's keys
  change **[M]**. So the app sets no volume of Android's.

## Loud sound

With a 16-bit driver the system cuts loud sound off: 2.9 % of the samples of a film trailer are then at full scale. So the driver takes
Float32 and has a limiter (`guest/audio/limiter.h`): it looks 2.9 ms ahead, turns both sides
down together, and bends the last 2 dB under -0.3 dBFS. Sound under -2.9 dBFS passes unchanged.

On the headset, 22 s of the same trailer **[M]**: no sample at full scale, and -9.0 instead of -7.8 LUFS. The limiter adds about 3 ms,
which the driver reports as its latency. `kLimiterOver` is the number to change if loud passages should be cleaner.

Apple's own peak limiter as a box in our graph gives no sound at all **[M]**.

## The microphone

Not supported yet.

- **What is there.** iDroid's: `MicLink.java` records and writes into a pipe, ikernel shows it as `/dev/idroid-mic-pcm`, and our driver
  offers an input device, `DigitalMic`, when the pipe is there.
- **What is missing.** The pipe is made for iOS only (`MicLink.prepare` in `GuestFiles.java`), and only `MainActivity` starts the recording.
  A package for others does not have Android's permission for the microphone. Inside visionOS only the speaker is prepared
  ("What visionOS needed"); the input has no such preparation.
- **Where to begin.** The call in `GuestFiles.java`, a `MicLink` in `XrActivity`, and the list of permissions in `scripts/build-apk.sh`
  and `scripts/check-release.sh`.

## Testing

- `limiter_test.c` and `downmix_test.c` run before every build of the driver.
- `scripts/test-audio.sh` plays a tone (`tests/guest/tone.m`) and records the link; `tools/panel.py listen` records alone. A background
  job may only play as Ambient with MixWithOthers: Playback is refused (-15686).
- `adb logcat -s iDroidAudio` has the format, the latency and the underruns of every burst.
- Whether anything can be heard, while the app holds the link: `adb shell dumpsys media.audio_flinger`, "Signal power history" of the
  first thread, a value for each second. The notes of Pision Test are at -36 to -41 dB there, silence is under -80 **[M]**.
- An app that stops its `AVAudioEngine` must stop its player nodes, too: they go on saying that they play, and `play()` then does
  nothing. A Mac does the same **[M]**.

## Spatial sound and delay

visionOS renders its spatial sound itself, and PICO's spatializer works on the result. The delay from visionOS's mix to the ear is 60 to
80 ms by the buffers **[I]**. In Safari the sound is 2 to 6 dB louder than the file, with a curve over the frequencies **[M]**, which
fits visionOS's spatial rendering **[I]**.
