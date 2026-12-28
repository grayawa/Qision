// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of finding a process's own pages (kernel/vision_pagemap.h), with real memory.
//   scripts/test-host.sh
#include "../../kernel/vision_pagemap.h"

#include <fcntl.h>
#include <initializer_list>
#include <sys/mman.h>

namespace {

using namespace idroid::vision;

int failures;

void check(bool ok, const char* what) {
  printf("%s %s\n", ok ? "ok" : "FAIL", what);
  if (!ok) ++failures;
}

}  // namespace

int main() {
  Span s;
  check(parse_private_span("180000000-1a0000000 rw-p 00000000 00:00 0 \n", &s) && s.lo == 0x180000000 && s.hi == 0x1a0000000 &&
            parse_private_span("180000000-1a0000000 r--p 00400000 fe:2d 77  /data/c\n", &s),
        "private mappings are taken");
  check(!parse_private_span("180000000-1a0000000 ---p 00000000 00:00 0 \n", &s) &&
            !parse_private_span("180000000-1a0000000 rw-s 00000000 00:01 9  /dev/zero\n", &s) &&
            !parse_private_span("180000000-1a0000000 r-xp 00400000 fe:2d 77  /data/c\n", &s) && !parse_private_span("", &s),
        "reservations, shared ones and code are not");

  const uint64_t page = static_cast<uint64_t>(sysconf(_SC_PAGESIZE)), pages = 3000;  // more than one read's
  const int fd = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
  char* mem = static_cast<char*>(mmap(nullptr, pages * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  madvise(mem, pages * page, MADV_NOHUGEPAGE);
  const uint64_t lo = reinterpret_cast<uint64_t>(mem), hi = lo + pages * page;
  Span runs[8];
  int n = 0;
  auto look = [&] {
    n = 0;
    return each_run(fd, lo, hi, own_in_memory, [&](uint64_t from, uint64_t to) {
      if (n < 8) runs[n] = {(from - lo) / page, (to - lo) / page};
      ++n;
    });
  };
  auto is = [&](int i, uint64_t from, uint64_t to) { return runs[i].lo == from && runs[i].hi == to; };
  check(fd >= 0 && look() == 0 && n == 0, "untouched memory has none");
  for (uint64_t i : {0ul, 1ul, 1022ul, 1023ul, 1024ul, 1025ul, 2999ul}) mem[i * page] = 1;
  check(look() == 0 && n == 3 && is(0, 0, 2) && is(1, 1022, 1026) && is(2, 2999, 3000), "runs, also across two reads and at the end");
  madvise(mem, 2 * page, 21 /*MADV_PAGEOUT*/);
  uint64_t swapped = 0;
  each_run(fd, lo, lo + 2 * page, [](uint64_t e) { return (e & kPageSwapped) != 0; },
           [&](uint64_t from, uint64_t to) { swapped += (to - from) / page; });
  check(look() == 0 && n == (swapped == 2 ? 2 : 3), "what is in swap is not in memory");
  printf("   %d pages went into swap\n", static_cast<int>(swapped));

  const int file = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
  char* text = static_cast<char*>(mmap(mem, 8 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED, file, 0));
  volatile char sink = text[0] + text[2 * page];
  (void)sink;
  check(text == mem && look() == 0 && n == 2, "a file's pages are not its own");
  text[2 * page] = 1;
  check(look() == 0 && n == 3 && is(0, 2, 3), "but one it has written to is");
  check(each_run(-1, lo, hi, own_in_memory, [](uint64_t, uint64_t) {}) == EBADF, "an error is told");
  printf(failures ? "%d FAILED\n" : "done\n", failures);
  return failures != 0;
}
