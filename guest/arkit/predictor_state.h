// SPDX-License-Identifier: GPL-3.0-or-later
// The state of the head from which ARKit's predictor goes on (CV3DPosePredictorState), as one of our own. Nothing
// exported makes one. The offsets were found by giving Apple's own functions of visionOS 27.3 (24N311) states with
// known contents and by which bytes a predictor cannot do without (docs/vision/tracking.md, "The head").
#pragma once
#include <stdint.h>
#include <string.h>

enum { kPredictorStateSize = 0x490 };

// Where the inertial sensor is and how it moves, in a world whose z is up. `axes`: the sensor's x, y and z in that world.
// Seconds of mach_absolute_time, metres and metres a second. ARKit then asks for the pose of the headset's first camera,
// from which it goes on to the head's, and has no answer without a camera. `camera_axes`: the sensor's x, y and z in the
// camera's axes. `camera`: where the camera is in the sensor's.
static inline void predictor_state(void *state, double seconds, const double axes[9], const double position[3],
                                   const double velocity[3], const double camera_axes[9], const double camera[3]) {
  uint8_t *s = (uint8_t *)state;
  memset(s, 0, kPredictorStateSize);
  memcpy(s + 0x08, &seconds, 8);
  memcpy(s + 0x10, &seconds, 8);
  memcpy(s + 0x18, axes, 72);
  memcpy(s + 0x78, velocity, 24);
  memcpy(s + 0xA8, position, 24);
  memcpy(s + 0xC0, camera_axes, 72);
  memcpy(s + 0x108, camera, 24);
  s[0x1E8] = 1;
  // The sensor's noise, two of the turning and two of the acceleration, and what pulls down.
  const double noise[4] = {5e-4, 5e-5, 5e-3, 5e-5}, gravity[3] = {0, 0, 9.80665};
  memcpy(s + 0x2B8, noise, 32);
  memcpy(s + 0x2D8, gravity, 24);
  // A tracking that has begun and goes well.
  s[0x1F4] = s[0x1F5] = s[0x1F7] = s[0x2B2] = s[0x3E8] = 1;
  s[0x2B0] = 5;
  // What a state of Apple's has where it says nothing in particular: ones, minus one, and no session.
  static const uint16_t kOnes[] = {0x2F8, 0x300, 0x308, 0x328, 0x330, 0x338, 0x358,
                                   0x378, 0x398, 0x3A0, 0x3C0, 0x3E0, 0x418, 0x438, 0x458};
  const double one = 1, minus = -1;
  for (unsigned i = 0; i < sizeof kOnes / sizeof *kOnes; i++) memcpy(s + kOnes[i], &one, 8);
  memcpy(s + 0x1F8, &minus, 8);
  memset(s + 0x3F0, 0xFF, 8);
}
