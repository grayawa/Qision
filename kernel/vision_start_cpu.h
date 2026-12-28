// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: writes down what a start of visionOS spends its time on: for the first 90 s one line every 5 s
// in memory.log, beside the memory's (kernel/vision_memory.h). In those seconds some 200 programs start at
// once. A line says how much processor time they took and on how many CPUs, and for the three processes the
// Home View waits for how long their main thread ran and how long it was ready and had no CPU: whether a
// start is slow for its work, for the others' work, or because it waits for an answer.
//
// The times are of processes that are there at the line: what one took that ended since is missing.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace idroid::vision {

inline constexpr int kStartCpuForMs = 90'000;
inline constexpr const char* kStartWaited[] = {"backboardd", "SurfBoard", "RealityLauncher"};
inline constexpr int kStartWaitedCount = sizeof kStartWaited / sizeof kStartWaited[0];
inline constexpr int kStartMost = 5;

// Processor time in ticks, from the text of /proc/PID/stat. The name before it may hold anything, so the
// fields are counted from its last parenthesis.
struct StartTicks {
  uint64_t user, system;
};
inline bool start_ticks(const char* stat, StartTicks* out) {
  const char* at = strrchr(stat, ')');
  unsigned long long user, system;
  if (!at || sscanf(at + 1, " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &user, &system) != 2) return false;
  *out = {user, system};
  return true;
}

// The main thread's times in ns, from the text of /proc/PID/schedstat: on a CPU, and ready without one.
struct StartThread {
  uint64_t ran, waited;
};
inline bool start_thread(const char* schedstat, StartThread* out) {
  unsigned long long ran, waited;
  if (sscanf(schedstat, "%llu %llu", &ran, &waited) != 2) return false;
  *out = {ran, waited};
  return true;
}

// What a process had at the line before: 0 for one that is new. A host pid that came again has less than
// was seen, and counts as new.
class StartSeen {
 public:
  StartTicks since(int32_t host, StartTicks now) {
    Place* p = place(host);
    if (!p) return {0, 0};
    const bool same = p->host == host && now.user >= p->ticks.user && now.system >= p->ticks.system;
    const StartTicks before = same ? p->ticks : StartTicks{0, 0};
    *p = {host, now};
    return {now.user - before.user, now.system - before.system};
  }

 private:
  static constexpr int kPlaces = 2048;  // more than start in the time
  struct Place {
    int32_t host;
    StartTicks ticks;
  };
  Place* place(int32_t host) {
    for (int k = 0, at = host % kPlaces; k < kPlaces; ++k, at = (at + 1) % kPlaces)
      if (!places_[at].host || places_[at].host == host) return &places_[at];
    return nullptr;
  }
  Place places_[kPlaces] = {};
};

struct StartCpuLine {
  int cpus;           // that Android lets this process use now
  StartTicks guests;  // all of them, since the line before
  StartTicks host;    // gpu-host's
  struct {
    char name[17];
    uint64_t ticks;
  } most[kStartMost];  // the guests with the most, the largest first
  struct {
    bool there;
    StartThread thread;  // since the line before
  } waited[kStartWaitedCount];

  void guest(const char* name, StartTicks t) {
    guests.user += t.user;
    guests.system += t.system;
    const uint64_t sum = t.user + t.system;
    int at = kStartMost;
    while (at > 0 && sum > most[at - 1].ticks) --at;
    if (at == kStartMost) return;
    memmove(&most[at + 1], &most[at], sizeof most[0] * static_cast<size_t>(kStartMost - 1 - at));
    snprintf(most[at].name, sizeof most[at].name, "%s", name);
    most[at].ticks = sum;
  }
};

// Seconds throughout. `hz`: ticks in a second.
inline void start_cpu_text(const StartCpuLine& l, double hz, char* out, size_t cap) {
  size_t n = 0;
  auto add = [&](const char* format, auto... args) {
    if (n >= cap) return;
    const int wrote = snprintf(out + n, cap - n, format, args...);
    if (wrote > 0) n += static_cast<size_t>(wrote);
  };
  auto s = [hz](uint64_t ticks) { return static_cast<double>(ticks) / hz; };
  add("CPU on %d CPUs: visionOS %.1f s (%.1f of it in the kernel), gpu-host %.1f s; most", l.cpus,
      s(l.guests.user + l.guests.system), s(l.guests.system), s(l.host.user + l.host.system));
  for (const auto& m : l.most)
    if (m.ticks) add(" %s %.1f", m.name, s(m.ticks));
  for (int i = 0; i < kStartWaitedCount; ++i) {
    if (!l.waited[i].there) add(" | no %s", kStartWaited[i]);
    else add(" | %s ran %.1f, waited for a CPU %.1f", kStartWaited[i], static_cast<double>(l.waited[i].thread.ran) / 1e9,
             static_cast<double>(l.waited[i].thread.waited) / 1e9);
  }
}

}  // namespace idroid::vision
