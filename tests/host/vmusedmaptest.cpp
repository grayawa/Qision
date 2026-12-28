// SPDX-License-Identifier: GPL-3.0-or-later

// vm.cpp's map of used guest pages takes no page of the process's own for a whole host page of it
// that is all used or all free: a large range reserved, as every visionOS process reserves 16 GiB,
// costs the edges only, and the map still answers and changes as before, in this process and in one
// forked from it.
//   scripts/test-host.sh
#include <sys/wait.h>
#include <unistd.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../../kernel/identity.h"
#include "../../kernel/log.h"
#include "../../kernel/memobj.h"
#include "../../kernel/vm.h"

namespace idroid {

uint32_t g_log_mask = 0;
void logf(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc('\n', stderr);
}
[[noreturn]] void fatal(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc('\n', stderr);
  abort();
}

namespace identity {
bool mac() { return false; }
}  // namespace identity

namespace memobj {
bool prepare_write(uint64_t, uint64_t) { return false; }
void forget_region(uint64_t, uint64_t) {}
void note_fresh(uint64_t, uint64_t) {}
void on_unmap(uint64_t, uint64_t) {}
void on_protect(uint64_t, uint64_t, int) {}
void reset_local() {}
bool region(uint64_t, Region*) { return false; }
}  // namespace memobj

}  // namespace idroid

using namespace idroid;

static int failures;

static void check(bool ok, const char* what) {
  printf("%s %s\n", ok ? "ok" : "FAIL", what);
  if (!ok) ++failures;
}

// The process's anonymous memory in KiB: a page of a file that it has not written is none.
static long anonymous_kb() {
  FILE* f = fopen("/proc/self/smaps_rollup", "re");
  char line[256];
  long kb = -1;
  while (f && fgets(line, sizeof line, f))
    if (!strncmp(line, "Anonymous:", 10)) kb = strtol(line + 10, nullptr, 10);
  if (f) fclose(f);
  return kb;
}

int main() {
  // 16.5 GiB from an address that is no multiple of what a host page of the map covers.
  constexpr uint64_t kAt = vm::kGuestLo + (29ull << 30) + 37 * vm::kPage, kLen = (33ull << 29) + 5 * vm::kPage;
  constexpr uint64_t kIn = kAt + (7ull << 30), kHalf = (33ull << 28) + 2 * vm::kPage;
  // What the edges and this test's own printing may take: the range's bits are 132 KiB.
  const long slack_kb = 8 * (sysconf(_SC_PAGESIZE) / 1024);
  vm::reserve_all();
  printf("   (the process has %ld KiB of anonymous memory)\n", anonymous_kb());
  const uint64_t mapped = vm::mapped_bytes();
  const long before = anonymous_kb();
  vm::mark(kAt, kLen, true);
  const long reserved = anonymous_kb();
  printf("   (a range of %.1f GiB marked used: %ld KiB of the process's own; its bits are %llu KiB)\n",
         static_cast<double>(kLen) / (1ull << 30), reserved - before,
         static_cast<unsigned long long>(kLen / vm::kPage / 8 / 1024));
  check(before >= 0 && reserved - before <= slack_kb, "a large range marked used costs the map's edges only");
  check(!vm::is_free(kAt, kLen) && vm::mapped_bytes() == mapped + kLen, "all of it is used, and counted");
  check(!vm::page_free_unlocked(kAt) && !vm::page_free_unlocked(kIn) && !vm::page_free_unlocked(kAt + kLen - 1) &&
            vm::page_free_unlocked(kAt - 1) && vm::page_free_unlocked(kAt + kLen),
        "and nothing beside it");
  vm::mark(kAt, kLen, true);
  check(anonymous_kb() - reserved <= slack_kb / 2 && vm::mapped_bytes() == mapped + kLen,
        "marked again, nothing changes");

  vm::mark(kIn, vm::kPage, false);
  check(vm::page_free_unlocked(kIn) && !vm::page_free_unlocked(kIn - 1) && !vm::page_free_unlocked(kIn + vm::kPage) &&
            vm::mapped_bytes() == mapped + kLen - vm::kPage,
        "one page freed in the middle is free, its neighbours are not");
  check(anonymous_kb() - reserved <= slack_kb / 2, "that takes a page of the map, not the range's");
  check(vm::claim_if_free(kIn, vm::kPage) && !vm::claim_if_free(kIn, vm::kPage) && !vm::is_free(kAt, kLen),
        "and it can be claimed again, once");

  vm::before_fork();
  const pid_t child = fork();
  vm::after_fork();
  if (child == 0) {
    alarm(5);
    bool ok = !vm::is_free(kAt, kLen) && vm::mapped_bytes() == mapped + kLen;
    vm::mark(kAt, kLen, false);
    ok = ok && vm::is_free(kAt, kLen) && vm::mapped_bytes() == mapped;
    vm::mark(kAt + vm::kPage, kHalf, true);
    ok = ok && vm::page_free_unlocked(kAt) && !vm::page_free_unlocked(kAt + vm::kPage) &&
         !vm::page_free_unlocked(kAt + kHalf) && vm::page_free_unlocked(kAt + vm::kPage + kHalf) &&
         vm::mapped_bytes() == mapped + kHalf;
    _exit(ok ? 0 : 2);
  }
  int status = 0;
  check(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
        "a forked process has the map, frees the range and marks another, all counted");
  check(!vm::is_free(kAt, kLen) && vm::mapped_bytes() == mapped + kLen, "which changes nothing here");

  vm::mark(kAt, kLen, false);
  const long freed = anonymous_kb();
  printf("   (freed: %ld KiB of the process's own against the start)\n", freed - before);
  check(vm::is_free(kAt, kLen) && vm::mapped_bytes() == mapped, "freed, all of it is free, and counted");
  check(freed - before <= slack_kb, "and the map's pages are given back but for the edges");
  const uint64_t at = vm::allocate(kLen);
  check(at && !vm::is_free(at, kLen) && vm::mapped_bytes() == mapped + kLen,
        "an allocation of that size finds its place");

  if (failures) {
    printf("vmusedmaptest: %d FAILED\n", failures);
    return 1;
  }
  printf("vmusedmaptest: passed\n");
  return 0;
}
