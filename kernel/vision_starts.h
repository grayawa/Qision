// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: which programs are started again and again. A service that ends by itself and that launchd
// starts anew leaves no line anywhere: ikernel names ends by a signal, and Android's log knows only
// that launchd started one more xpcproxy. So the starts are counted, and once a minute memory.log
// (vision_memory.h) gets a line for each program with many of them, with how its last one ended.
//
// launchd starts a job as xpcproxy with the job's label, which becomes the job's program. Such a
// process counts under the label.
#pragma once
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace idroid::vision {

inline constexpr uint32_t kStartsOften = 5;  // in a minute; launchd starts a job that fails every 10 s

struct StartsShared {
  static constexpr uint32_t kNames = 1024;  // a power of two; a whole start has some 400
  enum : uint32_t { kFree, kTaken, kNamed };
  struct Name {
    std::atomic<uint32_t> state;
    std::atomic<uint32_t> starts, ends;  // since the last line; ends: those the process told itself
    std::atomic<int32_t> status;         // of the last end, as wait(2) has it
    std::atomic<uint32_t> lived_ms;      // the last one's time
    char program[32];                    // what xpcproxy became, empty: nothing yet or no job
    char name[72];
  } names[kNames];
  std::atomic<uint32_t> unnamed;  // starts that found no place
};
inline StartsShared* g_starts = nullptr;  // not visionOS: none

// This process's own start. After a fork the child still has its parent's: `pid` tells.
struct OwnStart {
  pid_t pid;
  StartsShared::Name* at;
  bool proxy;  // still xpcproxy
  int64_t ms;
};
inline OwnStart g_own_start{};

inline int64_t starts_now_ms() {
  timespec t{};
  clock_gettime(CLOCK_MONOTONIC, &t);
  return int64_t{t.tv_sec} * 1000 + t.tv_nsec / 1'000'000;
}

// The place of a name, null if there is none left. A place somebody is just taking is passed by: at
// worst a name has two, and its first minute is split.
inline StartsShared::Name* starts_place(const char* name) {
  using S = StartsShared;
  uint32_t hash = 2166136261u;
  for (const char* c = name; *c; ++c) hash = (hash ^ static_cast<uint8_t>(*c)) * 16777619u;
  for (uint32_t i = 0; i < 64; ++i) {
    S::Name& n = g_starts->names[(hash + i) % S::kNames];
    uint32_t state = n.state.load(std::memory_order_acquire);
    if (state == S::kFree && n.state.compare_exchange_strong(state, S::kTaken, std::memory_order_acquire)) {
      snprintf(n.name, sizeof n.name, "%s", name);
      n.state.store(S::kNamed, std::memory_order_release);
      return &n;
    }
    if (state == S::kNamed && !strncmp(n.name, name, sizeof n.name - 1)) return &n;
  }
  return nullptr;
}

// This process takes on a program. `first` is its first argument, null: none.
inline void started(const char* path, const char* first) {
  if (!g_starts) return;
  const char* base = strrchr(path, '/');
  base = base ? base + 1 : path;
  const pid_t pid = getpid();
  if (g_own_start.pid == pid && g_own_start.proxy) {  // the job's program: counted already
    g_own_start.proxy = false;
    if (g_own_start.at) snprintf(g_own_start.at->program, sizeof g_own_start.at->program, "%s", base);
    return;
  }
  const bool proxy = !strcmp(base, "xpcproxy") && first && *first;
  g_own_start = {pid, starts_place(proxy ? first : base), proxy, starts_now_ms()};
  if (g_own_start.at) g_own_start.at->starts.fetch_add(1, std::memory_order_relaxed);
  else g_starts->unnamed.fetch_add(1, std::memory_order_relaxed);
}

// This process ends, by itself or by its own fault.
inline void ended(int status) {
  if (!g_starts || g_own_start.pid != getpid() || !g_own_start.at) return;
  auto& n = *g_own_start.at;
  n.status.store(status, std::memory_order_relaxed);
  n.lived_ms.store(static_cast<uint32_t>(starts_now_ms() - g_own_start.ms), std::memory_order_relaxed);
  n.ends.fetch_add(1, std::memory_order_relaxed);
}

// Says each program started often since the last call, and starts counting anew: say(text).
template <class Say>
void starts_often(Say say) {
  if (!g_starts) return;
  char text[256];
  for (auto& n : g_starts->names) {
    if (n.state.load(std::memory_order_acquire) != StartsShared::kNamed) continue;
    const uint32_t starts = n.starts.exchange(0, std::memory_order_relaxed);
    const uint32_t ends = n.ends.exchange(0, std::memory_order_relaxed);
    if (starts < kStartsOften) continue;
    int at = snprintf(text, sizeof text, "STARTED %s", n.name);
    if (n.program[0]) at += snprintf(text + at, sizeof text - at, " (%.31s)", n.program);
    at += snprintf(text + at, sizeof text - at, " %u times in a minute; %u ended by themselves", starts, ends);
    if (ends) {
      const int status = n.status.load(std::memory_order_relaxed);
      snprintf(text + at, sizeof text - at, ", the last with %s %d after %u ms", status & 0x7f ? "signal" : "exit status",
               status & 0x7f ? status & 0x7f : status >> 8 & 0xff, n.lived_ms.load(std::memory_order_relaxed));
    }
    say(text);
  }
  if (const uint32_t more = g_starts->unnamed.exchange(0, std::memory_order_relaxed)) {
    snprintf(text, sizeof text, "STARTED %u programs that found no place in the count", more);
    say(text);
  }
}

}  // namespace idroid::vision
