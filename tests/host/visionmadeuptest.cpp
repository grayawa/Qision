// SPDX-License-Identifier: GPL-3.0-or-later

// The wearer that a test plays (kernel/vision_made_up.h): a hand that is one, the pinch where it was asked for, and no
// change to the head, on any computer:
//   c++ -std=gnu++20 tests/host/visionmadeuptest.cpp kernel/vision_pose.cpp -o t && ./t
#include "../../kernel/vision_made_up.h"

#include <cmath>
#include <cstdio>

using namespace idroid;
namespace mu = vision_made_up;

static int failures = 0;
#define CHECK(what, ...)                            \
  do {                                              \
    if (!(__VA_ARGS__)) {                           \
      printf("FAIL %s (line %d)\n", what, __LINE__); \
      ++failures;                                   \
    }                                               \
  } while (0)

constexpr uint64_t kMs = 1000000, kFrame = 11 * kMs, kLasts = 500 * kMs;

static float apart(const IdtrHand& h) { return rig_length(rig_sub(rig_place(&h.joints[mu::kThumbTip].pose), rig_place(&h.joints[mu::kIndexTip].pose))); }
static RigV3 between(const IdtrHand& h) {
  return rig_scale(rig_add(rig_place(&h.joints[mu::kThumbTip].pose), rig_place(&h.joints[mu::kIndexTip].pose)), 0.5f);
}
static bool near(RigV3 a, RigV3 b, float by) { return rig_length(rig_sub(a, b)) <= by; }

static vision_input::NaturalInput looks(bool pinching) {
  vision_input::NaturalInput in;
  in.origin[1] = 1.5;
  in.direction[2] = -1;
  in.right.tracked = true;
  in.right.pinching = pinching;
  in.right.position[0] = 0.2, in.right.position[1] = 1.1, in.right.position[2] = -0.4;
  return in;
}

int main() {
  for (int side = 0; side < 2; ++side) {
    IdtrHand open{}, closed{};
    mu::joints(side, 0, open.joints);
    mu::joints(side, 1, closed.joints);
    CHECK("the pads touch: as far apart as a finger is thick", std::fabs(apart(closed) - 0.012f) < 0.002f);
    CHECK("and are apart", apart(open) > 0.04f);
    float before = apart(open);
    for (float c = 0.1f; c < 1.01f; c += 0.1f) {
      IdtrHand h{};
      mu::joints(side, c, h.joints);
      CHECK("they come nearer all the way", apart(h) < before);
      before = apart(h);
    }
    // The thumb is towards the other hand; the fingers lie ahead.
    CHECK("the thumb's side", (closed.joints[mu::kThumbTip].pose.position[0] < 0) == (side == 1));
    for (int f = 1; f < 5; ++f) CHECK("ahead", open.joints[f * 5 + 5].pose.position[2] < -0.12f);
  }

  // A room that is turned and moved: the record is in its axes, the test spoke of the world.
  vision_pose::Pose room;
  room.position[0] = 1, room.position[1] = 0.5;
  room.orientation[1] = std::sqrt(0.5), room.orientation[3] = std::sqrt(0.5);  // a quarter turn to the left
  const RigV3 where = rig_v3(0.4f, 0.6f, -0.8f);  // of looks()'s pinch, in that room
  mu::Wearer w;
  IdtrRecord r{};
  r.kinds = kIdtrHead;
  r.head.position[0] = 7;
  uint64_t now = 1000 * kMs;
  w.dress(&r, now, room);
  CHECK("nobody plays", r.kinds == kIdtrHead && !r.gaze.flags && !r.hands[1].flags);

  w.say(3, looks(false), now, kLasts);
  w.dress(&r, now, room);
  CHECK("everything is there", r.kinds == 7 && r.head.position[0] == 7 && r.gaze.flags == 15);
  CHECK("the look", std::fabs(r.gaze.direction[0] - 1) < 1e-5 && std::fabs(r.gaze.direction[2]) < 1e-5);
  CHECK("from its place", std::fabs(r.gaze.origin[0]) < 1e-5 && std::fabs(r.gaze.origin[1] - 1) < 1e-5 && std::fabs(r.gaze.origin[2] + 1) < 1e-5);
  CHECK("one hand", !r.hands[0].flags && r.hands[1].flags & kIdtrHandTracked && !(r.hands[1].flags & kIdtrPinching) && r.hands[1].found == 1);
  CHECK("half closed", apart(r.hands[1]) > 0.01f && apart(r.hands[1]) < 0.05f);
  for (const IdtrJoint& j : r.hands[1].joints) {
    const float* q = j.pose.orientation;
    CHECK("turns are turns", std::fabs(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3] - 1) < 1e-4 && j.flags == 15);
  }

  // A pinch: it closes in some frames, meets where it was said, once, and opens again.
  int frames = 0, met = 0;
  for (uint64_t t = 0; t < 300 * kMs; t += kFrame) {
    w.say(3, looks(true), now += kFrame, kLasts);
    w.dress(&r, now, room);
    ++frames;
    if (r.hands[1].flags & kIdtrPinching) ++met;
  }
  CHECK("not at once", frames - met >= 2 && frames - met <= 7);
  CHECK("closed", r.hands[1].pinches == 1 && r.hands[1].strength == 1 && near(between(r.hands[1]), where, 0.003f));
  int open = 0;
  for (; open < 20 && r.hands[1].flags & kIdtrPinching; ++open) {
    w.say(3, looks(false), now += kFrame, kLasts);
    w.dress(&r, now, room);
  }
  CHECK("open again", open >= 2 && open <= 6 && r.hands[1].pinches == 1);

  // The sender goes in the middle of a pinch: the fingers open, and then nobody is there.
  for (int i = 0; i < 20; ++i) w.say(3, looks(true), now += kFrame, kLasts), w.dress(&r, now, room);
  CHECK("the second", r.hands[1].pinches == 2 && r.hands[1].flags & kIdtrPinching);
  w.gone(4);
  w.dress(&r, now += kFrame, room);
  CHECK("another one went", r.hands[1].flags & kIdtrPinching);
  w.gone(3);
  for (int i = 0; i < 10; ++i) w.dress(&r, now += kFrame, room);
  CHECK("it is let go", w.there(now) && !(r.hands[1].flags & kIdtrPinching));
  r = {};
  r.kinds = kIdtrHead;
  w.dress(&r, now += kLasts, room);
  CHECK("and gone", !w.there(now) && r.kinds == kIdtrHead);
  w.say(3, looks(false), now, kLasts);
  w.dress(&r, now, room);
  CHECK("found again", r.hands[1].found == 2 && r.hands[1].pinches == 2);
  vision_input::NaturalInput end = looks(false);
  end.ended = true;
  w.say(3, end, now, kLasts);
  CHECK("the last word", !w.there(now));
  printf(failures ? "visionmadeuptest: %d failed\n" : "visionmadeuptest: ok\n", failures);
  return failures ? 1 : 0;
}
