// SPDX-License-Identifier: GPL-3.0-or-later
#include "vision_idle.h"

#include <fcntl.h>
#include <unistd.h>

#include <cstdio>

#include "idle_exit.h"
#include "log.h"
#include "proc.h"
#include "vision_early_swap.h"

namespace idroid::vision {
namespace {

using namespace idle_exit;

// All of this is one thread's: the first process's that looks at the memory.
History g_history;
Service g_all[proc::kMaxProcs];
const Service* g_idle[proc::kMaxProcs];

struct Counts {
  int ended, returned, swapped;  // swapped: told to put their memory out
  int64_t kb;
};
Counts g_total, g_said;
Counts g_first;              // of the first two minutes, in which the ends go faster at first
constexpr int64_t kFirstNs = 120'000'000'000;
int g_awaited;               // how many a look spared at most since the last line, because somebody waits for them
int64_t g_start_ns;          // the first look, within the first second or two
double g_cpu_gone;           // the processor time of those that had come back and were ended again
int64_t g_looked_ns, g_line_ns;
constexpr int kSwapPerSecond = 8;  // a turn is 9 ms of processor time
constexpr int64_t kSwapIdleNs = 10'000'000'000;

bool read_text(int32_t host, const char* name, char* out, size_t cap) {
  char file[48];
  snprintf(file, sizeof file, "/proc/%d/%s", host, name);
  const int fd = open(file, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  size_t got = 0;
  for (ssize_t r; got < cap - 1 && (r = read(fd, out + got, cap - 1 - got)) > 0;) got += static_cast<size_t>(r);
  close(fd);
  out[got] = 0;
  return got > 0;
}

double cpu_of(int32_t host) {
  char text[1024];
  uint64_t ticks;
  if (!read_text(host, "stat", text, sizeof text) || !early_swap_ticks(text, &ticks)) return 0;
  return static_cast<double>(ticks) / static_cast<double>(sysconf(_SC_CLK_TCK));
}

int64_t memory_of(int32_t host) {
  char rollup[2048], status[4096];
  if (!read_text(host, "smaps_rollup", rollup, sizeof rollup) || !read_text(host, "status", status, sizeof status)) return 0;
  return given_back_kb(rollup, status);
}

void say(int n, long pct) {
  double cpu = g_cpu_gone;
  for (int i = 0; i < n; ++i)
    if (g_history.returned(g_all[i].path, g_all[i].enrolled_ns)) cpu += cpu_of(g_all[i].host);
  logf("ikernel: idle exit: in the last minute %d ended, %d came back, %lld MiB given back; in all %d, %d and %lld MiB, "
       "%.1f s of processor time by those that came back; %d of them put %llu MiB out; %d services left, %ld%% available; "
       "in the first two minutes %d ended, %d came back; %d spared at most, as somebody waits for them",
       g_total.ended - g_said.ended, g_total.returned - g_said.returned, static_cast<long long>((g_total.kb - g_said.kb) >> 10),
       g_total.ended, g_total.returned, static_cast<long long>(g_total.kb >> 10), cpu, g_total.swapped,
       static_cast<unsigned long long>(g_early_swap ? g_early_swap->idle_kb.load() >> 10 : 0), n, pct,
       g_first.ended, g_first.returned, g_awaited);
  g_said = g_total;
  g_awaited = 0;
}

}  // namespace

void end_idle_services(long pct, int64_t critical_ns, int64_t now_ns) {
  if (!g_start_ns) g_start_ns = now_ns;
  const int64_t up_ns = now_ns - g_start_ns;
  const Terms t = terms(pct, critical_ns, g_critical_pace, g_early, up_ns);
  if (!t.budget && !g_total.ended) return;
  const int n = proc::idle_services(g_all);
  int idle = 0, swap = 0;
  const bool may_swap = t.budget && early_swap_may_tell();
  int32_t to_swap[kSwapPerSecond];
  for (int i = 0; i < n; ++i) {
    const Service& s = g_all[i];
    const bool returned = g_history.returned(s.path, s.enrolled_ns);
    if (g_looked_ns && s.enrolled_ns > g_looked_ns && returned) {
      ++g_total.returned;
      g_history.came_back(s.path, s.enrolled_ns);
      if (up_ns < kFirstNs) ++g_first.returned;
    }
    if (!t.budget || !s.may_exit) continue;
    const int64_t idle_ns = now_ns - s.since_ns;
    const bool ends = idle_ns >= (returned ? t.stay_ns : t.idle_ns) && g_history.may_end(s.path, now_ns, t.wait_ns);
    const bool swaps = may_swap && !ends && returned && idle_ns >= kSwapIdleNs && swap < kSwapPerSecond;
    // The picture, the sound and the input wait for nobody (vision_early_swap.h has those).
    if ((!ends && !swaps) || proc::is_protected_daemon(s.path) || early_swap_spares(s.path)) continue;
    if (ends && t.start && asked_again_in_a_start(s.path)) continue;
    if (ends) g_idle[idle++] = &s;
    // It stays for minutes, but not in RAM. All that it has is new there: Android has had no time to swap it out.
    else if (g_history.swap_once(s.path, s.enrolled_ns)) to_swap[swap++] = s.pid;
  }
  g_looked_ns = now_ns;
  early_swap_tell(to_swap, swap);
  g_total.swapped += swap;
  longest_first(g_idle, idle);
  int left = t.budget;
  int awaited = 0;
  for (int i = 0; i < idle && left > 0; ++i) {
    const Service& s = *g_idle[i];
    // (Two of one program in one second: the second waits its turn.)
    if (!g_history.may_end(s.path, now_ns, t.wait_ns)) continue;
    if (proc::service_awaited(s)) {
      g_awaited = std::max(g_awaited, ++awaited);
      continue;
    }
    const double used = cpu_of(s.host);
    if (used >= kDearCpu && now_ns - s.since_ns < t.stay_ns) continue;
    const int64_t kb = memory_of(s.host);
    const double cpu = g_history.returned(s.path, s.enrolled_ns) ? used : 0;
    --left;
    if (!proc::end_idle_service(s)) continue;
    g_history.ended(s.path, now_ns);
    ++g_total.ended;
    if (up_ns < kFirstNs) ++g_first.ended;
    g_total.kb += kb;
    g_cpu_gone += cpu;
    ILOG(kLoad, "idle exit: pid %d (%s) idle for %lld s, %lld KiB", s.pid, s.path,
         static_cast<long long>((now_ns - s.since_ns) / 1'000'000'000), static_cast<long long>(kb));
  }
  if (!g_total.ended) return;
  if (!g_line_ns) g_line_ns = now_ns;
  if (now_ns - g_line_ns < 60'000'000'000) return;
  g_line_ns = now_ns;
  say(n, pct);
}

}  // namespace idroid::vision
