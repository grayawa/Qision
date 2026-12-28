// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: where visionOS's head is (vision_pose.h).
#include "vision_pose.h"

#include <cmath>
#include <cstring>

namespace idroid::vision_pose {

namespace {

void heading_quat(double heading, double (&q)[4]) {
  q[0] = q[2] = 0;
  q[1] = std::sin(heading / 2);
  q[3] = std::cos(heading / 2);
}

void normalize(double (&q)[4]) {
  const double n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
  if (n < 1e-9) {
    q[0] = q[1] = q[2] = 0;
    q[3] = 1;
    return;
  }
  for (double& v : q) v /= n;
}

// Which way the face points across the floor, as a turn to the left from -z. A face that looks
// straight up or down points where the top of the head, or the chin, says.
double heading_of(const double (&q)[4]) {
  double ahead[3], up[3];
  rotate(q, {0, 0, -1}, ahead);
  if (std::hypot(ahead[0], ahead[2]) < 0.1) {
    rotate(q, {0, 1, 0}, up);
    const double sign = ahead[1] > 0 ? -1 : 1;
    ahead[0] = sign * up[0];
    ahead[2] = sign * up[2];
  }
  return std::atan2(-ahead[0], -ahead[2]);
}

}  // namespace

void multiply(const double (&a)[4], const double (&b)[4], double (&out)[4]) {
  const double r[4] = {a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1],
                       a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
                       a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3],
                       a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
  memcpy(out, r, sizeof r);
}

void rotate(const double (&q)[4], const double (&v)[3], double (&out)[3]) {
  // v + 2w(u x v) + 2u x (u x v)
  const double t[3] = {2 * (q[1] * v[2] - q[2] * v[1]), 2 * (q[2] * v[0] - q[0] * v[2]), 2 * (q[0] * v[1] - q[1] * v[0])};
  const double r[3] = {v[0] + q[3] * t[0] + q[1] * t[2] - q[2] * t[1], v[1] + q[3] * t[1] + q[2] * t[0] - q[0] * t[2],
                       v[2] + q[3] * t[2] + q[0] * t[1] - q[1] * t[0]};
  memcpy(out, r, sizeof r);
}

bool sample_of(uint64_t time_ns, const float (&f)[kSampleFloats], Sample* out) {
  for (int i = 0; i < kSampleFloats; ++i)
    if (!std::isfinite(f[i]) || std::fabs(f[i]) > 1000) return false;
  Sample s;
  s.time_ns = time_ns;
  double n = 0;
  for (int i = 0; i < 4; ++i) n += static_cast<double>(f[3 + i]) * f[3 + i];
  if (std::fabs(n - 1) > 0.01) return false;
  for (int i = 0; i < 3; ++i) s.pose.position[i] = f[i];
  for (int i = 0; i < 4; ++i) s.pose.orientation[i] = f[3 + i];
  normalize(s.pose.orientation);
  for (int i = 0; i < 3; ++i) s.velocity[i] = f[7 + i], s.turning[i] = f[10 + i];
  *out = s;
  return true;
}

Pose pose_at(const Sample& s, uint64_t time_ns) {
  const bool after = time_ns >= s.time_ns;
  const uint64_t apart = after ? time_ns - s.time_ns : s.time_ns - time_ns;
  const double dt = (after ? 1e-9 : -1e-9) * static_cast<double>(apart < kReachNs ? apart : kReachNs);
  Pose p = s.pose;
  for (int i = 0; i < 3; ++i) p.position[i] += s.velocity[i] * dt;
  const double rate = std::sqrt(s.turning[0] * s.turning[0] + s.turning[1] * s.turning[1] + s.turning[2] * s.turning[2]);
  if (rate > 1e-9) {
    const double k = std::sin(rate * dt / 2) / rate;
    const double turn[4] = {s.turning[0] * k, s.turning[1] * k, s.turning[2] * k, std::cos(rate * dt / 2)};
    multiply(turn, s.pose.orientation, p.orientation);
    normalize(p.orientation);
  }
  return p;
}

void matrix_of(const Pose& p, float (&out)[16]) {
  const double axes[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
  for (int c = 0; c < 3; ++c) {
    double column[3];
    rotate(p.orientation, axes[c], column);
    for (int r = 0; r < 3; ++r) out[4 * c + r] = static_cast<float>(column[r]);
    out[4 * c + 3] = 0;
  }
  for (int r = 0; r < 3; ++r) out[12 + r] = static_cast<float>(p.position[r]);
  out[15] = 1;
}

bool pose_of(const float (&m)[16], Pose* out) {
  for (int c = 0; c < 3; ++c) {
    double length = 0, across = 0;
    for (int r = 0; r < 3; ++r) {
      length += static_cast<double>(m[4 * c + r]) * m[4 * c + r];
      across += static_cast<double>(m[4 * c + r]) * m[4 * ((c + 1) % 3) + r];
    }
    if (!(std::fabs(length - 1) < 0.01) || !(std::fabs(across) < 0.01)) return false;
  }
  for (int r = 0; r < 3; ++r)
    if (!(std::fabs(m[12 + r]) < 1000)) return false;
  // The largest of the four first: it is never near 0.
  const double xx = m[0], yy = m[5], zz = m[10];
  const double four[4] = {1 + xx - yy - zz, 1 - xx + yy - zz, 1 - xx - yy + zz, 1 + xx + yy + zz};
  const double turn[3] = {m[6] - m[9], m[8] - m[2], m[1] - m[4]};  // 4w times x, y, z
  const double both[3] = {m[9] + m[6], m[8] + m[2], m[4] + m[1]};  // 4yz, 4xz, 4xy
  int k = 0;
  for (int i = 1; i < 4; ++i)
    if (four[i] > four[k]) k = i;
  Pose p;
  if (k == 3) {
    for (int i = 0; i < 3; ++i) p.orientation[i] = turn[i];
    p.orientation[3] = four[3];
  } else {
    for (int i = 0; i < 3; ++i) p.orientation[i] = i == k ? four[k] : both[3 - i - k];
    p.orientation[3] = turn[k];
  }
  normalize(p.orientation);
  for (int r = 0; r < 3; ++r) p.position[r] = m[12 + r];
  *out = p;
  return true;
}

Pose Track::room() const {
  Pose p;
  double origin[3];
  heading_quat(heading_, p.orientation);
  rotate(p.orientation, room_, origin);
  for (int i = 0; i < 3; ++i) p.position[i] = world_[i] - origin[i];
  return p;
}

Pose Track::in_room(const Pose& world) const {
  Pose p;
  double back[4];
  heading_quat(-heading_, back);
  const double from[3] = {world.position[0] - world_[0], world.position[1] - world_[1], world.position[2] - world_[2]};
  rotate(back, from, p.position);
  for (int i = 0; i < 3; ++i) p.position[i] += room_[i];
  multiply(back, world.orientation, p.orientation);
  return p;
}

void Track::align(const Pose& room, const Pose& world) {
  heading_ = heading_of(world.orientation) - heading_of(room.orientation);
  memcpy(room_, room.position, sizeof room_);
  memcpy(world_, world.position, sizeof world_);
  ++rooms_;
}

void Track::sent(int source, uint32_t flags, const Sample& s) {
  if (flags & kWorld) {
    memset(room_, 0, sizeof room_);
    memset(world_, 0, sizeof world_);
    if (!fixed_) ++rooms_;
    heading_ = 0;
  } else if (!live_ || fixed_ || source_ != source || (flags & kRoomMoved)) {
    align(s.pose, at(s.time_ns));
  }
  live_ = 1;
  fixed_ = (flags & kWorld) != 0;
  source_ = source;
  sample_ = s;
  if (flags & kLast) stop();
}

bool Track::gone(int source) {
  if (!live_ || source_ != source) return false;
  stop();
  return true;
}

void Track::stop() {
  const Pose p = at(sample_.time_ns);  // where it was seen last, not where it was heading
  live_ = 0;
  memcpy(rest_, p.position, sizeof rest_);
  memcpy(rest_turn_, p.orientation, sizeof rest_turn_);
}

void Track::begin(uint64_t time_ns) {
  begun_ = 1;
  if (live_ && fixed_) return;
  memset(rest_, 0, sizeof rest_);
  memset(rest_turn_, 0, sizeof rest_turn_);
  if (live_) align(pose_at(sample_, time_ns), Pose{});
}

Pose Track::at(uint64_t time_ns) const {
  Pose p;
  if (!begun_) return p;
  if (!live_) {
    memcpy(p.position, rest_, sizeof rest_);
    memcpy(p.orientation, rest_turn_, sizeof rest_turn_);
    normalize(p.orientation);  // all zero: no turn
    return p;
  }
  double turn[4];
  const Pose room = pose_at(sample_, time_ns);
  heading_quat(heading_, turn);
  const double from[3] = {room.position[0] - room_[0], room.position[1] - room_[1], room.position[2] - room_[2]};
  rotate(turn, from, p.position);
  for (int i = 0; i < 3; ++i) p.position[i] += world_[i];
  multiply(turn, room.orientation, p.orientation);
  return p;
}

}  // namespace idroid::vision_pose
