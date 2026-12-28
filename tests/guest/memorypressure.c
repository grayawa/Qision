// SPDX-License-Identifier: GPL-3.0-or-later

// Memory warnings, the way programs get them: a dispatch source for memory pressure, in a
// process large enough to be asked for memory and in one that is too small. The level is set by
// hand (kern.memorypressure_manual_trigger, for root only), as memory_pressure -S does.
//   memorypressure [watch SECONDS]   watch: sets nothing, prints the notes that come
#include <dispatch/dispatch.h>
#include <errno.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>

static const char kTrigger[] = "kern.memorypressure_manual_trigger";
static const char kLevel[] = "kern.memorystatus_vm_pressure_level";

static dispatch_semaphore_t g_came;
static atomic_ulong g_note;
static atomic_int g_count;

static int level(void) {
  int v = 0;
  size_t n = sizeof v;
  return sysctlbyname(kLevel, &v, &n, NULL, 0) == 0 ? v : -1;
}

static void listen_for(unsigned long mask) {
  g_came = dispatch_semaphore_create(0);
  dispatch_source_t s = dispatch_source_create(DISPATCH_SOURCE_TYPE_MEMORYPRESSURE, 0, mask,
                                               dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
  dispatch_source_set_event_handler(s, ^{
    atomic_store(&g_note, dispatch_source_get_data(s));
    atomic_fetch_add(&g_count, 1);
    printf("pid %d: note %#lx, level %d\n", getpid(), atomic_load(&g_note), level());
    fflush(stdout);
    dispatch_semaphore_signal(g_came);
  });
  dispatch_activate(s);
  sleep(1);  // registered by libdispatch's own thread
}

// The next note within `seconds`, 0 if none comes.
static unsigned long next(int seconds) {
  if (dispatch_semaphore_wait(g_came, dispatch_time(DISPATCH_TIME_NOW, seconds * NSEC_PER_SEC))) return 0;
  return atomic_load(&g_note);
}

static volatile sig_atomic_t g_ending;
static void on_term(int sig) { g_ending = sig; }

static int set(int v) { return sysctlbyname(kTrigger, NULL, NULL, &v, sizeof v) == 0 ? 0 : errno; }

static char *grow(void) {
  char *p = malloc(24 << 20);
  memset(p, 1, 24 << 20);
  return p;
}

static int failures;
static void check(int ok, const char *what) {
  printf("%s %s\n", ok ? "ok" : "FAIL", what);
  fflush(stdout);
  if (!ok) ++failures;
}

int main(int argc, char **argv) {
  const unsigned long all =
      DISPATCH_MEMORYPRESSURE_NORMAL | DISPATCH_MEMORYPRESSURE_WARN | DISPATCH_MEMORYPRESSURE_CRITICAL;
  if (argc > 2 && !strcmp(argv[1], "watch")) {
    char *mine = grow();
    listen_for(all);
    printf("pid %d watches, level %d\n", getpid(), level());
    fflush(stdout);
    sleep((unsigned)atoi(argv[2]));
    printf("%d notes\n", atomic_load(&g_count));
    return mine[5] - 1;
  }
  pid_t small = fork();
  if (small == 0) {
    signal(SIGTERM, on_term);
    listen_for(all);
    while (!g_ending) usleep(100000);
    _exit(atomic_load(&g_count) != 0);
  }
  char *mine = grow();
  listen_for(all);
  check(next(2) == 0, "a watch does not hear of the level there is");
  check(set(3) == EINVAL, "a level that is none is refused");
  check(set(2) == 0, "root sets a warning");
  // A machine with many programs is told a few at a time, the largest first.
  check(next(90) == DISPATCH_MEMORYPRESSURE_WARN, "the warning comes");
  check(level() == 2, "the level's sysctl says so");
  check(next(5) == 0, "once");
  check(set(4) == 0 && next(30) == DISPATCH_MEMORYPRESSURE_CRITICAL, "critical comes");
  check(set(1) == 0 && next(90) == DISPATCH_MEMORYPRESSURE_NORMAL, "and the end of it");
  check(level() == 1, "the level is normal");
  int st = 0;
  kill(small, SIGTERM);
  check(waitpid(small, &st, 0) == small && WIFEXITED(st) && WEXITSTATUS(st) == 0, "a small process was left alone");
  check(mine[7] == 1, "nobody was ended");
  printf(failures ? "FAILED\n" : "passed\n");
  return failures != 0;
}
