// SPDX-License-Identifier: GPL-3.0-or-later

// Memory of IOSurfaces taken while memory is short: the one longest volatile first, the next only later,
// and never one that is needed. The level is set by hand (kern.memorypressure_manual_trigger, for root
// only). What the states answer otherwise: tests/abi/iosurfacepurge.c.
#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurfaceRef.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;
static void check(int ok, const char *what) {
  printf("%s %s\n", ok ? "ok" : "FAIL", what);
  fflush(stdout);
  if (!ok) ++failures;
}

static IOSurfaceRef make(void) {
  int side = 1024, bytes = 4;
  CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &side), b = CFNumberCreate(NULL, kCFNumberIntType, &bytes);
  const void *k[] = {kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement}, *v[] = {n, n, b};
  IOSurfaceRef s =
      IOSurfaceCreate(CFDictionaryCreate(NULL, k, v, 3, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
  IOSurfaceLock(s, 0, NULL);
  memset(IOSurfaceGetBaseAddress(s), 0x5a, IOSurfaceGetAllocSize(s));
  IOSurfaceUnlock(s, 0, NULL);
  return s;
}

static uint32_t set(IOSurfaceRef s, uint32_t state) {
  uint32_t old = 99;
  return IOSurfaceSetPurgeable(s, state, &old) ? 98 : old;
}
static uint32_t state(IOSurfaceRef s) { return set(s, kIOSurfacePurgeableKeepCurrent); }

static int holds(IOSurfaceRef s, int byte) {
  IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL);
  const unsigned char *p = IOSurfaceGetBaseAddress(s);
  const size_t n = IOSurfaceGetAllocSize(s);
  int same = p[0] == byte && !memcmp(p, p + 1, n - 1);
  IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL);
  return same;
}

static int level(int v) { return sysctlbyname("kern.memorypressure_manual_trigger", NULL, NULL, &v, sizeof v); }

int main(void) {
  // (The first process looks at the memory while it has a child, as launchd always does.)
  const pid_t child = fork();
  if (child == 0) {
    for (;;) pause();
  }
  IOSurfaceRef newer = make(), older = make(), needed = make(), back = make();
  set(older, kIOSurfacePurgeableVolatile);
  usleep(2000);
  set(newer, kIOSurfacePurgeableVolatile);
  set(back, kIOSurfacePurgeableVolatile);
  check(set(back, kIOSurfacePurgeableNonVolatile) == kIOSurfacePurgeableVolatile, "one is needed again in time");
  sleep(2);
  check(state(older) == kIOSurfacePurgeableVolatile && holds(older, 0x5a), "nothing is taken while there is enough");
  check(level(2) == 0, "root sets a warning");
  uint32_t of_newer = 99;
  int waited = 0;
  for (; waited < 6000 && state(older) != kIOSurfacePurgeableEmpty; ++waited) usleep(1000);
  of_newer = state(newer);
  check(waited < 6000, "the oldest volatile one is emptied");
  check(of_newer == kIOSurfacePurgeableVolatile, "alone, as that is enough for now");
  check(holds(older, 0), "its contents are gone");
  for (waited = 0; waited < 6000 && state(newer) != kIOSurfacePurgeableEmpty; ++waited) usleep(1000);
  check(waited < 6000, "the next follows while memory is short");
  check(level(1) == 0, "enough again");
  check(set(older, kIOSurfacePurgeableNonVolatile) == kIOSurfacePurgeableEmpty, "its next change says so");
  check(set(older, kIOSurfacePurgeableNonVolatile) == kIOSurfacePurgeableNonVolatile, "once");
  check(state(needed) == kIOSurfacePurgeableNonVolatile && holds(needed, 0x5a), "one never volatile keeps its contents");
  check(holds(back, 0x5a), "and so does the one needed again");
  kill(child, SIGKILL);
  waitpid(child, NULL, 0);
  printf(failures ? "FAILED\n" : "passed\n");
  return failures != 0;
}
