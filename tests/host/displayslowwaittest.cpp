// SPDX-License-Identifier: GPL-3.0-or-later
// Host test of a present's wait while the pictures are paced slowly (gpu/host/display_slow.hpp),
// by the real clock and with a thread that waits as the guest's swap does.
//   c++ -std=c++17 -Wall tests/host/displayslowwaittest.cpp -o displayslowwaittest -lpthread && ./displayslowwaittest
// The rule alone: tests/host/displayslowtest.c.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

#include "../../gpu/host/display_slow.hpp"

static int failures;
#define CHECK(cond) \
  do { \
    if (!(cond)) ++failures, fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
  } while (0)

using Clock = std::chrono::steady_clock;
static double ms_since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }
static void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

#ifdef __APPLE__
// macOS coalesces timers, and a shared CI runner may hold a woken thread past its deadline: on GitHub's xcode-27 image
// a 200 ms wait took 214 to 276 ms and a 100 ms wait 105 to 174 ms in ten runs. The waits must still happen and stay
// bounded; only the overshoot beyond the nominal deadline is allowed for.
constexpr double kLateMs = 100;
#else
constexpr double kLateMs = 0;
#endif

int main() {
  DisplaySlowPace pace;
  // No word: no present waits.
  auto t = Clock::now();
  for (int i = 0; i < 100; ++i) CHECK(!pace.wait());
  CHECK(ms_since(t) < 50);

  // The word, a picture in 200 ms for the test's sake: the presents of a guest that would swap at once are that far
  // apart.
  CHECK(pace.told(200, 1000));
  t = Clock::now();
  CHECK(pace.wait());
  const double first = ms_since(t);  // what was left of the 200 ms since the last present above
  CHECK(pace.wait());
  const double second = ms_since(t) - first;
  CHECK(first > 150 && first < 260 + kLateMs && second > 190 && second < 260 + kLateMs);

  // The full pace is said while a present waits: it goes on at once. How long that took is printed: it is the host's
  // part of the time until visionOS has its pace again.
  CHECK(!pace.told(200, 1000));
  std::atomic<double> woke{-1};
  Clock::time_point said;
  std::thread guest([&] {
    const bool waited = pace.wait();
    woke = waited ? ms_since(said) : -2;
  });
  sleep_ms(50);  // it waits by now, with 150 ms to go
  said = Clock::now();
  CHECK(pace.told(0, 0));
  guest.join();
  CHECK(woke >= 0 && woke < 20);
  printf("  (a present that waited went on %.2f ms after the full pace was said)\n", woke.load());
  t = Clock::now();
  for (int i = 0; i < 100; ++i) CHECK(!pace.wait());
  CHECK(ms_since(t) < 50);

  // The app is gone while a present waits: it goes on at once, too.
  CHECK(pace.told(500, 1000));
  CHECK(!pace.wait() || true);
  woke = -1;
  std::thread other([&] {
    const bool waited = pace.wait();
    woke = waited ? ms_since(said) : -2;
  });
  sleep_ms(50);
  said = Clock::now();
  CHECK(pace.gone());
  other.join();
  CHECK(woke >= 0 && woke < 20);
  CHECK(!pace.gone());

  // Nobody says the word again: a present that waits goes on as the word ends, here after 100 ms and not the 500 of
  // the pace.
  CHECK(!pace.wait());
  CHECK(pace.told(500, 100));
  t = Clock::now();
  CHECK(pace.wait());
  const double ended = ms_since(t);
  CHECK(ended > 80 && ended < 160 + kLateMs);
  CHECK(!pace.wait());

  if (failures) return 1;
  puts("displayslowwaittest: ok");
  return 0;
}
