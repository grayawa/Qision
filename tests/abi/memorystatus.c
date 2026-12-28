// SPDX-License-Identifier: GPL-3.0-or-later

// EVFILT_MEMORYSTATUS as a program may ask for it: which notes are taken, and that a watch
// says nothing of the level there already is. (The notes themselves need memory to run short:
// tests/guest/memorypressure.c.)
#include <errno.h>
#include <sys/event.h>
#include <sys/sysctl.h>

#include "abi.h"

// bsd/sys/event_private.h
#define EVFILT_MEMORYSTATUS_ (-14)

static void ask(const char* key, unsigned notes, int again) {
  int q = kqueue();
  struct timespec now = {0};
  struct kevent ev, out;
  if (again) {
    EV_SET(&ev, 0, EVFILT_MEMORYSTATUS_, EV_ADD, 0x7, 0, NULL);
    kevent(q, &ev, 1, NULL, 0, &now);
  }
  EV_SET(&ev, 0, EVFILT_MEMORYSTATUS_, EV_ADD, notes, 5, NULL);
  errno = 0;
  int add = kevent(q, &ev, 1, NULL, 0, &now);
  int error = add < 0 ? errno : 0;
  int got = kevent(q, NULL, 0, &out, 1, &now);
  EV_SET(&ev, 0, EVFILT_MEMORYSTATUS_, EV_DELETE, 0, 0, NULL);
  errno = 0;
  int del = kevent(q, &ev, 1, NULL, 0, &now);
  REC(key, "add %d errno %d events %d delete %d errno %d", add, error, got, del, del < 0 ? errno : 0);
  close(q);
}

int main(void) {
  ask("levels", 0x7, 0);
  ask("low swap and own limit", 0x38, 0);
  ask("the four high bits", 0xf0000000u, 0);
  ask("no notes", 0, 0);
  ask("unknown bit 6", 0x47, 0);
  ask("unknown bit 10", 0x400, 0);
  ask("again, other notes", 0x2, 1);
  ask("again, unknown bit 6", 0x40, 1);
  int level = 0;
  size_t n = sizeof level;
  int r = sysctlbyname("kern.memorystatus_vm_pressure_level", &level, &n, NULL, 0);
  REC("the level's sysctl", "%d size %zu a level %d", r, n, level == 1 || level == 2 || level == 4);
  ABI_END();
  return 0;
}
