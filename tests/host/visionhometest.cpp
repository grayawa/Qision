// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of when Home is pressed for a visionOS that shows nothing (kernel/vision_home.h).
//   scripts/test-host.sh
#include <cstdio>
#include <cstring>

#include "../../kernel/vision_home.h"

namespace {

using namespace idroid::vision;

int failures;

void check(bool ok, const char* what) {
  printf("%s %s\n", ok ? "ok" : "FAIL", what);
  if (!ok) ++failures;
}

constexpr uint64_t kStart = 5'000'000, kS = 1000;
constexpr uint64_t at(uint64_t s) { return kStart + s * kS; }

}  // namespace

int main() {
  constexpr auto kWait = HomeStep::kWait, kPress = HomeStep::kPress, kShown = HomeStep::kShown,
                 kGiveUp = HomeStep::kGiveUp;
  // now, start, work, making, press, {presses with it open, with nothing open}, open, picture
  constexpr bool kOpen = true, kShut = false;
  check(home_step(at(30), kStart, at(29), 0, 0, {}, kOpen, true) == kShown, "a picture ends it");
  check(home_step(at(500), kStart, at(20), 0, at(100), {1, 0}, kOpen, true) == kShown, "a picture is never pressed away");
  check(home_step(at(500), kStart, at(20), 0, at(100), {0, 1}, kShut, true) == kShown, "nor where nothing seems open");
  // RealityLauncher runs: the Home View is open, and a press closes it.
  check(home_step(at(59), kStart, at(20), 0, 0, {}, kOpen, false) == kWait, "open: not in the first minute");
  check(home_step(at(60), kStart, at(20), 0, 0, {}, kOpen, false) == kPress, "then, when the work ended long ago");
  check(home_step(at(300), kStart, 0, 0, 0, {}, kOpen, false) == kWait, "not without a single GPU object");
  check(home_step(at(100), kStart, at(81), 0, 0, {}, kOpen, false) == kWait, "not 19 s after the last one");
  check(home_step(at(101), kStart, at(81), 0, 0, {}, kOpen, false) == kPress, "20 s after it");
  check(home_step(at(300), kStart, at(81), 1, 0, {}, kOpen, false) == kWait, "not while one is being made, however long");
  check(home_step(at(130), kStart, at(71), 0, at(101), {1, 0}, kOpen, false) == kWait, "a press gets 30 s");
  check(home_step(at(131), kStart, at(71), 0, at(101), {1, 0}, kOpen, false) == kPress, "and then the second one");
  check(home_step(at(189), kStart, at(160), 0, at(101), {1, 0}, kOpen, false) == kWait, "more while its pipelines are made");
  check(home_step(at(190), kStart, at(160), 0, at(101), {1, 0}, kOpen, false) == kPress, "30 s after the last of those");
  check(home_step(at(120), kStart, at(20), 0, at(100), {}, kOpen, false) == kWait, "the user's press or pinch gets them too");
  check(home_step(at(300), kStart, at(160), 0, at(205), {2, 0}, kOpen, false) == kGiveUp, "never a third");
  // It does not run: nothing is open, and a press can only open it.
  check(home_step(at(39), kStart, at(20), 0, 0, {}, kShut, false) == kWait, "shut: not in the first 40 s");
  check(home_step(at(40), kStart, at(20), 0, 0, {}, kShut, false) == kPress, "then, when the work ended 10 s ago");
  check(home_step(at(300), kStart, 0, 0, 0, {}, kShut, false) == kWait, "not without a single GPU object");
  check(home_step(at(57), kStart, at(48), 0, 0, {}, kShut, false) == kWait, "not 9 s after the last one");
  check(home_step(at(58), kStart, at(48), 0, 0, {}, kShut, false) == kPress, "10 s after it");
  check(home_step(at(300), kStart, at(48), 1, 0, {}, kShut, false) == kWait, "not while one is being made");
  check(home_step(at(67), kStart, at(48), 0, at(58), {0, 1}, kShut, false) == kWait, "a press gets 10 s to bring RealityLauncher");
  check(home_step(at(68), kStart, at(48), 0, at(58), {0, 1}, kShut, false) == kPress, "and then the second one");
  check(home_step(at(97), kStart, at(48), 0, at(68), {0, 2}, kShut, false) == kWait, "the later ones are 30 s apart");
  check(home_step(at(98), kStart, at(48), 0, at(68), {0, 2}, kShut, false) == kPress, "for a SurfBoard that is not up yet");
  check(home_step(at(188), kStart, at(48), 0, at(158), {0, 5}, kShut, false) == kGiveUp, "never a sixth");
  // A press that opened it is not undone early, and does not count as one that closed it.
  check(home_step(at(68), kStart, at(60), 0, at(58), {0, 1}, kOpen, false) == kWait, "what a press opened gets its time");
  check(home_step(at(90), kStart, at(60), 0, at(58), {0, 1}, kOpen, false) == kPress, "30 s after its last pipeline");
  check(home_step(at(121), kStart, at(60), 0, at(90), {1, 1}, kOpen, false) == kPress, "and is opened again");
  {
    HomeWork idle(false);
    check(g_home_work.load() == 0 && g_home_making.load() == 0, "a call that makes nothing is no work");
  }
  { HomeWork work(true); check(g_home_work.load() != 0 && g_home_making.load() == 1, "a call that makes something is, from its begin"); g_home_work = 0; }
  check(g_home_work.load() != 0 && g_home_making.load() == 0, "and at its end");
  home_used();
  check(g_home_press.load() != 0, "what the user does is noted");
  char text[200];
  home_state_text({-1, 41, 1840, 3100}, text, sizeof text);
  check(!strcmp(text, "no RealityLauncher, Siri for 41 s, 1840 MiB of memory available, 3100 swapped out"),
        "what is there at a press is named");
  printf(failures ? "%d failed\n" : "all passed\n", failures);
  return failures != 0;
}
