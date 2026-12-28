// SPDX-License-Identifier: GPL-3.0-or-later
//
// Where the GPU ended a command buffer, on the guest's clock (Pision, docs/vision/frames.md).
//
// The host stamps a command buffer's GPU end on its own clock (CB_COMPLETE's gpu_end_ns, the host's
// CLOCK_MONOTONIC), which the guest cannot read. So the bundle answered GPUEndTime with the guest's
// clock as it took the record, later than the GPU's end by the record's way to the guest. visionOS's
// render loop takes a frame's GPU time from its own clock to GPUEndTime and paces itself by it, so
// that way counted as GPU time.
//
// Under ikernel the guest runs on the host's CPUs with no machine in between, so both read one
// counter (CNTVCT_EL0). gpu-host, which answers for the kext, hands the bundle a pair with each wake
// of its completion thread: its clock and the counter, read at one moment, and the counter's rate as
// ikernel measured it (gpu/host/completion_clock.hpp; the register that should tell the rate does not
// on every phone). The record's end is then a counter value, and the guest's clock runs with the
// counter.
//
// The end is never placed before the truth. The host's clock may be slewed against the counter, by
// 500 ppm at the most, over the time between the record's end and the pair's reading; that and the
// pair's own reading are taken off what is answered. A record whose end lies more than kNearNs from
// the pair's reading is answered as before.
#pragma once

#include <atomic>
#include <cstdint>

namespace pision {

// The host's clock and the CPU's counter at one moment, and the counter's ticks a second; ticks or
// hz 0: none.
struct HostClock {
  uint64_t mono_ns = 0;
  uint64_t ticks = 0;
  uint64_t hz = 0;
};

constexpr uint64_t kNearNs = 100'000'000;  // a record's end this near the pair's reading is placed
constexpr double kSlew = 500e-6;           // the most the host's clock runs off the counter
constexpr double kReadSeconds = 2e-6;      // the pair's two reads, and rounding

// How long before the counter stood at `now_ticks` the GPU ended at the host's `end_ns`, in seconds:
// the least it can have been, so that the guest's clock at `now_ticks` less this is never before the
// end. Negative where it is not known: no pair, no end, or an end far from the pair's reading.
inline double gpu_end_ago(HostClock pair, uint64_t end_ns, uint64_t now_ticks) {
  if (pair.ticks == 0 || end_ns == 0 || pair.hz == 0 || now_ticks < pair.ticks) return -1;
  const bool after = end_ns > pair.mono_ns;
  const uint64_t apart_ns = after ? end_ns - pair.mono_ns : pair.mono_ns - end_ns;
  if (apart_ns > kNearNs) return -1;
  const double apart = static_cast<double>(apart_ns) / 1e9;
  const double since_pair = static_cast<double>(now_ticks - pair.ticks) / static_cast<double>(pair.hz);
  const double ago = since_pair + (after ? -apart : apart) - apart * kSlew - kReadSeconds;
  return ago > 0 ? ago : 0;
}

// The newest pair, written by the one thread that takes it and read by any: a reader never sees half
// of one.
class HostClockBox {
 public:
  void store(HostClock pair) {
    const uint32_t s = seq_.load(std::memory_order_relaxed);
    seq_.store(s + 1, std::memory_order_release);
    mono_ns_.store(pair.mono_ns, std::memory_order_release);
    ticks_.store(pair.ticks, std::memory_order_release);
    hz_.store(pair.hz, std::memory_order_release);
    seq_.store(s + 2, std::memory_order_release);
  }
  HostClock load() const {
    for (int tries = 0; tries < 8; ++tries) {
      const uint32_t before = seq_.load(std::memory_order_acquire);
      const HostClock pair{mono_ns_.load(std::memory_order_acquire), ticks_.load(std::memory_order_acquire),
                           hz_.load(std::memory_order_acquire)};
      if ((before & 1) == 0 && seq_.load(std::memory_order_acquire) == before) return pair;
    }
    return {};  // a writer was at it every time: none, and the record is answered as before
  }

 private:
  std::atomic<uint32_t> seq_{0};
  std::atomic<uint64_t> mono_ns_{0};
  std::atomic<uint64_t> ticks_{0};
  std::atomic<uint64_t> hz_{0};
};

}  // namespace pision
