// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: --trace-waits PROGRAMS (wait_trace.h): the clock, the thread's own count and the line in the log.
#include "wait_trace.h"

#include <unistd.h>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <new>

#include "commpage.h"
#include "log.h"

namespace idroid::wait_trace {

const char* g_programs = nullptr;

namespace {

bool g_on = false;   // this process's program is among g_programs
char g_name[32];

void ms(char* out, size_t size, const Span& s) {
  snprintf(out, size, "%.2f %.2f %.2f", static_cast<double>(s.least) / 1000, static_cast<double>(s.middle) / 1000,
           static_cast<double>(s.most) / 1000);
}

}  // namespace

void exec(const char* path, bool listed) {
  g_on = listed;
  if (!g_on) return;
  const char* base = strrchr(path, '/');
  snprintf(g_name, sizeof g_name, "%s", base ? base + 1 : path);
}

void note(uint64_t deadline) {
  if (!g_on) return;
  // Made at a thread's first ask and kept for its life: threads that never wait for a moment pay nothing.
  static thread_local Thread* t = nullptr;
  if (!t && !(t = new (std::nothrow) Thread)) return;
  timespec cpu{};
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu);
  Line l;
  if (!t->ask(commpage::absolute_time(), deadline,
              static_cast<uint64_t>(cpu.tv_sec) * 1000000000ull + static_cast<uint64_t>(cpu.tv_nsec), &l))
    return;
  char left[48], apart[48], busy[48], ran[48];
  ms(left, sizeof left, l.left);
  ms(apart, sizeof apart, l.apart);
  ms(busy, sizeof busy, l.busy);
  ms(ran, sizeof ran, l.ran);
  logf("waits: %s thread %d: %d asks in %lld ms, %d late, %d measured; ms least middle most: left %s; apart %s; "
       "busy %s; ran %s",
       g_name, static_cast<int>(gettid()), l.asks, static_cast<long long>(l.us / 1000), l.late, l.measured, left, apart,
       busy, ran);
}

}  // namespace idroid::wait_trace
