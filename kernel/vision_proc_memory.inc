// SPDX-License-Identifier: GPL-3.0-or-later
//
// Pision's part of proc.cpp for memory that runs low: which processes are told of it (memory_notes.h), and
// the looks at it between iDroid's whole ones. proc.cpp includes this file once, inside namespace
// idroid::proc and before shed_under_pressure. It is not compiled by itself: it uses proc.cpp's own table
// (g, Proc, Wakes), which no header gives out.

void ask_memory_notes(uint32_t notes) {
  if (!g) return;
  shm::Hold h(g->lock);
  self().memory_asked = notes;
  if (!notes) self().memory_told = 0;  // whoever asks next has heard nothing
}

MemoryNote memory_note() {
  if (!g) return {};
  shm::Hold h(g->lock);
  return self().memory_note;
}

void take_memory_note(uint32_t count) {
  shm::Hold h(g->lock);
  self().memory_taken = count;
}

uint32_t memory_level() { return g ? g->memory_level.load() : memory_notes::kNormal; }

void force_memory_level(uint32_t level) {
  if (g) g->memory_forced.store(level);
}

namespace {

// A process's own memory, in memory and swapped out: what it could give back.
int64_t own_memory_kb(int32_t host_pid) {
  char file[40], line[128];
  snprintf(file, sizeof file, "/proc/%d/status", host_pid);
  FILE* f = fopen(file, "re");
  if (!f) return 0;
  int64_t sum = 0;
  long kb;
  while (fgets(line, sizeof line, f))
    if (sscanf(line, "RssAnon: %ld", &kb) == 1 || sscanf(line, "VmSwap: %ld", &kb) == 1) sum += kb;
  fclose(f);
  return sum;
}

// Pision: the level as it is this moment, for volatile surfaces, and the one that has stood, for the programs.
// One thread's (reap_children of pid 1), as is whether processes were being shed at the last whole look.
memory_notes::State g_memory_now, g_memory_told{memory_notes::kStandsNs};
bool g_memory_shedding;

// Tells the guest's processes how short memory is, as XNU does (memory_notes.h has the rules).
// Called once a second, with the sample just taken.
void tell_of_memory(long pct, bool shedding, int64_t now_ns) {
  memory_notes::State& state = g_memory_told;
  static memory_notes::Client clients[kMaxProcs];
  static int told;
  const uint32_t forced = g->memory_forced.load(), before = state.level();
  const uint32_t level =
      forced ? state.force(forced) : state.sample(pct, shedding, memory_notes::kLevels, now_ns);
  g_memory_shedding = shedding;
  if (forced) g_memory_now.force(forced);
  else g_memory_now.sample(pct, shedding, memory_notes::kLevels, now_ns);
  if (level != before) {
    g->memory_level.store(level);
    told = 0;
    logf("ikernel: memory: %s (%ld%% available%s)",
         level == memory_notes::kNormal ? "normal again" : level == memory_notes::kWarn ? "warning" : "critical", pct,
         forced ? ", by hand" : "");
  }
  bool again;
  if (!memory_notes::g_enabled) {
    if (forced == memory_notes::kNormal) g->memory_forced.store(0);
    return;
  }
  if (!state.may_tell(now_ns, &again)) return;
  int32_t host[kMaxProcs];
  int n = 0;
  {
    shm::Hold h(g->lock);
    for (auto& p : g->procs) {
      if (again) p.memory_told &= ~level;
      // Who does not want to hear of the end starts afresh with it, too.
      if (level == memory_notes::kNormal && !(p.memory_asked & level)) p.memory_told = 0;
      if (!p.used || p.exited || p.host_pid <= 0 || !memory_notes::wants(p.memory_asked, p.memory_told, level)) continue;
      const int slot = static_cast<int>(&p - g->procs);
      host[slot] = p.host_pid;
      clients[n++] = {slot, p.memory_asked, p.memory_told, 0};
    }
  }
  for (int i = 0; i < n; ++i) clients[i].kb = own_memory_kb(host[clients[i].slot]);
  n = memory_notes::choose(clients, n, level);
  if (n == 0) {
    if (told) {
      int taken = 0;
      {
        shm::Hold h(g->lock);
        for (const auto& p : g->procs)
          taken += p.used && !p.exited && p.memory_note.note == level && p.memory_taken == p.memory_note.count;
      }
      logf("ikernel: memory: %d processes were told, %d have taken it", told, taken);
    }
    told = 0;
    if (forced == memory_notes::kNormal) g->memory_forced.store(0);
    state.all_told(now_ns);
    return;
  }
  n = std::min(n, level == memory_notes::kCritical ? memory_notes::kPerTickCritical : memory_notes::kPerTick);
  Wakes w;
  {
    shm::Hold h(g->lock);
    for (int i = 0; i < n; ++i) {
      Proc& p = g->procs[clients[i].slot];
      if (!p.used || p.exited || p.host_pid != host[clients[i].slot]) continue;  // gone meanwhile
      p.memory_told = level == memory_notes::kNormal ? 0 : p.memory_told | level;
      p.memory_note = {p.memory_note.count + 1, level};
      w.add(p);
      ++told;
    }
    w.bump();
  }
  w.send();
}

void shed_under_pressure(bool at_once);  // proc.cpp's, just after this file

// Pision: the look between two whole ones while memory runs low (memory_notes.h). It reads the first
// lines of one file, takes volatile memory while a level stands, and calls for a whole look only when
// a worse level is due, so a level still ends as slowly as before.
void look_quickly() {
  char text[256];
  const int fd = open("/proc/meminfo", O_RDONLY | O_CLOEXEC);
  if (fd < 0) return;
  const ssize_t n = read(fd, text, sizeof text - 1);
  close(fd);
  if (n <= 0) return;
  text[n] = 0;
  const char *total = strstr(text, "MemTotal:"), *avail = strstr(text, "MemAvailable:");
  long total_kb = 0, avail_kb = -1;
  if (!total || !avail || sscanf(total, "MemTotal: %ld", &total_kb) != 1 || sscanf(avail, "MemAvailable: %ld", &avail_kb) != 1)
    return;
  const auto pressure = memory_pressure().sample(total_kb, avail_kb);
  if (pressure.incomplete || g->memory_forced.load()) return;
  const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                          std::chrono::steady_clock::now().time_since_epoch())
                          .count();
  const bool due = g_memory_now.look(pressure.level, g_memory_shedding, memory_notes::kLevels, now);
  if (g_memory_told.look(pressure.level, g_memory_shedding, memory_notes::kLevels, now) || due) return shed_under_pressure(true);
  // 1: nothing is missing, the level stands for another reason. That is the whole look's.
  if (const uint64_t need = memory_notes::missing(g_memory_now.level(), total_kb, avail_kb, memory_notes::kLevels); need > 1)
    iosurface::empty_volatile(need);
}

// reap_children's wait of pid 1 while memory runs low: in pieces of memory_notes::kQuickNs, with a quick
// look after each. Returns false where it is not due, and the caller waits as iDroid does. (References,
// and always inline: with them the compiler makes of it what it made of these lines in reap_children.)
[[gnu::always_inline]] inline bool waited_looking(std::atomic<uint32_t>* word, const uint32_t& seq, const bool& children,
                                                  const bool& exiting, int64_t whole_ns) {
  if (g_self == 0 && children && !exiting && memory_pressure().level < memory_notes::kQuickPct) {
    for (int64_t waited = 0; waited < whole_ns && word->load() == seq; waited += memory_notes::kQuickNs) {
      shm::wait(word, seq, memory_notes::kQuickNs);
      look_quickly();
    }
    return true;
  }
  return false;
}

}  // namespace
