// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Memory pressure as XNU tells it to programs: EVFILT_MEMORYSTATUS (libdispatch's
// DISPATCH_SOURCE_TYPE_MEMORYPRESSURE), on which an app gets its memory warning and a framework
// drops its caches. Here are the rules: which level the host's memory stands for, when it counts
// as over, and who is told next. proc.cpp (pid 1) applies them and kevent.cpp delivers.
//
// The rules follow what XNU does (observed in bsd/kern/kern_memorystatus_notify.c):
//   - A process is told of a level once, the largest first, a few each second: all at once would
//     have every process wake, and read back what was swapped out, just when memory is short.
//   - Small processes have nothing to give and are left alone.
//   - When everybody has been told, there is a rest of 25 s. If the level still stands then,
//     they are told again.
//   - A level is over only when it has been for 5 s. "Normal" goes to those who were told of
//     pressure, and to nobody else.
// One rule is Pision's own: a level is told only once it has stood for 2 s. The headset's tracking opens
// two cameras for a second every few seconds while somebody wears it, which takes about 800 MiB for that
// long (docs/vision/memory.md). Nothing that a program gives back would come in time.
// Nothing here ends a process: shed_under_pressure (proc.cpp) does that, by its own levels.

#include <algorithm>
#include <cstdint>
#include <cstdio>

namespace idroid::memory_notes {

// The notes (fflags) of EVFILT_MEMORYSTATUS: names and values of bsd/sys/event_private.h.
inline constexpr uint32_t kNormal = 0x1, kWarn = 0x2, kCritical = 0x4;
// All that a program may ask for; the rest (low swap, its own limit, malloc stack logging) is
// accepted and never happens here. Any other bit is refused with ENOTSUP.
inline constexpr uint32_t kAllNotes = 0xf000003f;

// Below which share of MemTotal in MemAvailable a level begins. XNU warns at 12% and hurries at
// 8% on a device of this size, but there the system that ends processes is XNU itself, later.
// Here it is Android, whose own processes need memory too: on a headset of 16 GB it begins at
// 13 to 14%, so both levels begin before that (docs/vision/memory.md has the measurements).
struct Levels {
  long warn_pct = 20;
  long critical_pct = 15;
};
// A level is left this much above where it begins.
inline constexpr long kMarginPct = 2;
inline constexpr int64_t kCalmNs = 5'000'000'000;   // lower for this long before it counts
inline constexpr int64_t kStandsNs = 2'000'000'000;  // under the mark for this long, without a break, before it is told
// Below this share the host's memory is looked at every kQuickNs and not once a second: a few windows
// opened together take 500 MiB in one. That look reads MemAvailable and nothing else.
inline constexpr long kQuickPct = 25;
inline constexpr int64_t kQuickNs = 250'000'000;
inline constexpr int64_t kRestNs = 25'000'000'000;  // between two rounds of one level
inline constexpr int64_t kSmallKb = 6 * 1024;       // a process under this is not told
// How many processes are told each second. XNU: one every 0.25 s, without a pause when critical.
inline constexpr int kPerTick = 4, kPerTickCritical = 16;

// The level, and the rounds of telling. One thread's.
class State {
 public:
  // `rise_ns`: for how long the share has to have been under a level's mark before the level begins.
  explicit State(int64_t rise_ns = 0) : rise_ns_(rise_ns) {}
  uint32_t level() const { return level_; }
  // A look between two samples: it can break a time under a mark or begin one, and changes no level.
  // Returns whether a worse level is due, which the next sample gives.
  bool look(long pct, bool shedding, const Levels& levels, int64_t now_ns);
  // For how long the share has been under critical's mark. Set by hand it counts as for ever.
  int64_t critical_for(int64_t now_ns) const {
    if (by_hand_) return level_ == kCritical ? INT64_MAX : 0;
    return under_since_[1] ? now_ns - under_since_[1] : 0;
  }
  // A new sample, `pct` of memory available. `shedding`: processes are being ended to get
  // memory back, which counts as a warning whatever the share. Returns the level.
  uint32_t sample(long pct, bool shedding, const Levels& levels, int64_t now_ns);
  // The level is this one until the next call (kern.memorypressure_manual_trigger). A change by
  // hand waits for no rest.
  uint32_t force(uint32_t level);
  // Whether anybody may be told now. *again: everybody may be told of this level once more.
  bool may_tell(int64_t now_ns, bool* again);
  // Everybody who asked for this level has been told: the rest begins.
  void all_told(int64_t now_ns);

 private:
  int64_t& rest() { return rest_until_[level_ == kCritical]; }
  // The worst level under whose mark the share has been for long enough.
  uint32_t stood(int64_t now_ns) const {
    for (int i = 1; i >= 0; --i)
      if (under_since_[i] && now_ns - under_since_[i] >= rise_ns_) return i ? kCritical : kWarn;
    return kNormal;
  }
  int64_t rise_ns_;
  int64_t under_since_[2] = {};  // since when under the mark of a warning and of critical (0: it is not)
  bool by_hand_ = false;
  uint32_t level_ = kNormal;
  int64_t lower_since_ = 0;  // since when samples say a lower level (0: they do not)
  int64_t rest_until_[2] = {};
};

inline bool State::look(long pct, bool shedding, const Levels& levels, int64_t now_ns) {
  const bool under[2] = {pct < levels.warn_pct || shedding, pct < levels.critical_pct};
  for (int i = 0; i < 2; ++i) under_since_[i] = !under[i] ? 0 : under_since_[i] ? under_since_[i] : now_ns;
  return stood(now_ns) > level_;
}

inline uint32_t State::sample(long pct, bool shedding, const Levels& levels, int64_t now_ns) {
  by_hand_ = false;
  look(pct, shedding, levels, now_ns);
  const long critical = levels.critical_pct + (level_ == kCritical && levels.critical_pct ? kMarginPct : 0);
  const long warn = levels.warn_pct + (level_ != kNormal && levels.warn_pct ? kMarginPct : 0);
  const uint32_t now = pct < critical ? kCritical : pct < warn || shedding ? kWarn : kNormal;
  if (now >= level_) {
    level_ = std::max(level_, stood(now_ns));
    lower_since_ = 0;
  } else if (!lower_since_) {
    lower_since_ = now_ns;
  } else if (now_ns - lower_since_ >= kCalmNs) {
    level_ = now;
    lower_since_ = 0;
  }
  return level_;
}

inline uint32_t State::force(uint32_t level) {
  if (level != level_) rest_until_[0] = rest_until_[1] = 0;
  level_ = level;
  by_hand_ = true;
  lower_since_ = under_since_[0] = under_since_[1] = 0;
  return level_;
}

inline bool State::may_tell(int64_t now_ns, bool* again) {
  *again = false;
  if (level_ == kNormal || !rest()) return true;
  if (now_ns < rest()) return false;
  rest() = 0;
  *again = true;
  return true;
}

inline void State::all_told(int64_t now_ns) {
  if (level_ != kNormal) rest() = now_ns + kRestNs;
}

// Pision: how many bytes to take from volatile memory now (iosurface::empty_volatile): what is missing
// until the level ends, and something in any case while one stands, by hand or for the processes shed.
inline uint64_t missing(uint32_t level, long total_kb, long avail_kb, const Levels& levels) {
  if (level == kNormal) return 0;
  const long wanted = total_kb / 100 * (levels.warn_pct + kMarginPct) - avail_kb;
  return wanted > 0 ? static_cast<uint64_t>(wanted) * 1024 : 1;
}

struct Client {
  int slot;
  uint32_t asked;  // the notes any of its watches asks for
  uint32_t told;   // the pressure levels it was told of and not yet released from
  int64_t kb;      // its own memory, in memory and swapped out
};
// Whether this process is still to be told of `level`.
inline bool wants(uint32_t asked, uint32_t told, uint32_t level) {
  if (!(asked & level)) return false;
  return level == kNormal ? told != 0 : !(told & level);
}
// Puts the clients to tell now to the front, largest first, and returns how many they are.
inline int choose(Client* clients, int n, uint32_t level) {
  // Whoever was told of pressure hears of its end, however small it has made itself.
  Client* end = std::remove_if(clients, clients + n, [level](const Client& c) {
    return !wants(c.asked, c.told, level) || (level != kNormal && c.kb < kSmallKb);
  });
  std::sort(clients, end, [](const Client& a, const Client& b) { return a.kb > b.kb; });
  return static_cast<int>(end - clients);
}

inline constexpr Levels kLevels;
inline bool g_enabled = true;  // --no-memory-notes: the levels are kept, nobody is told

}  // namespace idroid::memory_notes
