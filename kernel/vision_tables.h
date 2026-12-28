// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: an idle process gives back the page tables of the shared cache.
//
// On XNU the shared cache has one set of page tables, which every process uses. On Linux each
// process has its own for what it has touched of the cache: a table of 4 KiB for each 2 MiB, about
// 2.6 MiB a process, which with 200 processes is half a GiB that cannot be swapped out. Linux
// frees a table only when what is mapped there is unmapped. So a process that has used no processor
// time for a while maps the pieces of the cache again in which it has no page of its own: the same
// file at the same place with the same protection, in one step (vm.h's remap_ro_cache), and the
// tables of those pieces are free. Nothing is lost: the pages stay in the host's page cache, and a
// page that is touched is mapped again by a fault that reads nothing.
//
// The first process looks every 5 s, with the look that writes down the memory (tables_look). Who
// has used no processor time for a minute and has 512 KiB of tables more than its last turn left it
// is told, through its process watcher (kevent.cpp's proc_main), and does it (tables_own, in the
// .cpp). The programs that must not wait for anything are left alone: vision_early_swap.h has them.
//
// A turn costs processor time (10 ms in Docker, 20 ms on the headset: half of it is reading the page
// entries of the whole cache, which Android lets an app do in no cheaper way), so they are few. A
// minute of rest keeps them out of the start, where the processor is short and a process that
// rests for ten seconds works again soon or ends; and three at a look are at most 60 ms of them in
// 5 s, with room for every process of a system in its first ten minutes.
#pragma once
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <limits.h>
#include <sys/mman.h>
#include <unistd.h>

#include <string>
#include <vector>

#include "fileport.h"
#include "vision_pagemap.h"
#include "vm.h"

namespace idroid::vision {

inline constexpr int kTablesIdleLooks = 12;     // looks without processor time: a minute
inline constexpr int64_t kTablesWorthKb = 512;  // tables above what its last turn left it
inline constexpr int kTablesPerLook = 3;        // the processes told at one look
inline constexpr uint64_t kTablesPiece = 2 << 20;  // what one page table of the host maps
inline constexpr int kTablesRun = 16;  // pieces looked at, and mapped again, at once: another thread's change waits for these

// What the watcher knows of one process.
struct TablesSeen {
  int32_t host;     // its host process, 0: nobody yet
  uint64_t ticks;   // the processor time it had used
  int idle_looks;   // the looks since that changed
  int64_t rest_kb;  // the tables its last turn left it
  bool told;        // at the last look
};
// A look at process `host`, which has used `ticks` by now and has `kb` of page tables. Returns
// whether it may be told.
inline bool tables_due(TablesSeen* s, int32_t host, uint64_t ticks, int64_t kb) {
  if (s->host != host) *s = {host, ticks, 0, 0, false};
  else if (s->ticks != ticks) s->ticks = ticks, s->idle_looks = 0;
  else ++s->idle_looks;
  // What its turn left it is what it has at the look after: what it maps when it works again, even
  // within the minute, is to give back at its next rest.
  if (s->told) s->rest_kb = kb, s->told = false;
  return s->idle_looks >= kTablesIdleLooks && kb - s->rest_kb >= kTablesWorthKb;
}
inline void tables_told(TablesSeen* s) {
  s->told = true;
  s->idle_looks = 0;
}
// It had not looked by the next look, so it has had no turn: it is told again after its next rest.
inline void tables_not_taken(TablesSeen* s) { s->told = false; }

struct TablesClient {
  int32_t pid;
  int seen;    // its TablesSeen
  int64_t kb;  // the tables above what its last turn left it
};
// Puts those to tell now to the front, the largest first, and returns how many they are.
inline int tables_choose(TablesClient* clients, int n) {
  std::sort(clients, clients + n, [](const TablesClient& a, const TablesClient& b) { return a.kb > b.kb; });
  return std::min(n, kTablesPerLook);
}

// The pieces of a mapping, `per_piece` pagemap entries each, that can be given back: those with a
// page mapped and none of the process's own (in memory or swapped out). Calls use(first, last) for
// each run [first, last) of them.
template <class Use>
void tables_runs(const uint64_t* entries, int pieces, int per_piece, Use use) {
  int from = -1;
  for (int p = 0; p < pieces; ++p) {
    const uint64_t* const e = entries + p * per_piece;
    // Most pieces have no page at all: found in a pass with no way out, which is made of wide steps.
    uint64_t bits = 0;
    for (int i = 0; i < per_piece; ++i) bits |= e[i];
    const bool any = bits & (kPagePresent | kPageSwapped);
    bool own = false;
    for (int i = 0; any && i < per_piece && !own; ++i) own = (e[i] & kPageSwapped) || own_in_memory(e[i]);
    if (any && !own) {
      if (from < 0) from = p;
      continue;
    }
    if (from >= 0) use(from, p);
    from = -1;
  }
  if (from >= 0) use(from, pieces);
}

// A line of /proc/self/maps that is a private mapping of a file which cannot be written: what
// remap_ro_cache can map again.
struct TablesMapping {
  uint64_t lo, hi, offset;
  bool exec;
  const char* path;  // in the line
};

inline bool parse_tables_mapping(char* line, TablesMapping* out) {
  char flags[5];
  int at = 0;
  if (sscanf(line, "%" SCNx64 "-%" SCNx64 " %4s %" SCNx64 " %*x:%*x %*u %n", &out->lo, &out->hi, flags, &out->offset,
             &at) != 4 || !at || line[at] != '/')
    return false;
  if (strlen(flags) != 4 || flags[0] != 'r' || flags[1] != '-' || flags[3] != 'p') return false;
  out->exec = flags[2] == 'x';
  line[strcspn(line, "\n")] = 0;
  out->path = line + at;
  return true;
}

// The files of the shared cache, each kept open as the loader mapped it: a piece mapped again from
// that very descriptor is the same file for certain, and the host joins it with the mapping around
// it, which it does not for a file opened again. The descriptors are the kernel's own, out of the
// guest's sight; a forked process has its parent's.
struct TablesCacheFile {
  std::string path;  // the host's, as /proc/self/maps names it
  int fd;
};
inline std::vector<TablesCacheFile> g_tables_cache_files;
// The loader's: as it maps a file of the cache, and before it maps the cache anew.
inline void tables_cache_file(const char* host_path, int fd) {
  char whole[PATH_MAX];
  const int kept = realpath(host_path, whole) ? fcntl(fd, F_DUPFD_CLOEXEC, fileport::kPrivate) : -1;
  if (kept >= 0) g_tables_cache_files.push_back({whole, kept});
}
inline void tables_cache_files_reset() {
  for (const TablesCacheFile& f : g_tables_cache_files) close(f.fd);
  g_tables_cache_files.clear();
}
inline int tables_cache_fd(const char* path) {
  for (const TablesCacheFile& f : g_tables_cache_files)
    if (f.path == path) return f.fd;
  return -1;
}

// Gives back what it can of this process's mappings in [lo, hi) and returns 0 or the host's errno;
// *pieces is how many 2 MiB pieces it mapped again.
inline int tables_give_back(uint64_t lo, uint64_t hi, uint64_t* pieces) {
  const uint64_t page = static_cast<uint64_t>(sysconf(_SC_PAGESIZE)), kPiece = kTablesPiece;
  const int kRun = kTablesRun, per_piece = static_cast<int>(kPiece / page);
  const size_t bytes = static_cast<size_t>(kRun) * per_piece * sizeof(uint64_t);
  *pieces = 0;
  if (lo >= hi) return 0;
  const int pagemap = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
  if (pagemap < 0) return errno;
  // Memory of its own for the entries, given back at the end: on this thread's stack or among the
  // process's data it would stay with every process for good.
  void* const mem = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  FILE* const maps = mem != MAP_FAILED ? fopen("/proc/self/maps", "re") : nullptr;
  int error = maps ? 0 : errno;
  auto* const entries = static_cast<uint64_t*>(mem);
  char line[1024];
  TablesMapping m;
  while (!error && fgets(line, sizeof line, maps)) {
    if (!parse_tables_mapping(line, &m) || m.hi <= lo || m.lo >= hi) continue;
    const uint64_t from = (std::max(m.lo, lo) + kPiece - 1) & ~(kPiece - 1), to = std::min(m.hi, hi) & ~(kPiece - 1);
    if (from >= to) continue;
    // A file the loader mapped, under the name it has now: one deleted since has another here
    // ("... (deleted)"), and so has the memory that stands for patched code.
    const int fd = tables_cache_fd(m.path);
    if (fd < 0) continue;
    const int prot = PROT_READ | (m.exec ? PROT_EXEC : 0);
    for (uint64_t at = from; at < to && !error; at += kRun * kPiece) {
      const int n = static_cast<int>(std::min<uint64_t>(kRun, (to - at) / kPiece));
      const ssize_t want = static_cast<ssize_t>(n) * per_piece * static_cast<ssize_t>(sizeof(uint64_t));
      if (pread(pagemap, entries, static_cast<size_t>(want), static_cast<off_t>(at / page * sizeof(uint64_t))) != want) continue;
      tables_runs(entries, n, per_piece, [&](int first, int last) {
        const uint64_t a = at + first * kPiece, b = at + last * kPiece;
        if (error) return;
        if (vm::remap_ro_cache(a, b, prot, fd, m.offset + (a - m.lo))) {
          *pieces += static_cast<uint64_t>(last - first);
          return;
        }
        error = errno;  // 0: one of them changed since, or no part of the cache
        if (error || last - first == 1) return;
        for (uint64_t one = a; one < b; one += kPiece)
          if (vm::remap_ro_cache(one, one + kPiece, prot, fd, m.offset + (one - m.lo))) ++*pieces;
          else if (errno) error = errno;
      });
    }
  }
  if (maps) fclose(maps);
  if (mem != MAP_FAILED) munmap(mem, bytes);
  close(pagemap);
  return error;
}

struct TablesShared {
  std::atomic<int32_t> told[kTablesPerLook];  // guest pids; whoever finds its own takes it out
  std::atomic<uint32_t> turns;                // how often one has done it
  std::atomic<uint64_t> kb;                   // the tables they gave back
  std::atomic<uint64_t> cpu_us;               // the processor time that took them
  std::atomic<int32_t> error;                 // the host's errno where one could not
};
inline TablesShared* g_tables = nullptr;  // not visionOS: none
// tables_own, set with it: the tests of kevent.cpp have not got the rest of this.
inline void (*g_tables_own)() = nullptr;

// In any process, when its process watcher wakes, with no lock held.
inline void tables_check(int32_t pid) {
  if (!g_tables) return;
  for (auto& t : g_tables->told) {
    int32_t mine = pid;
    if (t.load(std::memory_order_relaxed) == pid && t.compare_exchange_strong(mine, 0)) return g_tables_own();
  }
}

// In the first process: before it forks; and by the thread that writes down the memory, at each look.
void tables_init();
void tables_look();
}  // namespace idroid::vision
