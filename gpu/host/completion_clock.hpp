// SPDX-License-Identifier: GPL-3.0-or-later
//
// gpu-host's clock and the CPU's counter at one moment, for the bundle to place a command buffer's
// GPU end on the guest's clock (gpu/bundle/gpu_end_clock.h): handed over with each answer to the
// completion thread's wait. The counter's rate goes with them, as ikernel measures it for the guest's
// clock (kernel/counter.cpp): the register that should tell it does not on every phone.
//
// The clock is CLOCK_MONOTONIC, the one a CB_COMPLETE's gpu_end_ns counts on Linux (reims-vgpu's
// clock/runtime.rs passes metal2vulkan's times as they are). The counter is read after the clock,
// so a pair read late places an end late, never early; of three readings the one whose two clock
// reads lie closest is taken.
#pragma once

#include <cstdint>
#include <time.h>

namespace idroid {

struct CompletionClock {
  uint64_t mono_ns = 0;
  uint64_t ticks = 0;  // 0: none
  uint64_t hz = 0;     // the counter's ticks a second
};

inline uint64_t completion_clock_mono_ns() {
  timespec t{};
  clock_gettime(CLOCK_MONOTONIC, &t);
  return static_cast<uint64_t>(t.tv_sec) * 1000000000ull + static_cast<uint64_t>(t.tv_nsec);
}

inline uint64_t completion_clock_ticks() {
#if defined(__aarch64__)
  uint64_t ticks;
  __asm__ volatile("mrs %0, cntvct_el0" : "=r"(ticks));
  return ticks;
#else
  return 0;  // no counter the guest shares: the bundle answers as before
#endif
}

inline CompletionClock read_completion_clock(uint64_t hz) {
  CompletionClock best;
  if (hz == 0) return best;
  uint64_t least = UINT64_MAX;
  for (int tries = 0; tries < 3; ++tries) {
    const uint64_t before = completion_clock_mono_ns();
    const uint64_t ticks = completion_clock_ticks();
    const uint64_t bracket = completion_clock_mono_ns() - before;
    if (ticks != 0 && bracket < least) least = bracket, best = {before, ticks, hz};
  }
  return best;
}

// What the bundle says became of its command buffers' GPU ends, with each wait: how many it placed by
// the pair, by how many nanoseconds in all they lay before their records were taken, and how many it
// answered as before. due() is true once in kEvery where there is something to say, for a line of the
// log; take() then gives the sums and begins anew.
class CompletionEnds {
 public:
  static constexpr uint64_t kEvery = 5000000000ull;
  struct Sums {
    uint64_t placed = 0, placed_ns = 0, as_before = 0, over_ns = 0;
  };
  void add(uint64_t placed, uint64_t placed_ns, uint64_t as_before) {
    sums_.placed += placed, sums_.placed_ns += placed_ns, sums_.as_before += as_before;
  }
  bool due(uint64_t now_ns) {
    if (since_ == 0) since_ = now_ns;
    return now_ns - since_ >= kEvery && (sums_.placed != 0 || sums_.as_before != 0);
  }
  Sums take(uint64_t now_ns) {
    Sums out = sums_;
    out.over_ns = now_ns - since_;
    sums_ = {}, since_ = now_ns;
    return out;
  }

 private:
  Sums sums_;
  uint64_t since_ = 0;
};

}  // namespace idroid
