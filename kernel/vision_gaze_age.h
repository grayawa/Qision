// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: how old the gaze is that arkitd's memory holds (--log frames). Times and counts only, never a gaze.
//
// The host app sends the gaze once for each of its frames, and visionOS reads the newest one whenever it
// begins a picture, at a moment of its own. So what visionOS gets is, on average over time, as old as the
// newest gaze in the memory is on average: that is counted here, from the moment the app made the record
// that first brought that gaze, and with it how long a record takes from the app to the memory and how many
// records bring a gaze that the one before did not have. The eye tracker's own delay lies before all of it
// and is not in it (docs/vision/frames.md).
//
// Nothing of ikernel here: tests/host/visiongazeagetest.cpp runs it on any computer.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace idroid::vision_gaze_age {

// A name for a gaze's bits (FNV-1a): whether two are the same can be told without keeping one.
inline uint64_t name_of(const float* floats, size_t count) {
  uint64_t h = 0xcbf29ce484222325ull;
  for (size_t i = 0; i < count; ++i) {
    uint8_t bytes[sizeof(float)];
    memcpy(bytes, &floats[i], sizeof bytes);
    for (uint8_t b : bytes) h = (h ^ b) * 0x100000001b3ull;
  }
  return h;
}

class GazeAge {
 public:
  static constexpr uint64_t kEveryNs = 1000000000;  // a line a second
  static constexpr uint64_t kBreakNs = 100000000;   // no gaze for longer than this is a break, and no age

  struct Told {
    uint32_t records = 0;  // with a gaze
    uint32_t fresh = 0;    // of them with another gaze than the one before
    uint32_t breaks = 0;
    double seconds = 0;    // that the line is of
    double link_ms = 0, link_most_ms = 0;  // from the app's making of a record until it is here
    double age_ms = 0, age_most_ms = 0;    // the newest gaze here, over the time without the breaks
  };

  // A record with a gaze is here at `now_ns`. `made_ns`: when the app made it, on the same clock (0, or later
  // than now: not told). `name`: of the gaze's bits.
  void arrived(uint64_t now_ns, uint64_t made_ns, uint64_t name) {
    if (!since_) since_ = now_ns;
    const bool told = made_ns && made_ns <= now_ns;
    if (last_ns_ && now_ns > last_ns_) span(now_ns);
    if (told) {
      const double link = ms(now_ns - made_ns);
      link_sum_ += link, ++linked_;
      if (link > told_.link_most_ms) told_.link_most_ms = link;
    }
    const bool fresh = !last_ns_ || name != name_ || now_ns - last_ns_ > kBreakNs;
    if (fresh) born_ns_ = told ? made_ns : now_ns, ++told_.fresh;
    name_ = name, last_ns_ = now_ns;
    ++told_.records;
  }

  bool due(uint64_t now_ns) const { return since_ && now_ns - since_ >= kEveryNs; }

  // The line of the time since the last one. The gaze that is here stays, for the next line.
  Told take(uint64_t now_ns) {
    Told t = told_;
    t.seconds = static_cast<double>(now_ns - since_) / 1e9;
    t.link_ms = linked_ ? link_sum_ / linked_ : 0;
    t.age_ms = held_ns_ ? age_sum_ / static_cast<double>(held_ns_) / 1e6 : 0;
    told_ = {}, since_ = now_ns, link_sum_ = age_sum_ = 0, linked_ = 0, held_ns_ = 0;
    return t;
  }

 private:
  static double ms(uint64_t ns) { return static_cast<double>(ns) / 1e6; }

  // From the record before to this one the gaze of then was the newest: its age went from a to b.
  void span(uint64_t now_ns) {
    if (now_ns - last_ns_ > kBreakNs) {
      ++told_.breaks;
      return;
    }
    const double a = static_cast<double>(last_ns_ - born_ns_), b = static_cast<double>(now_ns - born_ns_);
    age_sum_ += (a + b) / 2 * (b - a);  // nanoseconds squared
    held_ns_ += now_ns - last_ns_;
    if (b / 1e6 > told_.age_most_ms) told_.age_most_ms = b / 1e6;
  }

  Told told_;
  uint64_t since_ = 0, last_ns_ = 0, born_ns_ = 0, name_ = 0, held_ns_ = 0;
  uint32_t linked_ = 0;
  double link_sum_ = 0, age_sum_ = 0;
};

}  // namespace idroid::vision_gaze_age
