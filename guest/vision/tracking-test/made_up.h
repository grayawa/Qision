// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: made-up tracking, a head, two hands and a gaze that depend on the time alone. tools/made-up-tracking.c sends them
// to ikernel as the headset's (kernel/vision_tracking_layout.h), and the test app at the far end of ARKit makes the
// same ones again, to say how far the joints it is given are from those of the record. The app cannot read the
// record: only arkitd may.
#pragma once
#include "../hand_rig.h"

// It begins again after ten minutes, so that whoever has another clock knows how far to look for the moment.
enum { kMadeUpSeconds = 600 };
static inline double made_up_time(double seconds) { return seconds - kMadeUpSeconds * floor(seconds / kMadeUpSeconds); }

static inline float made_up_wave(double t, double seconds, double phase) { return (float)sin(2 * M_PI * (t / seconds + phase)); }
static inline float made_up_rise(double t, double seconds, double phase) { return 0.5f + 0.5f * made_up_wave(t, seconds, phase); }

static inline void made_up_pose(IdtrPose* p, RigV3 at, RigM3 turn) {
  p->position[0] = at.x, p->position[1] = at.y, p->position[2] = at.z;
  rig_to_quaternion(turn, p->orientation);
}

// side: 0 the left one, 1 the right one, as in the record. The joints that are straight, bent and spread are a hand's,
// in round numbers; the periods have no common one under some minutes, so that each moment looks like itself only.
static inline void made_up_hand(double t, int side, IdtrHand* hand) {
  static const float kStart[5][3] = {{-25, -15, -25}, {-20, 0, -30}, {-5, 0, -30}, {8, 0, -30}, {20, -3, -28}};
  static const float kLong[5][4] = {{45, 32, 26}, {65, 40, 25, 20}, {65, 45, 28, 20}, {58, 42, 27, 20}, {54, 32, 20, 20}};
  static const float kFan[5] = {0, 0.1f, 0, -0.08f, -0.18f};
  const float m = side ? 1 : -1;  // a right hand is made; the left one is its picture in the mirror
  memset(hand, 0, sizeof *hand);
  hand->flags = kIdtrHandTracked | kIdtrStrengthKnown;
  hand->found = 1;
  const RigM3 wrist = rig_euler(0.3f * made_up_wave(t, 5.3 + side, 0.1), 0.4f * made_up_wave(t, 7.1 - side, 0.3), 0.5f * made_up_wave(t, 8.9 + side, 0.6));
  const RigV3 where = {0.18f + 0.06f * made_up_wave(t, 6.1 + side, 0), 1.2f + 0.08f * made_up_wave(t, 4.7 + side, 0.2),
                       -0.4f + 0.05f * made_up_wave(t, 9.7 - side, 0.5)};
#define MADE_UP(n, p, r)                                                                  \
  do {                                                                                    \
    RigV3 p_ = rig_add(where, rig_turn(wrist, p));                                        \
    RigM3 r_ = rig_times(wrist, r);                                                       \
    p_.x *= m, r_.x.y *= m, r_.x.z *= m, r_.y.x *= m, r_.z.x *= m;                        \
    made_up_pose(&hand->joints[n].pose, p_, r_);                                          \
    hand->joints[n].radius = 0.01f, hand->joints[n].flags = 15;                           \
  } while (0)
  MADE_UP(0, rig_v3(0, 0, -0.06f), rig_euler(0, 0, 0));
  MADE_UP(1, rig_v3(0, 0, 0), rig_euler(0, 0, 0));
  for (int f = 0; f < 5; ++f) {
    const float bend = made_up_rise(t, 3.7 + 0.6 * f + side, 0.13 * f), spread = 0.15f * made_up_wave(t, 6.7 + side, 0);
    RigV3 at = rig_scale(rig_v3(kStart[f][0], kStart[f][1], kStart[f][2]), 0.001f);
    RigM3 turn = f ? rig_euler(0, kFan[f], 0) : rig_times(rig_euler(-0.35f, 0.65f, 0), rig_euler(0, 0, 1));
    for (int k = 0; k < (f ? 5 : 4); ++k) {
      if (f && k == 1) turn = rig_times(turn, rig_times(rig_euler(0, spread * (2.5f - (float)f) / 1.5f, 0), rig_euler(-1.2f * bend, 0, 0)));
      else if (f && k > 1 && k < 4) turn = rig_times(turn, rig_euler(k == 2 ? -1.5f * bend : -0.8f * bend, 0, 0));
      else if (!f && k < 3) turn = rig_times(turn, rig_euler(-0.6f * bend, 0, 0));
      MADE_UP((f ? f * 5 : 1) + 1 + k, at, turn);
      if (k < (f ? 4 : 3)) at = rig_add(at, rig_turn(turn, rig_v3(0, 0, -kLong[f][k] / 1000)));
    }
  }
#undef MADE_UP
  // The pinch goes by itself, five times in a minute: nothing here says that the tips touch.
  const double turns = t / 12 + 0.5 * side;
  hand->pinches = (uint32_t)(int64_t)fmax(floor(turns) + 1, 0);
  if (turns - floor(turns) < 0.1) hand->flags |= kIdtrPinching;
  hand->strength = hand->flags & kIdtrPinching ? 1 : 0;
}

static inline void made_up_head(double t, IdtrPose* head) {
  made_up_pose(head, rig_v3(0.05f * made_up_wave(t, 11.3, 0), 1.6f + 0.02f * made_up_wave(t, 7.9, 0.4), 0.04f * made_up_wave(t, 13.1, 0.7)),
               rig_euler(0.15f * made_up_wave(t, 9.1, 0.2), 0.3f * made_up_wave(t, 12.7, 0), 0));
}

// The same head as it moves: 13 floats, position, orientation, velocity and angular velocity, as 'IXHN' has them.
static inline void made_up_moving_head(double t, float out[13]) {
  const double h = 0.01;
  IdtrPose at, a, b;
  made_up_head(t, &at), made_up_head(t - h, &a), made_up_head(t + h, &b);
  memcpy(out, &at, sizeof at);
  for (int i = 0; i < 3; ++i) out[7 + i] = (float)((b.position[i] - a.position[i]) / (2 * h));
  // b's turn after a's undone: for a small one, half of it is the vector part.
  const float *p = a.orientation, *q = b.orientation;
  const float sign = p[0] * q[0] + p[1] * q[1] + p[2] * q[2] + p[3] * q[3] < 0 ? -1 : 1;
  out[10] = (float)(sign * (-q[3] * p[0] + q[0] * p[3] - q[1] * p[2] + q[2] * p[1]) / h);
  out[11] = (float)(sign * (-q[3] * p[1] + q[1] * p[3] - q[2] * p[0] + q[0] * p[2]) / h);
  out[12] = (float)(sign * (-q[3] * p[2] + q[2] * p[3] - q[0] * p[1] + q[1] * p[0]) / h);
}

// Where the made-up eyes look, seen from the head: they rest on a point, trembling a little, for 0.8 s, and are at the
// next one after a jump of 40 ms, as an eye is. In one rest out of nine PICO loses them for 0.3 s. 0: lost.
#define kMadeUpRest 0.8
#define kMadeUpJump 0.04
static inline void made_up_point(int64_t n, float at[2]) {
  uint32_t dice = (uint32_t)n * 2654435761u + 12345u;
  dice = (dice ^ dice >> 15) * 2246822519u, dice ^= dice >> 13;
  at[0] = ((float)(dice & 1023) / 1023 - 0.5f) * 0.5f, at[1] = ((float)(dice >> 10 & 1023) / 1023 - 0.5f) * 0.8f;  // up, to the side
}
static inline int made_up_look(double t, RigV3* direction) {
  const int64_t n = (int64_t)floor(t / kMadeUpRest);
  const double in = t - (double)n * kMadeUpRest;
  float a[2], b[2];
  made_up_point(n - 1, a), made_up_point(n, b);
  const float way = in < kMadeUpJump ? (float)(in / kMadeUpJump) : 1;
  const float up = a[0] + (b[0] - a[0]) * way + 0.002f * made_up_wave(t, 0.31, 0), side = a[1] + (b[1] - a[1]) * way + 0.002f * made_up_wave(t, 0.43, 0.2);
  *direction = rig_turn(rig_euler(up, side, 0), rig_v3(0, 0, -1));
  return !(n % 9 == 4 && in > 0.3 && in < 0.6);
}
static const RigV3 kMadeUpEyes = {0.002f, -0.03f, -0.01f};  // the place between them, from the head's
static inline void made_up_gaze(double t, const IdtrPose* head, IdtrGaze* gaze) {
  RigV3 way;
  if (!made_up_look(t, &way)) return;
  const RigM3 turn = rig_of_quaternion(head->orientation);
  const RigV3 at = rig_add(rig_v3(head->position[0], head->position[1], head->position[2]), rig_turn(turn, kMadeUpEyes));
  way = rig_turn(turn, way);
  gaze->flags = kIdtrOrientationValid | kIdtrPositionValid | kIdtrOrientationTracked | kIdtrPositionTracked;
  gaze->origin[0] = at.x, gaze->origin[1] = at.y, gaze->origin[2] = at.z;
  gaze->direction[0] = way.x, gaze->direction[1] = way.y, gaze->direction[2] = way.z;
}

// t: made_up_time of any clock. Fills what the kinds ask for, and leaves the numbers and times to the sender.
static inline void made_up_record(double t, uint32_t kinds, IdtrRecord* r) {
  memset(r, 0, sizeof *r);
  r->magic = kIdtrMagic, r->version = kIdtrVersion, r->size = sizeof *r, r->kinds = kinds;
  r->state = kIdtrStateNormal;
  r->flags = kIdtrWornKnown | kIdtrWorn;
  r->display_rate = 90;
  r->room = 1;
  if (kinds & kIdtrHead) made_up_head(t, &r->head), r->head_flags = 15;
  if (kinds & kIdtrHands)
    for (int side = 0; side < 2; ++side) made_up_hand(t, side, &r->hands[side]);
  if ((kinds & kIdtrGaze) && (kinds & kIdtrHead)) made_up_gaze(t, &r->head, &r->gaze);
}
