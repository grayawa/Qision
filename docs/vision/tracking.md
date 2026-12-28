<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Head, hands and eyes

The head, both hands and the gaze come from PICO's runtime and enter visionOS inside Apple's own tracking daemon, `arkitd`. The shell,
RealityKit and every app then get them as on a Vision Pro, and look and pinch are worked out by visionOS itself.
visionOS 27.3 (24N311) on a PICO Space Pro.

Marks: **[M]** measured, **[R]** read in the firmware, **[C]** read in our code, **[I]** inferred.

## The road

| Step | On a Vision Pro | Here |
| --- | --- | --- |
| Sensors | cameras, inertial sensor, a clock device | none that an app may read: PICO gives finished poses and no camera pictures |
| Algorithms in `arkitd` | subclasses of `ARAlgorithm`, each with its outputs, run by Polaris | **ours**, in a bundle (`guest/arkit/`) |
| Services | `com.apple.arkit.service.*` | Apple's, unchanged |
| Clients | ARKit in the shell or in an app | Apple's, unchanged |

PICO's result goes in at the narrowest place that is open, the algorithm. Everything after it stays Apple's: the services, the
question for permission, the access for the app in front, the delivery. In between lies a device of `ikernel`:

```
PICO's OpenXR runtime → app/xr/jni (record 'IXTR', 90 a second) → panel link → kernel/vision_tracking.*
  → IOKit service PisionTracking → guest/arkit in arkitd → Apple's services → NaturalInputSupport, apps
```

**When `arkitd` does not come up**, the head stands still and nothing can be tapped. The app then writes "visionOS is up and
arkitd has asked for no tracking" into Android's log. Nothing starts again by itself.

## The bundle in arkitd

- **[R]** `arkitd` can load added algorithms from `/System/Library/ARKit/Bundles`. Shipped systems keep that door shut, by
  `ARInternalOSBuild()` and by a preference. Two patches leave out both questions, there and nowhere else.
- One output belongs to one algorithm, and which of two gets it is chance. So Apple's own for the gaze, the hands and the world
  are put on `arkitd`'s own list of algorithms to leave out (`algorithmRestrictions`, a patch). Without cameras they cannot run
  anyway.
- The services look for "a kind of" Apple's class. Ours are subclasses made as plain `ARAlgorithm`s, because Apple's own `init`
  wants cameras. Every method that Apple's class adds and a service may call has to be answered by us. **[M]** One that is not
  answered makes a client wait for good, or crashes `arkitd` (`latestError`).
- `arkitd` waits for two camera sessions at its start, without a limit. Patches skip these waits. Which services it opens is a
  list on its stack; ours has authorization, world tracking, prediction, gaze and hands.
- **Delivery.** An algorithm hands in each result when it comes (`ps_writer_acquire`, `…_relinquish`, `…_publish`), so no clock is
  needed. **[M]** 90 a second on the headset, 0.11 ms later at the observer (median). Writing starts at `didSubmitGraphsToPolaris`
  and ends at `willRemoveGraphsFromPolaris`. A running algorithm must give back the same graph object when it is asked again. If
  Polaris refuses a graph, `arkitd` aborts.
- **Demand.** An algorithm opens `ikernel`'s device with its graph and closes it with it. So nothing leaves PICO's runtime that
  nobody asked for: the host does not even ask the runtime for a kind of tracking without a client.

## The record

`kernel/vision_tracking_layout.h` is the layout, in plain C, for the host, `ikernel` and the code in `arkitd`. Version 1 is fixed:
later ones use spare bytes or append.

- **`IXTR`**, 2304 bytes, one for each XR frame: times, whether the headset is worn, the state of the tracking, the head with its
  speeds, the unfiltered gaze, and for each hand 26 joints, the pinch, its strength and the wrist's speeds. Every pose **and every
  velocity** is in the axes of the host's room: x right, y up, -z ahead, metres and radians. What is not known is zero, and its
  flag says so.
- **`IXHN`**, 72 bytes, 200 a second: the head as it is *now*. A frame's pose is for the moment it will be seen, and Apple's
  predictor looks ahead by itself.
- **The room.** OpenXR's `LOCAL` space jumps when the wearer recentres. The host takes known jumps out (`app/xr/jni/xr_room.h`);
  an unknown one raises a number in the record.
- **The device** `PisionTracking` can be opened by `arkitd` alone: the process that launchd started from `arkitd`'s own file. Its
  memory is mapped read only, holds the last 8 records and is zeroed for a kind of tracking when its last reader goes.

**What PICO gives [M]:**

| | |
| --- | --- |
| Prediction | 36 ms ahead in the middle, 19 to 53 for 90 % of the frames |
| Head | good to 0.6 mm over that time |
| Gaze | one ray for both eyes, present in about 90 % of the frames, most gaps under half a second. Its own time stamp is useless (always 255 ms or older) |
| Hands | 30 samples a second, 32 to 59 ms old when asked for. Between two poses, one camera period apart, the answer lies on a line; beyond about 100 ms after the picture nothing newer comes. All joints always say "tracked"; velocities are never given |
| Planes | want the permission `SPATIAL_DATA`, which the app does not ask for. Anchors open without one, environment depth does not start |

As no velocity of a hand comes, the host asks for the wrist 20 ms before and after the moment as well and takes the faster way of
the two (`app/xr/jni/xr_record.h`).

## The head

Apple's predictor starts from a state of the head that an algorithm gives, and goes on with the samples of the inertial sensor.
There are two predictors, the compositor's in its own process and one in `arkitd` for apps.

- `guest/arkit/head.m` makes that state from `IXHN`. Its layout was found by giving Apple's functions states with known contents
  (`guest/arkit/predictor_state.h`).
- `ikernel` is the inertial sensor (`AOP_imu`, `kernel/vision_imu.h`): PICO gives its sensor to no app, so 800 samples a second
  are worked out from the head's speeds.
- The predictor refuses to answer without the sensor's noise, the direction of gravity, a calibration with the sensor's
  parameters, the headset's first camera, or any samples at all. Its world has z up, wants degrees a second and g.
- **[M]** In Docker with a made-up head, the whole chain is right to 0.02 mm for the compositor and 0.2 mm for an app, up to 45 ms
  ahead. With noise added to the poses the predictor alone is off by 0.45 mm and 0.09 degrees at 30 ms, better than carrying the
  pose on by its speeds (0.66 mm, 0.23 degrees).

**When a prediction is missing [R]**, RealitySimulation tries the current time, then reuses the last pose, then makes one fixed to
the head. State 0 or 4 after a good one ends the shell, so nothing may answer with a fixed pose in between. The test for it is
`build/tracking-test/pose-miss`, made by `scripts/build-tracking-test.sh`.

**The travel mode** stays answered by a patch: `backboardd` asks for it while it starts and `arkitd` waits for `backboardd` at the
same moment, so both would hang.

## The hands

visionOS takes its pinches from both hands, and an app gets them through ARKit's hand tracking once the wearer has allowed it in
visionOS's own dialog ("Privacy"). `guest/vision/test-app` has a page that draws them.

`guest/arkit/hands.m` makes three outputs from each record: the message with the joints (through Apple's exported setters), the
state for predictions (`guest/arkit/hands_state.h`), and a correction, which is zero.

- **Joints.** OpenXR has a palm that ARKit has not, ARKit two joints of the forearm that nobody sees. These are guessed from the
  wrist and marked with confidence 0.
- **Apple's hand rig** (`guest/vision/hand_rig.h`). The state wants 35 angles and 27 bone lengths. `hand_rig_solve` finds the ones
  with which Apple's `getRigTransformsFromEulerPose` gives PICO's joints back. The rig's own numbers are Apple's and are not in
  the repository: the code asks the function once for each hand. A joint lies as `rest * Rz * Ry * Rx` in its parent; the rig
  hangs from the index finger's knuckle, not from the wrist. **[M]** Worst joint 1 to 2.7 mm over made-up hands of all sizes and
  poses. The rig has no angle for where a finger starts at the wrist, so these five joints lie where Apple's model has them.
- **Apple's predictor** takes the mean of the states of the last 30 ms, because its own hands come 30 times a second. So each
  state is put ahead by its own speed for that long. Two states less than 4 ms apart put a hand far off (it divides by the time
  between them), so they are never sent. **[M]** At the client the worst joint is 2.7 to 4.2 mm off for moments up to 40 ms ahead.
- A hand that is not tracked, and both after 100 ms without a record, are "not there".

### No sample twice

The same state twice is a division by zero: both hands become "nan" in natural input and stay so until they are lost and found
again. Nearly no pinch opens anything meanwhile. visionOS says `Invalid ray length nan; skipping raycast.` **When pinches are
dead, look for this line first.**

- `arkitd` hands samples to its services in a graph of its own, which takes *the newest* one whenever it is woken.
  `ps_writer_relinquish` makes a sample the newest, `ps_writer_publish` wakes the graph. If the graph is late and looks between
  these two calls, it takes the next sample now and once more when it is woken for it.
- So the hands' samples wait for each other (`+waits`, `algorithm.m`): one of our observers beside `arkitd`'s says which was read
  last. After half a second without a reader the hands are said to be gone.
- **[M]** In Docker with a graph held up on purpose: 240 of 1700 samples read twice before, none after.
  `scripts/test-hand-times.sh` keeps it so.

## The gaze

`guest/arkit/gaze.m` fills one sample (`ARGaze`): both eyes with PICO's one ray from their own places, the common ray, the head's
pose, a tracking state, the record's time and "on the head".

- The ray goes in unfiltered; visionOS has a filter of its own.
- Without a ray the samples go on, with the tracking state 0.
- **An eye needs a pupil.** visionOS works out with a small network whether an eye rests or jumps, and moves the look only for one
  that rests. Without a pupil's size it takes every eye for a jumping one, and the look stays where it was first. PICO gives no
  size, so a sample says 3.5 mm. **[M]** An eye at rest is then taken as such 89 to 99 % of the time, before never. Any size from
  2 to 6 mm does (`guest/arkit/probe-judge.m`).
- **[M]** With made-up eyes the ray is right to 0.3 degrees, and on the headset eight of eight icons aimed at were lit, within
  about 0.4 degrees.
- `--ez check_gaze true` measures how exact PICO's gaze is for a wearer: nine points, 40 seconds
  ([development.md](development.md), "Pision's pages").
- **No app gets the gaze.** Only programs of the firmware do.

## The pinch

`arkitd`'s hands message has a bit for it, and Apple's NaturalInputSupport in `backboardd` makes taps, drags and scrolling of it.
Our part is to say when the fingers close and open (`xray_pinch_tips`, `app/xr/jni/xr_ray.h`): closed under 15 mm between the
tips; open once they are 20 mm apart and have parted by 10 mm from their closest. The runtime's own pinch strength only holds a
drag, ends a pinch or calls it off.

**What visionOS makes of a pinch [R][M]:**

- It measures the way at the **index finger's knuckle**. A hand that stands still while its fingers close has a way of 0.
- For 10 s after an accepted pinch it trusts the hand and takes the next one at once.
- Without trust it takes a *plain* one at once: the tips meet quickly (over 0.2 m/s), the thumb from the front. It also takes one
  soon after another at about the same place. Any other counts as a tap only if it is shorter than 0.5 s and moves less than 15
  mm; else it is refused as an accident, and the next is judged as hard.
- A hand that comes into sight already pinching is refused.
- A drag begins to pull after about 15 mm and then goes further than the hand. The dead band and the scaling are visionOS's own.
- A look counts for its target 0.13 to 0.15 s after the glance.

**The bounds.** Opening only at 30 mm makes one long press of several quick taps. Against the pinches that PICO's own system logs, about
one in twenty is missing or is ours alone **[M]**. A *false* pinch presses whatever the wearer looks at, and a resting hand can have its
tips together.

`backboardd` says what it refused with these arguments of `ikernel` (24N311 only): `--only backboardd --probe 0x246cd60b4:200
--probe 0x246cd5a2c:200 --probe 0x246cd6028:200` (accepted; refused at the end; called off). `scripts/natural-input-log.py` reads
from a log whether natural input runs at all.

## Controllers and tests

A controller's ray, a test's look and pinch and a touch come as `IXNI` over the panel link. `ikernel` puts them into the record in
place of the headset's own gaze and hands: a whole made-up hand around the point, whose fingers close within 0.12 s
(`kernel/vision_made_up.h`). So a tap can never come twice, and visionOS treats them like a wearer's.

- **One sender at a time** (`OneSender`, `kernel/vision_input.h`). Who begins has the word until it ends or is silent for half a
  second, and nobody takes it from a closed pinch. If a script and the app were mixed record by record, one pinch would press several
  times.
- **A drag of a controller or a test** is scaled in the host (`xvis_hands`, `app/xr/jni/xr_vision.h`): by 1.9 m over the hand's
  distance, so that a window goes by the angle the hand goes. visionOS alone moves it metre for metre. The wearer's own hands are
  scaled by visionOS.
- **Play them on the headset.** `tools/panel.py` sends looks and pinches ahead to a small program there (`tools/panel-play.c`).
  **[M]** Over Wi-Fi they arrive in bunches: natural input takes a pinch that was held up for 0.2 s and none from 0.35 s on.
- A pinch of a test must last about 0.3 s; 0.12 s is sometimes missed.

## Worn

PICO's runtime says whether somebody wears the headset (`XR_EXT_user_presence`), and the gaze sample carries it to SurfBoard.
Taken off, visionOS goes dark; put on, it comes back.
From a headset that was taken off only the head goes to visionOS, no gaze, hand or pinch, even where the runtime takes something for
eyes. The host's own buttons still go by the eyes, should the word be wrong (`app/xr/tests/host_test.c`, `doff` and
`doff_with_eyes`).

- SurfBoard goes from "nobody" to "somebody" only with a gaze, unless a preference for people whose eyes cannot be tracked is set
  (`AXMROverrideUseSkinDetectionForUserPresence`). `fwprep` sets it.
- As long as nobody has said it, it counts as worn, or visionOS would stay dark for good.
- **A test without a wearer** says `tools/panel.py worn yes`, or gives the app `--es worn yes`. `ask` believes PICO again.

## The world for apps

`guest/arkit/world.m` answers for Apple's world tracking: whether the tracking is good, as PICO says it; the origin that
`backboardd` gives each app; and the anchors of apps. PICO keeps its room in place and ikernel keeps that room in place in
visionOS's world, so an anchor only has to be remembered. It is remembered as long as `arkitd` lives, for after that nothing says
where the old world was. A recentre is visionOS's own, begun by the Home key ([full-vr.md](full-vr.md), "Recentre").

A provider counts as running only when `backboardd` has given the app a world origin, so an app needs world tracking for its hands
as well. If one service of an ARKit session fails, ARKit stops all of them.

**Planes and meshes of the room** are not supported yet.

- **What is there.** The way for finished tracking: a record from the host, a device of `ikernel`, an algorithm in `arkitd`. `ikernel`
  lets apps look up `planeDetection` and `meshReconstruction`, but `arkitd` does not open these services.
- **What is missing.** PICO's planes and mesh, with the permission `SPATIAL_DATA` and the extensions of the runtime; a message of its own
  for them, as a record has a fixed size and comes with each frame; an algorithm for each of the two; and their services in `arkitd`'s
  list, which is full with six.
- **Where to begin.** `app/xr/jni/xr_host.c`, where the extensions are chosen, and `kernel/vision_tracking_layout.h` for the message.
  `guest/arkit/algorithm.h` says how an algorithm is written, and `gaze.m` is a small one. The list is in
  `tools/fwprep/vision_tracking.go`.

## Privacy

What stands between an app and the hands or the gaze:

1. **Lookup** (`kernel/vision_services.h`). An installed app finds the services of ARKit's public interface and no other of
   `arkitd`'s, nor `backboardd`'s and Polaris's, whatever its signature claims.
2. **Claims** (`kernel/vision_claims.h`). A real headset does not start an app that claims a right Apple did not grant. Here such
   claims are taken out of an installed app's signature. **[M]** Before that, an app that claimed ARKit's entitlement got the
   hands without a question.
3. **Task ports** of other processes go only to root and to entitled programs of the firmware.
4. **Permission** is visionOS's own dialog, and nothing of ours answers it. "Not determined" stays that. An app that is not in
   front gets nothing. A permission taken back ends the access of every client within seconds (`guest/arkit/withdrawn.m`).
5. **Logs** hold no position, direction or joint, only counts.

`guest/vision/tracking-test` tries all of this as an app would (`TrackingTest --refusals`).

**What it cannot do.** `ikernel` lives inside the very process it serves. An app that uses Apple's interfaces is refused; one with
native code written to break out of `ikernel` is not, and could reach whatever Pision's Android app can. So the gate protects from
ordinary apps, not from hostile ones. Nothing of ours checks rights that an entitled process hands on to another, or what a client does
with the memory of a stream it was given.

**Permissions for apps.**

- **What is there.** visionOS asks for each kind of data itself, keeps the answers in `tccd`, and shows them in its Settings. For the hands
  the list above makes a refusal hold.
- **What is missing.** For photos, contacts and other data a refusal binds only an app that asks through Apple's interfaces: the files
  behind them are open to it ([apps.md](apps.md), "Added apps are not confined").
- **Where to begin.** The rule for files named there; `kernel/vision_claims.cpp` for the rights that an app may not claim.

## Testing without a wearer

| | |
| --- | --- |
| `scripts/build-arkit.sh`, `scripts/build-arkit-probe.sh` | the bundle; small clients that run in Docker |
| `tools/made-up-tracking.c` | plays the headset: a head, hands and eyes that depend on time alone, so a client can work out how far off it is |
| `scripts/test-hand-rig.sh [guest]`, `scripts/test-hand-times.sh` | the rig, against a made-up one or Apple's; the order of samples |
| `scripts/build-tracking-test.sh`, `scripts/install-tracking-test.sh` | an app that asks ARKit as any app does, draws the joints and writes rates, ages and errors once a second. It runs on the headset only. `… done` takes the installer out again, `… remove` the app |

## The patches

All are in `tools/fwprep/vision.go` and `vision_tracking.go`, with the reason beside each. For tracking they are: the two locks of
the loader, the list of Apple's algorithms, the skipped camera waits, the list of services, the control services outside that
list, the travel mode, a guard for a missing predictor, and `polarisd`'s missing clock device (three).
Going to an older build and back: [firmware.md](firmware.md), "Kinds of change".
