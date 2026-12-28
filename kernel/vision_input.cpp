// SPDX-License-Identifier: GPL-3.0-or-later

#include "vision_input.h"

#include <cmath>

#include "vision_view.h"

namespace idroid::vision_input {

bool from_record(uint32_t flags, const float (&f)[kRecordFloats], NaturalInput* out, Axes* axes) {
  enum : uint32_t { kRight = 1, kRightPinch = 2, kLeft = 4, kLeftPinch = 8, kEnded = 16, kAtRest = 32, kRoom = 64 };
  if (flags & ~(127u | kWearers) || (flags & kAtRest && flags & kRoom)) return false;
  for (float v : f)
    if (!std::isfinite(v) || std::fabs(v) > 1000) return false;  // metres
  auto unit = [](const float* from, int n, double* to) {
    double length = 0;
    for (int i = 0; i < n; ++i) length += static_cast<double>(from[i]) * from[i];
    length = std::sqrt(length);
    if (length < 1e-3) return false;
    for (int i = 0; i < n; ++i) to[i] = from[i] / length;
    return true;
  };
  NaturalInput in;
  for (int i = 0; i < 3; ++i) in.origin[i] = f[i];
  if (!unit(f + 3, 3, in.direction)) return false;
  auto hand = [&](Hand& h, bool tracked, bool pinching, const float* from) {
    h.tracked = tracked;
    h.pinching = tracked && pinching;
    if (!tracked) return true;
    for (int i = 0; i < 3; ++i) h.position[i] = from[i];
    return unit(from + 3, 4, h.orientation);
  };
  if (!hand(in.right, flags & kRight, flags & kRightPinch, f + 6) ||
      !hand(in.left, flags & kLeft, flags & kLeftPinch, f + 13)) return false;
  in.ended = flags & kEnded;
  *out = in;
  *axes = flags & kAtRest ? Axes::kAtRest : flags & kRoom ? Axes::kRoom : Axes::kWorld;
  return true;
}

bool OneSender::takes(int source, const NaturalInput& in, bool lasts, uint64_t now_ns) {
  auto silent = [&](int who) {
    const auto it = heard_.find(who);
    return it == heard_.end() || now_ns - it->second >= kSilence;
  };
  const bool begins = silent(source);
  const bool other = source_ != -1 && source_ != source && (lasts_ || !silent(source_));
  if (in.ended) heard_.erase(source);
  else heard_[source] = now_ns;
  if (other && (pinching_ || !begins)) {
    ++held_[source_];
    return false;
  }
  source_ = in.ended ? -1 : source;
  pinching_ = !in.ended && (in.right.pinching || in.left.pinching);
  lasts_ = pinching_ && lasts;
  return true;
}

unsigned OneSender::gone(int source) {
  heard_.erase(source);
  if (source_ == source) source_ = -1, pinching_ = lasts_ = false;
  const auto it = held_.find(source);
  if (it == held_.end()) return 0;
  const unsigned n = it->second;
  held_.erase(it);
  return n;
}

void HeadFrame::carry(const vision_pose::Pose& head, NaturalInput* in) {
  if (!held_) frame_ = head;
  held_ = !in->ended && (in->right.pinching || in->left.pinching);
  place(frame_, in);
}

void place(const vision_pose::Pose& axes, NaturalInput* in) {
  auto point = [&](double (&p)[3]) {
    vision_pose::rotate(axes.orientation, p, p);
    for (int i = 0; i < 3; ++i) p[i] += axes.position[i];
  };
  point(in->origin);
  vision_pose::rotate(axes.orientation, in->direction, in->direction);
  for (Hand* h : {&in->right, &in->left}) {
    if (!h->tracked) continue;
    point(h->position);
    vision_pose::multiply(axes.orientation, h->orientation, h->orientation);
  }
}

void panel_direction(double x, double y, double (&d)[3]) {
  d[0] = (2 * x - 1) * kVisionViewTanX;
  d[1] = (1 - 2 * y) * kVisionViewTanY;
  d[2] = -1;
  const double length = std::sqrt(d[0] * d[0] + d[1] * d[1] + 1);
  for (double& v : d) v /= length;
}

NaturalInput PanelGaze::now(bool pinching) const {
  NaturalInput in;
  double across = 2 * kVisionViewTanX, down = 2 * kVisionViewTanY;
  panel_direction(gaze_x_, gaze_y_, in.direction);
  if (eyes_.two) {
    double eye[3];
    vision_eyes::ray(eyes_, gaze_x_, gaze_y_, eye, in.direction, &across, &down);
    for (int i = 0; i < 3; ++i) in.origin[i] += eye[i];
  }
  in.right.tracked = true;
  in.right.pinching = pinching;
  // As far as the finger went at the content's distance, not the hand's: content moves by the
  // metres the hand moves, and so stays under the finger.
  in.right.position[0] = kVisionHandX + moved_x_ * across * -kVisionContentZ;
  in.right.position[1] = kVisionHandY - moved_y_ * down * -kVisionContentZ;
  in.right.position[2] = kVisionHandZ;
  return in;
}

int PanelGaze::touch(int source, uint32_t finger, uint32_t phase, double x, double y, NaturalInput (&out)[2]) {
  if (!std::isfinite(x) || !std::isfinite(y)) return 0;
  x = x < 0 ? 0 : x > 1 ? 1 : x;
  y = y < 0 ? 0 : y > 1 ? 1 : y;
  const bool mine = pinching_ && owner_ == source && finger_ == finger;
  switch (phase) {
    case kDown:
      // Another finger waits for the first to lift. One of a new connection takes over: the old
      // panel may still be closing. A second down of the same finger lost its up.
      if (pinching_ && owner_ == source && !mine) return 0;
      moved_x_ = moved_y_ = 0;
      gaze_x_ = x;
      gaze_y_ = y;
      owner_ = source;
      finger_ = finger;
      pinching_ = true;
      // The look first: a pinch is at what the eyes already rest on.
      out[0] = now(false);
      out[1] = now(true);
      down_x_ = x;
      down_y_ = y;
      return 2;
    case kMove:
    case kUp:
      if (!mine) return 0;
      if (eyes_.two) x = down_x_ < 0.5 ? std::fmin(x, 0.5) : std::fmax(x, 0.5);
      moved_x_ = x - down_x_;
      moved_y_ = y - down_y_;
      pinching_ = phase == kMove;
      out[0] = now(pinching_);
      return 1;
    case kHover:
      if (pinching_) return 0;
      moved_x_ = moved_y_ = 0;
      gaze_x_ = x;
      gaze_y_ = y;
      owner_ = source;
      out[0] = now(false);
      return 1;
    case kCancel:
      if (!mine) return 0;
      break;
    case kHoverEnd:
      if (pinching_ || owner_ != source) return 0;
      break;
    default: return 0;
  }
  return gone(source, &out[0]);
}

void PanelGaze::sent(int source, const NaturalInput& in) {
  pinching_ = false;
  owner_ = in.ended ? -1 : source;
}

bool PanelGaze::gone(int source, NaturalInput* out) {
  if (owner_ != source) return false;
  owner_ = -1;
  pinching_ = false;
  *out = now(false);
  out->ended = true;
  return true;
}

int Crown::turn(float notches) {
  if (!(std::fabs(notches) < 4096)) return 0;  // not a number either
  rest_ += static_cast<double>(notches) * kCrownUnitsPerNotch;
  // A unit sent in tenths may add up to a little less than one.
  const int whole = static_cast<int>(rest_ + std::copysign(1e-3, rest_));
  rest_ -= whole;
  return whole;
}

}  // namespace idroid::vision_input
