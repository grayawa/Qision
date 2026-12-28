// SPDX-License-Identifier: GPL-3.0-or-later
// A hand as Hands.framework keeps it, for queries at a moment in time: `hands_state_v2`. arkitd hands it to each
// client, whose predictor (`hands_predictor_v2_query_hands_with_timestamp`) carries it to the moment asked for and has
// Apple's hand rig make the joints. docs/vision/tracking.md, "The hands".
//
// The layout is from how the framework's exported functions read and write it, visionOS 27.3 (24N311); nothing exported
// sets its parts. What a name here does not say, nothing we know of reads, and it stays zero.
//
// Plain C with no dependency but the C library: tests/host/handstatetest.c runs it against Apple's predictor.
#pragma once
#include "../vision/hand_rig.h"

typedef struct {
  int64_t value;
  int32_t scale;
  uint32_t flags;  // 1: valid
  int64_t epoch;
} HandsTime;  // CMTime

typedef struct {
  float knuckle[4], velocity[4];  // of the index finger's knuckle, in visionOS's world
  uint8_t spare[0x1c0];
  float turn[4], turning[4];      // the second: how far it turns in 1/90 s, in its own axes
  uint8_t spare2[0x40];
  struct {
    float angle, speed;
    uint8_t spare[0x38];
  } angles[kRigAngles];
  float scale, spare3;
  float lengths[kRigJoints];
  uint8_t spare4[0x6c];
  uint64_t identifier;
  float radius;
  uint8_t actions[4], cancelled;  // the first action: the pinch
  float health;
  uint8_t side;
  uint8_t seen[kRigJoints];       // a joint's confidence, 0 or 1
  float uncertain[kRigJoints], covered[6][kRigJoints];
  uint8_t input_off, silent, known, tracked;  // known: there is all of the above
  uint8_t spare5[4];
} HandsStateHand;

typedef struct {
  HandsStateHand hands[2];  // the right one, the left one
  HandsTime time, exposure;
  uint8_t spare[0x10];
  float device[16];         // in the world
  uint32_t divider;         // the rate is the pulse's by this. Clients divide by it
  uint64_t pulse;
} HandsState;
IDTR_ASSERT(sizeof(HandsStateHand) == 0xf10 && sizeof(HandsState) == 0x1eb0);
IDTR_ASSERT(offsetof(HandsStateHand, turn) == 0x1e0 && offsetof(HandsStateHand, angles) == 0x240);
IDTR_ASSERT(offsetof(HandsStateHand, scale) == 0xb00 && offsetof(HandsStateHand, lengths) == 0xb08);
IDTR_ASSERT(offsetof(HandsStateHand, identifier) == 0xbe0 && offsetof(HandsStateHand, health) == 0xbf4);
IDTR_ASSERT(offsetof(HandsStateHand, seen) == 0xbf9 && offsetof(HandsStateHand, uncertain) == 0xc14);
IDTR_ASSERT(offsetof(HandsStateHand, covered) == 0xc80 && offsetof(HandsStateHand, known) == 0xf0a);
IDTR_ASSERT(offsetof(HandsState, time) == 0x1e20 && offsetof(HandsState, exposure) == 0x1e38);
IDTR_ASSERT(offsetof(HandsState, device) == 0x1e60 && offsetof(HandsState, pulse) == 0x1ea8);

// A turn about v, by its length, and the way back. For small ones: the way back is good up to a right angle and more.
static inline void rig_turned_by(RigV3 v, float q[4]) {
  const float angle = rig_length(v), k = angle > 1e-6f ? sinf(angle / 2) / angle : 0.5f;
  q[0] = v.x * k, q[1] = v.y * k, q[2] = v.z * k, q[3] = cosf(angle / 2);
}
static inline RigV3 rig_turn_of(RigM3 m) {
  float q[4];
  rig_to_quaternion(m, q);
  const float s = q[3] < 0 ? -2 : 2, sine = rig_length(rig_v3(q[0], q[1], q[2]));
  const float k = sine > 1e-6f ? s * atan2f(sine, fabsf(q[3])) / sine : s;
  return rig_v3(q[0] * k, q[1] * k, q[2] * k);
}

enum { kHandsWindow = 8 };  // the states a predictor keeps
// What is kept of a hand from one record to the next.
typedef struct {
  int count;                     // how many of `times` there are, the newest first
  double times[kHandsWindow];
  RigV3 knuckle;                 // the newest ones, as they were before hands_state_hand changed them
  RigM3 turn;
  float angles[kRigAngles];
} HandsPast;

// Whether there is to be a state for `seconds` after one for `last`. For a moment before its newest state the predictor
// divides by what lies between the newest two: with half a millisecond the hand is somewhere else. Records come closer
// than frames only when some were held up, and the next one is not far.
static inline int hands_state_due(double last, double seconds) { return !(seconds - last < 0.004 && seconds - last > -0.1); }

// One hand of the state. `world` is the room in visionOS's world.
//
// The predictor takes the mean of all states of the last 30 ms before it looks ahead. Apple's hands come 30 times a
// second, so there it is one state. PICO's come with every frame, and the mean of three lies a frame behind. So each
// state is put ahead by its own speed for as long as that mean lies behind, and the mean comes out where the hand is.
static inline void hands_state_hand(HandsPast* past, HandsStateHand* out, const HandRig* rig, const RigHand* h, const IdtrHand* hand,
                                    const IdtrPose* world, double seconds) {
  const RigM3 room = rig_of_quaternion(world->orientation);
  const float* w = h->wrist;
  const RigM3 wrist = rig_times(room, (RigM3){{w[0], w[1], w[2]}, {w[4], w[5], w[6]}, {w[8], w[9], w[10]}});
  const RigM3 turn = rig_times(rig_flip(rig->rest[kRigWrist]), wrist);
  const RigV3 in_room = {h->knuckle[0], h->knuckle[1], h->knuckle[2]};
  const RigV3 knuckle = rig_add(rig_place(world), rig_turn(room, in_room));

  RigV3 going = {0, 0, 0}, turning = {0, 0, 0};
  float bending[kRigAngles] = {0};
  const double gone = past->count ? seconds - past->times[0] : 0;
  if (!(gone > 0 && gone < 0.05)) past->count = 0;
  double behind = 0;
  if (past->count) {
    const float k = (float)(1 / gone);
    going = rig_scale(rig_sub(knuckle, past->knuckle), k);
    turning = rig_scale(rig_turn_of(rig_times(rig_flip(past->turn), turn)), k);
    for (int i = 0; i < kRigAngles; ++i) {
      const float by = h->angles[i] - past->angles[i];
      if (fabsf(by) < 0.5f) bending[i] = by * k;  // more is no finger's: the rig has found another way to the same place
    }
    int n = 0;
    while (n < past->count && seconds - past->times[n] <= 0.03) behind += seconds - past->times[n++];
    behind /= n + 1;
  }
  past->count = past->count < kHandsWindow - 1 ? past->count + 1 : kHandsWindow - 1;
  memmove(past->times + 1, past->times, (size_t)(past->count - 1) * sizeof past->times[0]);
  past->times[0] = seconds, past->knuckle = knuckle, past->turn = turn;
  memcpy(past->angles, h->angles, sizeof past->angles);

  const float ahead = (float)behind;
  float by[4];
  memset(out, 0, sizeof *out);
  const RigV3 at = rig_add(knuckle, rig_scale(going, ahead));
  rig_turned_by(rig_scale(turning, ahead), by);
  rig_to_quaternion(rig_times(turn, rig_of_quaternion(by)), out->turn);
  for (int i = 0; i < kRigAngles; ++i) out->angles[i].angle = h->angles[i] + bending[i] * ahead, out->angles[i].speed = bending[i];
  // The runtime's own speeds, where it says them: it knows more of the hand than two places.
  if (hand->flags & kIdtrWristAngularVelocity) {
    const RigV3 spin = {hand->angular_velocity[0], hand->angular_velocity[1], hand->angular_velocity[2]};
    turning = rig_back(wrist, rig_turn(room, spin));
    if (hand->flags & kIdtrWristVelocity)
      going = rig_turn(room, rig_add(rig_v3(hand->velocity[0], hand->velocity[1], hand->velocity[2]),
                                     rig_cross(spin, rig_sub(in_room, rig_v3(w[12], w[13], w[14])))));
  }
  out->knuckle[0] = at.x, out->knuckle[1] = at.y, out->knuckle[2] = at.z, out->knuckle[3] = 1;
  out->velocity[0] = going.x, out->velocity[1] = going.y, out->velocity[2] = going.z;
  rig_turned_by(rig_scale(turning, 1 / 90.0f), out->turning);
  out->scale = 1;
  memcpy(out->lengths, h->lengths, sizeof out->lengths);
  out->identifier = (uint64_t)hand->found << 1 | (unsigned)rig->side;
  out->actions[0] = (hand->flags & kIdtrPinching) != 0;
  out->cancelled = (hand->flags & kIdtrPinchCutOff) != 0;
  out->health = 1;
  out->side = (uint8_t)rig->side;
  for (int j = 0; j < kRigJoints; ++j) out->seen[j] = j < kRigForearm, out->uncertain[j] = j < kRigForearm ? 0 : 1;
  out->known = out->tracked = 1;
}

// The rest of the state.
static inline void hands_state_times(HandsState* s, double seconds, const float device[16], unsigned pulse) {
  s->time = s->exposure = (HandsTime){.value = (int64_t)(seconds * 1e9), .scale = 1000000000, .flags = 1};
  memcpy(s->device, device, sizeof s->device);
  s->divider = 1, s->pulse = pulse;
}
