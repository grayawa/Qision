// SPDX-License-Identifier: GPL-3.0-or-later

// --trace-waits (kernel/wait_trace.h): the count of a thread's waits against a model of a frame loop, which asks to
// sleep until its next frame's moment after some work and some waiting for others.
//   scripts/test-host.sh, or on any computer:
//   c++ -std=c++20 tests/host/waittracetest.cpp -o t && ./t
#include "../../kernel/wait_trace.h"

#include <cstdio>
#include <memory>

using namespace idroid::wait_trace;

static int g_failed = 0;
#define CHECK(c) \
  do { \
    if (!(c)) printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c), ++g_failed; \
  } while (0)

constexpr int64_t kMsTicks = 24000;
constexpr uint64_t kStart = 5000000000ull;  // a clock that has run for a while

// A loop with a frame every `period` ms: after each wake it works `ran` ms on a CPU and waits `blocked` ms for others,
// then asks to sleep until the next frame's moment. Returns the lines of `seconds`.
struct Model {
  Thread thread;
  uint64_t now = kStart, cpu_ns = 7000000, deadline = kStart;
  int lines = 0;
  Line last;
  void frames(int count, double period, double ran, double blocked) {
    for (int i = 0; i < count; ++i) {
      now += static_cast<uint64_t>((ran + blocked) * kMsTicks);
      cpu_ns += static_cast<uint64_t>(ran * 1e6);
      deadline += static_cast<uint64_t>(period * kMsTicks);
      Line l;
      if (thread.ask(now, deadline, cpu_ns, &l)) ++lines, last = l;
      if (deadline > now) now = deadline;  // it sleeps until the moment; a late one goes on at once
    }
  }
};

static bool near(int64_t us, double ms) { return us >= ms * 1000 - 2 && us <= ms * 1000 + 2; }

// A loop on every tick of 90 a second with time to spare: a line a second, each time as the model has it.
static void a_loop_with_time_to_spare() {
  auto m = std::make_unique<Model>();
  m->frames(200, 1000.0 / 90, 3.0, 2.0);
  CHECK(m->lines == 2);
  CHECK(m->last.asks >= 90 && m->last.asks <= 91);
  CHECK(m->last.measured == m->last.asks && m->last.late == 0);
  CHECK(m->last.us >= 1000000 && m->last.us < 1012000);
  CHECK(near(m->last.left.middle, 1000.0 / 90 - 5.0));
  CHECK(near(m->last.apart.least, 1000.0 / 90) && near(m->last.apart.most, 1000.0 / 90));
  CHECK(near(m->last.busy.middle, 5.0) && near(m->last.ran.middle, 3.0));
}

// The same loop on every second tick: the pace shows in `apart`, and what is left is a tick longer.
static void a_loop_on_every_second_tick() {
  auto m = std::make_unique<Model>();
  m->frames(100, 2000.0 / 90, 3.0, 2.0);
  CHECK(m->lines == 2);
  CHECK(m->last.asks == 45 || m->last.asks == 46);
  CHECK(near(m->last.apart.middle, 2000.0 / 90));
  CHECK(near(m->last.left.middle, 2000.0 / 90 - 5.0));
}

// A loop that has too much to do: every ask is late, nothing is left, and `busy` is its whole frame, since a wait
// that is late does not sleep.
static void a_loop_that_is_late() {
  auto m = std::make_unique<Model>();
  m->frames(120, 1000.0 / 90, 9.0, 4.0);
  CHECK(m->lines >= 1);
  CHECK(m->last.late == m->last.asks);
  CHECK(m->last.left.most == 0);
  CHECK(near(m->last.busy.middle, 13.0) && near(m->last.ran.middle, 9.0));
}

// One slow frame among many: it is the most of `busy` and the least of `left`, and the middle does not move.
static void one_slow_frame() {
  auto m = std::make_unique<Model>();
  m->frames(100, 1000.0 / 90, 3.0, 2.0);
  m->frames(1, 1000.0 / 90, 3.0, 7.5);
  m->frames(100, 1000.0 / 90, 3.0, 2.0);
  CHECK(m->lines == 2);
  CHECK(near(m->last.busy.most, 10.5) && near(m->last.busy.middle, 5.0));
  CHECK(near(m->last.left.least, 1000.0 / 90 - 10.5));
  CHECK(m->last.late == 0);
}

// A thread that asks now and then is not a frame loop and gives no line; nor does a loop's first second after a
// long rest count the rest as a frame of its last line.
static void a_thread_that_asks_seldom() {
  auto m = std::make_unique<Model>();
  m->frames(30, 250.0, 1.0, 0.0);
  CHECK(m->lines == 0);
  m->frames(200, 1000.0 / 90, 3.0, 2.0);
  CHECK(m->lines == 2);
  CHECK(near(m->last.apart.most, 1000.0 / 90));
}

// More asks in a line than are measured: all are counted, the spans are of the first kMost.
static void more_asks_than_are_measured() {
  auto m = std::make_unique<Model>();
  m->frames(1500, 1.0, 0.2, 0.1);
  CHECK(m->lines == 1);
  CHECK(m->last.asks >= 999 && m->last.asks <= 1001);
  CHECK(m->last.measured == kMost);
  CHECK(near(m->last.apart.middle, 1.0) && near(m->last.busy.middle, 0.3));
}

// Times that do not fit (a moment far in the past or the future, a clock that began at 0) stay in their bounds.
static void times_out_of_range() {
  auto t = std::make_unique<Thread>();
  Line l;
  CHECK(!t->ask(100, 0, 0, &l));
  CHECK(!t->ask(200, UINT64_MAX, 5, &l));
  for (int i = 0; i < 20; ++i) CHECK(!t->ask(300 + i, 1ull << 62, 5, &l));
  CHECK(t->ask(300 + kLineTicks, 400 + kLineTicks, 9, &l));
  CHECK(l.asks == 22 && l.late == 1 && l.measured == 21);  // a moment that never comes is not late
  CHECK(l.left.least == INT32_MAX && l.left.most == INT32_MAX);
  CHECK(l.apart.least == -INT32_MAX && l.apart.most == INT32_MAX);
  CHECK(l.busy.least >= 0 && l.ran.most == 0);
}

int main() {
  a_loop_with_time_to_spare();
  a_loop_on_every_second_tick();
  a_loop_that_is_late();
  one_slow_frame();
  a_thread_that_asks_seldom();
  more_asks_than_are_measured();
  times_out_of_range();
  printf(g_failed ? "waittracetest: %d FAILED\n" : "waittracetest: ok\n", g_failed);
  return g_failed ? 1 : 0;
}
