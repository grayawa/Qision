// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: the headset's inertial sensor (vision_imu.h).
#include "vision_imu.h"

#include <sys/mman.h>

#include <cmath>
#include <mutex>

#include "commpage.h"
#include "identity.h"
#include "ipc.h"
#include "log.h"
#include "memobj.h"
#include "proc.h"
#include "shm.h"
#include "vm.h"

namespace idroid::vision_imu {

namespace {

constexpr int32_t kNoMemory = static_cast<int32_t>(0xe00002bd), kNoResources = static_cast<int32_t>(0xe00002be);

constexpr uint64_t kBetween = 1250, kFilled = 20000;  // microseconds: between two samples; the longest gap that is filled
struct Shared {
  shm::Lock lock;
  struct Holder {
    int32_t pid;
    uint32_t opened;
  } holders[128];
  uint32_t open;     // of all of them
  uint64_t last_us;  // the newest sample's time
  float last[6];     // and what it said
};
Shared* g_shared = nullptr;
// Every process has it at the same address, from the first.
void* g_memory = nullptr;
void (*g_next_task_gone)(int32_t) = nullptr;

// The lock held. Nothing of what was stays once nobody has it open.
void changed(uint32_t before) {
  if (!before == !g_shared->open) return;
  if (!g_shared->open) {
    clear(g_memory);
    memset(g_shared->last, 0, sizeof g_shared->last);
    g_shared->last_us = 0;
  }
  logf("ikernel: vision: the inertial sensor is %s", g_shared->open ? "open" : "closed");
}

void leave(int32_t pid, bool all) {
  if (!g_shared) return;
  shm::Hold hold(g_shared->lock);
  for (auto& h : g_shared->holders) {
    if (h.pid != pid || !h.opened) continue;
    const uint32_t before = g_shared->open, n = all ? h.opened : 1;
    h.opened -= n;
    g_shared->open -= n;
    if (!h.opened) h.pid = 0;
    return changed(before);
  }
}

}  // namespace

void init() {
  if (!identity::vision()) return;
  void* const m = mmap(nullptr, kMemoryBytes, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  if (m == MAP_FAILED) return;
  begin(m);
  g_memory = m;
  g_shared = shm::make<Shared>();
  g_next_task_gone = ipc::g_on_task_gone;
  ipc::g_on_task_gone = task_gone;
}

int32_t open() {
  if (!g_shared) return kNoResources;
  const int32_t self = proc::self_pid();
  shm::Hold hold(g_shared->lock);
  Shared::Holder* free = nullptr;
  for (auto& h : g_shared->holders) {
    if (h.opened && h.pid == self) {
      free = &h;
      break;
    }
    if (!h.opened && !free) free = &h;
  }
  if (!free) return kNoResources;
  free->pid = self;
  ++free->opened;
  changed(g_shared->open++);
  return 0;
}

void close() { leave(proc::self_pid(), false); }

int32_t map(uint64_t* address, uint64_t* size) {
  // Once in a process, and kept: another connection of its may read.
  static std::mutex lock;
  std::lock_guard<std::mutex> hold(lock);
  if (!g_mapped.load(std::memory_order_relaxed)) {
    uint64_t at = 0;
    if (vm::map_anon(&at, kMemoryBytes, 0, 1 /*ANYWHERE*/, PROT_READ) != 0) return kNoMemory;
    // The same pages again (an old size of 0), and never writable here.
    void* const seen = mremap(g_memory, 0, kMemoryBytes, MREMAP_MAYMOVE | MREMAP_FIXED, reinterpret_cast<void*>(at));
    if (seen == MAP_FAILED || mprotect(seen, kMemoryBytes, PROT_READ) != 0) {
      vm::deallocate(at, kMemoryBytes);
      return kNoMemory;
    }
    memobj::bump_maps_gen(at, at + kMemoryBytes);
    g_mapped.store(at, std::memory_order_release);
  }
  *address = g_mapped.load(std::memory_order_relaxed);
  *size = kMemoryBytes;
  return 0;
}

void sent(uint64_t time_mach, const float gyro[3], const float accel[3]) {
  if (!g_shared) return;
  for (int i = 0; i < 3; ++i)
    if (!std::isfinite(gyro[i]) || !std::isfinite(accel[i])) return;
  // Continuous time is absolute time here (commpage.cpp).
  const uint64_t us = commpage::ticks_to_ns_saturating(time_mach) / 1000;
  shm::Hold hold(g_shared->lock);
  // Two messages can come right after one another, when the host was held up. A sensor has no two samples that close, and
  // Apple's predictor says that they are out of order.
  if (!g_shared->open || us < g_shared->last_us + kBetween / 2) return;
  // Apple's sensor speaks 800 times a second, and its predictor is off by half the time between two samples. What
  // lies between two of ours is filled in, evenly.
  const uint64_t since = us - g_shared->last_us;
  const int steps = since <= kFilled ? static_cast<int>((since + kBetween / 2) / kBetween) : 1;
  for (int i = 1; i <= steps || i == 1; ++i) {
    const float share = i < steps ? static_cast<float>(i) / static_cast<float>(steps) : 1;
    float now[6];
    for (int k = 0; k < 6; ++k) {
      const float to = k < 3 ? gyro[k] : accel[k - 3];
      now[k] = share < 1 ? g_shared->last[k] + (to - g_shared->last[k]) * share : to;
    }
    put(g_memory, i < steps ? g_shared->last_us + since * static_cast<uint64_t>(i) / static_cast<uint64_t>(steps) : us, now + 3, now);
  }
  g_shared->last_us = us;
  memcpy(g_shared->last, gyro, 3 * sizeof(float));
  memcpy(g_shared->last + 3, accel, 3 * sizeof(float));
}

void image() {
  leave(proc::self_pid(), true);
  g_mapped.store(0, std::memory_order_release);
}

void task_gone(int32_t pid) {
  if (g_next_task_gone) g_next_task_gone(pid);
  leave(pid, true);
}

}  // namespace idroid::vision_imu
