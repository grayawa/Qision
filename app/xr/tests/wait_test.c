// SPDX-License-Identifier: GPL-3.0-or-later

// Checks until when an XR frame can take a picture, and the count of how long pictures stay (app/xr/jni/xr_wait.h):
//   cc -O1 -Wall -o /tmp/wait_test app/xr/tests/wait_test.c && /tmp/wait_test
#include <stdio.h>
#include <string.h>

#include "../jni/xr_wait.h"

static int failures;

#define CHECK(cond)                                              \
  do {                                                           \
    if (!(cond)) {                                               \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++failures;                                                \
    }                                                            \
  } while (0)

#define MS 1000000LL
#define PERIOD 11111111LL

// The rest of the frame needs its time.
static void work(void) {
  struct Xwait w = {0};
  int64_t now = 0;
  for (int i = 0; i < 100; ++i) xwait_begin(&w, now += PERIOD, PERIOD), xwait_worked(&w, MS);
  CHECK(xwait_latest(&w) == now + PERIOD - XWAIT_MARGIN - MS);
  xwait_worked(&w, 7 * MS);  // one long one
  for (int i = 0; i < kXwaitWork; ++i) {
    xwait_begin(&w, now += PERIOD, PERIOD);
    CHECK(xwait_latest(&w) == now + PERIOD - XWAIT_MARGIN - 7 * MS);
    xwait_worked(&w, 2 * MS);
  }
  xwait_begin(&w, now += PERIOD, PERIOD);
  CHECK(xwait_latest(&w) == now + PERIOD - XWAIT_MARGIN - 2 * MS);
  xwait_worked(&w, 30 * MS);
  xwait_begin(&w, now += PERIOD, PERIOD);
  CHECK(xwait_latest(&w) == now);  // no time at all, and not a moment before the frame
}

static struct Xstays s;
// Pictures `gap` apart, taken at the beginning of the XR frame after they came, and `blocked` XR frames later every tenth time.
static void stays(int64_t gap, int blocked, int pictures) {
  s = (struct Xstays){0};
  int64_t last = 0;
  for (int i = 1; i <= pictures; ++i) {
    const int64_t came = 1000000 * MS + i * gap;
    int64_t shown = (came / PERIOD + 1) * PERIOD;
    if (i % 10 == 0) shown += blocked * PERIOD;
    if (shown <= last) continue;  // overtaken
    xstays_shown(&s, came, shown, PERIOD);
    last = shown;
  }
}
static int sum(void) { return s.stayed[0] + s.stayed[1] + s.stayed[2] + s.stayed[3] + s.stayed[4]; }

static void rhythm(void) {
  stays(16666667, 0, 1000);
  CHECK(sum() == 999 && s.stayed[0] > 490 && s.stayed[1] > 490 && !s.stayed[2] && !s.odd);  // 60 on 90: 1, 2, 1, 2
  stays(PERIOD, 0, 1000);
  CHECK(s.stayed[0] == 999 && !s.odd);  // 90 on 90: one each
  stays(22222222, 0, 1000);
  CHECK(s.stayed[1] > 990 && !s.odd);  // and its half rate: two each
  stays(34 * MS, 0, 1000);
  CHECK(s.stayed[2] > 900 && s.stayed[3] > 10 && !s.odd);
  stays(100 * MS, 0, 100);
  CHECK(s.stayed[4] == 99 && !s.odd);
  stays(34 * MS, 2, 1000);
  CHECK(s.odd > 150);  // held up: one stays too long, and the one held up too short
  s = (struct Xstays){0};
  xstays_shown(&s, 5 * MS, 100 * MS, PERIOD);
  xstays_shown(&s, 5000 * MS, 5095 * MS, PERIOD);  // visionOS stood still: no rhythm
  CHECK(!sum() && !s.odd);
  xstays_shown(&s, 5016 * MS, 5095 * MS + 2 * PERIOD, 0);  // a runtime that says no period
  CHECK(!sum());
}

int main(void) {
  work();
  rhythm();
  if (failures) return fprintf(stderr, "wait_test: %d failed\n", failures), 1;
  puts("wait_test: ok");
  return 0;
}
