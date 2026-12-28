// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: which pages of this process are its own, from /proc/self/pagemap (Linux's
// Documentation/admin-guide/mm/pagemap.rst). Linux 6.7 has a faster call for it, PAGEMAP_SCAN, but
// Android's SELinux policy refuses that to apps; reading is allowed.
#pragma once
#include <cerrno>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unistd.h>

namespace idroid::vision {

// A page's entry there.
inline constexpr uint64_t kPagePresent = 1ull << 63, kPageSwapped = 1ull << 62, kPageFile = 1ull << 61;

// Calls use(from, to) for each run of pages in [lo, hi) whose entry satisfies `match`. Returns 0 or the
// host's errno.
template <class Match, class Use>
int each_run(int pagemap, uint64_t lo, uint64_t hi, Match match, Use use) {
  static const uint64_t page = static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
  uint64_t entries[1024], from = 0;
  bool in_run = false;
  while (lo < hi) {
    const uint64_t want = (hi - lo) / page < 1024 ? (hi - lo) / page : 1024;
    const ssize_t n = pread(pagemap, entries, want * sizeof *entries, static_cast<off_t>(lo / page * sizeof *entries));
    if (n < 0 && errno == EINTR) continue;
    if (n < static_cast<ssize_t>(sizeof *entries)) return n < 0 ? errno : EIO;
    for (ssize_t i = 0; i < n / static_cast<ssize_t>(sizeof *entries); ++i, lo += page) {
      if (match(entries[i]) == in_run) continue;
      if (in_run) use(from, lo);
      in_run = !in_run;
      from = lo;
    }
  }
  if (in_run) use(from, hi);
  return 0;
}

// In memory, and of the process's own: neither a file's nor shared memory's.
inline bool own_in_memory(uint64_t entry) { return (entry & kPagePresent) && !(entry & kPageFile); }

struct Span {
  uint64_t lo, hi;
};
// A line of /proc/self/maps: a private mapping that can be read and is no code. The rest has no pages
// worth a look: a reservation nobody may touch, shared memory, code (most of the shared cache, of which
// a program has hardly any page of its own).
inline bool parse_private_span(const char* line, Span* out) {
  char flags[5];
  return sscanf(line, "%" SCNx64 "-%" SCNx64 " %4s", &out->lo, &out->hi, flags) == 3 && flags[0] == 'r' &&
         strlen(flags) == 4 && flags[2] == '-' && flags[3] == 'p';
}

}  // namespace idroid::vision
