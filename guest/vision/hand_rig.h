// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: from a hand as PICO tracks it (kernel/vision_tracking_layout.h, 26 joints of XR_EXT_hand_tracking) to
// what ARKit holds of a hand: 27 joints in ARKit's order and axes, and the 35 angles and 27 lengths from which
// Apple's own hand rig makes the same hand again. docs/vision/tracking.md.
//
// Apple's rig is `getRigTransformsFromEulerPose` of Hands.framework. How far its bones are apart and how they
// lie at rest are Apple's numbers, and are not here: whoever uses this calls that function once for each hand,
// with all angles 0 and all lengths 1, and gives the answer to hand_rig_learn.
//
// Plain C with no dependency but the C library, and no state of its own. Angles in radians, metres.
#pragma once
#include <math.h>
#include <string.h>

#include "../../kernel/vision_tracking_layout.h"

enum { kRigJoints = 27, kRigAngles = 35 };
enum { kRigRight = 0, kRigLeft = 1 };  // Apple's numbers for the sides, ar_hand_chirality_t's. IdtrRecord.hands has the left one first
// ARKit's joints: the wrist, the thumb's 4, 5 of each finger, and the forearm's two, which OpenXR has not.
enum { kRigWrist = 0, kRigThumb = 1, kRigIndexKnuckle = 6, kRigForearm = 25, kRigArm = 26 };

typedef struct { float x, y, z; } RigV3;
typedef struct { RigV3 x, y, z; } RigM3;  // its columns

typedef struct {
  int side;
  RigM3 rest[kRigJoints];   // how a joint lies in its parent with its angles 0
  RigV3 bone[kRigJoints];   // from the parent, in the parent's axes, for a length of 1
} HandRig;

typedef struct {
  // ARKit's own form: the wrist in the axes of the record, and each joint as seen from the wrist, column by column.
  // The places are PICO's, the turns are the rig's.
  float wrist[16];
  float joints[kRigJoints][16];
  // The rig's: what to give getRigTransformsFromEulerPose, with a scale of 1.
  float turn[4];       // x, y, z, w
  float knuckle[3];    // where the index finger's knuckle is: the rig hangs from there
  float angles[kRigAngles];
  float lengths[kRigJoints];  // of each bone from its parent, in Apple's mean ones
  // How far the rig's joints are from PICO's, in metres. The five bones at the wrist start in ways that are fixed in
  // the rig (it has their lengths, no angles), so their starts are told apart: they do not spoil the joints after them.
  float worst;         // of the wrist and the joints of the fingers
  float worst_start;   // of the five starts
  int worst_joint;     // the one of `worst`, ARKit's number
} RigHand;

static inline RigV3 rig_v3(float x, float y, float z) { return (RigV3){x, y, z}; }
static inline RigV3 rig_place(const IdtrPose* p) { return rig_v3(p->position[0], p->position[1], p->position[2]); }
static inline RigV3 rig_add(RigV3 a, RigV3 b) { return rig_v3(a.x + b.x, a.y + b.y, a.z + b.z); }
static inline RigV3 rig_sub(RigV3 a, RigV3 b) { return rig_v3(a.x - b.x, a.y - b.y, a.z - b.z); }
static inline RigV3 rig_scale(RigV3 a, float k) { return rig_v3(a.x * k, a.y * k, a.z * k); }
static inline float rig_dot(RigV3 a, RigV3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline RigV3 rig_cross(RigV3 a, RigV3 b) {
  return rig_v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}
static inline float rig_length(RigV3 a) { return sqrtf(rig_dot(a, a)); }
static inline RigV3 rig_turn(RigM3 m, RigV3 v) {
  return rig_add(rig_add(rig_scale(m.x, v.x), rig_scale(m.y, v.y)), rig_scale(m.z, v.z));
}
static inline RigV3 rig_back(RigM3 m, RigV3 v) { return rig_v3(rig_dot(m.x, v), rig_dot(m.y, v), rig_dot(m.z, v)); }
static inline RigM3 rig_times(RigM3 a, RigM3 b) { return (RigM3){rig_turn(a, b.x), rig_turn(a, b.y), rig_turn(a, b.z)}; }
static inline RigM3 rig_flip(RigM3 a) {  // the way back
  return (RigM3){rig_v3(a.x.x, a.y.x, a.z.x), rig_v3(a.x.y, a.y.y, a.z.y), rig_v3(a.x.z, a.y.z, a.z.z)};
}
// The rig's order: first about x, then y, then z.
static inline RigM3 rig_euler(float x, float y, float z) {
  const float cx = cosf(x), sx = sinf(x), cy = cosf(y), sy = sinf(y), cz = cosf(z), sz = sinf(z);
  return (RigM3){rig_v3(cz * cy, sz * cy, -sy), rig_v3(cz * sy * sx - sz * cx, sz * sy * sx + cz * cx, cy * sx),
                 rig_v3(cz * sy * cx + sz * sx, sz * sy * cx - cz * sx, cy * cx)};
}
static inline RigM3 rig_of_quaternion(const float q[4]) {
  const float x = q[0], y = q[1], z = q[2], w = q[3];
  return (RigM3){rig_v3(1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w)),
                 rig_v3(2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w)),
                 rig_v3(2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y))};
}
static inline void rig_to_quaternion(RigM3 m, float q[4]) {
  const float four[4] = {1 + m.x.x - m.y.y - m.z.z, 1 - m.x.x + m.y.y - m.z.z, 1 - m.x.x - m.y.y + m.z.z,
                         1 + m.x.x + m.y.y + m.z.z};
  int k = 0;
  for (int i = 1; i < 4; ++i)
    if (four[i] > four[k]) k = i;
  const float a = m.y.z - m.z.y, b = m.z.x - m.x.z, c = m.x.y - m.y.x;
  const float d = m.x.y + m.y.x, e = m.z.x + m.x.z, f = m.y.z + m.z.y;
  const float all[4][4] = {{four[0], d, e, a}, {d, four[1], f, b}, {e, f, four[2], c}, {a, b, c, four[3]}};
  const float half = 0.5f / sqrtf(four[k]);
  for (int i = 0; i < 4; ++i) q[i] = all[k][i] * half;
}
static inline void rig_matrix(RigM3 m, RigV3 at, float out[16]) {
  const float all[16] = {m.x.x, m.x.y, m.x.z, 0, m.y.x, m.y.y, m.y.z, 0, m.z.x, m.z.y, m.z.z, 0, at.x, at.y, at.z, 1};
  memcpy(out, all, sizeof all);
}

static inline int rig_parent(int joint) {
  return joint <= kRigThumb || joint == kRigForearm || (joint < kRigForearm && joint % 5 == 0) ? kRigWrist : joint - 1;
}
// OpenXR's joint: the palm comes first there, and is none of ARKit's.
static inline int rig_openxr(int joint) { return joint + 1; }

// Where the bones along a finger point in their joint's own axes.
static inline float rig_along(int side) { return side == kRigLeft ? 1 : -1; }

// OpenXR's axes of a joint, -z along the bone and y out of the back of the hand, as ARKit's: x along the bone (the left
// hand) or against it (the right one), and z such that a finger closes with a positive turn about it.
static inline RigM3 rig_axes(int side, RigM3 openxr) {
  const float s = rig_along(side);
  return (RigM3){rig_scale(openxr.z, -s), rig_scale(openxr.y, -s), rig_scale(openxr.x, -1)};
}

// Takes Apple's rig: what it answers for this side with the wrist at 0 and not turned, all angles 0 and all lengths
// 1. 0: that is not the rig this file knows, and nothing may be made with it.
static inline int hand_rig_learn(HandRig* rig, int side, const float local[kRigJoints][16]) {
  rig->side = side;
  for (int j = 0; j < kRigJoints; ++j) {
    const float* m = local[j];
    rig->rest[j] = (RigM3){{m[0], m[1], m[2]}, {m[4], m[5], m[6]}, {m[8], m[9], m[10]}};
    rig->bone[j] = j ? rig_v3(m[12], m[13], m[14]) : rig_v3(0, 0, 0);
    const RigM3 one = rig_times(rig_flip(rig->rest[j]), rig->rest[j]);
    if (!(fabsf(one.x.x - 1) + fabsf(one.y.y - 1) + fabsf(one.z.z - 1) + fabsf(one.x.y) + fabsf(one.y.z) + fabsf(one.z.x) < 1e-2f))
      return 0;
    const float length = rig_length(rig->bone[j]);
    if (j && j != kRigForearm && !(length > 0.005f && length < 0.5f)) return 0;
    if (j && rig_parent(j) != kRigWrist && j != kRigArm && !(rig->bone[j].x * rig_along(side) > 0.999f * length)) return 0;
  }
  // The fingers go away from the wrist, and the thumb is on the palm's side: else it is the other hand.
  return rig->bone[10].x * rig_along(side) > 0 && rig->bone[kRigThumb].y * rig_along(side) > 0;
}

// Where a finger starts among the angles: three for its first joint; for the four fingers two for the knuckle; one
// for each of the next two.
static inline int rig_angle(int first) { return first == kRigThumb ? 0 : 5 + (first / 5 - 1) * 7; }

typedef struct {
  RigM3 turn[kRigJoints];
  RigV3 at[kRigJoints];  // from the wrist, in its axes
} RigPose;

// The rig, as Apple's makes it, with the wrist at 0 and not turned.
static inline void hand_rig_pose(const HandRig* rig, const float angles[kRigAngles], const float lengths[kRigJoints], RigPose* out) {
  out->turn[0] = (RigM3){{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
  out->at[0] = rig_v3(0, 0, 0);
  for (int j = 1; j < kRigJoints; ++j) {
    float x = 0, y = 0, z = 0;
    if (j == kRigForearm) {
      y = angles[33], z = angles[34];
    } else if (j < kRigForearm) {
      const int first = j < 5 ? kRigThumb : j / 5 * 5, k = j - first, thumb = first == kRigThumb;
      const float* a = angles + rig_angle(first);
      if (k == 0) x = a[0], y = a[1], z = a[2];
      else if (thumb && k < 3) z = a[2 + k];
      else if (!thumb && k == 1) y = a[3], z = a[4];
      else if (!thumb && k < 4) z = a[3 + k];
    }
    const int p = rig_parent(j);
    out->at[j] = rig_add(out->at[p], rig_turn(out->turn[p], rig_scale(rig->bone[j], lengths[j])));
    out->turn[j] = rig_times(out->turn[p], rig_times(rig->rest[j], rig_euler(x, y, z)));
  }
}

// The angles about y and z that turn the bone's own way (+x or -x) to v, seen in the joint's axes at rest.
static inline void rig_aim(float along, RigV3 v, float* y, float* z) {
  v = rig_scale(v, along);
  *z = atan2f(v.y, v.x);
  *y = atan2f(-v.z, hypotf(v.x, v.y));
}

// One finger with the turn of its first joint about the bone given, and what is wrong with it then: the joints'
// distances from where they should be, squared, and a little for turns that are not PICO's (a straight finger does
// not say about which axis it would bend). A centimetre for a radian.
static inline float rig_finger(const HandRig* rig, int first, int count, float roll, const RigV3 want[kRigJoints],
                               const RigM3 turned[kRigJoints], float* angles, float lengths[kRigJoints]) {
  const float along = rig_along(rig->side);
  float wrong = 0;
  RigV3 at = rig_scale(rig->bone[first], lengths[first]);
  RigM3 turn = rig->rest[first];
  float* a = angles;
  for (int k = 0; k + 1 < count; ++k) {
    const int j = first + k, next = j + 1;
    if (k) turn = rig_times(turn, rig->rest[j]);
    const RigV3 way = rig_back(turn, rig_sub(want[next], at));
    const float mean = rig_length(rig->bone[next]);
    float x = 0, y = 0, z = 0, reach = rig_length(way);
    if (k == 0 || (first != kRigThumb && k == 1)) {
      rig_aim(along, way, &y, &z);
      if (k == 0) x = roll, *a++ = x;
      *a++ = y, *a++ = z;
    } else {  // it only bends: as near as it comes in its plane
      z = atan2f(way.y * along, way.x * along);
      reach = hypotf(way.x, way.y);
      *a++ = z;
    }
    lengths[next] = reach / mean;
    turn = rig_times(turn, rig_euler(x, y, z));
    at = rig_add(at, rig_turn(turn, rig_v3(along * reach, 0, 0)));
    const RigV3 off = rig_sub(at, want[next]);
    const float like = rig_dot(turn.y, turned[j].y) + rig_dot(turn.z, turned[j].z);  // 2: the same
    wrong += rig_dot(off, off) + 1e-4f * (2 - like);
  }
  return wrong;
}

// The turn about the first bone that leaves the least wrong: looked for around, then closer.
static inline void rig_solve_finger(const HandRig* rig, int first, int count, const RigV3 want[kRigJoints],
                                    const RigM3 turned[kRigJoints], float angles[kRigAngles], float lengths[kRigJoints]) {
  float* const a = angles + rig_angle(first);
  float best = 0, least = INFINITY, step = 0.35f;
  for (int k = -4; k <= 4; ++k) {
    const float wrong = rig_finger(rig, first, count, k * step, want, turned, a, lengths);
    if (wrong < least) least = wrong, best = k * step;
  }
  float low = best - step, high = best + step;
  const float golden = 0.618034f;
  float p = high - golden * (high - low), q = low + golden * (high - low);
  float wp = rig_finger(rig, first, count, p, want, turned, a, lengths), wq = rig_finger(rig, first, count, q, want, turned, a, lengths);
  for (int i = 0; i < 16; ++i) {
    if (wp < wq) {
      high = q, q = p, wq = wp, p = high - golden * (high - low);
      wp = rig_finger(rig, first, count, p, want, turned, a, lengths);
    } else {
      low = p, p = q, wp = wq, q = low + golden * (high - low);
      wq = rig_finger(rig, first, count, q, want, turned, a, lengths);
    }
  }
  rig_finger(rig, first, count, (low + high) / 2, want, turned, a, lengths);
}

// How far a finger's joints after its start are from where they should be: in metres, the tip's double, for it is what
// touches.
static inline void rig_finger_off(const HandRig* rig, int first, int count, const float* a, const float* lengths,
                                  const RigV3 want[kRigJoints], RigV3 off[4]) {
  const int thumb = first == kRigThumb;
  RigV3 at = rig_scale(rig->bone[first], lengths[first]);
  RigM3 turn = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
  for (int k = 0; k + 1 < count; ++k) {
    const float x = k ? 0 : *a++, y = k == 0 || (!thumb && k == 1) ? *a++ : 0, z = *a++;
    turn = rig_times(turn, rig_times(rig->rest[first + k], rig_euler(x, y, z)));
    at = rig_add(at, rig_turn(turn, rig_scale(rig->bone[first + k + 1], lengths[first + k + 1])));
    off[k] = rig_scale(rig_sub(at, want[first + k + 1]), k + 2 == count ? 2 : 1);
  }
}

// rig_solve_finger goes from joint to joint, so where a finger does not lie in one plane, as the rig's must, all of it
// is wrong at the tip. This spreads it: the least squares over the angles and lengths together (Gauss-Newton), held a
// little to what they were.
static inline void rig_settle_finger(const HandRig* rig, int first, int count, const RigV3 want[kRigJoints],
                                     float angles[kRigAngles], float lengths[kRigJoints]) {
  enum { kMost = 11 };
  const int turns = first == kRigThumb ? 5 : 7, n = turns + count - 1;
  const float hold = 1e-4f, step = 1e-3f;  // a centimetre for a radian, and for twice the length: less, and it trembles
  float* const a = angles + rig_angle(first);
  float* const l = lengths + first + 1;
  float gone[kMost] = {0}, brake = 0;
  for (int round = 0; round < 6; ++round) {
    RigV3 off[4], by[kMost][4];
    rig_finger_off(rig, first, count, a, lengths, want, off);
    float before = 0, after = 0;
    for (int k = 0; k + 1 < count; ++k) before += rig_dot(off[k], off[k]);
    for (int i = 0; i < n; ++i) before += hold * gone[i] * gone[i];
    for (int i = 0; i < n; ++i) {
      float* const p = i < turns ? a + i : l + i - turns;
      const float was = *p;
      *p = was + step;
      rig_finger_off(rig, first, count, a, lengths, want, by[i]);
      *p = was;
      for (int k = 0; k + 1 < count; ++k) by[i][k] = rig_scale(rig_sub(by[i][k], off[k]), 1 / step);
    }
    float m[kMost][kMost + 1];
    for (int y = 0; y < n; ++y) {
      for (int x = 0; x < n; ++x) {
        m[y][x] = x == y ? hold + brake : 0;
        for (int k = 0; k + 1 < count; ++k) m[y][x] += rig_dot(by[y][k], by[x][k]);
      }
      m[y][n] = -hold * gone[y];
      for (int k = 0; k + 1 < count; ++k) m[y][n] -= rig_dot(by[y][k], off[k]);
    }
    for (int y = 0; y < n; ++y)
      for (int z = 0; z < n; ++z) {
        if (z == y) continue;
        const float k = m[z][y] / m[y][y];
        for (int x = y; x <= n; ++x) m[z][x] -= k * m[y][x];
      }
    for (int way = 1; way >= -1; way -= 2) {  // a step that makes it worse is taken back, and the next is a shorter one
      for (int i = 0; i < n; ++i) {
        const float d = (float)way * m[i][n] / m[i][i];
        gone[i] += d;
        *(i < turns ? a + i : l + i - turns) += d;
      }
      if (way < 0) break;
      rig_finger_off(rig, first, count, a, lengths, want, off);
      for (int k = 0; k + 1 < count; ++k) after += rig_dot(off[k], off[k]);
      for (int i = 0; i < n; ++i) after += hold * gone[i] * gone[i];
      if (after <= before) break;
      brake = brake > 0 ? 10 * brake : 1e-4f;
    }
  }
}

// How the wrist has to be turned so that the five bones that start at it lie as the rig has them, for these cannot
// bend: a few steps from PICO's own turn, and not far from it. `want` is in the axes of the record, from the wrist.
static inline RigM3 rig_solve_wrist(const HandRig* rig, RigM3 turn, const RigV3 want[kRigJoints], float lengths[kRigJoints]) {
  static const int kBases[5] = {kRigThumb, 5, 10, 15, 20};
  const float hold = 1e-4f;  // to PICO's turn: a centimetre for a radian, as for the fingers
  RigV3 gone = {0, 0, 0};
  for (int step = 0; step < 4; ++step) {
    // The least of |turn (1 + d x) bone - want|^2 + hold |gone + d|^2, for a small d in the wrist's axes.
    float m[3][4] = {{hold, 0, 0, -hold * gone.x}, {0, hold, 0, -hold * gone.y}, {0, 0, hold, -hold * gone.z}};
    for (int i = 0; i < 5; ++i) {
      const int j = kBases[i];
      const RigV3 is = rig_back(turn, want[j]);
      const float mean = rig_dot(rig->bone[j], rig->bone[j]);
      lengths[j] = fmaxf(rig_dot(is, rig->bone[j]) / mean, 0.05f);
      const RigV3 b = rig_scale(rig->bone[j], lengths[j]), c = rig_cross(b, is);
      const float s = rig_dot(b, b), v[3] = {b.x, b.y, b.z}, r[3] = {c.x, c.y, c.z};
      for (int y = 0; y < 3; ++y) {
        for (int x = 0; x < 3; ++x) m[y][x] += (x == y ? s : 0) - v[y] * v[x];
        m[y][3] += r[y];
      }
    }
    for (int y = 0; y < 3; ++y)
      for (int z = 0; z < 3; ++z) {
        if (z == y) continue;
        const float k = m[z][y] / m[y][y];
        for (int x = y; x < 4; ++x) m[z][x] -= k * m[y][x];
      }
    const RigV3 d = {m[0][3] / m[0][0], m[1][3] / m[1][1], m[2][3] / m[2][2]};
    gone = rig_add(gone, d);
    const float h[4] = {d.x / 2, d.y / 2, d.z / 2, 1}, n = 1 / sqrtf(1 + rig_dot(d, d) / 4);
    const float q[4] = {h[0] * n, h[1] * n, h[2] * n, n};
    turn = rig_times(turn, rig_of_quaternion(q));
  }
  return turn;
}

// A hand of the record as ARKit has it. 0: there is no whole hand in it, and nothing is said.
static inline int hand_rig_solve(const HandRig* rig, const IdtrHand* hand, RigHand* out) {
  memset(out, 0, sizeof *out);
  if (!(hand->flags & kIdtrHandTracked)) return 0;
  RigV3 want[kRigJoints] = {{0, 0, 0}};
  RigM3 turned[kRigJoints];
  const IdtrJoint* const wrist = &hand->joints[rig_openxr(kRigWrist)];
  const RigV3 at = {wrist->pose.position[0], wrist->pose.position[1], wrist->pose.position[2]};
  for (int j = 0; j < kRigForearm; ++j) {
    const IdtrJoint* k = &hand->joints[rig_openxr(j)];
    if ((k->flags & 3) != 3) return 0;
    turned[j] = rig_axes(rig->side, rig_of_quaternion(k->pose.orientation));
    want[j] = rig_sub(rig_v3(k->pose.position[0], k->pose.position[1], k->pose.position[2]), at);
    if (!isfinite(rig_length(want[j]) + rig_length(turned[j].x) + rig_length(turned[j].y) + rig_length(turned[j].z))) return 0;
  }
  const RigM3 turn = rig_solve_wrist(rig, turned[kRigWrist], want, out->lengths);
  for (int j = 0; j < kRigForearm; ++j) want[j] = rig_back(turn, want[j]), turned[j] = rig_times(rig_flip(turn), turned[j]);

  float size = 0;
  for (int first = kRigThumb; first < kRigForearm; first = first == kRigThumb ? 5 : first + 5) {
    const int count = first == kRigThumb ? 4 : 5;
    rig_solve_finger(rig, first, count, want, turned, out->angles, out->lengths);
    rig_settle_finger(rig, first, count, want, out->angles, out->lengths);
  }
  for (int j = 5; j < kRigForearm; ++j) size += out->lengths[j] / 20;
  // The forearm: nobody sees it. It goes on straight from the wrist, as long for its hand as Apple's mean one.
  out->lengths[kRigWrist] = 1;
  out->lengths[kRigForearm] = out->lengths[kRigArm] = size;

  RigPose is;
  hand_rig_pose(rig, out->angles, out->lengths, &is);
  // The rig hangs from the index finger's knuckle, so what is wrong there is wrong everywhere else.
  const RigV3 shift = rig_sub(want[kRigIndexKnuckle], is.at[kRigIndexKnuckle]);
  for (int j = 0; j < kRigForearm; ++j) {
    const float off = rig_length(rig_sub(rig_add(is.at[j], shift), want[j]));
    if (j && rig_parent(j) == kRigWrist) out->worst_start = fmaxf(out->worst_start, off);
    else if (off > out->worst) out->worst = off, out->worst_joint = j;
  }
  rig_matrix(turn, at, out->wrist);
  for (int j = 0; j < kRigJoints; ++j) rig_matrix(is.turn[j], j < kRigForearm ? want[j] : is.at[j], out->joints[j]);
  rig_to_quaternion(rig_times(rig_flip(rig->rest[kRigWrist]), turn), out->turn);  // the rig turns first, then lays to rest
  const RigV3 knuckle = rig_add(at, rig_turn(turn, want[kRigIndexKnuckle]));
  out->knuckle[0] = knuckle.x, out->knuckle[1] = knuckle.y, out->knuckle[2] = knuckle.z;
  if (!isfinite(out->worst + out->worst_start + out->turn[0] + out->turn[1] + out->turn[2] + out->turn[3])) return memset(out, 0, sizeof *out), 0;
  return 1;
}
