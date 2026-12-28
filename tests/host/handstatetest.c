// SPDX-License-Identifier: GPL-3.0-or-later

// Tests guest/arkit/hands_state.h: made-up hands go into Apple's own predictor (Hands.framework) as arkitd's state,
// and come back for other moments. Runs in visionOS only (scripts/test-hand-rig.sh guest). It prints distances in
// millimetres and counts.
#include <dlfcn.h>
#include <simd/simd.h>
#include <stdio.h>
#include <stdlib.h>

#include "../../guest/arkit/hands_state.h"
#include "../../guest/vision/tracking-test/made_up.h"

#define NAMES(X)                                                                                                       \
  X(void, getRigTransformsFromEulerPose, (const float*, const float*, int, simd_float4x4*, float, simd_float4, simd_float4)) \
  X(void*, hands_predictor_v2_alloc, (void))                                                                           \
  X(void, hands_predictor_v2_push_state, (void*, const void*))                                                         \
  X(int, hands_predictor_v2_query_hands_with_timestamp, (void*, double, void*))                                        \
  X(size_t, hands_state_v2_get_size, (void))                                                                           \
  X(void*, ARHandsAlloc, (void))                                                                                       \
  X(void*, ARHandsGetHandByType, (void*, long))                                                                        \
  X(simd_float4x4, ARHandGetWristTransform, (void*))                                                                   \
  X(void*, ARHandGetFingerByType, (void*, long))                                                                       \
  X(simd_float4x4, ARFingerGetJointTransformByIndex, (void*, int))
#define X(r, n, a) static r(*n) a;
NAMES(X)
#undef X

static HandRig g_rigs[2];

// Where the hands' joints are in the world, from the predictor's answer.
static int joints(void* hands, int side, simd_float4x4 device, simd_float4 out[kRigForearm]) {
  void* h = ARHandsGetHandByType(hands, side);
  if (!h) return 0;
  simd_float4x4 all[kRigForearm];
  all[0] = simd_mul(device, ARHandGetWristTransform(h));
  for (int j = 1; j < kRigForearm; ++j)
    all[j] = simd_mul(all[rig_parent(j)], ARFingerGetJointTransformByIndex(ARHandGetFingerByType(h, j / 5), j < 5 ? j - 1 : j % 5));
  for (int j = 0; j < kRigForearm; ++j) out[j] = all[j].columns[3];
  return 1;
}

// Seven seconds of records `rate` times a second, and after each a question `ahead` seconds after it. kLost: up to three
// after each other are missing; kBunched: one in ten comes right after the one before.
enum { kEven, kLost, kBunched };
static int run(double rate, double ahead, const IdtrPose* world, int how) {
  void* predictor = hands_predictor_v2_alloc();
  void* answer = ARHandsAlloc();
  HandsPast past[2] = {{0}};
  HandsState* state = aligned_alloc(16, sizeof *state);
  simd_float4x4 device = matrix_identity_float4x4;
  const RigM3 room = rig_of_quaternion(world->orientation);
  float worst = 0;
  double sum = 0;
  int n = 0, over = 0, lost = 0;
  const int records = (int)(7 * rate);
  unsigned dice = 7;
  double t = 100, stated = 0;
  for (int i = 0; i < records; ++i) {
    dice = dice * 1103515245u + 12345u;
    const unsigned thrown = dice >> 16 & 0x7fff;
    t += how == kLost ? (1 + thrown % 4) / rate : how == kBunched && thrown % 10 == 0 ? 0.0005 : 1 / rate;
    if (!hands_state_due(stated, t)) continue;
    stated = t;
    IdtrRecord r;
    made_up_record(made_up_time(t), kIdtrHands | kIdtrHead, &r);
    memset(state, 0, sizeof *state);
    for (int side = 0; side < 2; ++side) {
      RigHand h;
      if (hand_rig_solve(&g_rigs[side], &r.hands[side == kRigRight], &h))
        hands_state_hand(&past[side], &state->hands[side], &g_rigs[side], &h, &r.hands[side == kRigRight], world, t);
    }
    float one[16];
    memcpy(one, &device, sizeof one);
    hands_state_times(state, t, one, (unsigned)rate);
    hands_predictor_v2_push_state(predictor, state);
    if (i < 10) continue;
    const int told = hands_predictor_v2_query_hands_with_timestamp(predictor, t + ahead, answer);
    made_up_record(made_up_time(t + ahead), kIdtrHands, &r);
    for (int side = 0; side < 2; ++side) {
      simd_float4 is[kRigForearm];
      if (!told || !joints(answer, side, device, is)) {
        lost++;
        continue;
      }
      float most = 0;
      for (int j = 0; j < kRigForearm; ++j) {
        const float* p = r.hands[side == kRigRight].joints[rig_openxr(j)].pose.position;
        const RigV3 want = rig_add(rig_place(world), rig_turn(room, rig_v3(p[0], p[1], p[2])));
        most = fmaxf(most, simd_distance(is[j].xyz, simd_make_float3(want.x, want.y, want.z)));
      }
      worst = fmaxf(worst, most), sum += most, over += most > 0.005f;
      n++;
    }
  }
  static const char* const kHow[] = {"", ", some lost", ", some in bunches"};
  printf("%5.0f a second%s, %+6.1f ms: %4d hands, worst joint %5.2f mm, mean of the worst %5.2f mm, over 5 mm: %d, no answer: %d\n",
         rate, kHow[how], ahead * 1e3, n, worst * 1e3f, n ? sum / n * 1e3 : 0, over, lost);
  free(state);
  return n > 0 && !lost;
}

int main(void) {
  void* const a = dlopen("/System/Library/PrivateFrameworks/Hands.framework/Hands", RTLD_NOW);
  void* const b = dlopen("/System/Library/PrivateFrameworks/ARKitFoundation.framework/ARKitFoundation", RTLD_NOW);
#define X(r, n, args) \
  if (!(*(void**)&n = dlsym(RTLD_DEFAULT, #n)) && !(*(void**)&n = dlsym(a, #n)) && !(*(void**)&n = dlsym(b, #n))) return printf("%s is not there\n", #n), 1;
  NAMES(X)
#undef X
  if (hands_state_v2_get_size() != sizeof(HandsState)) return printf("the state is another one\n"), 1;
  int ok = 1;
  for (int side = 0; side < 2; ++side) {
    float none[kRigAngles] = {0}, one[kRigJoints], rest[kRigJoints][16];
    for (int j = 0; j < kRigJoints; ++j) one[j] = 1;
    simd_float4x4 out[kRigJoints];
    getRigTransformsFromEulerPose(none, one, side, out, 1, simd_make_float4(0, 0, 0, 1), simd_make_float4(0, 0, 0, 1));
    memcpy(rest, out, sizeof rest);
    ok &= hand_rig_learn(&g_rigs[side], side, rest);
  }
  if (!ok) return printf("the rig is another one\n"), 1;
  const IdtrPose still = {{0, 0, 0}, {0, 0, 0, 1}}, turned = {{1, -2, 3}, {0.1f, 0.7f, 0.1f, 0.7f}};
  static const double kAhead[] = {0, 0.004, 0.011, 0.020, 0.035, -0.010, -0.020};
  for (unsigned i = 0; i < sizeof kAhead / sizeof *kAhead; ++i) ok &= run(90, kAhead[i], &still, kEven) & run(90, kAhead[i], &still, kLost) & run(90, kAhead[i], &still, kBunched);
  ok &= run(72, 0.011, &still, kEven) & run(120, 0.011, &still, kEven) & run(60, 0.011, &still, kEven) & run(30, 0.011, &still, kEven);
  ok &= run(90, 0.011, &turned, kEven);
  puts(ok ? "every question was answered" : "FAILED");
  return !ok;
}
