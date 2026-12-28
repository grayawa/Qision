// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: writes down how much memory is left while somebody uses visionOS, for afterwards: every
// 5 s one line in /private/var/idroid/memory.log, and one for each process that Android's low memory
// killer or this kernel's own shedding ended. A session with a wearer has no computer beside it that
// could look, and a process that is gone says nothing of itself.
//
// The first process writes it, which lives as long as visionOS does. It knows every guest's host
// process, so it needs no walk over /proc. The graphics figure covers the whole headset.
// gpu-host.log compares it with Vulkan allocations and, where readable, the process's KGSL charge.
#pragma once
#include <sys/socket.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace idroid::vision {

inline constexpr int kMemoryEveryMs = 5000;
// --services-log: beside it the table services.tsv, a line for each process: what it has in memory, and whether it says
// that it has something to do (idle_exit.h). Written anew every 5 s.
inline bool g_services_log = false;

// A process's memory in KiB, as /proc/PID/status gives it; the page tables cannot be swapped. Pages
// still shared since a fork count in each process, so the sums are too high (on the headset 2268 MiB in
// memory where all, swapped ones too, were 1968): they are for comparing one minute with another. The
// right numbers (smaps_rollup) take a walk over every page table, too much beside a wearer's frames.
struct MemoryUse {
  int64_t anon, swap, tables;
};
inline bool memory_use(const char* status, MemoryUse* out) {
  auto value = [status](const char* key) -> int64_t {
    const char* at = strstr(status, key);
    return at ? strtoll(at + strlen(key), nullptr, 10) : -1;
  };
  const MemoryUse use{value("\nRssAnon:"), value("\nVmSwap:"), value("\nVmPTE:")};
  if (use.anon < 0 || use.swap < 0 || use.tables < 0) return false;  // (a process that has just ended)
  *out = use;
  return true;
}

struct MemoryLine {
  int64_t available, free, swapped;  // the headset's, KiB
  int guests;
  MemoryUse all;  // the guests' together
  const char* biggest;  // the guest with the most
  int64_t biggest_kb;
  MemoryUse host, app;  // gpu-host's and the Android app's, anon < 0: not there
  int64_t fixed, graphics;  // the headset's that cannot be swapped, and the GPU's; graphics < 0: not told
};
// MiB throughout.
inline void memory_text(const MemoryLine& m, char* out, size_t cap) {
  auto own = [](const char* name, const MemoryUse& u, char (&to)[48]) {
    if (u.anon < 0) snprintf(to, sizeof to, "no %s", name);
    else snprintf(to, sizeof to, "%s %lld", name, static_cast<long long>((u.anon + u.swap + u.tables) / 1024));
  };
  char host[48], app[48];
  own("gpu-host", m.host, host);
  own("app", m.app, app);
  auto mib = [](int64_t kb) { return static_cast<long long>(kb / 1024); };
  char graphics[40] = "";
  if (m.graphics >= 0) snprintf(graphics, sizeof graphics, ", graphics %lld", mib(m.graphics));
  snprintf(out, cap,
           "available %lld, free %lld, swapped %lld | %d processes: in memory %lld, swapped %lld, page tables %lld, "
           "most %s %lld | %s, %s | not to be swapped %lld%s",
           mib(m.available), mib(m.free), mib(m.swapped), m.guests, mib(m.all.anon), mib(m.all.swap),
           mib(m.all.tables), m.biggest ? m.biggest : "-", mib(m.biggest_kb), host, app,
           mib(m.fixed), graphics);
}

// Who ended a process: for the kills that memory may be the reason of.
enum class MemoryKill : uint32_t { kShed, kHost };

// What the other processes tell the one that writes. Lock-free: a kill is noted under the process
// table's lock.
struct MemoryShared {
  static constexpr uint32_t kKills = 64;
  std::atomic<int32_t> host;    // gpu-host's process, 0: not known yet
  std::atomic<uint32_t> kills;  // how many were ever noted
  struct {
    std::atomic<uint32_t> number;  // which one this is, from 1, once it is written
    MemoryKill how;
    int32_t level;  // kShed: the memory level; kHost: the signal
    char name[40];
  } kill[kKills];
};
inline MemoryShared* g_memory = nullptr;  // not visionOS: none

inline void memory_killed(const char* path, MemoryKill how, int level) {
  if (!g_memory) return;
  const uint32_t number = g_memory->kills.fetch_add(1, std::memory_order_relaxed) + 1;
  auto& k = g_memory->kill[(number - 1) % MemoryShared::kKills];
  k.number.store(0, std::memory_order_relaxed);
  const char* name = strrchr(path, '/');
  k.how = how;
  k.level = level;
  snprintf(k.name, sizeof k.name, "%s", name ? name + 1 : path);
  k.number.store(number, std::memory_order_release);
}

// Says each kill noted since `*said`, oldest first: say(text). More than fit are counted.
template <class Say>
void memory_kills(uint32_t* said, Say say) {
  if (!g_memory) return;
  const uint32_t last = g_memory->kills.load(std::memory_order_relaxed);
  char text[128];
  if (last - *said > MemoryShared::kKills) {
    snprintf(text, sizeof text, "%u more were ended", last - *said - MemoryShared::kKills);
    say(text);
    *said = last - MemoryShared::kKills;
  }
  for (; *said != last; ++*said) {
    const auto& k = g_memory->kill[*said % MemoryShared::kKills];
    if (k.number.load(std::memory_order_acquire) != *said + 1) return;  // being written: next time
    if (k.how == MemoryKill::kShed) snprintf(text, sizeof text, "ENDED %s: shed by ikernel at memory level %d", k.name, k.level);
    else snprintf(text, sizeof text, "ENDED %s: signal %d from outside visionOS", k.name, k.level);
    say(text);
  }
}

// gpu-host's process, from a connection to it.
inline void memory_host(int fd) {
  if (!g_memory) return;
  ucred peer{};
  socklen_t size = sizeof peer;
  if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) == 0 && peer.pid > 0)
    g_memory->host.store(peer.pid, std::memory_order_relaxed);
}

// In the first process, after shm::init; and once its root and process table are there: starts writing.
void memory_init();
void memory_record();

}  // namespace idroid::vision
