// SPDX-License-Identifier: GPL-3.0-or-later

// kernel/vision_gaze_age.h: the age of the newest gaze over time, from made-up records. Runs on any computer
// (tests/host/test_gaze_age.py) and on the device (scripts/test-host.sh).
#include <cmath>
#include <cstdio>

#include "../../kernel/vision_gaze_age.h"

using idroid::vision_gaze_age::GazeAge;
using idroid::vision_gaze_age::name_of;

static int failed;
#define CHECK(what, ...) \
  do { \
    if (!(what)) { \
      ++failed; \
      printf("FAILED %s:%d: ", __FILE__, __LINE__); \
      printf(__VA_ARGS__); \
      printf("\n"); \
    } \
  } while (0)

static bool near(double a, double b, double by = 0.01) { return std::fabs(a - b) <= by; }
constexpr uint64_t kMs = 1000000;

int main() {
  // A name tells two gazes apart, and one from itself not.
  const float one[6] = {0, 0, 0, 0.1f, 0.2f, -0.97f}, other[6] = {0, 0, 0, 0.1f, 0.2f, -0.96f};
  CHECK(name_of(one, 6) == name_of(one, 6) && name_of(one, 6) != name_of(other, 6), "the names");

  {
    // A new gaze every 10 ms, each record 2 ms on its way: the newest is 2 ms old when it comes and 12 ms when
    // the next one does, 7 ms on average.
    GazeAge age;
    uint64_t now = 5000 * kMs;
    CHECK(!age.due(now), "due before anything came");
    for (int k = 0; k <= 100; ++k, now += 10 * kMs) age.arrived(now, now - 2 * kMs, 100 + k);
    now -= 10 * kMs;
    CHECK(age.due(now), "not due after a second");
    const GazeAge::Told t = age.take(now);
    CHECK(t.records == 101 && t.fresh == 101 && t.breaks == 0 && near(t.seconds, 1.0), "%u records, %u new, %u breaks in %.2f s", t.records,
          t.fresh, t.breaks, t.seconds);
    CHECK(near(t.link_ms, 2) && near(t.link_most_ms, 2), "the way: %.2f, at most %.2f", t.link_ms, t.link_most_ms);
    CHECK(near(t.age_ms, 7) && near(t.age_most_ms, 12), "the age: %.2f, at most %.2f", t.age_ms, t.age_most_ms);
    CHECK(!age.due(now + 500 * kMs) && age.due(now + 1000 * kMs), "the next line a second later");
  }
  {
    // The same records, but the tracker has a new gaze for every other one only: each gaze stays the newest for
    // 20 ms, so it is 2 to 22 ms old, 12 on average.
    GazeAge age;
    uint64_t now = 5000 * kMs;
    for (int k = 0; k <= 100; ++k, now += 10 * kMs) age.arrived(now, now - 2 * kMs, 100 + k / 2);
    const GazeAge::Told t = age.take(now - 10 * kMs);
    CHECK(t.records == 101 && t.fresh == 51, "%u records, %u new", t.records, t.fresh);
    CHECK(near(t.age_ms, 12) && near(t.age_most_ms, 22), "every other one new: %.2f, at most %.2f", t.age_ms, t.age_most_ms);
  }
  {
    // Half a second without a gaze (a blink, or the tracker lost the eyes) is a break and no age of 500 ms; and the
    // gaze after it is a new one though its bits are the same.
    GazeAge age;
    uint64_t now = 5000 * kMs;
    for (int k = 0; k < 30; ++k, now += 10 * kMs) age.arrived(now, now - 2 * kMs, 7);
    now += 500 * kMs;
    for (int k = 0; k < 30; ++k, now += 10 * kMs) age.arrived(now, now - 2 * kMs, 7);
    const GazeAge::Told t = age.take(now);
    CHECK(t.breaks == 1 && t.fresh == 2 && t.records == 60, "%u breaks, %u new, %u records", t.breaks, t.fresh, t.records);
    // The one gaze of each run grows old in it: 2 ms at first, 292 ms at its end.
    CHECK(near(t.age_most_ms, 292) && near(t.age_ms, 147), "a gaze that stays: %.2f, at most %.2f", t.age_ms, t.age_most_ms);
  }
  {
    // A record that does not say when it was made, or says a moment that is still to come, has no way to count; its
    // gaze is as old as its arrival.
    GazeAge age;
    uint64_t now = 5000 * kMs;
    for (int k = 0; k <= 10; ++k, now += 10 * kMs) age.arrived(now, k % 2 ? 0 : now + kMs, 100 + k);
    const GazeAge::Told t = age.take(now);
    CHECK(t.records == 11 && near(t.link_ms, 0) && near(t.link_most_ms, 0), "untold: %.2f", t.link_ms);
    CHECK(near(t.age_ms, 5) && near(t.age_most_ms, 10), "untold: the age %.2f, at most %.2f", t.age_ms, t.age_most_ms);
    // Nothing came since: a line of nothing.
    const GazeAge::Told none = age.take(now + 1000 * kMs);
    CHECK(none.records == 0 && none.age_ms == 0 && near(none.seconds, 1.0), "a line of nothing: %u records", none.records);
  }

  if (failed) return printf("visiongazeagetest: %d FAILED\n", failed), 1;
  printf("visiongazeagetest: all passed\n");
  return 0;
}
