// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of gpu-host's DisplayGate: state classification for link/compat/showing flags,
// pacing only while explicitly hidden, and immediate wake on showing or fallback.
//   scripts/test-host.sh
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <thread>

#include "../../gpu/host/display_gate.hpp"
#include "../../gpu/host/display_pictures.hpp"
#include "../../kernel/display_link.h"

namespace {

constexpr auto kLongWait = std::chrono::seconds(10);
constexpr int64_t kImmediateMs = 2000;

int failures;

void check(bool ok, const char* what) {
  printf("%s %s\n", ok ? "ok" : "FAIL", what);
  if (!ok) ++failures;
}

int64_t ms_since(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now() - start)
      .count();
}

void test_picture_retirement() {
  DisplayPictures cache;
  const DisplayPacket current = {kDisplayShowing, 1, 1, kDisplayVersion, kDisplayRetiresBuffers};
  const uint64_t id = 0x123400000011ULL;
  int sent = 0;
  uint64_t last = 0;
  auto send = [&](const DisplayPacket& p) {
    ++sent;
    last = (uint64_t(p.b) << 32) | p.a;
    check(p.magic == kDisplayRetire && !p.c && !p.d, "retire carries just a picture id");
    return true;
  };
  cache.showing({kDisplayShowing, 1, 1, kDisplayVersion, kDisplayTakesViews});
  cache.shown(id);
  cache.released(id, send);
  cache.handoff(send);
  check(!sent && cache.known(id), "no new packets to an old app");
  cache.retire(id, send);
  check(!sent && !cache.known(id), "reader removal forgets an old app's handle locally");
  cache.showing(current);
  cache.shown(id);
  cache.shown(id + 1);
  cache.released(id + 1, send);
  cache.handoff(send);
  check(sent == 1 && last == id + 1 && !cache.known(id + 1), "idle handle retires before the new pool");
  cache.retire(id, send);
  cache.handoff(send);
  check(sent == 1 && cache.known(id), "Leave and quick return preserve a picture still on show");
  cache.released(id, send);
  cache.retire(id, send);
  check(sent == 2 && last == id && !cache.known(id), "last release retires once, next use needs IDBF");
  cache.shown(id);
  cache.handoff(send);
  cache.disconnect();
  cache.released(id, send);
  check(sent == 2 && !cache.known(id), "disconnect clears a pending retirement");
  cache.showing(current);
  cache.shown(id);
  cache.released(id, send);
  check(cache.known(id) && sent == 2, "reconnected reader owns its new delivery");
  cache.retire(id, send);
  check(!cache.known(id) && sent == 3, "reader removal after the handoff retires a late image");
  for (int i = 0; i < kDisplayKnownBuffers; ++i) cache.shown(id + i);
  check(!cache.make_room(send) && sent == 3, "no eviction of a held picture");
  cache.released(id + 3, send);
  check(!cache.make_room([](const DisplayPacket&) { return false; }) && cache.known(id + 3),
        "a failed retirement keeps both caches in sync");
  check(cache.make_room(send) && last == id + 3 && !cache.known(id + 3),
        "explicitly retire the free slot before another handle");

  cache.disconnect();
  cache.showing(current);
  int forgotten = 0;
  auto count = [&](const DisplayPacket&) { ++forgotten; return true; };
  for (int mode = 0; mode < 20; ++mode) {
    const uint64_t pool = id + mode * 7;
    for (int i = 0; i < 7; ++i) {
      cache.shown(pool + i);
      if (i) cache.released(pool + i, count);
    }
    cache.handoff(count);
    cache.released(pool, count);
  }
  check(forgotten == 140, "ten round trips retire twenty pools, including their last pictures");
}

void test_classify_states() {
  using S = DisplayGate::State;
  check(DisplayGate::classify(/*linked=*/false, /*retired=*/false, /*showing=*/false,
                              /*hidden_by_app=*/false) == S::kFallback,
        "unconnected link classifies as fallback");
  check(DisplayGate::classify(/*linked=*/false, /*retired=*/false, /*showing=*/false,
                              /*hidden_by_app=*/true) == S::kFallback,
        "disconnected link classifies as fallback even if hidden flag was set");
  check(DisplayGate::classify(/*linked=*/true, /*retired=*/true, /*showing=*/false,
                              /*hidden_by_app=*/true) == S::kFallback,
        "retired link classifies as fallback");
  check(DisplayGate::classify(/*linked=*/true, /*retired=*/true, /*showing=*/true,
                              /*hidden_by_app=*/false) == S::kFallback,
        "retired link overrides showing as fallback");
  check(DisplayGate::classify(/*linked=*/true, /*retired=*/false, /*showing=*/false,
                              /*hidden_by_app=*/false) == S::kFallback,
        "connected incompatible or pre-handshake link classifies as fallback");
  check(DisplayGate::classify(/*linked=*/true, /*retired=*/false, /*showing=*/true,
                              /*hidden_by_app=*/false) == S::kShowing,
        "compatible visible surface classifies as showing");
  check(DisplayGate::classify(/*linked=*/true, /*retired=*/false, /*showing=*/false,
                              /*hidden_by_app=*/true) == S::kHidden,
        "compatible explicitly hidden surface classifies as hidden");

  // Foreground layer-creation failure (or older v1 APK with flags == 0) must stay on fallback.
  const bool layer_failed_hidden =
      DisplayGate::is_hidden_showing(/*compatible=*/true, /*showing=*/false, /*flags=*/0, kDisplayShowingHidden);
  check(!layer_failed_hidden &&
            DisplayGate::classify(/*linked=*/true, /*retired=*/false, /*showing=*/false, layer_failed_hidden) ==
                S::kFallback,
        "v1 packet without kDisplayShowingHidden stays on unpaced fallback");
  const bool explicit_hidden = DisplayGate::is_hidden_showing(/*compatible=*/true, /*showing=*/false,
                                                              kDisplayShowingHidden, kDisplayShowingHidden);
  check(explicit_hidden &&
            DisplayGate::classify(/*linked=*/true, /*retired=*/false, /*showing=*/false, explicit_hidden) == S::kHidden,
        "v1 packet with kDisplayShowingHidden classifies as hidden");
  check(!DisplayGate::is_hidden_showing(/*compatible=*/false, /*showing=*/false, kDisplayShowingHidden,
                                        kDisplayShowingHidden),
        "incompatible packet with hidden flag is ignored");
  check(!DisplayGate::is_hidden_showing(/*compatible=*/true, /*showing=*/true, kDisplayShowingHidden,
                                        kDisplayShowingHidden),
        "visible showing packet is never hidden");
}

void test_fallback_never_paces() {
  DisplayGate gate;
  check(!gate.showing(), "starts in fallback state");

  const auto init_start = std::chrono::steady_clock::now();
  check(!gate.wait_until_showing(kLongWait) && ms_since(init_start) < kImmediateMs,
        "initial fallback state returns false immediately without pacing");

  gate.set_state(DisplayGate::State::kShowing);
  check(gate.showing(), "set_state(kShowing) marks display showing");

  gate.set_state(DisplayGate::State::kFallback);
  check(!gate.showing(), "set_state(kFallback) clears showing");
  const auto fb_start = std::chrono::steady_clock::now();
  check(!gate.wait_until_showing(kLongWait) && ms_since(fb_start) < kImmediateMs,
        "fallback state after disconnect or incompatible packet does not pace");
}

void test_hidden_wait_sleeps_cadence() {
  DisplayGate gate;
  gate.set_state(DisplayGate::State::kHidden);
  check(!gate.showing(), "set_state(kHidden) clears showing");

  const auto zero_start = std::chrono::steady_clock::now();
  check(!gate.wait_until_showing(std::chrono::milliseconds(0)) &&
            ms_since(zero_start) < kImmediateMs,
        "zero timeout returns false immediately while hidden");

  const auto start = std::chrono::steady_clock::now();
  const bool showed = gate.wait_until_showing(std::chrono::milliseconds(150));
  const int64_t elapsed = ms_since(start);
  check(!showed && elapsed >= 120,
        "hidden wait sleeps for the requested interval while explicitly hidden");
}

void test_showing_wakes_immediately() {
  DisplayGate gate;
  gate.set_state(DisplayGate::State::kHidden);
  std::atomic<bool> entered{false};
  std::atomic<bool> showed{false};
  std::chrono::steady_clock::time_point woke_at{};

  std::thread waiter([&] {
    entered.store(true, std::memory_order_release);
    showed.store(gate.wait_until_showing(kLongWait), std::memory_order_release);
    woke_at = std::chrono::steady_clock::now();
  });

  while (!entered.load(std::memory_order_acquire))
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  std::this_thread::sleep_for(std::chrono::milliseconds(20));

  const auto signal_at = std::chrono::steady_clock::now();
  gate.set_state(DisplayGate::State::kShowing);
  waiter.join();

  const int64_t wake_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(woke_at - signal_at).count();
  check(showed.load(std::memory_order_acquire) && gate.showing() &&
            wake_ms >= 0 && wake_ms < kImmediateMs,
        "set_state(kShowing) wakes hidden waiter immediately");

  const auto fast_start = std::chrono::steady_clock::now();
  check(gate.wait_until_showing(kLongWait) && ms_since(fast_start) < kImmediateMs,
        "already-showing wait returns true immediately");

  // Returning to explicitly hidden resumes pacing on subsequent waits.
  gate.set_state(DisplayGate::State::kHidden);
  check(!gate.showing(), "set_state(kHidden) marks display hidden again");
  const auto rehide_start = std::chrono::steady_clock::now();
  const bool rehid_showed = gate.wait_until_showing(std::chrono::milliseconds(100));
  check(!rehid_showed && ms_since(rehide_start) >= 80,
        "wait after returning to hidden sleeps again");
}

void test_fallback_wakes_hidden_waiter_immediately() {
  DisplayGate gate;
  gate.set_state(DisplayGate::State::kHidden);
  std::atomic<bool> entered{false};
  std::atomic<bool> showed{true};
  std::chrono::steady_clock::time_point woke_at{};

  std::thread waiter([&] {
    entered.store(true, std::memory_order_release);
    showed.store(gate.wait_until_showing(kLongWait), std::memory_order_release);
    woke_at = std::chrono::steady_clock::now();
  });

  while (!entered.load(std::memory_order_acquire))
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  std::this_thread::sleep_for(std::chrono::milliseconds(20));

  const auto fb_at = std::chrono::steady_clock::now();
  gate.set_state(DisplayGate::State::kFallback);
  waiter.join();

  const int64_t wake_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(woke_at - fb_at).count();
  check(!showed.load(std::memory_order_acquire) && !gate.showing() &&
            wake_ms >= 0 && wake_ms < kImmediateMs,
        "set_state(kFallback) wakes hidden waiter immediately with false");

  const auto after_fb = std::chrono::steady_clock::now();
  check(!gate.wait_until_showing(kLongWait) && ms_since(after_fb) < kImmediateMs,
        "fallback state after wake never paces future waits");

  // Fallback is recoverable when a compatible app reconnects.
  gate.set_state(DisplayGate::State::kShowing);
  check(gate.showing(), "compatible app reconnect after fallback restores showing");
}

}  // namespace

int main() {
  test_picture_retirement();
  test_classify_states();
  test_fallback_never_paces();
  test_hidden_wait_sleeps_cadence();
  test_showing_wakes_immediately();
  test_fallback_wakes_hidden_waiter_immediately();
  if (failures) {
    fprintf(stderr, "%d failed\n", failures);
    return 1;
  }
  printf("all passed\n");
  return 0;
}
