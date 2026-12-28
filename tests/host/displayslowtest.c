// SPDX-License-Identifier: GPL-3.0-or-later
// Host test of the pictures' slow pace as gpu-host keeps it (gpu/host/display_slow.h).
//   cc -std=gnu11 -Wall tests/host/displayslowtest.c -o displayslowtest && ./displayslowtest
// The app's side of the word: app/xr/tests/slow_test.c.
#include <stdio.h>

#include "../../gpu/host/display_slow.h"

static int failures;
#define CHECK(cond) \
  do { \
    if (!(cond)) ++failures, fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
  } while (0)

enum { kMs = 1000000 };
static struct DisplaySlow s;
static int64_t now;

// A guest that swaps `every` ms after its last swap returned, for `ms`; the app says its word every 250 ms where
// `word` is not 0. How many presents went on, and the longest that one waited.
static int64_t longest;
static int guest(int ms, int every, uint32_t word) {
  int passed = 0;
  int64_t next = now, said = now - 250 * kMs;
  for (const int64_t end = now + (int64_t)ms * kMs; now < end; now += kMs / 4) {
    if (word && now - said >= 250 * kMs) display_slow_told(&s, word, 1000, now), said = now;
    if (now < next) continue;
    static int64_t came;
    if (!came) came = now;
    if (display_slow_until(&s, now)) continue;  // it waits, and asks again
    if (now - came > longest) longest = now - came;
    came = 0;
    display_slow_passed(&s, now);
    ++passed;
    next = now + (int64_t)every * kMs;
  }
  return passed;
}

int main(void) {
  now = 5000LL * kMs;
  // No word: every present goes on at once.
  int n = guest(1000, 11, 0);
  CHECK(n >= 89 && n <= 91 && longest == 0);
  CHECK(!display_slow_on(&s, now));

  // The word, one picture in 500 ms: two a second, however fast the guest would be, and the first of them waits for
  // what is left of the 500 ms since the last present.
  CHECK(display_slow_told(&s, 500, 1000, now));
  CHECK(!display_slow_told(&s, 500, 1000, now));  // said again: no change, no line
  CHECK(display_slow_until(&s, now) > now + 480 * kMs && display_slow_until(&s, now) <= now + 500 * kMs);
  n = guest(10000, 11, 500);
  CHECK(n == 20 && longest > 480 * kMs && longest <= 500 * kMs);
  // A guest that is slower than that by itself is not held up.
  display_slow_told(&s, 500, 1000, now + 600 * kMs);
  now += 600 * kMs;
  longest = 0;
  n = guest(6000, 600, 500);
  CHECK(n == 10 && longest == 0);

  // The full pace is said: a present that waits goes on at once, and the next ones at the guest's pace.
  CHECK(!display_slow_told(&s, 500, 1000, now));  // it was the pace already
  display_slow_passed(&s, now);
  now += 100 * kMs;
  CHECK(display_slow_until(&s, now) == now + 400 * kMs);
  CHECK(display_slow_told(&s, 0, 0, now));
  CHECK(display_slow_until(&s, now) == 0);
  longest = 0;
  n = guest(1000, 11, 0);
  CHECK(n >= 89 && n <= 91 && longest == 0);

  // Nobody says the word again (the app's thread is gone): it ends by its own time, a second later, and a present
  // that waits then goes on.
  CHECK(display_slow_told(&s, 500, 1000, now));
  display_slow_passed(&s, now);
  CHECK(display_slow_until(&s, now + 900 * kMs) == 0);  // 500 ms after the last one
  display_slow_passed(&s, now + 900 * kMs);
  CHECK(display_slow_until(&s, now + 950 * kMs) == now + 1000 * kMs);  // not the 1400 ms of the pace: the word's end
  CHECK(display_slow_until(&s, now + 1000 * kMs) == 0 && !display_slow_on(&s, now + 1000 * kMs));
  now += 2000 * kMs;
  CHECK(!display_slow_told(&s, 0, 0, now));  // it was over already: no line

  // The app is gone: the full pace, and it says whether there was another.
  CHECK(display_slow_told(&s, 500, 1000, now));
  CHECK(display_slow_gone(&s, now) && !display_slow_on(&s, now) && display_slow_until(&s, now) == 0);
  CHECK(!display_slow_gone(&s, now));

  // No word makes the guest slower than a picture a second, or holds for longer than ten seconds.
  CHECK(display_slow_told(&s, 60000, 3600000, now));
  CHECK(s.period_ns == DISPLAY_SLOW_MOST_PERIOD_NS && s.until_ns == now + DISPLAY_SLOW_MOST_FOR_NS);
  // A period without a time to hold for is no word.
  CHECK(display_slow_told(&s, 500, 0, now) && !display_slow_on(&s, now));

  if (failures) return 1;
  puts("displayslowtest: ok");
  return 0;
}
