// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: where visionOS's head is, from what a tracker in the room says.
//
// Two frames. The room's is the tracker's own: its origin is wherever the tracker put it, and it
// may move it (a recentre). The world is visionOS's: metres, x right, y up, -z ahead, its origin
// at the head. For the first seconds visionOS draws head-locked, takes the identity for the head
// pose and asks nobody, and places the Home View for that; a first pose half a metre from there
// reads as a wearer who walked away, and closes it. So the first pose asked for is the origin of the
// world, in place and in heading (not in tilt: up stays up), and from then on nothing but the
// wearer's own movement moves the head: a tracker that starts later, that takes over from
// another or that moves its origin goes on from the pose there is.
//
// Plain data and functions, no other part of the kernel: tests/host/visionposetest.cpp checks them on
// any computer. vision_head.h is the kernel's end.
#pragma once
#include <cstdint>

namespace idroid::vision_pose {

struct Pose {
  double position[3] = {};
  double orientation[4] = {0, 0, 0, 1};  // a unit quaternion, x y z w: from the head's axes
};

// v turned by q, and a turn by b, then by a.
void rotate(const double (&q)[4], const double (&v)[3], double (&out)[3]);
void multiply(const double (&a)[4], const double (&b)[4], double (&out)[4]);

// A tracker's word: the pose at a time, and how it is changing.
struct Sample {
  uint64_t time_ns = 0;  // CLOCK_MONOTONIC
  Pose pose;
  double velocity[3] = {};  // metres a second
  double turning[3] = {};   // radians a second, about the room's axes
};
// The record's floats (hostlink.h's 'IXHP'): position, orientation, velocity, turning. False if
// they are not a pose.
constexpr int kSampleFloats = 13;
bool sample_of(uint64_t time_ns, const float (&f)[kSampleFloats], Sample* out);

// The pose at another time, going on as the sample says for kReachNs at most, either way. Past that
// it stays: a guess further than that is worse than none, and a tracker that went silent
// must not carry the wearer away.
constexpr uint64_t kReachNs = 50000000;
Pose pose_at(const Sample& s, uint64_t time_ns);

// A column-major 4x4 matrix, as simd_float4x4 lies in memory.
void matrix_of(const Pose& p, float (&out)[16]);
// The pose such a matrix is; false if it is none.
bool pose_of(const float (&m)[16], Pose* out);

// The rules above. All zero is a head at rest that nobody has asked for (it lives in the shared
// arena).
class Track {
 public:
  // Whose word it is, from now on.
  enum Flags : uint32_t {
    kRoomMoved = 1,  // the tracker's origin is not where it was: go on from the pose there is
    kLast = 2,       // the tracker's last: the head stays there
    kWorld = 4,      // the pose is in visionOS's world already, a jump included (tests)
  };
  void sent(int source, uint32_t flags, const Sample& s);
  // The connection ended; true if the head was its own.
  bool gone(int source);

  // visionOS's own first question, once in a system's life: this is the world's origin.
  void begin(uint64_t time_ns);
  // The head in the world. The identity until begin().
  Pose at(uint64_t time_ns) const;

  // The tracker's axes in the world, and a pose of the world in the tracker's axes. They hold on
  // after a tracker is gone, until the next one.
  Pose room() const;
  Pose in_room(const Pose& world) const;

  bool live() const { return live_; }
  // Another number each time those axes are laid anew.
  uint16_t rooms() const { return static_cast<uint16_t>(rooms_); }

 private:
  // Sets the frames so that `room` is where the head is in the world as `world` says.
  void align(const Pose& room, const Pose& world);
  void stop();

  uint32_t begun_;
  uint32_t live_;   // sample_ is a tracker's; otherwise the head rests
  uint32_t fixed_;  // it speaks of the world itself (kWorld)
  int32_t source_;
  Sample sample_;
  double room_[3], world_[3];  // the same point in both frames
  double heading_;             // the world's axes from the room's: a turn about y, radians
  double rest_[3], rest_turn_[4];  // where the head rests
  uint64_t rooms_;
};

}  // namespace idroid::vision_pose
