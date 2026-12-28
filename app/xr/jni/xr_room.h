// SPDX-License-Identifier: GPL-3.0-or-later

// The full VR mode's geometry (xr_host.c): poses, the room visionOS stands in, and the two eyes'
// pictures as a projection layer. Plain functions with no OpenXR or Android in them, as xr_ray.h's:
// app/xr/tests/room_test.c checks them on a computer.
//
// Metres, x right, y up, -z ahead, quaternions x y z w, as OpenXR has them. "The head" is the point
// between the eyes, OpenXR's VIEW space.
//
// THE ROOM. OpenXR's LOCAL space jumps when the wearer recentres. What stands in the room must not:
// visionOS's windows, and the frames already on their way, which say for which place of the head they
// were drawn. So the host keeps a room of its own. It begins as LOCAL and never moves: the runtime
// tells each jump as the new LOCAL in the old one, and that is taken out here. The head, the gaze and
// the hands go to visionOS in this room's axes, frames come back in them, and only what is
// submitted is brought into the LOCAL of its time.
#pragma once
#include <stdint.h>
#include <string.h>

#include "xr_ray.h"

typedef struct {
  XrayQuat turn;
  XrayV3 at;
} XroomPose;

static inline XroomPose xroom_none(void) { return (XroomPose){{0, 0, 0, 1}, {0, 0, 0}}; }

static inline XrayQuat xroom_unit(XrayQuat q) {
  const float n = sqrtf(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
  return n > 1e-6f ? (XrayQuat){q.x / n, q.y / n, q.z / n, q.w / n} : (XrayQuat){0, 0, 0, 1};
}

// Turned by b, then by a.
static inline XrayQuat xroom_times(XrayQuat a, XrayQuat b) {
  return (XrayQuat){a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                    a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

static inline XrayV3 xroom_point(XroomPose a, XrayV3 p) { return xray_add(a.at, xray_rotate(a.turn, p)); }

// b, said in a's axes, in the axes a is said in.
static inline XroomPose xroom_compose(XroomPose a, XroomPose b) {
  return (XroomPose){xroom_unit(xroom_times(a.turn, b.turn)), xroom_point(a, b.at)};
}

static inline XroomPose xroom_invert(XroomPose a) {
  const XrayQuat back = xray_conj(a.turn);
  return (XroomPose){back, xray_scale(xray_rotate(back, a.at), -1)};
}

// The angle between two turns (radians).
static inline float xroom_angle(XrayQuat a, XrayQuat b) {
  const float d = fabsf(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w);
  return 2 * acosf(d > 1 ? 1 : d);
}

// A turn about y (left is positive), and then up (positive) about the x that is left of it.
static inline XrayQuat xroom_facing(float yaw, float up) {
  return xroom_times((XrayQuat){0, sinf(yaw / 2), 0, cosf(yaw / 2)}, (XrayQuat){sinf(up / 2), 0, 0, cosf(up / 2)});
}

// Which way a head looks.
static inline void xroom_look(XrayQuat turn, float* yaw, float* up) {
  const XrayV3 d = xray_rotate(turn, xray_v3(0, 0, -1));
  *yaw = atan2f(-d.x, -d.z);
  *up = asinf(d.y > 1 ? 1 : d.y < -1 ? -1 : d.y);
}

// ---- the room ----

struct Xroom {
  XroomPose now;   // LOCAL in the room
  XroomPose next;  // and from `changes` on
  int64_t changes;
  bool pending;
};

static inline void xroom_init(struct Xroom* r) { *r = (struct Xroom){.now = xroom_none(), .next = xroom_none()}; }

// LOCAL jumps at a time (XrTime) to a pose in the LOCAL before it. A second jump told before the
// first has come goes on from it.
static inline void xroom_jumps(struct Xroom* r, int64_t time, XroomPose in_previous) {
  if (r->pending) r->now = r->next;
  r->next = xroom_compose(r->now, in_previous);
  r->changes = time;
  r->pending = true;
}

// LOCAL in the room, for what the runtime says or is told of this time.
static inline XroomPose xroom_local(const struct Xroom* r, int64_t time) {
  return r->pending && time >= r->changes ? r->next : r->now;
}

// Nothing before this time will be asked for any more.
static inline void xroom_passed(struct Xroom* r, int64_t time) {
  if (!r->pending || time < r->changes) return;
  r->now = r->next;
  r->pending = false;
}

// ---- the eyes ----

// One eye: the tangents of its field of view, each positive outwards, and its pose from the head.
struct XroomEye {
  float left, right, up, down;
  XroomPose pose;
};

// An eye as eleven numbers, the left one's before the right one's: what --vision-eyes says
// (docs/vision/development.md) and XrEyes.java keeps.
enum { kXroomEyeFloats = 11, kXroomEyesFloats = 22 };

static inline void xroom_eyes_write(const struct XroomEye eye[2], float* f) {
  for (int i = 0; i < 2; ++i, f += kXroomEyeFloats) {
    const struct XroomEye* e = &eye[i];
    const float v[kXroomEyeFloats] = {e->left,         e->right,       e->up,          e->down,        e->pose.at.x, e->pose.at.y,
                                      e->pose.at.z,    e->pose.turn.x, e->pose.turn.y, e->pose.turn.z, e->pose.turn.w};
    memcpy(f, v, sizeof v);
  }
}

// False where they are no pair of eyes, by ikernel's own limits: it does not start with others.
static inline bool xroom_eyes_read(const float* f, struct XroomEye eye[2]) {
  for (int i = 0; i < 2; ++i, f += kXroomEyeFloats) {
    for (int k = 0; k < kXroomEyeFloats; ++k)
      if (!isfinite(f[k])) return false;
    for (int k = 0; k < 4; ++k)
      if (f[k] < 0.1f || f[k] > 11.5f) return false;
    for (int k = 4; k < 7; ++k)
      if (fabsf(f[k]) > 0.1f) return false;
    const float n = f[7] * f[7] + f[8] * f[8] + f[9] * f[9] + f[10] * f[10];
    if (n < 0.98f || n > 1.02f) return false;
    eye[i] = (struct XroomEye){f[0], f[1], f[2], f[3], {{f[7], f[8], f[9], f[10]}, {f[4], f[5], f[6]}}};
  }
  return eye[0].pose.at.x < eye[1].pose.at.x;
}

// Whether the runtime means the same wearer: PICO's own distance differs by 0.2 mm from one session to the next.
static inline bool xroom_eyes_same(const struct XroomEye a[2], const struct XroomEye b[2]) {
  for (int i = 0; i < 2; ++i) {
    if (fabsf(a[i].left - b[i].left) > 0.005f || fabsf(a[i].right - b[i].right) > 0.005f || fabsf(a[i].up - b[i].up) > 0.005f ||
        fabsf(a[i].down - b[i].down) > 0.005f || xray_length(xray_sub(a[i].pose.at, b[i].pose.at)) > 0.00025f ||
        xroom_angle(a[i].pose.turn, b[i].pose.turn) > 0.005f)
      return false;
  }
  return true;
}

// ---- a frame as it is submitted ----

struct XroomView {
  XroomPose pose;                    // of the eye, in LOCAL, or in VIEW for a head-locked frame
  float left, right, up, down;       // XrFovf's angles
  int32_t x, y, width, height;       // of the picture
};

// The two views of a picture of w x h pixels with the left eye's half on the left, drawn for a head
// at `head` in the room. head_locked: the head is wherever it is, and the views are said from it.
static inline void xroom_views(const struct XroomEye eye[2], bool head_locked, XroomPose head, XroomPose local,
                               uint32_t w, uint32_t h, struct XroomView view[2]) {
  const XroomPose from = head_locked ? xroom_none() : xroom_compose(xroom_invert(local), head);
  for (int i = 0; i < 2; ++i) {
    view[i].pose = xroom_compose(from, eye[i].pose);
    view[i].left = -atanf(eye[i].left), view[i].right = atanf(eye[i].right);
    view[i].up = atanf(eye[i].up), view[i].down = -atanf(eye[i].down);
    view[i].x = i ? (int32_t)(w / 2) : 0, view[i].y = 0;
    view[i].width = (int32_t)(w / 2), view[i].height = (int32_t)h;
  }
}
