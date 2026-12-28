// SPDX-License-Identifier: GPL-3.0-or-later

// Pision, SHORTCUT: presses Home for a visionOS that is up and shows nothing.
//
// visionOS opens its Home View by itself. When many pipelines have to be made meanwhile (a new
// install, an update of the app) it sometimes stays black (docs/vision/starting.md, "The
// Home View without a press"): SurfBoard drops its request for the Home View because Siri's scene is in the foreground just
// then (fwprep keeps Siri from being opened in advance, seedVisionAssistantPrefs), or what it
// opened is never drawn. One press on Home brings it in the first case; in the second that press
// closes it and the next one brings it.
//
// Whether RealityLauncher runs tells the two apart: it draws the Home View, and starts with the first
// request for it that is granted. Without it nothing is open, so a press can only open the Home View:
// it comes early, and again soon if it brought nothing. With it a press closes what is open, so that one
// waits until a slow start is certainly over, and the next press opens it again.
//
// Never with a picture there, for a press then closes the Home View: the last thing before a press is a
// look at what the screen shows at that moment. And not while the user does something: a pinch or a press
// of Home holds it off as its own press does.
//
// It runs in the compositor (backboardd): that is where the pipelines are asked for and where Home
// goes in, so nothing on Android's side has to be there for it, a window least of all. A
// compositor that is started again starts it again.
//
// It can go once SurfBoard's request is no longer dropped, or no start has pipelines to make.
#pragma once
#include <time.h>

#include <atomic>
#include <cstdint>
#include <cstdio>

namespace idroid::vision {

// The compositor has to be there this long: a slow start is not a black one.
inline constexpr uint64_t kHomeAfterStartMs = 60'000;
// No GPU object asked for or made in this long, and none being made: the slowest pipeline seen
// took 28 s.
inline constexpr uint64_t kHomeQuietMs = 20'000;
// The same after a press, which has the Home View's own pipelines made: a press too early undoes it.
inline constexpr uint64_t kHomeQuietAfterPressMs = 30'000;
inline constexpr int kHomeMostPresses = 2;

// The same while nothing is open. In 145 starts on the PICO with four or six CPUs RealityLauncher was there
// after 16 s at the median, and after 26 s at the latest but for three (docs/vision/starting.md).
inline constexpr uint64_t kHomeShutAfterStartMs = 40'000;
inline constexpr uint64_t kHomeShutQuietMs = 10'000;
// RealityLauncher runs a moment after a press that was taken. The later ones are for a first start,
// in which SurfBoard itself can take minutes to come up.
inline constexpr uint64_t kHomeShutAgainMs = 10'000, kHomeShutLaterMs = 30'000;
inline constexpr int kHomeShutSoon = 2, kHomeShutMostPresses = 5;

enum class HomeStep { kWait, kPress, kShown, kGiveUp };

// The net's own presses so far, by what was there at each: the Home View open and not drawn, or nothing.
struct HomePresses {
  int open = 0, shut = 0;
};

// What to do at `now`. All times are of one clock, in milliseconds; 0: never. `making`: GPU objects
// being made at this moment. `press`: the last press, the net's or the user's. `open`: RealityLauncher runs.
inline constexpr HomeStep home_step(uint64_t now, uint64_t start, uint64_t work, int making, uint64_t press,
                                    HomePresses presses, bool open, bool picture) {
  if (picture) return HomeStep::kShown;
  // Not one GPU object yet: nothing is there that could draw the Home View.
  if (!work || making > 0) return HomeStep::kWait;
  if (now < start + (open ? kHomeAfterStartMs : kHomeShutAfterStartMs)) return HomeStep::kWait;
  if (now < work + (open ? kHomeQuietMs : kHomeShutQuietMs)) return HomeStep::kWait;
  if (!open) {
    if (press && now < press + (presses.shut < kHomeShutSoon ? kHomeShutAgainMs : kHomeShutLaterMs))
      return HomeStep::kWait;
    return presses.shut < kHomeShutMostPresses ? HomeStep::kPress : HomeStep::kGiveUp;
  }
  if (press && now < (press > work ? press : work) + kHomeQuietAfterPressMs) return HomeStep::kWait;
  return presses.open < kHomeMostPresses ? HomeStep::kPress : HomeStep::kGiveUp;
}

inline uint64_t home_clock_ms() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return static_cast<uint64_t>(t.tv_sec) * 1000 + static_cast<uint64_t>(t.tv_nsec) / 1'000'000;
}

// This process's last GPU object, and the user's last press of Home or pinch (0: none).
inline std::atomic<uint64_t> g_home_work{0}, g_home_press{0};
// How many GPU objects are being made.
inline std::atomic<int> g_home_making{0};

// Around a call that makes GPU objects: work when it begins and when it ends, for a pipeline's
// call returns only when the pipeline is made.
class HomeWork {
 public:
  explicit HomeWork(bool on) : on_(on) { note(1); }
  ~HomeWork() { note(-1); }
  HomeWork(const HomeWork&) = delete;
  HomeWork& operator=(const HomeWork&) = delete;

 private:
  void note(int making) {
    if (!on_) return;
    g_home_work.store(home_clock_ms(), std::memory_order_relaxed);
    g_home_making.fetch_add(making, std::memory_order_relaxed);
  }
  const bool on_;
};

// The user pressed Home or pinched: what that brings gets its time too.
inline void home_used() { g_home_press.store(home_clock_ms(), std::memory_order_relaxed); }

// What is there at a press, for the log. Ages in seconds, -1: no such process. Memory in MiB as Android
// counts it, -1: not known.
struct HomeState {
  int64_t launcher, siri;  // RealityLauncher, which draws the Home View, and Siri, whose scene takes its place
  int64_t available, swapped;
};
inline void home_state_text(const HomeState& s, char* out, size_t cap) {
  auto process = [](const char* name, int64_t age, char (&to)[48]) {
    if (age < 0) snprintf(to, sizeof to, "no %s", name);
    else snprintf(to, sizeof to, "%s for %lld s", name, static_cast<long long>(age));
  };
  char launcher[48], siri[48];
  process("RealityLauncher", s.launcher, launcher);
  process("Siri", s.siri, siri);
  snprintf(out, cap, "%s, %s, %lld MiB of memory available, %lld swapped out", launcher, siri,
           static_cast<long long>(s.available), static_cast<long long>(s.swapped));
}

// In the first process, after shm::init.
void home_init();
// In the compositor, once: watches this start. `key` puts Home in, down or up; `look` says whether
// the screen shows a picture now (picture_now). Nothing on another system than visionOS.
void home_watch(void (*key)(bool down), bool (*look)());

// Whether this compositor's picture has been seen, and that it has: true the first time.
bool home_seen();
bool home_see();

}  // namespace idroid::vision
