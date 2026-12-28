// SPDX-License-Identifier: GPL-3.0-or-later

// visionOS's word that it is up. iOS has a daemon of ours that writes
// /private/var/idroid/home-ready once SpringBoard is there (guest/installer); visionOS has none,
// and SurfBoard's own notification comes seconds before anything is drawn, minutes before it
// on an empty shader cache. So the word is taken from the picture: the first one that shows
// something. The app keeps its start screen until then (HomeReady, PanelView).
#pragma once
#include <atomic>
#include <cstdint>
#include <cstring>

#include "hostlink.h"

namespace idroid::vision {

// How many of the points of a kColumns by kRows grid over the picture are not (nearly) black.
inline constexpr uint32_t kColumns = 160, kRows = 90;
// A channel up to this is black (8 bits a channel).
inline constexpr uint8_t kBlack = 12;
// The same as a half float (12 / 255), for a surface of those: red, green, blue, alpha.
inline constexpr uint16_t kBlackHalf = 0x2a06;
inline bool lit_half(const uint8_t* p) {
  uint16_t half;
  memcpy(&half, p, sizeof half);
  return half > kBlackHalf && half <= 0x7c00;  // (above: not a number, and all that is negative)
}
inline uint32_t lit_points(const hostlink::Picture& picture) {
  if (!picture.pixels || picture.width < kColumns || picture.height < kRows) return 0;
  uint32_t lit = 0;
  for (uint32_t row = 0; row < kRows; ++row) {
    const uint8_t* line = picture.pixels + (uint64_t{picture.height} * row / kRows) * picture.bytes_per_row;
    for (uint32_t column = 0; column < kColumns; ++column) {
      const uint8_t* p = line + (uint64_t{picture.width} * column / kColumns) * (picture.rgba16f ? 8 : 4);
      if (picture.rgba16f ? lit_half(p) || lit_half(p + 2) || lit_half(p + 4)
                          : p[0] > kBlack || p[1] > kBlack || p[2] > kBlack)
        ++lit;
    }
  }
  return lit;
}

// Whether that many are a picture: more than the start of one. Home View on black lights about
// 4 % of the screen; a single small mark, which comes and goes before it, 0.2 %.
inline constexpr bool is_picture(uint32_t lit) { return lit * 100 >= kColumns * kRows; }

// A look at every picture would be waste: one after this long is enough. By time, not by the count
// of pictures: a window nobody looks at takes one or two a second, and the thirtieth of those is
// a quarter of a minute late.
inline constexpr uint64_t kLookEveryMs = 400;
// Whether a look is due at `now`; `last` is when the last one was (0: none yet).
inline bool look_due(uint64_t now, std::atomic<uint64_t>& last) {
  uint64_t was = last.load(std::memory_order_relaxed);
  return (!was || now >= was + kLookEveryMs) && last.compare_exchange_strong(was, now, std::memory_order_relaxed);
}

// The framebuffer shows surface `id`, whose pixels are finished. Cheap once the word is out,
// and nothing on another system than visionOS.
void picture_shown(uint32_t id, const hostlink::Picture& picture);
// Whether `picture`, what the screen shows now with its pixels current, is one; the word goes out
// if it had not yet.
bool picture_now(const hostlink::Picture& picture);

}  // namespace idroid::vision
