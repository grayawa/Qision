// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: what an inertial sensor on the wearer's head would measure, from the poses and velocities a tracker tells.
// PICO OS gives its own sensor to no app: Android's list has neither a gyroscope nor an accelerometer.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>

#include "vision_tracking_layout.h"

namespace idroid::vision_motion {

struct V {
  double x, y, z;
};
struct Q {
  double x, y, z, w;
};
constexpr V operator+(V a, V b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
constexpr V operator-(V a, V b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
constexpr V operator*(V a, double s) { return {a.x * s, a.y * s, a.z * s}; }
constexpr double dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
constexpr V cross(V a, V b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
constexpr V turned(Q q, V v) {
  const V u{q.x, q.y, q.z}, t = cross(u, v) * 2;
  return v + t * q.w + cross(u, t);
}
constexpr Q back(Q q) { return {-q.x, -q.y, -q.z, q.w}; }
// False if it is no turn. `f` is x, y, z, w.
inline bool turn_of(const float* f, Q* out) {
  const double n = std::sqrt(double(f[0]) * f[0] + double(f[1]) * f[1] + double(f[2]) * f[2] + double(f[3]) * f[3]);
  if (!(n > 0.7 && n < 1.4)) return false;
  *out = {f[0] / n, f[1] / n, f[2] / n, f[3] / n};
  return true;
}
inline V vector_of(const float* f) { return {f[0], f[1], f[2]}; }

constexpr double kGravity = 9.80665;

class Sensor {
 public:
  // `head` is where the head is in a room whose y is up, with both velocities known (IdtrNow); `sensor` is where the
  // sensor is on the head, in the head's axes. Degrees a second, and g with Core Motion's sign: at rest it reads 1
  // downwards. Both in the sensor's axes. False if nothing can be said.
  bool measure(const IdtrNow& head, const IdtrPose& sensor, float gyro[3], float accel[3]) {
    constexpr uint32_t kNeeded = kIdtrOrientationValid | kIdtrVelocityValid | kIdtrAngularVelocityValid;
    Q turn, on;
    if ((head.flags & kNeeded) != kNeeded || !turn_of(head.head.orientation, &turn) ||
        !turn_of(sensor.orientation, &on)) {
      count_ = 0;
      return false;
    }
    const V turning = vector_of(head.angular_velocity);
    // The sensor's own way: it swings around the head's middle.
    const V velocity = vector_of(head.velocity) + cross(turning, turned(turn, vector_of(sensor.position)));
    if (count_) {
      const int64_t since = static_cast<int64_t>(head.time_ns - at_[count_ - 1]);
      const V step = velocity - velocity_[count_ - 1];
      if (since <= 0) return false;
      // Another room, a gap, or a jump that is the tracker's and no head's.
      if (head.room != room_ || since > kGap || dot(step, step) > kJump * kJump) count_ = 0;
    }
    room_ = head.room;
    if (count_ == kKept) {
      memmove(at_, at_ + 1, sizeof at_ - sizeof at_[0]);
      memmove(velocity_, velocity_ + 1, sizeof velocity_ - sizeof velocity_[0]);
      --count_;
    }
    at_[count_] = head.time_ns;
    velocity_[count_++] = velocity;

    const V down = {0, -1, 0}, felt = down - acceleration() * (1 / kGravity);
    out(turned(back(on), turned(back(turn), felt)), accel);
    out(turned(back(on), turned(back(turn), turning)) * (180 / M_PI), gyro);
    return true;
  }

 private:
  // Of the last velocities, 35 ms at 200 a second: fewer let the tracker's noise through, more are late.
  static constexpr int kKept = 8;
  static constexpr int64_t kGap = 40000000;
  static constexpr double kJump = 2, kMost = 40;  // metres a second between two; metres a second squared

  static void out(V v, float to[3]) {
    to[0] = static_cast<float>(v.x), to[1] = static_cast<float>(v.y), to[2] = static_cast<float>(v.z);
  }
  // The slope of the velocities kept.
  V acceleration() const {
    if (count_ < 2) return {0, 0, 0};
    double mean = 0, squares = 0;
    V sum{0, 0, 0};
    for (int i = 0; i < count_; ++i) mean += seconds(i) / count_;
    for (int i = 0; i < count_; ++i) {
      const double t = seconds(i) - mean;
      squares += t * t;
      sum = sum + velocity_[i] * t;
    }
    const V a = sum * (1 / squares);
    const double n = std::sqrt(dot(a, a));
    return n > kMost ? a * (kMost / n) : a;
  }
  double seconds(int i) const { return static_cast<double>(static_cast<int64_t>(at_[i] - at_[0])) * 1e-9; }

  uint64_t at_[kKept] = {};
  V velocity_[kKept] = {};
  int count_ = 0;
  uint32_t room_ = 0;
};

}  // namespace idroid::vision_motion
