// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: the wearer's two eyes, for a visionOS that draws a picture for each (--vision-eyes). The
// two lie side by side on the panel, the left eye's on the left.
//
// Plain data and functions: tests/host/visioneyestest.cpp checks them on any computer.
#pragma once
#include <cstddef>
#include <cstdint>

#include "frame_view.h"
#include "vision_pose.h"

namespace idroid::vision_eyes {

struct Eye {
  double left = 1, right = 1, up = 1, down = 1;  // the tangents of its field of view, positive
  vision_pose::Pose pose;                        // from the head
};
struct Eyes {
  bool two = false;  // false: one picture, as the whole panel, from the head itself
  Eye eye[2];        // left, right
};

// "l,r,u,d,x,y,z,qx,qy,qz,qw;" and the right eye's the same, or "default": 90 degrees each way and
// 63 mm apart. False if it is neither, or no pair of eyes.
bool parse(const char* text, Eyes* out);

// What wakeboardd's V201 back end hands its render thread as it gets ready, 0x3e0 bytes: writes each
// view's tangents and its transform from the head.
constexpr size_t kConfigSize = 0x3e0;
void configure(const Eyes& eyes, uint8_t* config);

// A point of the panel (0..1, from the top left) as a ray from the eye whose half it is on, in the
// head's axes, and how much of a tangent the panel's width and height are there.
void ray(const Eyes& eyes, double x, double y, double (&origin)[3], double (&direction)[3], double* across,
         double* down);

// A V201 composite can carry five layers. The intermission uses the main layer's storage.
// These masks are indexed by the six presence flags, including the intermission at bit 5.
constexpr size_t kDescriptorSize = 0x2d30;
struct Composite {
  uint32_t present = 0, room = 0, selected = 0;
  uint64_t frames[6] = {};  // the client's Frame, independent of both the pose and the swap
  uint32_t changed(const Composite& before) const;
};

uint32_t drawn_from(const uint8_t* descriptor, vision_pose::Pose* pose, Composite* info = nullptr);

}  // namespace idroid::vision_eyes
