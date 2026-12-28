// SPDX-License-Identifier: GPL-3.0-or-later

#include "vision_home.h"

#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>

#include "identity.h"
#include "log.h"
#include "path.h"
#include "proc.h"
#include "shm.h"
#include "signals.h"

namespace idroid::vision {

namespace {

constexpr char kDirectory[] = "/private/var/idroid";
// One line on how each start went and one for each press, over all starts: what says how often
// this is needed.
constexpr char kLog[] = "/private/var/idroid/home-net.log";
constexpr off_t kLogCap = 64 << 10;

struct Shared {
  std::atomic<uint32_t> compositors;  // how many have started
  std::atomic<uint32_t> seen;         // the one whose picture was seen last, and one more (0: none)
};
Shared* g_shared;

void (*g_key)(bool down);
bool (*g_look)();

void sleep_ms(long ms) {
  timespec t{ms / 1000, ms % 1000 * 1'000'000};
  while (nanosleep(&t, &t) != 0) {}
}

void note(const char* what) {
  logf("ikernel: visionOS's Home View: %s", what);
  char file[path::kMax];
  if (path::resolve(kDirectory, true, file) == 0) mkdir(file, 0755);
  if (path::resolve(kLog, false, file) != 0) return;
  struct stat st;
  const bool full = stat(file, &st) == 0 && st.st_size > kLogCap;
  const int fd = open(file, O_WRONLY | O_CREAT | O_CLOEXEC | (full ? O_TRUNC : O_APPEND), 0644);
  if (fd < 0) return;
  const time_t now = time(nullptr);
  tm utc{};
  gmtime_r(&now, &utc);
  dprintf(fd, "%04d-%02d-%02dT%02d:%02d:%02dZ %s\n", utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday, utc.tm_hour,
          utc.tm_min, utc.tm_sec, what);
  close(fd);
}

int64_t age_of(int32_t pid) {
  int64_t sec;
  int32_t usec;
  if (!proc::start_time_of(pid, &sec, &usec)) return -1;
  const int64_t age = time(nullptr) - sec;
  return age > 0 ? age : 0;
}

// Ages of the two processes that say what a black start lacks. RealityLauncher tells a request that was
// dropped (it is not there) from a Home View that is open and not drawn.
void home_processes(HomeState* s) {
  static proc::Info all[proc::kMaxProcs];  // (the one thread's that watches)
  const int n = proc::procs_matching(1, 0, all, proc::kMaxProcs);
  for (int i = 0; i < n; ++i) {
    if (all[i].exited) continue;
    if (strcmp(all[i].comm, "RealityLauncher") == 0) s->launcher = age_of(all[i].pid);
    else if (strcmp(all[i].comm, "Siri") == 0) s->siri = age_of(all[i].pid);
  }
}

bool home_open() {
  HomeState s{-1, -1, -1, -1};
  home_processes(&s);
  return s.launcher >= 0;
}

void state_text(char* out, size_t cap) {
  HomeState s{-1, -1, -1, -1};
  home_processes(&s);
  if (FILE* f = fopen("/proc/meminfo", "re")) {
    char line[128];
    long long kb, total = -1, free = -1;
    while (fgets(line, sizeof line, f)) {
      if (sscanf(line, "MemAvailable: %lld", &kb) == 1) s.available = kb / 1024;
      else if (sscanf(line, "SwapTotal: %lld", &kb) == 1) total = kb;
      else if (sscanf(line, "SwapFree: %lld", &kb) == 1) free = kb;
    }
    fclose(f);
    if (total >= 0 && free >= 0) s.swapped = (total - free) / 1024;
  }
  home_state_text(s, out, cap);
}

void* watch(void*) {
  const uint64_t start = home_clock_ms();
  uint64_t own_press = 0;
  HomePresses presses;
  char what[400], state[200];
  for (;;) {
    sleep_ms(1000);
    const uint64_t work = g_home_work.load(std::memory_order_relaxed);
    const uint64_t users = g_home_press.load(std::memory_order_relaxed);
    const uint64_t now = home_clock_ms();
    const double s = (now - start) / 1000.0;
    const bool seen = home_seen();
    // (Not asked before it matters: it goes through all processes.)
    const bool open = seen || now < start + kHomeShutAfterStartMs || home_open();
    HomeStep step = home_step(now, start, work, g_home_making.load(std::memory_order_relaxed),
                              own_press > users ? own_press : users, presses, open, seen);
    // The certain look: what the swaps have said so far may be older than what is there.
    if (step == HomeStep::kPress && g_look()) step = HomeStep::kShown;
    switch (step) {
      case HomeStep::kWait: continue;
      case HomeStep::kPress:
        ++(open ? presses.open : presses.shut);
        state_text(state, sizeof state);
        snprintf(what, sizeof what, "press %d by the safety net at %.0f s, %.0f s after the last GPU object; %s",
                 presses.open + presses.shut, s, (now - work) / 1000.0, state);
        note(what);
        g_key(true);
        sleep_ms(80);
        g_key(false);
        own_press = home_clock_ms();
        continue;
      case HomeStep::kShown:
        state_text(state, sizeof state);
        snprintf(what, sizeof what, "seen at %.0f s, after %d presses by the safety net%s; %s", s,
                 presses.open + presses.shut, users ? "; the user was there" : "", state);
        break;
      case HomeStep::kGiveUp:
        state_text(state, sizeof state);
        snprintf(what, sizeof what, "not seen at %.0f s, after %d presses by the safety net: given up; %s", s,
                 presses.open + presses.shut, state);
        break;
    }
    note(what);
    return nullptr;
  }
}

}  // namespace

void home_init() { g_shared = shm::make<Shared>(); }

void home_watch(void (*key)(bool down), bool (*look)()) {
  if (!identity::vision() || g_key) return;
  g_key = key;
  g_look = look;
  g_shared->compositors.fetch_add(1);
  pthread_t thread;
  if (create_host_thread(&thread, nullptr, watch, nullptr) == 0) pthread_detach(thread);
}

bool home_seen() {
  return g_shared->seen.load(std::memory_order_relaxed) == g_shared->compositors.load(std::memory_order_relaxed) + 1;
}

bool home_see() {
  const uint32_t mark = g_shared->compositors.load() + 1;
  return g_shared->seen.exchange(mark) != mark;
}

}  // namespace idroid::vision
