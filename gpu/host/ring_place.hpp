// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>

namespace idroid {

// Where a message goes on a ring of `data` bytes whose messages never wrap: the pad up to the
// ring's end that comes before it.
struct RingPlace {
  uint64_t pad;
  // Whether the pad is published by itself, before the message waits for its room: the two
  // together are more than the ring, which a message over half of it can come to.
  bool alone;
};

// `size` bytes, at most `data`, after `produced` bytes in all.
constexpr RingPlace place_on_ring(uint64_t produced, uint64_t size, uint64_t data) {
  const uint64_t left = data - produced % data;
  const uint64_t pad = left < size ? left : 0;
  return {pad, pad + size > data};
}

}  // namespace idroid
