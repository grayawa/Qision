// SPDX-License-Identifier: GPL-3.0-or-later

// Which idle workqueue threads end when (kernel/workqueue_idle.h): portable, no kernel needed.
#include "../../kernel/workqueue_idle.h"

#include <cstdio>
#include <cstdlib>

namespace {

using namespace idroid::threads;
constexpr int64_t kSec = 1'000'000'000;
constexpr int64_t kWindow = IdleThreads::kWindowNs;

#define CHECK(x)                                                        \
  do {                                                                  \
    if (!(x)) {                                                         \
      fprintf(stderr, "workqueue_idle: line %d: %s\n", __LINE__, #x);   \
      abort();                                                          \
    }                                                                   \
  } while (0)

void delays() {
  IdleThreads idle;
  idle.set_cpus(8);  // fls(8) + 1 = 5 threads wait the whole window
  for (unsigned n = 0; n <= 5; ++n) CHECK(idle.delay(n) == kWindow);
  CHECK(idle.delay(6) == kWindow * 63 / 64);
  CHECK(idle.delay(5 + 32) == kWindow / 2);
  CHECK(idle.delay(5 + 63) == kWindow / 64);
  CHECK(idle.delay(5 + 64) == kWindow / 64);
  CHECK(idle.delay(500) == kWindow / 64);
  idle.set_cpus(1);
  CHECK(idle.delay(2) == kWindow && idle.delay(3) == kWindow * 63 / 64);
}

void one_stays() {
  IdleThreads idle;
  idle.set_cpus(8);
  IdleThread a;
  CHECK(idle.park(&a, 0) && a.idle && idle.count() == 1);
  CHECK(!idle.due(100 * kSec));  // the last idle thread is kept
  CHECK(idle.look_at(100 * kSec) == 0);
  CHECK(idle.take() == &a && !a.idle && idle.empty());
}

void oldest_first_one_at_a_time() {
  IdleThreads idle;
  idle.set_cpus(8);
  IdleThread t[4];
  for (int i = 0; i < 4; ++i) CHECK(idle.park(&t[i], i * kSec));
  CHECK(!idle.due(kWindow));  // not yet: longer than the window
  CHECK(idle.look_at(4 * kSec) == kWindow + 1);
  CHECK(idle.due(kWindow + 1) == &t[0] && !t[0].idle && idle.ending() == 1 && idle.count() == 3);
  CHECK(!idle.due(60 * kSec));  // one at a time
  CHECK(idle.look_at(60 * kSec) == 60 * kSec + kWindow / 10);
  idle.ended();
  CHECK(idle.due(60 * kSec) == &t[1]);
  idle.ended();
  CHECK(idle.due(60 * kSec) == &t[2]);
  idle.ended();
  CHECK(!idle.due(60 * kSec) && idle.count() == 1);  // the newest stays
  CHECK(idle.take() == &t[3]);
}

void newest_is_taken() {
  IdleThreads idle;
  idle.set_cpus(8);
  IdleThread a, b, c;
  CHECK(idle.park(&a, 0) && idle.park(&b, 1) && idle.park(&c, 2));
  CHECK(idle.take() == &c && idle.take() == &b);
  CHECK(!idle.due(60 * kSec));  // one left
  CHECK(idle.park(&c, 3 * kSec));
  CHECK(idle.look_at(3 * kSec) == kWindow + 1);
  CHECK(idle.due(kWindow + 1) == &a);
  idle.ended();
  CHECK(idle.take() == &c && idle.empty() && idle.count() == 0);
}

void parking_thread_ends_for_an_overdue_one() {
  IdleThreads idle;
  idle.set_cpus(8);
  IdleThread a, b, c;
  CHECK(idle.park(&a, 0));
  // `a` is long overdue: the thread that parks now ends in its place, and `a` counts as new.
  CHECK(!idle.park(&b, 60 * kSec) && !b.idle);
  CHECK(idle.ending() == 1 && idle.count() == 1 && a.idle_since == 60 * kSec);
  // While that one is ending, the next to park stays.
  CHECK(idle.park(&c, 120 * kSec) && idle.count() == 2);
  CHECK(!idle.due(200 * kSec));
  idle.ended();
  CHECK(idle.due(200 * kSec) == &a);
}

void no_more_than_the_most() {
  IdleThreads idle;
  idle.set_cpus(8);
  static IdleThread t[IdleThreads::kMost + 1];
  for (unsigned i = 0; i < IdleThreads::kMost; ++i) CHECK(idle.park(&t[i], 0));
  CHECK(!idle.park(&t[IdleThreads::kMost], 0) && idle.count() == IdleThreads::kMost);
  idle.reset();
  CHECK(idle.empty() && idle.count() == 0 && idle.ending() == 0);
}

}  // namespace

int main() {
  delays();
  one_stays();
  oldest_first_one_at_a_time();
  newest_is_taken();
  parking_thread_ends_for_an_overdue_one();
  no_more_than_the_most();
  puts("workqueue_idle: ok");
  return 0;
}
