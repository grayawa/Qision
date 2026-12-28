// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: the one ray that PICO gives for both eyes, as ARKit's gaze sample has it: seen from the head, whose x is to
// the right and whose -z is straight ahead (docs/vision/tracking.md, "The gaze"). The record has it in the axes
// of the host's room, for the same moment as the head. No filter: visionOS has one of its own.
#pragma once
#include "../vision/hand_rig.h"

typedef struct {
  RigV3 origin, direction;  // metres; of length 1
  RigV3 eyes[2];            // the left one and the right one: their middle is the origin
} GazeRay;

// Between the pupils: PICO does not say the wearer's. The middle of what people have.
static const float kGazeEyesApart = 0.063f;

// 0: there is no gaze, and nothing is written. The host sends none, it lost the eyes or the head, or nobody wears it.
static inline int gaze_ray(const IdtrRecord* r, GazeRay* out) {
  const uint32_t whole = kIdtrOrientationValid | kIdtrPositionValid;
  if (!(r->kinds & kIdtrGaze) || (r->gaze.flags & whole) != whole || (r->head_flags & whole) != whole) return 0;
  if ((r->flags & (kIdtrWornKnown | kIdtrWorn)) != (kIdtrWornKnown | kIdtrWorn)) return 0;
  const float *d = r->gaze.direction, *o = r->gaze.origin, *q = r->head.orientation;
  const float length = rig_length(rig_v3(d[0], d[1], d[2])), turn = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
  if (!(length > 0.5f && length < 2) || !(turn > 0.5f && turn < 2)) return 0;  // not a direction, not a turn
  const RigM3 head = rig_of_quaternion(q);
  out->direction = rig_scale(rig_back(head, rig_v3(d[0], d[1], d[2])), 1 / length);
  out->origin = rig_back(head, rig_sub(rig_v3(o[0], o[1], o[2]), rig_place(&r->head)));
  const RigV3 half = rig_v3(kGazeEyesApart / 2, 0, 0);
  out->eyes[0] = rig_sub(out->origin, half), out->eyes[1] = rig_add(out->origin, half);
  return 1;
}
