// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: idle services put their own private memory into the host's swap.
//
// About 230 services start within 20 s, and after that most of them only wait; others start or wake
// later and then rest again. Android swaps such memory out by itself, but during a burst (boot, or
// opening windows within seconds) it reacts too late. Here that is done proactively, by those it
// belongs to: a process may ask for the reclaim of its own pages (MADV_PAGEOUT), and nobody else
// without privileges may.
//
// The first process looks once a second for the first minute, then every 5 s (early_swap_watch).
// During the first minute a process with no processor time for 3 s (--early-swap) is told, through
// its process watcher (kevent.cpp's proc_main), and puts out the private pages it has in memory
// (early_swap_own, in the .cpp) — both the guest's and ikernel's own heap/data, leaving its own
// watcher stack and static data alone. After the first minute a resting process is told only after
// 30 s without processor time, when it has grown at least 2 MiB above what stayed after its last
// turn, with a per-process cooldown that doubles up to 10 minutes so a recurring service is never
// paged out repeatedly. vision_idle.cpp also tells services that came back after an idle exit
// (early_swap_tell). Programs that draw, the sound, the input and arkitd are always left alone.
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace idroid::vision {

// Below which share of MemTotal in MemAvailable it is done, in percent (--early-swap PCT[,SECONDS]); 0: never.
// The headset has 35 to 45 when visionOS begins.
inline long g_early_swap_pct = 50;
// Without processor time for this long in the first minute, in seconds, is idle.
inline long g_early_swap_idle_s = 3;

inline constexpr int64_t kEarlySwapNs = 60'000'000'000;     // fast startup phase from visionOS's start
inline constexpr int kEarlySwapTimes = 3;                   // turns per process in the first minute
inline constexpr int kEarlySwapPerTick = 32;                // the processes told in one startup second
inline constexpr int64_t kEarlySwapSmallKb = 1024;          // startup: less than this above rest_kb is not worth it

inline constexpr int kEarlySwapSteadyEveryS = 5;                       // look period after the first minute
inline constexpr int64_t kEarlySwapSteadyIdleNs = 30'000'000'000;      // resting for 30 s without processor time
inline constexpr int64_t kEarlySwapSteadyWorthKb = 2048;               // at least 2 MiB above what stayed last time
inline constexpr int64_t kEarlySwapSteadyCooldownNs = 60'000'000'000;  // 60 s initial cooldown between steady turns
inline constexpr int64_t kEarlySwapSteadyMaxCooldownNs = 600'000'000'000;  // up to 10 min for recurring services
inline constexpr int64_t kEarlySwapMinGainKb = 512;                    // less drop than this backs off immediately
inline constexpr int kEarlySwapSteadyPerLook = 8;                      // processes told per 5 s steady look
inline constexpr int64_t kEarlySwapPendingTimeoutNs = 15'000'000'000;  // give up waiting for an untaken slot

// Whether a program is never told: by its path in the guest.
inline bool early_swap_spares(const char* path) {
  if (!path || !*path) return true;
  // Apps draw, and visionOS's own shell is made of them (Reality*.app).
  if (strstr(path, "/Applications/") || strstr(path, "/containers/Bundle/")) return true;
  const char* slash = strrchr(path, '/');
  const char* name = slash ? slash + 1 : path;
  static constexpr const char* kNames[] = {
      "launchd",         // starts the others all this time
      "backboardd",      "wakeboardd",         "SurfBoard",      "MTLCompilerService",  // the picture
      "audiomxd",        "AudioConverterService", "mediaserverd", "audioaccessoryd",     // the sound
      "pointeruid",      "gamecontrollerd",    "kbd",            "bluetoothd",          // the input
      "arkitd",          "arkitd_objecttracking",
  };
  for (const char* n : kNames)
    if (strcmp(name, n) == 0) return true;
  return false;
}

// What the watcher knows of one process.
struct EarlySwapSeen {
  int32_t host;          // its host process, 0: nobody yet
  uint64_t ticks;        // the processor time it had used
  int64_t idle_ns;       // since when that is so
  int told;              // total turns told
  int64_t rest_kb;       // what it had in memory at the look after its last turn; 0: not seen yet
  int64_t before_kb;     // what it had in memory when last told
  int64_t last_told_ns;  // when it was last told
  int64_t cooldown_ns;   // steady-state wait before another turn; 0: none yet
  bool pending_rest;     // told, waiting for the next look to record rest_kb
  uint32_t gen;          // last look in which this host process was alive
};

inline void early_swap_observe(EarlySwapSeen* s, int32_t host, uint64_t ticks, int64_t now_ns) {
  if (s->host != host) {
    *s = {host, ticks, now_ns, 0, 0, 0, 0, 0, false, 0};
  } else if (s->ticks != ticks) {
    s->ticks = ticks;
    s->idle_ns = now_ns;
  }
}

// Records what stayed in memory at the look after a process took its turn. If a steady-state turn
// freed less than kEarlySwapMinGainKb (mostly shared CoW or immediately refaulted), doubles its
// cooldown so it is not chased again soon.
inline void early_swap_finish_turn(EarlySwapSeen* s, int64_t anon_kb, bool steady) {
  if (!s->pending_rest) return;
  s->pending_rest = false;
  s->rest_kb = std::max<int64_t>(anon_kb, 1);
  if (steady && s->before_kb - anon_kb < kEarlySwapMinGainKb) {
    const int64_t next = s->cooldown_ns > 0 ? s->cooldown_ns * 2 : kEarlySwapSteadyCooldownNs * 2;
    s->cooldown_ns = std::min(next, kEarlySwapSteadyMaxCooldownNs);
  }
}

// A look at process `host`, which has used `ticks` by now. Returns whether it may be told.
inline bool early_swap_due(EarlySwapSeen* s, int32_t host, uint64_t ticks, int64_t now_ns, bool steady = false) {
  early_swap_observe(s, host, ticks, now_ns);
  if (s->pending_rest) return false;
  if (!steady) return s->told < kEarlySwapTimes && now_ns - s->idle_ns >= g_early_swap_idle_s * 1'000'000'000;
  if (now_ns - s->idle_ns < kEarlySwapSteadyIdleNs) return false;
  return !s->cooldown_ns || now_ns - s->last_told_ns >= s->cooldown_ns;
}

// Whether it is worth telling one that may be told and has `kb` in memory. What stayed in memory
// after its last turn (shared CoW pages or hot working set) is left alone: only growth above it counts.
inline bool early_swap_worth(EarlySwapSeen* s, int64_t kb, bool steady = false) {
  const int64_t min_kb = steady ? kEarlySwapSteadyWorthKb : kEarlySwapSmallKb;
  return kb - s->rest_kb >= min_kb;
}

inline void early_swap_told(EarlySwapSeen* s, int64_t now_ns, int64_t before_kb = 0, bool steady = false) {
  if (steady) {
    if (!s->cooldown_ns || now_ns - s->last_told_ns >= 2 * s->cooldown_ns)
      s->cooldown_ns = kEarlySwapSteadyCooldownNs;
    else
      s->cooldown_ns = std::min(s->cooldown_ns * 2, kEarlySwapSteadyMaxCooldownNs);
  }
  ++s->told;
  s->idle_ns = now_ns;
  s->last_told_ns = now_ns;
  s->before_kb = before_kb;
  s->pending_rest = true;
}

// Called once at the end of the first minute: clears boot-time rest_kb baselines so processes that
// refaulted startup data during boot get one steady-state sweep after resting 30 s.
inline void early_swap_enter_steady(EarlySwapSeen* s) { s->rest_kb = 0; }

// The processor time (utime + stime) in the text of /proc/PID/stat. The name before it may hold
// anything, so the fields are counted from its last parenthesis.
inline bool early_swap_ticks(const char* stat, uint64_t* out) {
  const char* at = strrchr(stat, ')');
  unsigned long long user, system;
  if (!at || sscanf(at + 1, " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &user, &system) != 2) return false;
  *out = user + system;
  return true;
}

struct EarlySwapClient {
  int32_t pid;
  int seen;         // its EarlySwapSeen
  int64_t kb;       // growth above rest_kb (for sorting)
  int64_t anon_kb;  // total RssAnon when chosen (recorded as before_kb)
};
// Puts those to tell now to the front, the largest first, and returns how many they are.
inline int early_swap_choose(EarlySwapClient* clients, int n, int limit = kEarlySwapPerTick) {
  std::sort(clients, clients + n, [](const EarlySwapClient& a, const EarlySwapClient& b) { return a.kb > b.kb; });
  return std::min(n, limit);
}

// "50" or "50,1" (--early-swap); false: neither.
inline bool parse_early_swap(const char* text, long* pct_out, long* idle_s_out) {
  long pct, idle_s = *idle_s_out;
  char comma = ',', more;
  const int n = sscanf(text, "%ld%c%ld%c", &pct, &comma, &idle_s, &more);
  if ((n != 1 && n != 3) || comma != ',' || pct < 0 || pct > 100 || idle_s < 1 || idle_s > 60) return false;
  *pct_out = pct;
  *idle_s_out = idle_s;
  return true;
}

struct EarlySwapShared {
  // Guest pids: positive when queued by early_swap_watch, negative (-pid) when queued by
  // early_swap_tell (vision_idle). Whoever finds its own takes it out atomically.
  std::atomic<int32_t> told[kEarlySwapPerTick];
  std::atomic<uint32_t> turns;    // how often watch() has had one do it
  std::atomic<uint64_t> kb;       // what watch() turns put out
  std::atomic<uint64_t> cpu_us;   // the processor time watch() turns took
  std::atomic<uint64_t> idle_kb;  // what early_swap_tell() turns put out (returned idle services)
  std::atomic<int32_t> error;     // the host's errno where one could not
};
inline EarlySwapShared* g_early_swap = nullptr;  // not visionOS, or switched off: none
// early_swap_own, set with it: the tests of kevent.cpp have not got the rest of this.
inline void (*g_early_swap_own)(bool from_idle) = nullptr;

// In any process, when its process watcher wakes, with no lock held.
inline void early_swap_check(int32_t pid) {
  if (!g_early_swap) return;
  for (auto& t : g_early_swap->told) {
    const int32_t v = t.load(std::memory_order_relaxed);
    if (v != pid && v != -pid) continue;
    int32_t mine = v;
    if (t.compare_exchange_strong(mine, 0)) return g_early_swap_own(v < 0);
  }
}

// In the first process: before it forks, and once its process table is there.
void early_swap_init();
void early_swap_watch();
// In the first process, by one thread: whether processes can be told now (the first minute is over, and the swap has
// room), and tells `n` of them, given by their guest pids.
bool early_swap_may_tell();
void early_swap_tell(const int32_t* pids, int n);

}  // namespace idroid::vision
