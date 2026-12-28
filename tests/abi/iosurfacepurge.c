// SPDX-License-Identifier: GPL-3.0-or-later

// IOSurfaceSetPurgeable: the state each change answers, the one it leaves, and what is left of the
// contents. (That memory is taken when it is short: tests/guest/surfacepurge.c.)
#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurfaceRef.h>
#include <string.h>

#include "abi.h"

static IOSurfaceRef make(void) {
  int side = 256, bytes = 4;
  CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &side), b = CFNumberCreate(NULL, kCFNumberIntType, &bytes);
  const void *k[] = {kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement}, *v[] = {n, n, b};
  return IOSurfaceCreate(CFDictionaryCreate(NULL, k, v, 3, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
}

static void set(IOSurfaceRef s, uint32_t state, const char *key) {
  uint32_t old = 99, now = 99;
  int kr = IOSurfaceSetPurgeable(s, state, &old);
  IOSurfaceSetPurgeable(s, kIOSurfacePurgeableKeepCurrent, &now);
  REC(key, "kr %#x was %u is %u", kr, old, now);
}

static void fill(IOSurfaceRef s, int with) {
  IOSurfaceLock(s, 0, NULL);
  memset(IOSurfaceGetBaseAddress(s), with, IOSurfaceGetAllocSize(s));
  IOSurfaceUnlock(s, 0, NULL);
}

static void look(IOSurfaceRef s, const char *key) {
  int kr = IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL);
  const unsigned char *p = IOSurfaceGetBaseAddress(s);
  REC(key, "lock %#x first %#x last %#x", kr, p[0], p[IOSurfaceGetAllocSize(s) - 1]);
  IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL);
}

int main(void) {
  IOSurfaceRef s = make();
  set(s, 3, "a new one");
  fill(s, 0x5a);
  set(s, 1, "volatile");
  set(s, 1, "volatile again");
  set(s, 0, "needed again");
  look(s, "nothing was taken");
  set(s, 2, "empty");
  set(s, 1, "empty, then volatile");
  look(s, "an empty one");
  fill(s, 0x77);
  set(s, 3, "written while empty");
  look(s, "what was written");
  set(s, 2, "emptied again");
  look(s, "which is gone too");
  set(s, 0, "empty, then needed");
  static const uint32_t odd[] = {4, 5, 8, 0x10, 0x41, 0x100, 0x101, 0x10001, 0xffffffff};
  for (unsigned i = 0; i < sizeof odd / sizeof *odd; ++i) {
    char key[32];
    snprintf(key, sizeof key, "state %#x", odd[i]);
    set(s, odd[i], key);
    IOSurfaceSetPurgeable(s, 0, NULL);
  }
  fill(s, 0x5a);
  IOSurfaceLock(s, 0, NULL);
  set(s, 2, "empty under a lock");
  REC("under the lock", "%#x", *(unsigned char *)IOSurfaceGetBaseAddress(s));
  IOSurfaceUnlock(s, 0, NULL);
  set(s, 0, "after the lock");
  fill(s, 0x5a);
  IOSurfaceIncrementUseCount(s);
  set(s, 2, "empty while in use");
  look(s, "in use");
  IOSurfaceDecrementUseCount(s);
  ABI_END();
  return 0;
}
