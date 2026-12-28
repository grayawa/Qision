// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: the memory of the headset's inertial sensor (vision_imu.h), as the firmware's own reader expects it:
// /System/Library/Extensions/AppleSPU.kext/PlugIns/FastpathLib.plugin, and ARKitCore's _ar_rt_imu_reader on top
// of it, of visionOS 27.3 (24N311). The layouts are interfaces, found by watching what those two read.
#pragma once
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace idroid::vision_imu {

// One sample. The reader leaves out one without a time, one that is no newer than the last, and (its
// predictor) one without both flags.
struct __attribute__((packed)) Entry {
  uint32_t unknown0;
  uint64_t time_us;  // of mach_continuous_time, in microseconds
  uint16_t unknown1;
  uint32_t flags;
  uint8_t unknown2[12];
  int32_t accel[3];  // g, 16.16: a headset at rest, its top up, reads what Core Motion reads: -1 downwards
  int32_t gyro[3];   // degrees a second, 16.16
  uint8_t unknown3[4];
};
static_assert(sizeof(Entry) == 58 && offsetof(Entry, time_us) == 4 && offsetof(Entry, flags) == 0xe &&
              offsetof(Entry, accel) == 0x1e && offsetof(Entry, gyro) == 0x2a);
inline constexpr uint32_t kHasBoth = 0x6;

// What the driver tells the library of the memory: selector 0's answer.
struct Queue {
  uint32_t unknown;
  uint32_t header, header_bytes, ring, ring_bytes, log, log_bytes;  // where in the mapping, and how long
  uint32_t reserved;
};
static_assert(sizeof(Queue) == 0x20);

struct Header {
  uint32_t version;  // the library keeps it and nobody reads it
  uint32_t line;     // the control words are on the next line after the header's 32 bytes
  uint32_t entry_bytes;
  uint32_t entries;  // kept and not read, too
};
// Bytes ever written, never back to zero: begun, then done. What is older than begun - ring_bytes is lost.
struct Control {
  std::atomic<uint64_t> begun, done;
};

inline constexpr uint32_t kLine = 0x80, kRingAt = 0x4000, kEntries = 1024, kRingBytes = kEntries * sizeof(Entry);
inline constexpr uint32_t kMemoryBytes = 0x14000;  // whole pages of 16 KB
static_assert(kRingAt + kRingBytes <= kMemoryBytes && kMemoryBytes % 0x4000 == 0 && sizeof(Header) <= 0x20);
inline constexpr Queue kQueue{0, 0, kLine + sizeof(Control), kRingAt, kRingBytes, kRingAt + kRingBytes, 0, 0};

inline Control* control(void* memory) { return reinterpret_cast<Control*>(static_cast<char*>(memory) + kLine); }

inline void begin(void* memory) {
  const Header h{1, kLine, sizeof(Entry), kEntries};
  memcpy(memory, &h, sizeof h);
}

inline int32_t fixed(double v) {
  if (!std::isfinite(v)) return 0;
  v = v * 65536;
  return v >= 2147483647.0 ? 2147483647 : v <= -2147483648.0 ? -2147483647 - 1 : static_cast<int32_t>(std::lrint(v));
}

// One writer at a time.
inline void put(void* memory, uint64_t time_us, const float accel_g[3], const float gyro_degrees[3]) {
  Entry e{};
  e.time_us = time_us;
  e.flags = kHasBoth;
  for (int i = 0; i < 3; ++i) e.accel[i] = fixed(accel_g[i]), e.gyro[i] = fixed(gyro_degrees[i]);
  Control* const c = control(memory);
  const uint64_t at = c->done.load(std::memory_order_relaxed);
  c->begun.store(at + sizeof e, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_release);  // begun is seen before the old entry goes
  memcpy(static_cast<char*>(memory) + kRingAt + at % kRingBytes, &e, sizeof e);
  c->done.store(at + sizeof e, std::memory_order_release);
}

// Nothing of what was stays. The count goes on: a reader's place in it holds.
inline void clear(void* memory) {
  Control* const c = control(memory);
  const uint64_t at = c->done.load(std::memory_order_relaxed);
  c->begun.store(at + kRingBytes, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_release);
  memset(static_cast<char*>(memory) + kRingAt, 0, kRingBytes);
  c->done.store(at + kRingBytes, std::memory_order_release);
}

}  // namespace idroid::vision_imu
