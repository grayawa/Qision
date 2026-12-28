// SPDX-License-Identifier: GPL-3.0-or-later

// Where visionOS's head is (kernel/vision_pose.cpp): a sample carried to another time, and the
// origin of the world, which is where the head is first asked for and stays wherever a tracker's goes.
//   scripts/test-host.sh, or on any computer:
//   c++ -std=c++20 tests/host/visionposetest.cpp kernel/vision_pose.cpp -o t && ./t
#include "../../kernel/vision_pose.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>

#include "../../kernel/panel_reader.h"

using namespace idroid::vision_pose;

static int g_failed = 0;
#define CHECK(c) \
  do { \
    if (!(c)) printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c), ++g_failed; \
  } while (0)

constexpr double kDegree = 3.14159265358979 / 180;
constexpr uint64_t kMs = 1000000;

static bool near(double a, double b, double by = 1e-5) { return std::fabs(a - b) < by; }
static bool at(const Pose& p, double x, double y, double z) {
  return near(p.position[0], x) && near(p.position[1], y) && near(p.position[2], z);
}
// Where the face points: so many degrees left of -z, and up.
static bool faces(const Pose& p, double left, double up) {
  double d[3];
  rotate(p.orientation, {0, 0, -1}, d);
  return near(d[0], -std::sin(left * kDegree) * std::cos(up * kDegree)) && near(d[1], std::sin(up * kDegree)) &&
         near(d[2], -std::cos(left * kDegree) * std::cos(up * kDegree));
}

static Sample sample(uint64_t time_ns, double x, double y, double z, double left, double up) {
  Sample s;
  s.time_ns = time_ns;
  s.pose.position[0] = x, s.pose.position[1] = y, s.pose.position[2] = z;
  const double a[4] = {0, std::sin(left * kDegree / 2), 0, std::cos(left * kDegree / 2)};
  const double b[4] = {std::sin(up * kDegree / 2), 0, 0, std::cos(up * kDegree / 2)};
  multiply(a, b, s.pose.orientation);
  return s;
}

static Track fresh() {  // as the shared arena gives it
  Track t;
  memset(static_cast<void*>(&t), 0, sizeof t);
  return t;
}

static void records() {
  float f[kSampleFloats] = {1, 2, 3, 0, 0.6f, 0, 0.8f, 0.1f, 0.2f, 0.3f, 1, 2, 3};
  Sample s;
  CHECK(sample_of(7, f, &s) && s.time_ns == 7 && at(s.pose, 1, 2, 3) && near(s.pose.orientation[1], 0.6));
  CHECK(near(s.velocity[2], 0.3) && near(s.turning[0], 1));
  f[4] = 0;
  CHECK(!sample_of(7, f, &s));  // no unit quaternion
  f[4] = 0.6f, f[12] = NAN;
  CHECK(!sample_of(7, f, &s));
  CHECK(idroid::hostlink::record_size(idroid::hostlink::kHeadPoseMagic) == 16 + 4 * kSampleFloats);
}

static void other_times() {
  Sample s = sample(1000 * kMs, 1, 0, 0, 0, 0);
  s.velocity[0] = 2;
  s.turning[1] = 100 * kDegree;  // to the left
  CHECK(at(pose_at(s, 1000 * kMs), 1, 0, 0) && faces(pose_at(s, 1000 * kMs), 0, 0));
  CHECK(at(pose_at(s, 1020 * kMs), 1.04, 0, 0) && faces(pose_at(s, 1020 * kMs), 2, 0));
  CHECK(at(pose_at(s, 990 * kMs), 0.98, 0, 0) && faces(pose_at(s, 990 * kMs), -1, 0));
  // Never further than kReachNs.
  CHECK(at(pose_at(s, 1050 * kMs), 1.1, 0, 0) && faces(pose_at(s, 1050 * kMs), 5, 0));
  CHECK(at(pose_at(s, 9000 * kMs), 1.1, 0, 0) && faces(pose_at(s, 9000 * kMs), 5, 0));
  CHECK(at(pose_at(s, 0), 0.9, 0, 0));
  // The turn is about the room's axes: a head that looks up turns about the room's up.
  s = sample(0, 0, 0, 0, 0, 30);
  s.turning[1] = 200 * kDegree;
  CHECK(faces(pose_at(s, 50 * kMs), 10, 30));
}

static void matrices() {
  float m[16];
  matrix_of(Pose{}, m);
  const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  CHECK(!memcmp(m, identity, sizeof m));
  matrix_of(sample(0, 0.1, 1.6, -2, 20, 0).pose, m);
  CHECK(near(m[8], std::sin(20 * kDegree)) && near(m[10], std::cos(20 * kDegree)) && near(m[5], 1));
  CHECK(near(m[12], 0.1) && near(m[13], 1.6) && near(m[14], -2) && m[15] == 1 && m[3] == 0);
}

static void the_world_begins_at_the_head() {
  Track t = fresh();
  CHECK(at(t.at(0), 0, 0, 0) && faces(t.at(0), 0, 0) && !t.live());
  // Somebody walks about in the room while visionOS starts: it does not hear of it.
  t.sent(5, 0, sample(1000 * kMs, 3, 1.7, 2, 90, 10));
  CHECK(at(t.at(1000 * kMs), 0, 0, 0) && faces(t.at(1000 * kMs), 0, 0));
  t.sent(5, 0, sample(2000 * kMs, 4, 1.5, 2, 45, 20));
  t.begin(2000 * kMs);
  // The first pose: the origin, ahead; the tilt is real.
  CHECK(at(t.at(2000 * kMs), 0, 0, 0) && faces(t.at(2000 * kMs), 0, 20));
  // A step the way the face pointed is a step ahead, and up is up.
  const double s = std::sin(45 * kDegree);
  t.sent(5, 0, sample(3000 * kMs, 4 - s, 1.6, 2 - s, 65, 0));
  CHECK(at(t.at(3000 * kMs), 0, 0.1, -1) && faces(t.at(3000 * kMs), 20, 0));
}

// visionOS takes the identity matrix, all 16 numbers of it, for "no pose yet", and puts its recentre off
// (docs/vision/full-vr.md). A tracker's first pose is the origin, but its tilt stays, and the least
// of it is enough.
static void a_tracked_head_is_not_the_identity() {
  float none[16], m[16];
  matrix_of(Pose{}, none);
  for (const bool first : {false, true}) {  // it came before visionOS asked, or after
    for (const double up : {-8.0, 0.001, 0.0}) {
      Track t = fresh();
      if (!first) t.begin(0);
      t.sent(5, 0, sample(1000 * kMs, 1, 1.7, 2, 40, up));
      if (first) t.begin(1000 * kMs);
      const Pose p = t.at(1000 * kMs);
      CHECK(at(p, 0, 0, 0) && faces(p, 0, up));
      matrix_of(p, m);
      bool same = true;
      for (int i = 0; i < 16; ++i) same = same && m[i] == none[i];
      if (up != 0) CHECK(!same);  // none at all: only a head that is no wearer's
    }
  }
}

static void nothing_but_the_wearer_moves_the_head() {
  Track t = fresh();
  t.begin(0);
  CHECK(at(t.at(5), 0, 0, 0) && faces(t.at(5), 0, 0));
  // A tracker that starts later goes on from the head at rest.
  t.sent(5, 0, sample(1000 * kMs, 7, 1.7, 0, 120, 0));
  CHECK(at(t.at(1000 * kMs), 0, 0, 0) && faces(t.at(1000 * kMs), 0, 0));
  t.sent(5, 0, sample(1010 * kMs, 7, 1.9, 0, 130, 0));
  CHECK(at(t.at(1010 * kMs), 0, 0.2, 0) && faces(t.at(1010 * kMs), 10, 0));
  // It moves its origin to the wearer (a recentre): the same place, from other numbers.
  t.sent(5, Track::kRoomMoved, sample(1020 * kMs, 0, 0, 0, 0, 0));
  CHECK(at(t.at(1020 * kMs), 0, 0.2, 0) && faces(t.at(1020 * kMs), 10, 0));
  t.sent(5, 0, sample(1030 * kMs, 0, 0, -1, 0, 0));  // a step ahead
  CHECK(at(t.at(1030 * kMs), -std::sin(10 * kDegree), 0.2, -std::cos(10 * kDegree)));
  // Its connection ends in full motion: the head stays where it was seen.
  Sample s = sample(1040 * kMs, 0, 0, -1, 0, 0);
  s.velocity[0] = 10;
  t.sent(5, 0, s);
  CHECK(!t.gone(4) && t.live() && t.gone(5) && !t.live());
  CHECK(at(t.at(9000 * kMs), -std::sin(10 * kDegree), 0.2, -std::cos(10 * kDegree)) && faces(t.at(9000 * kMs), 10, 0));
  // Another one goes on from there, and says itself when it ends.
  t.sent(6, 0, sample(9000 * kMs, 1, 1, 1, 0, 0));
  t.sent(6, Track::kLast, sample(9010 * kMs, 1, 2, 1, 0, 0));
  CHECK(!t.live() && at(t.at(9999 * kMs), -std::sin(10 * kDegree), 1.2, -std::cos(10 * kDegree)));
  // The system starts again: so does the world.
  t.begin(9999 * kMs);
  CHECK(at(t.at(9999 * kMs), 0, 0, 0) && faces(t.at(9999 * kMs), 0, 0));
}

static void looking_straight_down_has_a_heading() {
  Track t = fresh();
  t.sent(5, 0, sample(0, 0, 0, 0, 40, -89.9));
  t.begin(0);
  t.sent(5, 0, sample(10 * kMs, 0, 0, 0, 40, 0));
  CHECK(faces(t.at(10 * kMs), 0, 0));
  t = fresh();
  t.sent(5, 0, sample(0, 0, 0, 0, -70, 89.9));
  t.begin(0);
  t.sent(5, 0, sample(10 * kMs, 0, 0, 0, -70, 0));
  CHECK(faces(t.at(10 * kMs), 0, 0));
}

static void a_test_says_where() {
  Track t = fresh();
  t.begin(0);
  t.sent(5, Track::kWorld, sample(10 * kMs, 0.1, 0, 0, 20, 0));
  CHECK(at(t.at(10 * kMs), 0.1, 0, 0) && faces(t.at(10 * kMs), 20, 0));
  CHECK(t.gone(5) && at(t.at(99 * kMs), 0.1, 0, 0) && faces(t.at(99 * kMs), 20, 0));
  // A tracker after a test goes on from there.
  t.sent(6, 0, sample(100 * kMs, 5, 5, 5, 0, 0));
  CHECK(at(t.at(100 * kMs), 0.1, 0, 0) && faces(t.at(100 * kMs), 20, 0));
}

// What the compositor hands on: a pose of the world as the tracker itself would say it, and back.
static void the_room_and_back() {
  Track t = fresh();
  t.sent(5, 0, sample(1000 * kMs, 3, 1.7, 2, 90, 10));
  t.begin(1000 * kMs);
  const Sample now = sample(1010 * kMs, 3.4, 1.6, 1.5, 130, -20);
  t.sent(5, 0, now);
  const uint16_t rooms = t.rooms();
  const Pose said = t.in_room(t.at(1010 * kMs));
  CHECK(at(said, 3.4, 1.6, 1.5) && faces(said, 130, -20));
  // A thing of the room, by the room's axes in the world: where the head would be there.
  const Pose room = t.room();
  double p[3];
  rotate(room.orientation, now.pose.position, p);
  const Pose head = t.at(1010 * kMs);
  for (int i = 0; i < 3; ++i) CHECK(near(p[i] + room.position[i], head.position[i]));
  // The axes have a number, another one where they are laid anew: a recentre, another tracker, a test.
  t.sent(5, 0, now);
  CHECK(t.rooms() == rooms);
  t.sent(5, Track::kRoomMoved, now);
  const uint16_t moved = t.rooms();
  t.sent(6, 0, now);
  const uint16_t other = t.rooms();
  t.sent(5, Track::kWorld, now);
  const uint16_t test = t.rooms();
  t.sent(5, Track::kWorld, now);
  CHECK(moved != rooms && other != moved && test != other && t.rooms() == test);
  t = fresh();
  t.sent(5, 0, sample(1000 * kMs, 3, 1.7, 2, 90, 10));
  t.begin(1000 * kMs);
  t.sent(5, 0, now);
  t.gone(5);  // the last axes go on
  CHECK(at(t.in_room(head), 3.4, 1.6, 1.5));
  // Nobody has sent anything: the world's own.
  t = fresh();
  CHECK(at(t.in_room(Pose{}), 0, 0, 0) && at(t.room(), 0, 0, 0) && faces(t.room(), 0, 0));
}

static void poses_of_matrices() {
  for (double left : {0.0, 40.0, 170.0, -100.0})
    for (double up : {0.0, 80.0, -60.0}) {
      const Pose p = sample(0, 1, 2, -3, left, up).pose;
      float m[16];
      matrix_of(p, m);
      Pose q;
      CHECK(pose_of(m, &q) && at(q, 1, 2, -3) && faces(q, left, up));
      double side[3], same[3];
      rotate(q.orientation, {1, 0, 0}, side), rotate(p.orientation, {1, 0, 0}, same);
      CHECK(near(side[0], same[0]) && near(side[1], same[1]) && near(side[2], same[2]));
    }
  float m[16] = {};
  Pose q;
  CHECK(!pose_of(m, &q));
  matrix_of(Pose{}, m);
  m[12] = NAN;
  CHECK(!pose_of(m, &q));
  m[12] = 0, m[0] = 2;
  CHECK(!pose_of(m, &q));
}

int main() {
  the_room_and_back();
  poses_of_matrices();
  records();
  other_times();
  matrices();
  the_world_begins_at_the_head();
  a_tracked_head_is_not_the_identity();
  nothing_but_the_wearer_moves_the_head();
  looking_straight_down_has_a_heading();
  a_test_says_where();
  printf(g_failed ? "%d failed\n" : "visionposetest: ok\n", g_failed);
  return g_failed != 0;
}
