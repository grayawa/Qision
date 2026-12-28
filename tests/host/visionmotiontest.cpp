// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: kernel/vision_motion.h: a head whose way is known, told as the tracker tells it, and what the sensor
// on it must feel.
//   scripts/test-host.sh
#include "../../kernel/vision_motion.h"

#include <cstdio>

using namespace idroid;
using namespace idroid::vision_motion;

static int failures = 0;
#define CHECK(what, ...)                             \
  do {                                               \
    if (!(__VA_ARGS__)) {                            \
      printf("FAIL %s (line %d)\n", what, __LINE__); \
      ++failures;                                    \
    }                                                \
  } while (0)

constexpr uint32_t kAll = 0x3f;
constexpr uint64_t kStep = 5000000;

static void put(float* to, V v) {
  to[0] = static_cast<float>(v.x), to[1] = static_cast<float>(v.y), to[2] = static_cast<float>(v.z);
}
static IdtrPose at(V position, V axis, double angle) {
  IdtrPose p;
  put(p.position, position);
  put(p.orientation, axis * std::sin(angle / 2));
  p.orientation[3] = static_cast<float>(std::cos(angle / 2));
  return p;
}
static bool near(const float a[3], V b, double by) {
  return std::fabs(a[0] - b.x) < by && std::fabs(a[1] - b.y) < by && std::fabs(a[2] - b.z) < by;
}
static IdtrNow still(uint64_t time) {
  IdtrNow n{};
  n.flags = kAll;
  n.time_ns = time;
  n.room = 1;
  n.head = at({0, 1.6, 0}, {0, 1, 0}, 0);
  return n;
}

int main() {
  const IdtrPose middle = at({0, 0, 0}, {0, 1, 0}, 0);
  float gyro[3], accel[3];
  {
    Sensor s;
    IdtrNow n = still(kStep);
    CHECK("at rest", s.measure(n, middle, gyro, accel) && near(accel, {0, -1, 0}, 1e-6) && near(gyro, {0, 0, 0}, 1e-6));
    CHECK("the same moment again is none", !s.measure(n, middle, gyro, accel));
    n = still(2 * kStep);
    n.head = at({0, 1.6, 0}, {1, 0, 0}, M_PI / 2);  // the face up: down is where the back of the head is
    CHECK("looking up", s.measure(n, middle, gyro, accel) && near(accel, {0, 0, 1}, 1e-6));
    // A sensor turned by a quarter around the head's z.
    CHECK("turned on the head", s.measure(still(3 * kStep), at({0, 0, 0}, {0, 0, 1}, M_PI / 2), gyro, accel) &&
                                    near(accel, {-1, 0, 0}, 1e-6));
    n = still(4 * kStep);
    n.flags = kIdtrOrientationValid;
    CHECK("no velocities, no sample", !s.measure(n, middle, gyro, accel));
    n = still(5 * kStep);
    n.head.orientation[3] = 0;
    CHECK("no turn, no sample", !s.measure(n, middle, gyro, accel));
  }
  {
    // 3 m/s2 to the right, turned a quarter to the left: that is backwards for the head.
    Sensor s;
    bool ok = true;
    for (int i = 1; i <= 10; ++i) {
      IdtrNow n = still(static_cast<uint64_t>(i) * kStep);
      n.head = at({0, 0, 0}, {0, 1, 0}, M_PI / 2);
      put(n.velocity, {3 * i * 0.005, 0, 0});
      ok = s.measure(n, middle, gyro, accel) && (i < 2 || near(accel, {0, -1, -3 / kGravity}, 1e-4)) && ok;
    }
    CHECK("speeding up", ok);
    IdtrNow n = still(11 * kStep);
    n.room = 2;
    put(n.velocity, {1, 0, 0});
    CHECK("another room starts again", s.measure(n, middle, gyro, accel) && near(accel, {0, -1, 0}, 1e-6));
    n = still(12 * kStep);
    n.room = 2;
    put(n.velocity, {-2, 0, 0});
    CHECK("a jump is no acceleration", s.measure(n, middle, gyro, accel) && near(accel, {0, -1, 0}, 1e-6));
    n = still(40 * kStep);
    n.room = 2;
    CHECK("nor is a gap", s.measure(n, middle, gyro, accel) && near(accel, {0, -1, 0}, 1e-6));
  }
  {
    // Turning at 2 rad/s around y, the sensor 0.1 m before the head's middle: 0.4 m/s2 towards the middle.
    Sensor s;
    bool ok = true;
    for (int i = 1; i <= 100; ++i) {
      IdtrNow n = still(static_cast<uint64_t>(i) * kStep);
      n.head = at({0, 0, 0}, {0, 1, 0}, 2 * i * 0.005);
      put(n.angular_velocity, {0, 2, 0});
      ok = s.measure(n, at({0, 0, -0.1}, {0, 1, 0}, 0), gyro, accel) && near(gyro, {0, 2 * 180 / M_PI, 0}, 1e-4) &&
           (i < 8 || near(accel, {0, -1, -0.4 / kGravity}, 2e-3)) && ok;
    }
    CHECK("swinging around the neck", ok);
  }
  printf(failures ? "%d failures\n" : "visionmotiontest: ok\n", failures);
  return failures != 0;
}
