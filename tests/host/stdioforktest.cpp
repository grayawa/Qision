// SPDX-License-Identifier: GPL-3.0-or-later

// A process forked while other threads of it open FILEs must still open one itself
// (host_stdio.h, as fork_guest uses it). launchd's first spawn hung in this way: the
// reaper thread was opening /proc/meminfo while the main thread forked, and the child
// stopped in sysconf(_SC_NPROCESSORS_CONF), which opens a FILE inside bionic.
//   scripts/test-host.sh
#include <pthread.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <vector>

#include "../../kernel/host_stdio.h"

namespace idroid {
void logf(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc('\n', stderr);
}
}  // namespace idroid

using namespace idroid;

static int failures;

static void check(bool ok, const char* what) {
  printf("%s %s\n", ok ? "ok" : "FAIL", what);
  fflush(stdout);
  if (!ok) ++failures;
}

static std::atomic<bool> g_stop{false};

static void* open_loop(void*) {
  while (!g_stop.load(std::memory_order_relaxed))
    if (FILE* f = fopen("/dev/null", "re")) fclose(f);
  return nullptr;
}

static bool child_opens() {
  FILE* f = fopen("/dev/null", "re");
  return f && fclose(f) == 0 && sysconf(_SC_NPROCESSORS_CONF) > 0;
}

// Forks up to `rounds` times while two threads open FILEs, each child under an alarm,
// and stops at the first child that hung or failed. Returns that round, or 0 for none.
static int first_bad(int rounds, bool guarded) {
  g_stop = false;
  pthread_t t[2];
  for (auto& thread : t) pthread_create(&thread, nullptr, open_loop, nullptr);
  int bad = 0;
  for (int r = 1; r <= rounds && !bad; ++r) {
    if (guarded) host_stdio::before_fork();
    pid_t child = fork();
    if (guarded) host_stdio::after_fork();
    if (child == 0) {
      alarm(2);
      _exit(child_opens() ? 0 : 2);
    }
    int status = 0;
    if (child < 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status) ||
        WEXITSTATUS(status) != 0)
      bad = r;
  }
  g_stop = true;
  for (auto& thread : t) pthread_join(thread, nullptr);
  return bad;
}

int main() {
  // The more FILEs are open, the longer fopen holds bionic's lock looking for a free one.
  rlimit limit{};
  getrlimit(RLIMIT_NOFILE, &limit);
  std::vector<FILE*> open;
  for (rlim_t i = 0; i < std::min<rlim_t>(limit.rlim_cur, 1024) / 2; ++i)
    if (FILE* f = fopen("/dev/null", "re")) open.push_back(f);

  constexpr int kRounds = 2000;
  // Not a check: whether it happens is up to the C library and to timing.
  if (int r = first_bad(kRounds, false))
    printf("  without the guard: child %d hung or failed\n", r);
  else
    printf("  without the guard: none of %d children hung (not a C library with the fault?)\n", kRounds);

  const int bad = first_bad(kRounds, true);
  if (bad) printf("  with the guard: child %d of %d hung or failed\n", bad, kRounds);
  check(!bad, "a child forked while other threads open FILEs opens one itself");
  check(child_opens(), "the parent opens FILEs after the forks");
  for (FILE* f : open) fclose(f);
  if (failures) {
    printf("%d failure(s)\n", failures);
    return 1;
  }
  printf("all passed\n");
  return 0;
}
