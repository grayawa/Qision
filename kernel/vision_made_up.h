// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: a look and hands that no headset's tracking has (hostlink.h's 'IXNI' without the flag 128), as its record would
// have them, with all their joints: a wearer that a test plays, or a controller's ray and trigger. So a test takes the way that a wearer's own eyes and
// fingers take, through arkitd and visionOS's own judgement of what a pinch is, and not one beside it.
//
// The sender says where the fingertips meet and whether they do; the hand around that point is made here. Natural input
// takes a pinch out of a wide open hand for an accident, so between pinches the fingers rest half closed, as those of
// somebody about to pinch, and they need a moment to close and to open.
//
// No other part of the kernel is needed here: tests/host/visionmadeuptest.cpp checks it on any computer.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>

#include "../guest/vision/hand_rig.h"
#include "vision_input.h"
#include "vision_pose.h"
#include "vision_tracking_layout.h"

namespace idroid::vision_made_up {

constexpr float kRest = 0.5f;           // how far the fingers are closed between two pinches
constexpr float kMeet = 0.9f, kPart = 0.7f;  // the tips meet from here on, and until there
constexpr uint64_t kClosing = 120000000;     // ns, from wide open to closed

// XR_EXT_hand_tracking's joints of a hand, palm down and fingers ahead, its wrist at the origin. side: 0 the left one, 1
// the right one. closed: 0 wide open, 1 the tips of the thumb and the index finger touch. Round numbers, nobody's hand.
inline void joints(int side, float closed, IdtrJoint (&out)[kIdtrJoints]) {
  static const float kStart[5][3] = {{-25, -15, -25}, {-20, 0, -30}, {-5, 0, -30}, {8, 0, -30}, {20, -3, -28}};
  static const float kLong[5][4] = {{45, 32, 26}, {65, 40, 25, 20}, {65, 45, 28, 20}, {58, 42, 27, 20}, {54, 32, 20, 20}};
  static const float kFan[5] = {0, 0.1f, 0, -0.08f, -0.18f};
  // The thumb's turn about x and y and its bend, and the index finger's bend.
  static const float kOpen[4] = {-0.35f, 0.65f, 0.1f, 0.25f}, kPinch[4] = {-0.4832f, 0.0467f, 0, 0.6592f};
  float v[4];
  for (int i = 0; i < 4; ++i) v[i] = kOpen[i] + (kPinch[i] - kOpen[i]) * closed;
  auto joint = [&](int n, RigV3 p, RigM3 r) {
    if (!side) p.x = -p.x, r.x.y = -r.x.y, r.x.z = -r.x.z, r.y.x = -r.y.x, r.z.x = -r.z.x;  // the picture in the mirror
    IdtrJoint& j = out[n];
    j = {};
    j.pose.position[0] = p.x, j.pose.position[1] = p.y, j.pose.position[2] = p.z;
    rig_to_quaternion(r, j.pose.orientation);
    j.radius = 0.008f;
    j.flags = kIdtrOrientationValid | kIdtrPositionValid | kIdtrOrientationTracked | kIdtrPositionTracked;
  };
  joint(0, rig_v3(0, 0, -0.06f), rig_euler(0, 0, 0));
  joint(1, rig_v3(0, 0, 0), rig_euler(0, 0, 0));
  for (int f = 0; f < 5; ++f) {
    const float bend = f == 0 ? v[2] : f == 1 ? v[3] : 0.3f;
    RigV3 at = rig_scale(rig_v3(kStart[f][0], kStart[f][1], kStart[f][2]), 0.001f);
    RigM3 turn = f ? rig_euler(0, kFan[f], 0) : rig_times(rig_euler(v[0], v[1], 0), rig_euler(0, 0, 1));
    const int count = f ? 5 : 4;
    for (int k = 0; k < count; ++k) {
      if (f && k > 0 && k < 4) turn = rig_times(turn, rig_euler((k == 1 ? -1.0f : k == 2 ? -1.1f : -0.6f) * bend, 0, 0));
      else if (!f && k > 0 && k < 3) turn = rig_times(turn, rig_euler(-0.6f * bend, 0, 0));
      joint((f ? f * 5 : 1) + 1 + k, at, turn);
      if (k < count - 1) at = rig_add(at, rig_turn(turn, rig_v3(0, 0, -kLong[f][k] / 1000)));
    }
  }
}

constexpr int kThumbTip = 5, kIndexTip = 10;

// Where the tips meet, from the wrist.
inline RigV3 meeting(int side) {
  IdtrJoint j[kIdtrJoints];
  joints(side, 1, j);
  return rig_scale(rig_add(rig_place(&j[kThumbTip].pose), rig_place(&j[kIndexTip].pose)), 0.5f);
}

// All zero but for its defaults is nobody. The caller has a lock.
class Wearer {
 public:
  // What the sender says, in visionOS's world. It holds for `lasts` ns, and goes with the end of what it says.
  void say(int source, const vision_input::NaturalInput& in, uint64_t now, uint64_t lasts) {
    if (in.ended && source != source_) return;  // another's goes on
    if (!there(now)) {
      for (Hand& h : hands_) h = {.found = h.found, .pinches = h.pinches};
    }
    source_ = source;
    in_ = in;
    until_ = in.ended ? 0 : now + lasts;
  }
  // Its connection ended: the fingers open, and what it said runs out.
  void gone(int source) {
    if (source == source_) in_.right.pinching = in_.left.pinching = false;
  }
  bool there(uint64_t now) const { return now < until_; }

  // Puts them into a record of the headset's, whose axes lie in visionOS's world like `room`, in place of its own. `now`
  // goes forward.
  void dress(IdtrRecord* r, uint64_t now, const vision_pose::Pose& room) {
    if (!there(now)) return;
    r->kinds |= kIdtrHands | kIdtrGaze;
    const double (&q)[4] = room.orientation, back[4] = {-q[0], -q[1], -q[2], q[3]};
    auto place = [&](const double (&world)[3], float* out) {
      double p[3];
      for (int i = 0; i < 3; ++i) p[i] = world[i] - room.position[i];
      vision_pose::rotate(back, p, p);
      for (int i = 0; i < 3; ++i) out[i] = static_cast<float>(p[i]);
    };
    r->gaze = {};
    r->gaze.flags = kIdtrOrientationValid | kIdtrPositionValid | kIdtrOrientationTracked | kIdtrPositionTracked;
    r->gaze.sample_ns = r->made_ns;
    place(in_.origin, r->gaze.origin);
    double along[3];
    vision_pose::rotate(back, in_.direction, along);
    for (int i = 0; i < 3; ++i) r->gaze.direction[i] = static_cast<float>(along[i]);
    const float passed = at_ && now > at_ ? static_cast<float>(std::min<uint64_t>(now - at_, kClosing)) / kClosing : 0;
    at_ = now;
    for (int side = 0; side < 2; ++side) hand(side, side ? in_.right : in_.left, passed, back, place, &r->hands[side]);
  }

 private:
  struct Hand {
    bool shown = false, meets = false;
    float closed = kRest;
    uint32_t found = 0, pinches = 0;
  };

  void hand(int side, const vision_input::Hand& said, float passed, const double (&back)[4], const auto& place, IdtrHand* out) {
    Hand& h = hands_[side];
    *out = {};
    if (!said.tracked) {
      h.shown = h.meets = false, h.closed = kRest;
      out->found = h.found, out->pinches = h.pinches;
      return;
    }
    if (!h.shown) ++h.found, h.shown = true;
    h.closed = std::clamp(said.pinching ? 1.0f : kRest, h.closed - passed, h.closed + passed);
    const bool met = h.meets;
    h.meets = h.closed > (met ? kPart : kMeet);
    if (h.meets && !met) ++h.pinches;
    out->flags = kIdtrHandTracked | kIdtrStrengthKnown | (h.meets ? static_cast<uint32_t>(kIdtrPinching) : 0);
    out->found = h.found, out->pinches = h.pinches, out->strength = h.closed;
    double turn[4];
    vision_pose::multiply(back, said.orientation, turn);
    const float quarter[4] = {static_cast<float>(turn[0]), static_cast<float>(turn[1]), static_cast<float>(turn[2]), static_cast<float>(turn[3])};
    const RigM3 axes = rig_of_quaternion(quarter);
    float tips[3];
    place(said.position, tips);
    const RigV3 wrist = rig_sub(rig_v3(tips[0], tips[1], tips[2]), rig_turn(axes, meeting(side)));
    joints(side, h.closed, out->joints);
    for (IdtrJoint& j : out->joints) {
      const RigV3 p = rig_add(wrist, rig_turn(axes, rig_place(&j.pose)));
      j.pose.position[0] = p.x, j.pose.position[1] = p.y, j.pose.position[2] = p.z;
      rig_to_quaternion(rig_times(axes, rig_of_quaternion(j.pose.orientation)), j.pose.orientation);
    }
  }

  int source_ = -1;
  uint64_t until_ = 0, at_ = 0;
  vision_input::NaturalInput in_;
  Hand hands_[2];
};

}  // namespace idroid::vision_made_up
