// SPDX-License-Identifier: GPL-3.0-or-later

#include "vision_tables.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "identity.h"
#include "log.h"
#include "path.h"
#include "proc.h"
#include "shm.h"
#include "vision_early_swap.h"
#include "vision_memory.h"
#include "vm.h"

namespace idroid::vision {

namespace {

int64_t now_ns(clockid_t clock) {
  timespec t{};
  clock_gettime(clock, &t);
  return static_cast<int64_t>(t.tv_sec) * 1'000'000'000 + t.tv_nsec;
}

bool read_text(const char* file, char* out, size_t cap) {
  const int fd = open(file, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  size_t have = 0;
  for (ssize_t n; have < cap - 1 && (n = read(fd, out + have, cap - 1 - have)) > 0;) have += static_cast<size_t>(n);
  close(fd);
  out[have] = 0;
  return have > 0;
}

int64_t own_tables_kb() {
  char text[4096];
  MemoryUse use;
  return read_text("/proc/self/status", text, sizeof text) && memory_use(text, &use) ? use.tables : 0;
}

void tables_own() {
  const int64_t begun = now_ns(CLOCK_THREAD_CPUTIME_ID), before = own_tables_kb();
  const vm::Range span = vm::ro_cache_span();
  uint64_t pieces = 0;
  if (const int e = tables_give_back(span.lo, span.hi, &pieces)) g_tables->error.store(e);
  // What went is counted, not what was asked for.
  g_tables->kb.fetch_add(static_cast<uint64_t>(std::max<int64_t>(before - own_tables_kb(), 0)));
  g_tables->turns.fetch_add(1);
  g_tables->cpu_us.fetch_add(static_cast<uint64_t>((now_ns(CLOCK_THREAD_CPUTIME_ID) - begun) / 1000));
}

uint32_t g_looks, g_said_turns;  // the one thread's that looks

void say() {
  const uint32_t turns = g_tables->turns.load();
  if (turns == g_said_turns) return;
  g_said_turns = turns;
  const int e = g_tables->error.load();
  char trouble[80] = "";
  if (e) snprintf(trouble, sizeof trouble, "; some could not: %s", strerror(e));
  logf("ikernel: page tables: idle processes gave %llu MiB back so far, in %u turns and %llu ms of processor time%s",
       static_cast<unsigned long long>(g_tables->kb.load() / 1024), turns,
       static_cast<unsigned long long>(g_tables->cpu_us.load() / 1000), trouble);
}

}  // namespace

void tables_init() {
  if (!identity::vision()) return;
  g_tables_own = tables_own;
  g_tables = shm::make<TablesShared>();
}

void tables_look() {
  if (!g_tables) return;
  static proc::Info all[proc::kMaxProcs];  // (the one thread's that looks)
  static TablesSeen seen[proc::kMaxProcs];
  static TablesClient clients[proc::kMaxProcs];
  static TablesClient last[kTablesPerLook];  // those told at the last look
  static int last_n;
  for (int i = 0; i < last_n; ++i)
    if (g_tables->told[i].load() == last[i].pid) tables_not_taken(&seen[last[i].seen]);
  const int n = proc::procs_matching(1, 0, all, proc::kMaxProcs);
  int due = 0;
  for (int i = 0; i < n; ++i) {
    const int32_t host = all[i].exited ? 0 : proc::host_pid_of(all[i].pid);
    char file[40], text[4096], path[path::kMax];
    uint64_t ticks;
    MemoryUse use;
    if (host <= 0) continue;
    snprintf(file, sizeof file, "/proc/%d/stat", host);
    if (!read_text(file, text, sizeof text) || !early_swap_ticks(text, &ticks)) continue;
    snprintf(file, sizeof file, "/proc/%d/status", host);
    if (!read_text(file, text, sizeof text) || !memory_use(text, &use)) continue;
    // A place for this host process: its own, or one whose process is gone.
    int at = host % proc::kMaxProcs, place = -1;
    for (int k = 0; k < proc::kMaxProcs; ++k, at = (at + 1) % proc::kMaxProcs) {
      if (seen[at].host == host) { place = at; break; }
      if (!seen[at].host) { if (place < 0) place = at; break; }
    }
    if (place < 0) continue;  // more came and went than there are places
    if (!tables_due(&seen[place], host, ticks, use.tables)) continue;
    if (!proc::path_of(all[i].pid, path, sizeof path) || early_swap_spares(path)) continue;
    clients[due++] = {all[i].pid, place, use.tables - seen[place].rest_kb};
  }
  due = tables_choose(clients, due);
  int32_t pids[kTablesPerLook];
  for (int i = 0; i < kTablesPerLook; ++i) {
    g_tables->told[i].store(i < due ? clients[i].pid : 0);
    if (i >= due) continue;
    tables_told(&seen[clients[i].seen]);
    pids[i] = clients[i].pid;
    last[i] = clients[i];
  }
  last_n = due;
  proc::wake_watchers(pids, due);
  // After two minutes, and then every ten.
  if (++g_looks == 120'000 / kMemoryEveryMs || g_looks % (600'000 / kMemoryEveryMs) == 0) say();
}

}  // namespace idroid::vision
