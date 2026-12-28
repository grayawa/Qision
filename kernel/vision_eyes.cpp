// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: the wearer's two eyes (vision_eyes.h). Offsets are those of 24N311's wakeboardd.
#include "vision_eyes.h"

#include <cmath>
#include <cstdlib>
#include <cstring>

namespace idroid::vision_eyes {

using vision_pose::Pose;

bool parse(const char* text, Eyes* out) {
  Eyes e;
  e.two = true;
  if (!strcmp(text, "default")) {
    e.eye[0].pose.position[0] = -0.0315;
    e.eye[1].pose.position[0] = 0.0315;
    *out = e;
    return true;
  }
  constexpr int kEach = 11;
  double v[2 * kEach];
  for (int i = 0; i < 2 * kEach; ++i) {
    char* end;
    v[i] = strtod(text, &end);
    const char after = i == kEach - 1 ? ';' : i == 2 * kEach - 1 ? 0 : ',';
    if (end == text || *end != after || !std::isfinite(v[i])) return false;
    text = end + 1;
  }
  for (int k = 0; k < 2; ++k) {
    const double* f = v + kEach * k;
    Eye& eye = e.eye[k];
    // Between some 6 and 85 degrees a side, and within a hand's width of the head's middle.
    for (int i = 0; i < 4; ++i)
      if (f[i] < 0.1 || f[i] > 11.5) return false;
    double n = 0;
    for (int i = 0; i < 3; ++i)
      if (std::fabs(f[4 + i]) > 0.1) return false;
    for (int i = 0; i < 4; ++i) n += f[7 + i] * f[7 + i];
    if (std::fabs(n - 1) > 0.01) return false;
    eye.left = f[0], eye.right = f[1], eye.up = f[2], eye.down = f[3];
    for (int i = 0; i < 3; ++i) eye.pose.position[i] = f[4 + i];
    for (int i = 0; i < 4; ++i) eye.pose.orientation[i] = f[7 + i] / std::sqrt(n);
  }
  if (e.eye[0].pose.position[0] >= e.eye[1].pose.position[0]) return false;  // the left one is on the left
  *out = e;
  return true;
}

void configure(const Eyes& eyes, uint8_t* config) {
  for (int k = 0; k < 2; ++k) {
    const Eye& eye = eyes.eye[k];
    const float tangents[4] = {static_cast<float>(eye.left), static_cast<float>(eye.right), static_cast<float>(eye.up),
                               static_cast<float>(eye.down)};
    memcpy(config + 0x10 * k, tangents, sizeof tangents);
    memcpy(config + 0x320 + 0x10 * k, tangents, sizeof tangents);
    float head_from_eye[16];
    vision_pose::matrix_of(eye.pose, head_from_eye);
    memcpy(config + 0x120 + 0x40 * k, head_from_eye, sizeof head_from_eye);
  }
}

void ray(const Eyes& eyes, double x, double y, double (&origin)[3], double (&direction)[3], double* across,
         double* down) {
  const int k = eyes.two && x >= 0.5;
  const Eye& eye = eyes.eye[k];
  const double u = eyes.two ? 2 * x - k : x;
  const double d[3] = {u * (eye.left + eye.right) - eye.left, eye.up - y * (eye.up + eye.down), -1};
  const double n = std::sqrt(d[0] * d[0] + d[1] * d[1] + 1);
  vision_pose::rotate(eye.pose.orientation, {d[0] / n, d[1] / n, d[2] / n}, direction);
  memcpy(origin, eye.pose.position, sizeof origin);
  *across = (eye.left + eye.right) * (eyes.two ? 2 : 1);
  *down = eye.up + eye.down;
}

uint32_t Composite::changed(const Composite& before) const {
  uint32_t changed = present & ~before.present;
  for (unsigned i = 0; i < 6; ++i)
    if ((present & (1u << i)) && frames[i] != before.frames[i]) changed |= 1u << i;
  return changed;
}

uint32_t drawn_from(const uint8_t* descriptor, Pose* pose, Composite* info) {
  // 24N311 wakeboardd: rt_hmd_fill_descriptor_layers reuses slot 0 for the intermission,
  // clearing flags 0 and 1 and setting 5. rt_compositor_descriptor_layer_to_dictionary
  // names Frame and IsHeadlocked. rt_monocular_composite_encode_and_commit reads the alpha.
  constexpr size_t kPresent = 0x80, kLayers = 0x1610, kLayer = 0x4a0;
  constexpr size_t kFrame = 0x68, kAlpha = 0x80, kPose = 0x90, kTracking = kPose + 0xe9, kLocked = 0x1a1;
  Composite c;
  bool visible = false, invalid = false;
  for (unsigned i = 0; i < 6; ++i) {
    if (!(descriptor[kPresent + i] & 1)) continue;
    const uint32_t bit = 1u << i;
    const uint8_t* layer = descriptor + kLayers + kLayer * (i == 5 ? 0 : i);
    c.present |= bit;
    memcpy(&c.frames[i], layer + kFrame, sizeof c.frames[i]);
    // ARKit tracking 1 is limited, 2 normal. Both supply a device anchor. Tracking 0
    // supplies none. A head-locked layer cannot speak for the rest of the picture.
    if (layer[kLocked] || (layer[kTracking] != 1 && layer[kTracking] != 2)) continue;
    float m[16], alpha;
    memcpy(m, layer + kPose, sizeof m);
    Pose world;
    if (!vision_pose::pose_of(m, &world)) {
      invalid = true;
      continue;
    }
    c.room |= bit;
    memcpy(&alpha, layer + kAlpha, sizeof alpha);
    // V201 has flattened the layers into one picture. Keep the main anchor when it
    // contributes. A layer faded to zero only counts when no visible anchor exists.
    if (!c.selected || (!visible && alpha > 0)) {
      c.selected = bit;
      visible = alpha > 0;
      *pose = world;
    }
  }
  if (info) *info = c;
  if (c.selected) return kFrameViewRoom;
  return invalid ? kFrameViewNone : kFrameViewHeadLocked;
}

}  // namespace idroid::vision_eyes
