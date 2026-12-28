// SPDX-License-Identifier: GPL-3.0-or-later

// Tests guest/vision/hand_rig.h with made-up hands. Two ways to run it:
//   on a computer   scripts/test-hand-rig.sh: against a made-up rig of the same build as Apple's, in round numbers
//   in visionOS     the same file built for it (docs/vision/tracking.md): against Apple's own rig, which is asked
//                   for what it is and then has to give the joints back
// It prints distances in millimetres and nothing else of a rig.
#include <stdio.h>
#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

#include "../../guest/vision/hand_rig.h"

static int g_failed;
#define CHECK(what) ((what) ? (void)0 : (void)(printf("  FAILED line %d: %s\n", __LINE__, #what), ++g_failed))

static uint32_t g_seed = 1;
static float between(float low, float high) {
  g_seed = g_seed * 1664525u + 1013904223u;
  return low + (high - low) * (float)(g_seed >> 8) / 16777216.0f;
}
static RigV3 any_v3(float most) { return rig_v3(between(-most, most), between(-most, most), between(-most, most)); }

// ---- The rig that is asked. Both have the shape of getRigTransformsFromEulerPose.
static void made_up_rest(int side, RigM3 rest[kRigJoints], RigV3 bone[kRigJoints]) {
  static const float kBase[5][3] = {{30, 15, 25}, {30, 0, 20}, {30, 0, 10}, {30, 0, 0}, {30, 0, -10}};
  static const float kLong[5][4] = {{50, 40, 30}, {60, 40, 30, 20}, {60, 40, 30, 20}, {60, 40, 30, 20}, {60, 40, 30, 20}};
  static const float kSpread[5] = {0.5f, 0.1f, 0, -0.1f, -0.2f};
  const float s = side == kRigLeft ? 1 : -1;
  const RigM3 none = rig_euler(0, 0, 0);
  for (int j = 0; j < kRigJoints; ++j) rest[j] = none, bone[j] = rig_v3(0, 0, 0);
  if (side == kRigRight) rest[0] = rig_euler((float)M_PI, 0, 0);
  for (int f = 0; f < 5; ++f) {
    const int first = f ? f * 5 : 1;
    bone[first] = rig_v3(s * kBase[f][0] / 1000, s * kBase[f][1] / 1000, -s * kBase[f][2] / 1000);
    rest[first] = rig_euler(f ? 0 : 1, kSpread[f], f ? 0 : 0.2f);
    for (int k = 0; k < (f ? 4 : 3); ++k) bone[first + 1 + k] = rig_v3(s * kLong[f][k] / 1000, 0, 0);
  }
  rest[11] = rig_euler(0.2f, 0, 0), rest[16] = rig_euler(0, 0.1f, 0);
  rest[kRigForearm] = rig_euler(0, (float)M_PI, 0);
  bone[kRigArm] = rig_v3(s * 0.2f, 0, 0);
}
typedef void (*Rig)(const float* angles, const float* lengths, int side, float out[kRigJoints][16], const float turn[4], const float at[3]);

__attribute__((unused)) static void made_up_rig(const float* angles, const float* lengths, int side, float out[kRigJoints][16], const float turn[4], const float at[3]) {
  RigM3 rest[kRigJoints], whole[kRigJoints];
  RigV3 bone[kRigJoints], where[kRigJoints];
  made_up_rest(side, rest, bone);
  float a[kRigJoints][3] = {{0}};
  int n = 0;
  for (int i = 0; i < 3; ++i) a[1][i] = angles[n++];
  a[2][2] = angles[n++], a[3][2] = angles[n++];
  for (int f = 5; f < 25; f += 5) {
    for (int i = 0; i < 3; ++i) a[f][i] = angles[n++];
    a[f + 1][1] = angles[n++], a[f + 1][2] = angles[n++], a[f + 2][2] = angles[n++], a[f + 3][2] = angles[n++];
  }
  a[25][1] = angles[n++], a[25][2] = angles[n++];
  whole[0] = rig_times(rest[0], rig_of_quaternion(turn)), where[0] = rig_v3(0, 0, 0);
  for (int j = 1; j < kRigJoints; ++j) {
    static const int kParent[kRigJoints] = {0, 0, 1, 2, 3, 0, 5, 6, 7, 8, 0, 10, 11, 12, 13, 0, 15, 16, 17, 18, 0, 20, 21, 22, 23, 0, 25};
    const int p = kParent[j];
    const RigM3 local = rig_times(rest[j], rig_times(rig_euler(0, 0, a[j][2]), rig_times(rig_euler(0, a[j][1], 0), rig_euler(a[j][0], 0, 0))));
    where[j] = rig_add(where[p], rig_turn(whole[p], rig_scale(bone[j], lengths[j])));
    whole[j] = rig_times(whole[p], local);
    rig_matrix(local, rig_scale(bone[j], lengths[j]), out[j]);
  }
  rig_matrix(whole[0], rig_sub(rig_v3(at[0], at[1], at[2]), where[kRigIndexKnuckle]), out[0]);
}

#if defined(__APPLE__) && !TARGET_OS_OSX
#include <dlfcn.h>
#include <simd/simd.h>
typedef void (*AppleRig)(const float* angles, const float* lengths, int hand, simd_float4x4* out, float scale, simd_float4 turn, simd_float4 at);
static AppleRig g_apple;
static void apple_rig(const float* angles, const float* lengths, int side, float out[kRigJoints][16], const float turn[4], const float at[3]) {
  simd_float4x4 m[kRigJoints];
  g_apple(angles, lengths, side, m, 1, simd_make_float4(turn[0], turn[1], turn[2], turn[3]), simd_make_float4(at[0], at[1], at[2], 1));
  memcpy(out, m, sizeof m);
}
static Rig the_rig(void) {
  void* hands = dlopen("/System/Library/PrivateFrameworks/Hands.framework/Hands", RTLD_NOW);
  g_apple = hands ? (AppleRig)dlsym(hands, "getRigTransformsFromEulerPose") : NULL;
  return g_apple ? apple_rig : NULL;
}
#else
static Rig the_rig(void) { return made_up_rig; }
#endif

static Rig g_rig;
static HandRig g_learnt[2];
static void ask(int side, float out[kRigJoints][16]) {
  const float none[kRigAngles] = {0}, still[4] = {0, 0, 0, 1}, at[3] = {0};
  float one[kRigJoints];
  for (int j = 0; j < kRigJoints; ++j) one[j] = 1;
  g_rig(none, one, side, out, still, at);
}

static void put(IdtrJoint* j, RigV3 at, RigM3 turn) {
  j->pose.position[0] = at.x, j->pose.position[1] = at.y, j->pose.position[2] = at.z;
  rig_to_quaternion(turn, j->pose.orientation);
  j->radius = 0.01f, j->flags = 15;
}
static RigV3 place(const IdtrJoint* j) { return rig_v3(j->pose.position[0], j->pose.position[1], j->pose.position[2]); }

// The rig's joints for an answer, where they are in the record's axes.
static void made_again(int side, const RigHand* h, RigV3 out[kRigJoints], RigM3 turns[kRigJoints]) {
  float local[kRigJoints][16];
  g_rig(h->angles, h->lengths, side, local, h->turn, h->knuckle);
  for (int j = 0; j < kRigJoints; ++j) {
    const float* m = local[j];
    const RigM3 t = {{m[0], m[1], m[2]}, {m[4], m[5], m[6]}, {m[8], m[9], m[10]}};
    const RigV3 at = {m[12], m[13], m[14]};
    const int p = rig_parent(j);
    out[j] = j ? rig_add(out[p], rig_turn(turns[p], at)) : at;
    turns[j] = j ? rig_times(turns[p], t) : t;
  }
}

typedef struct {
  float joints, starts;  // the worst distance of the rig from the record: the five bones' starts at the wrist, and the rest
} Off;
static Off worse(Off a, Off b) { return (Off){fmaxf(a.joints, b.joints), fmaxf(a.starts, b.starts)}; }

// What holds for every answer. Gives how far the rig is from the record.
static Off check_answer(int side, const IdtrHand* hand, const RigHand* h) {
  RigV3 again[kRigJoints];
  RigM3 turns[kRigJoints];
  made_again(side, h, again, turns);
  const float* w = h->wrist;
  const RigM3 wrist = {{w[0], w[1], w[2]}, {w[4], w[5], w[6]}, {w[8], w[9], w[10]}};
  const RigV3 at = {w[12], w[13], w[14]};
  Off worst = {0, 0};
  for (int j = 0; j < kRigJoints; ++j) {
    const float* m = h->joints[j];
    const RigV3 mine = rig_add(at, rig_turn(wrist, rig_v3(m[12], m[13], m[14])));
    const RigM3 turn = rig_times(wrist, (RigM3){{m[0], m[1], m[2]}, {m[4], m[5], m[6]}, {m[8], m[9], m[10]}});
    // The turns are the rig's own.
    CHECK(rig_length(rig_sub(turn.x, turns[j].x)) < 2e-3f && rig_length(rig_sub(turn.y, turns[j].y)) < 2e-3f);
    if (j >= kRigForearm) continue;
    // The places are the record's.
    CHECK(rig_length(rig_sub(mine, place(&hand->joints[rig_openxr(j)]))) < 1e-5f);
    const float off = rig_length(rig_sub(again[j], place(&hand->joints[rig_openxr(j)])));
    worst = worse(worst, j && rig_parent(j) == kRigWrist ? (Off){0, off} : (Off){off, 0});
  }
  CHECK(fabsf(worst.joints - h->worst) < 5e-5f && fabsf(worst.starts - h->worst_start) < 5e-5f);
  CHECK(rig_length(rig_sub(again[kRigIndexKnuckle], place(&hand->joints[rig_openxr(kRigIndexKnuckle)]))) < 1e-5f);
  // The forearm starts at the wrist and goes away from the fingers.
  const RigV3 arm = rig_v3(h->joints[kRigArm][12], h->joints[kRigArm][13], h->joints[kRigArm][14]);
  const RigV3 middle = rig_v3(h->joints[11][12], h->joints[11][13], h->joints[11][14]);
  CHECK(fabsf(h->joints[kRigForearm][12]) + fabsf(h->joints[kRigForearm][13]) + fabsf(h->joints[kRigForearm][14]) < 1e-5f);
  CHECK(rig_length(arm) > 0.1f && rig_length(arm) < 0.5f && rig_dot(arm, middle) < -0.5f * rig_length(arm) * rig_length(middle));
  return worst;
}

// ---- Hands the rig itself made: angles and lengths have to come back.
static void test_own_hands(void) {
  Off worst = {0, 0};
  float off = 0;
  for (int n = 0; n < 2000; ++n) {
    const int side = n & 1;
    RigHand in = {.turn = {between(-1, 1), between(-1, 1), between(-1, 1), between(-1, 1)}};
    float l = 0;
    for (int i = 0; i < 4; ++i) l += in.turn[i] * in.turn[i];
    if (l < 0.01f) continue;
    for (int i = 0; i < 4; ++i) in.turn[i] /= sqrtf(l);
    for (int i = 0; i < 3; ++i) in.knuckle[i] = between(-1, 1);
    const float size = between(0.75f, 1.25f);
    for (int j = 0; j < kRigJoints; ++j) in.lengths[j] = size * between(0.9f, 1.1f);
    float* a = in.angles;
    for (int i = 0; i < 3; ++i) *a++ = between(-0.4f, 0.4f);
    *a++ = between(0, 1), *a++ = between(0, 1.2f);
    for (int f = 0; f < 4; ++f) {
      for (int i = 0; i < 3; ++i) *a++ = between(-0.15f, 0.15f);
      *a++ = between(-0.3f, 0.3f), *a++ = between(-0.3f, 1.5f), *a++ = between(0, 1.7f), *a++ = between(0, 1.2f);
    }
    RigV3 at[kRigJoints];
    RigM3 turns[kRigJoints];
    made_again(side, &in, at, turns);
    IdtrHand hand = {.flags = kIdtrHandTracked};
    // An OpenXR joint from the rig's: rig_axes the other way round, written out.
    const float s = side == kRigLeft ? 1 : -1;
    for (int j = 0; j < kRigForearm; ++j)
      put(&hand.joints[j + 1], at[j], (RigM3){rig_scale(turns[j].z, -1), rig_scale(turns[j].y, -s), rig_scale(turns[j].x, -s)});
    RigHand out;
    CHECK(hand_rig_solve(&g_learnt[side], &hand, &out));
    worst = worse(worst, check_answer(side, &hand, &out));
    for (int i = 0; i < 33; ++i) off = fmaxf(off, fabsf(out.angles[i] - in.angles[i]));
    for (int j = 1; j < kRigForearm; ++j) off = fmaxf(off, fabsf(out.lengths[j] - in.lengths[j]));
  }
  printf("own hands: worst joint %.3f mm, worst angle or length off by %.4f\n", fmaxf(worst.joints, worst.starts) * 1000, off);
  CHECK(worst.joints < 0.0005f && worst.starts < 0.0005f);
  CHECK(off < 0.02f);
}

// ---- Hands made without the rig, as an OpenXR runtime gives them: each finger from its own bones and bends.
typedef struct {
  const char* name;
  float bend[5][3];  // the thumb's and the four fingers' three joints, radians
  float spread;      // of the fingers
} Shape;
static const Shape kShapes[] = {
    {"flat", {{0.1f, 0.1f, 0.05f}, {0.02f, 0.02f, 0.02f}, {0.02f, 0.02f, 0.02f}, {0.02f, 0.02f, 0.02f}, {0.02f, 0.02f, 0.02f}}, 0},
    {"spread", {{-0.2f, 0, 0}, {-0.1f, 0.05f, 0}, {-0.1f, 0.05f, 0}, {-0.1f, 0.05f, 0}, {-0.1f, 0.05f, 0}}, 0.2f},
    {"at ease", {{0.2f, 0.3f, 0.2f}, {0.4f, 0.4f, 0.2f}, {0.5f, 0.5f, 0.3f}, {0.5f, 0.5f, 0.3f}, {0.5f, 0.5f, 0.3f}}, 0.05f},
    {"fist", {{0.5f, 0.7f, 0.8f}, {1.4f, 1.7f, 1.0f}, {1.5f, 1.7f, 1.0f}, {1.5f, 1.7f, 1.0f}, {1.4f, 1.6f, 1.0f}}, -0.03f},
    {"pinch", {{0.4f, 0.4f, 0.5f}, {0.8f, 1.0f, 0.5f}, {0.4f, 0.5f, 0.3f}, {0.3f, 0.4f, 0.2f}, {0.2f, 0.3f, 0.2f}}, 0.05f},
    {"pointing", {{0.5f, 0.6f, 0.6f}, {0, 0.05f, 0}, {1.4f, 1.6f, 0.9f}, {1.4f, 1.6f, 0.9f}, {1.3f, 1.5f, 0.9f}}, 0},
};
enum { kShapeCount = sizeof kShapes / sizeof *kShapes, kEachShape = 400 };

static RigV3 g_tilt;  // of the wrist's own axes against the hand: a runtime may see them a little otherwise than Apple
// base: how far the bones at the wrist start from where the rig would have them; noise: of every joint. Metres.
static void outside_hand(int side, const Shape* shape, float size, float base, float noise, IdtrHand* hand) {
  static const float kLong[5][4] = {{46, 32, 26}, {66, 40, 24, 22}, {64, 45, 28, 23}, {58, 42, 27, 23}, {54, 33, 20, 21}};
  static const float kFan[5] = {0, 0.1f, 0, -0.08f, -0.18f};
  memset(hand, 0, sizeof *hand);
  hand->flags = kIdtrHandTracked;
  float q[4], l = 0;
  for (int i = 0; i < 4; ++i) q[i] = between(-1, 1), l += q[i] * q[i];
  for (int i = 0; i < 4; ++i) q[i] = l > 0.01f ? q[i] / sqrtf(l) : i == 3;
  const RigM3 room = rig_of_quaternion(q);
  const RigV3 where = any_v3(1);
  const HandRig* rig = &g_learnt[side];
  // A right hand, palm down, fingers to -z; the left one is its picture in the mirror.
  const float m = side == kRigRight ? 1 : -1;
#define PUT(n, p, t)                                                                                               \
  do {                                                                                                             \
    RigV3 p_ = rig_add(p, any_v3(noise / 1.732f));                                                                 \
    RigM3 t_ = t;                                                                                                  \
    p_.x *= m, t_.x.y *= m, t_.x.z *= m, t_.y.x *= m, t_.z.x *= m;                                                 \
    put(&hand->joints[n], rig_add(where, rig_turn(room, p_)), rig_times(room, t_));                                \
  } while (0)
  PUT(0, rig_v3(0, 0, -0.06f * size), rig_euler(0, 0, 0));
  PUT(1, rig_v3(0, 0, 0), rig_euler(g_tilt.x, g_tilt.y, g_tilt.z));
  for (int f = 0; f < 5; ++f) {
    const int first = f ? f * 5 : 1;
    // Where the rig starts this finger, in OpenXR's axes of the wrist, and then `base` beside it.
    const RigV3 b = rig->bone[first];
    const float s = side == kRigRight ? -1 : 1;
    RigV3 at = rig_scale(rig_v3(m * -b.z, -s * b.y, -s * b.x), size);
    RigV3 beside = any_v3(1);
    beside = rig_scale(beside, base / fmaxf(rig_length(beside), 0.01f));
    at = rig_add(at, beside);
    // rig_euler's x turns -z upwards: a bend is against it.
    RigM3 t = f ? rig_euler(0, kFan[f], 0) : rig_times(rig_euler(-0.35f, 0.65f, 0), rig_euler(0, 0, 1.0f));
    for (int k = 0; k < (f ? 5 : 4); ++k) {
      if (f && k == 1) t = rig_times(t, rig_times(rig_euler(0, shape->spread * (float)(2.5f - (float)f) / 1.5f, 0), rig_euler(-shape->bend[f][0], 0, 0)));
      else if (f && k > 1 && k < 4) t = rig_times(t, rig_euler(-shape->bend[f][k - 1], 0, 0));
      else if (!f && k < 3) t = rig_times(t, rig_euler(-shape->bend[0][k] * (k ? 1 : 0.5f), 0, 0));
      PUT(first + 1 + k, at, t);
      if (k < (f ? 4 : 3)) at = rig_add(at, rig_turn(t, rig_v3(0, 0, -kLong[f][k] / 1000 * size)));
    }
  }
#undef PUT
}

static int g_within;  // of the hands of the last outside_hands: with every joint after the starts within 5 mm
static Off outside_hands(float base, float noise, int print) {
  g_within = 0;
  Off all = {0, 0};
  for (int s = 0; s < kShapeCount; ++s) {
    Off worst = {0, 0};
    for (int n = 0; n < kEachShape; ++n) {
      IdtrHand hand;
      RigHand out;
      const int side = n & 1;
      outside_hand(side, &kShapes[s], between(0.75f, 1.25f), base, noise, &hand);
      CHECK(hand_rig_solve(&g_learnt[side], &hand, &out));
      const Off off = check_answer(side, &hand, &out);
      worst = worse(worst, off), g_within += off.joints < 0.005f;
      if (base == 0) {
        // A finger closes with positive angles, and only about as far as it was closed.
        const float* a = out.angles + 5;
        for (int f = 1; f < 5; ++f, a += 7)
          for (int k = 0; k < 2; ++k) CHECK(fabsf(a[5 + k] - kShapes[s].bend[f][1 + k]) < 0.25f);
      }
    }
    if (print) printf("  %-8s worst joint %.2f mm, worst start of a bone %.2f mm\n", kShapes[s].name, worst.joints * 1000, worst.starts * 1000);
    all = worse(all, worst);
  }
  return all;
}

static void test_outside_hands(void) {
  printf("hands of an OpenXR runtime, 1 mm of noise, the bones start where the rig has them:\n");
  Off off = outside_hands(0, 0.001f, 1);
  CHECK(off.joints < 0.005f && off.starts < 0.005f);
  g_tilt = rig_v3(0.2f, -0.2f, 0.2f);
  off = outside_hands(0, 0.001f, 0);
  g_tilt = rig_v3(0, 0, 0);
  printf("the wrist's own axes tilted by 0.35: worst joint %.2f mm, worst start of a bone %.2f mm\n", off.joints * 1000, off.starts * 1000);
  CHECK(off.joints < 0.005f && off.starts < 0.005f);
  // Where a bone starts beside the rig's own way, the rig cannot follow with that start; with the fingers it can.
  for (int mm = 3; mm <= 15; mm += 4) {
    off = outside_hands((float)mm / 1000, 0.001f, 0);
    const float share = (float)g_within / (kShapeCount * kEachShape);
    printf("each bone starts %2d mm beside that: worst joint %.2f mm, %.1f %% of the hands within 5 mm; worst start of a bone %.2f mm\n", mm,
           off.joints * 1000, share * 100, off.starts * 1000);
    if (mm == 3) CHECK(off.joints < 0.005f);
    if (mm == 7) CHECK(share > 0.99f);
  }
}

static void test_refusals(void) {
  float rest[kRigJoints][16];
  HandRig rig;
  for (int side = 0; side < 2; ++side) {
    ask(side, rest);
    CHECK(hand_rig_learn(&rig, side, (const float(*)[16])rest));
    CHECK(!hand_rig_learn(&rig, !side, (const float(*)[16])rest));  // the other hand's
    rest[7][12] = -rest[7][12];
    CHECK(!hand_rig_learn(&rig, side, (const float(*)[16])rest));
    ask(side, rest);
    rest[kRigThumb][13] = -rest[kRigThumb][13];  // a thumb on the back of the hand
    CHECK(!hand_rig_learn(&rig, side, (const float(*)[16])rest));
    ask(side, rest);
    rest[3][0] = 2;
    CHECK(!hand_rig_learn(&rig, side, (const float(*)[16])rest));
    ask(side, rest);
    rest[12][13] = NAN;
    CHECK(!hand_rig_learn(&rig, side, (const float(*)[16])rest));
  }
  memset(rest, 0, sizeof rest);
  CHECK(!hand_rig_learn(&rig, kRigLeft, (const float(*)[16])rest));

  static const RigHand kNothing;
  IdtrHand good, bad;
  RigHand out;
  outside_hand(kRigLeft, &kShapes[2], 1, 0, 0, &good);
  CHECK(hand_rig_solve(&g_learnt[kRigLeft], &good, &out));
  bad = good, bad.flags = 0;
  CHECK(!hand_rig_solve(&g_learnt[kRigLeft], &bad, &out) && !memcmp(&out, &kNothing, sizeof out));
  for (int j = 1; j < kIdtrJoints; ++j)
    for (int flag = 1; flag <= 2; ++flag) {
      bad = good, bad.joints[j].flags &= ~(uint32_t)flag;
      CHECK(!hand_rig_solve(&g_learnt[kRigLeft], &bad, &out) && !memcmp(&out, &kNothing, sizeof out));
    }
  bad = good, bad.joints[0].flags = 0;  // the palm is not needed
  CHECK(hand_rig_solve(&g_learnt[kRigLeft], &bad, &out));
  // Guessed joints are joints: whoever wants only seen ones looks at the flags.
  bad = good;
  for (int j = 0; j < kIdtrJoints; ++j) bad.joints[j].flags = 3;
  CHECK(hand_rig_solve(&g_learnt[kRigLeft], &bad, &out));
  bad = good, bad.joints[9].pose.position[1] = NAN;
  CHECK(!hand_rig_solve(&g_learnt[kRigLeft], &bad, &out) && !memcmp(&out, &kNothing, sizeof out));
  // All joints in one place: whatever is said, it is a number.
  bad = good;
  for (int j = 0; j < kIdtrJoints; ++j) bad.joints[j].pose = good.joints[1].pose;
  if (hand_rig_solve(&g_learnt[kRigLeft], &bad, &out))
    for (int i = 0; i < kRigAngles; ++i) CHECK(isfinite(out.angles[i]));
}

// A hand that moves a little is answered with a rig that moves and turns a little. (Its angles may move more: with a
// finger bent at the knuckle, two of them do nearly the same.)
static void test_steady(void) {
  float moved = 0, turned = 0, angle = 0;
  for (int n = 0; n < 1200; ++n) {
    const int side = n & 1;
    IdtrHand hand;
    outside_hand(side, &kShapes[n % kShapeCount], 1, 0.003f, 0, &hand);
    RigHand h[2];
    RigV3 at[2][kRigJoints];
    RigM3 turns[2][kRigJoints];
    for (int k = 0; k < 2; ++k) {
      CHECK(hand_rig_solve(&g_learnt[side], &hand, &h[k]));
      made_again(side, &h[k], at[k], turns[k]);
      for (int j = 0; j < kIdtrJoints; ++j)
        for (int i = 0; i < 3; ++i) hand.joints[j].pose.position[i] += between(-0.0002f, 0.0002f);
    }
    for (int j = 0; j < kRigForearm; ++j) {
      moved = fmaxf(moved, rig_length(rig_sub(at[0][j], at[1][j])));
      turned = fmaxf(turned, rig_length(rig_sub(turns[0][j].y, turns[1][j].y)));
      turned = fmaxf(turned, rig_length(rig_sub(turns[0][j].z, turns[1][j].z)));
    }
    for (int i = 0; i < 33; ++i) angle = fmaxf(angle, fabsf(h[0].angles[i] - h[1].angles[i]));
  }
  printf("0.2 mm of trembling moves no joint by more than %.2f mm, turns none by more than %.3f, and no angle by more than %.3f\n",
         moved * 1000, turned, angle);
  CHECK(moved < 0.001f);
  CHECK(turned < 0.1f);
}

int main(void) {
  g_rig = the_rig();
  if (!g_rig) return printf("no rig here\n"), 1;
  for (int side = 0; side < 2; ++side) {
    float rest[kRigJoints][16];
    ask(side, rest);
    if (!hand_rig_learn(&g_learnt[side], side, (const float(*)[16])rest)) return printf("side %d: not the rig this file knows\n", side), 1;
  }
  test_own_hands();
  test_outside_hands();
  test_steady();
  test_refusals();
  printf(g_failed ? "handrigtest: %d FAILED\n" : "handrigtest: ok\n", g_failed);
  return g_failed != 0;
}
