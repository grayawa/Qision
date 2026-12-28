// SPDX-License-Identifier: GPL-3.0-or-later

// A process's memory limit as memorystatus_control tells it (MEMORYSTATUS_CMD_GET_MEMLIMIT_PROPERTIES
// and MEMORYSTATUS_CMD_GET_MEMLIMIT_EXCESS): the answer is written, the same for the short and the
// long layout, and what XNU refuses is refused with its errno. A caller that got success and a
// buffer nobody had written took whatever the buffer held for its limit.
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

// The BSD number is called directly: the SDK has no header for it. Origin: B_memorystatus_control
// in kernel/gen/trap_names.inc, which tools/gen_trap_names.py generates from XNU's system call
// table. The commands and the layouts are those of XNU's bsd/sys/kern_memorystatus.h.
#define BSD_memorystatus_control 440
#define GET_MEMLIMIT_PROPERTIES 8
#define GET_MEMLIMIT_EXCESS 13
struct limits {
  int32_t active_mb;
  uint32_t active_attr;
  int32_t inactive_mb;
  uint32_t inactive_attr;
};
struct limits2 {
  struct limits v1;
  uint32_t increase_mb, increase_bytes;
};

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
static int control(int command, pid_t pid, uint32_t flags, void* buffer, size_t size) {
  return syscall(BSD_memorystatus_control, command, pid, flags, buffer, size);
}
#pragma clang diagnostic pop

static int refused(int command, pid_t pid, uint32_t flags, void* buffer, size_t size) {
  errno = 0;
  return control(command, pid, flags, buffer, size) == -1 ? errno : 0;
}

int main(void) {
  const pid_t me = getpid();
  assert(getuid() == 0);

  struct limits l;
  memset(&l, 0xA5, sizeof l);
  assert(control(GET_MEMLIMIT_PROPERTIES, me, 0, &l, sizeof l) == 0);
  // A limit in MiB, the same in both states where none was set, and no attribute but "fatal".
  assert(l.active_mb > 0 && l.active_mb < (1 << 20) && l.inactive_mb == l.active_mb);
  assert((l.active_attr & ~1u) == 0 && (l.inactive_attr & ~1u) == 0);

  struct limits2 l2;
  memset(&l2, 0xA5, sizeof l2);
  assert(control(GET_MEMLIMIT_PROPERTIES, me, 0, &l2, sizeof l2) == 0);
  assert(memcmp(&l2.v1, &l, sizeof l) == 0 && l2.increase_mb == 0 && l2.increase_bytes == 0);

  // Another process's: launchd's is the same where no limit was set.
  struct limits other;
  memset(&other, 0xA5, sizeof other);
  assert(control(GET_MEMLIMIT_PROPERTIES, getppid() > 0 ? getppid() : me, 0, &other, sizeof other) == 0);
  assert(other.active_mb > 0);

  uint64_t over = ~0ull;
  assert(control(GET_MEMLIMIT_EXCESS, me, 0, &over, sizeof over) == 0);
  assert(over == 0);  // (a test of a few MiB is not above a limit)

  // What is refused: no process named, no buffer, a size that is not the answer's, flags.
  assert(refused(GET_MEMLIMIT_PROPERTIES, 0, 0, &l, sizeof l) == EINVAL);
  assert(refused(GET_MEMLIMIT_PROPERTIES, me, 0, NULL, sizeof l) == EINVAL);
  assert(refused(GET_MEMLIMIT_PROPERTIES, me, 0, &l, sizeof l - 4) == EINVAL);
  assert(refused(GET_MEMLIMIT_PROPERTIES, me, 0, &l2, sizeof l2 + 4) == EINVAL);
  assert(refused(GET_MEMLIMIT_EXCESS, 0, 0, &over, sizeof over) == EINVAL);
  assert(refused(GET_MEMLIMIT_EXCESS, me, 0, NULL, sizeof over) == EINVAL);
  assert(refused(GET_MEMLIMIT_EXCESS, me, 0, &over, 4) == EINVAL);
  assert(refused(GET_MEMLIMIT_EXCESS, me, 1, &over, sizeof over) == EINVAL);
  // No such process.
  assert(refused(GET_MEMLIMIT_PROPERTIES, 99999, 0, &l, sizeof l) == ESRCH);
  assert(refused(GET_MEMLIMIT_EXCESS, 99999, 0, &over, sizeof over) == ESRCH);
  // A buffer that cannot be written.
  void* bad = mmap(NULL, (size_t)getpagesize(), PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
  assert(bad != MAP_FAILED);
  assert(refused(GET_MEMLIMIT_PROPERTIES, me, 0, bad, sizeof l) == EFAULT);
  assert(refused(GET_MEMLIMIT_EXCESS, me, 0, bad, sizeof over) == EFAULT);

  // Neither root nor the entitlement (this program has none): not told, whatever is asked.
  fflush(stdout);
  const pid_t child = fork();
  assert(child >= 0);
  if (child == 0) {
    struct limits mine;
    uint64_t mine_over;
    if (setgid(501) != 0 || setuid(501) != 0) _exit(2);
    if (refused(GET_MEMLIMIT_PROPERTIES, getpid(), 0, &mine, sizeof mine) != EPERM) _exit(3);
    if (refused(GET_MEMLIMIT_EXCESS, getpid(), 0, &mine_over, sizeof mine_over) != EPERM) _exit(4);
    if (refused(GET_MEMLIMIT_PROPERTIES, 0, 0, NULL, 0) != EPERM) _exit(5);
    _exit(0);
  }
  int status = 0;
  assert(waitpid(child, &status, 0) == child);
  assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);

  puts("done");
}
