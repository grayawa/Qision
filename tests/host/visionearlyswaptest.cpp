// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of the rules of the early swap (kernel/vision_early_swap.h).
//   scripts/test-host.sh
#include "../../kernel/vision_early_swap.h"

namespace {

using namespace idroid::vision;

int failures;

void check(bool ok, const char* what) {
  printf("%s %s\n", ok ? "ok" : "FAIL", what);
  if (!ok) ++failures;
}

constexpr int64_t kSecond = 1'000'000'000;

}  // namespace

int main() {
  {
    EarlySwapSeen s{};
    int64_t t = 100 * kSecond;
    check(!early_swap_due(&s, 7, 5, t), "a process just seen is not idle");
    check(!early_swap_due(&s, 7, 5, t + 2 * kSecond), "nor after 2 s");
    check(early_swap_due(&s, 7, 5, t + 3 * kSecond), "after 3 s without processor time it is");
    check(early_swap_due(&s, 7, 5, t + 4 * kSecond), "and stays so until it is told");
    early_swap_told(&s, t + 4 * kSecond, 4000);
    check(!early_swap_due(&s, 7, 5, t + 5 * kSecond), "while pending_rest, it is left alone");
    early_swap_finish_turn(&s, 1000, false);
    check(!early_swap_due(&s, 7, 6, t + 9 * kSecond), "one that works is not idle");
    check(early_swap_due(&s, 7, 6, t + 12 * kSecond), "3 s after its work it is again");
    early_swap_told(&s, t + 12 * kSecond, 3000);
    early_swap_finish_turn(&s, 1000, false);
    early_swap_told(&s, t + 16 * kSecond, 3000);
    early_swap_finish_turn(&s, 1000, false);
    check(!early_swap_due(&s, 7, 6, t + 40 * kSecond), "not more than 3 times in startup");
    check(!early_swap_due(&s, 8, 6, t + 40 * kSecond) && early_swap_due(&s, 8, 6, t + 43 * kSecond),
          "another host process in its place starts afresh");
  }
  {
    EarlySwapSeen s{};
    early_swap_due(&s, 7, 5, 0);
    g_early_swap_idle_s = 1;
    check(!early_swap_due(&s, 7, 5, kSecond / 2) && early_swap_due(&s, 7, 5, kSecond), "with a wait of 1 s after 1 s");
    g_early_swap_idle_s = 3;
    check(!early_swap_worth(&s, 500) && early_swap_worth(&s, 1500), "a small one has nothing to give");
    early_swap_told(&s, 0, 1500);
    early_swap_finish_turn(&s, 900, false);
    check(!early_swap_worth(&s, 900) && !early_swap_worth(&s, 1900), "what it needed again after its turn stays");
    check(early_swap_worth(&s, 1924), "1 MiB on top of that goes too");
    early_swap_told(&s, 0, 6000);
    early_swap_finish_turn(&s, 5000, false);
    check(!early_swap_worth(&s, 5000) && early_swap_worth(&s, 6024), "after each turn anew");
  }
  {
    // Steady-state rules: 30 s idle, 2 MiB above rest_kb, exponential cooldown up to 10 min,
    // and immediate backoff when a turn yields < 512 KiB.
    EarlySwapSeen s{};
    int64_t t = 100 * kSecond;
    check(!early_swap_due(&s, 9, 10, t, true), "steady: newly seen is not due");
    check(!early_swap_due(&s, 9, 10, t + 29 * kSecond, true), "steady: not due before 30 s idle");
    check(early_swap_due(&s, 9, 10, t + 30 * kSecond, true), "steady: due at 30 s idle");
    check(!early_swap_worth(&s, 2000, true) && early_swap_worth(&s, 2048, true), "steady: needs 2 MiB");
    early_swap_told(&s, t + 30 * kSecond, 8000, true);
    check(s.cooldown_ns == kEarlySwapSteadyCooldownNs, "steady: first cooldown is 60 s");
    check(!early_swap_due(&s, 9, 10, t + 100 * kSecond, true), "steady: pending_rest blocks until turn finishes");
    early_swap_finish_turn(&s, 4000, true);
    check(s.rest_kb == 4000 && s.cooldown_ns == kEarlySwapSteadyCooldownNs, "steady: good gain keeps 60 s cooldown");
    check(!early_swap_worth(&s, 6000, true) && early_swap_worth(&s, 6048, true), "steady: needs 2 MiB above rest_kb");
    check(!early_swap_due(&s, 9, 10, t + 89 * kSecond, true), "steady: blocked before 60 s cooldown");
    check(early_swap_due(&s, 9, 10, t + 90 * kSecond, true), "steady: allowed once 60 s cooldown elapsed");
    // Told again within 2 * cooldown -> doubles to 120 s.
    early_swap_told(&s, t + 90 * kSecond, 7000, true);
    check(s.cooldown_ns == 2 * kEarlySwapSteadyCooldownNs, "steady: quick repeat doubles cooldown to 120 s");
    // Poor gain (< 512 KiB freed) doubles cooldown immediately to 240 s.
    early_swap_finish_turn(&s, 6800, true);
    check(s.cooldown_ns == 4 * kEarlySwapSteadyCooldownNs, "steady: poor gain doubles cooldown immediately");
    // Cap at 600 s.
    early_swap_told(&s, t + 330 * kSecond, 9000, true);
    check(s.cooldown_ns == 8 * kEarlySwapSteadyCooldownNs, "steady: doubles to 480 s");
    early_swap_finish_turn(&s, 9000, true);
    check(s.cooldown_ns == kEarlySwapSteadyMaxCooldownNs, "steady: caps at 600 s");
    // Quiet for >= 2 * cooldown resets cooldown back to 60 s.
    const int64_t later = t + 330 * kSecond + 2 * kEarlySwapSteadyMaxCooldownNs;
    check(early_swap_due(&s, 9, 10, later, true), "steady: due after long quiet period");
    early_swap_told(&s, later, 12000, true);
    check(s.cooldown_ns == kEarlySwapSteadyCooldownNs, "steady: resets to 60 s after 2x quiet period");
    // Transition from startup to steady clears boot-time rest_kb.
    EarlySwapSeen boot{};
    early_swap_due(&boot, 11, 3, t, false);
    early_swap_told(&boot, t + 3 * kSecond, 9000, false);
    early_swap_finish_turn(&boot, 7000, false);
    check(!early_swap_worth(&boot, 7000, true), "boot rest_kb would block steady sweep");
    early_swap_enter_steady(&boot);
    check(early_swap_worth(&boot, 7000, true), "entering steady clears boot rest_kb for one post-boot sweep");
  }
  {
    uint64_t ticks = 0;
    check(early_swap_ticks("42 (a) b (c) S 1 42 42 0 -1 4194304 900 0 3 0 120 34 0 0 20 0 9 0 555 1 2", &ticks) &&
              ticks == 154,
          "the processor time, whatever the name holds");
    check(!early_swap_ticks("42 (a", &ticks) && !early_swap_ticks("", &ticks) && !early_swap_ticks("1 (a) S 1", &ticks),
          "no processor time in a broken line");
  }
  {
    check(!early_swap_spares("/usr/libexec/routined") && !early_swap_spares("/System/Library/CoreServices/x/homed"),
          "services are told");
    check(early_swap_spares("/usr/libexec/backboardd") && early_swap_spares("/usr/sbin/audiomxd") &&
              early_swap_spares("/usr/libexec/arkitd") && early_swap_spares("/usr/libexec/pointeruid") &&
              early_swap_spares("/sbin/launchd"),
          "the picture, the sound, arkitd, the input and launchd are not");
    check(early_swap_spares("/Applications/RealityLauncher.app/RealityLauncher") &&
              early_swap_spares("/System/Library/CoreServices/SurfBoard.app/SurfBoard") &&
              early_swap_spares("/private/var/containers/Bundle/Application/X/A.app/A"),
          "apps are not");
    check(early_swap_spares("") && early_swap_spares(nullptr), "nor is a program without a path");
  }
  {
    EarlySwapClient c[kEarlySwapPerTick + 3];
    for (int i = 0; i < kEarlySwapPerTick + 3; ++i) c[i] = {i + 1, i, 2000 + i, 2000 + i};
    check(early_swap_choose(c, kEarlySwapPerTick + 3) == kEarlySwapPerTick && c[0].kb == 2000 + kEarlySwapPerTick + 2,
          "the largest first, so many in a second");
    check(early_swap_choose(c, kEarlySwapPerTick + 3, kEarlySwapSteadyPerLook) == kEarlySwapSteadyPerLook,
          "steady limit caps batch size");
    check(early_swap_choose(c, 2) == 2 && early_swap_choose(c, 0) == 0, "fewer are all of them");
  }
  {
    // Verify early_swap_check dispatches watch (+) and vision_idle (-) slots separately.
    EarlySwapShared sh{};
    g_early_swap = &sh;
    int watch_calls = 0, idle_calls = 0;
    static int* w_ptr;
    static int* i_ptr;
    w_ptr = &watch_calls;
    i_ptr = &idle_calls;
    g_early_swap_own = [](bool from_idle) {
      if (from_idle) ++(*i_ptr);
      else ++(*w_ptr);
    };
    sh.told[0].store(42);
    sh.told[1].store(-42);
    early_swap_check(42);
    check(watch_calls == 1 && idle_calls == 0 && sh.told[0].load() == 0, "positive slot dispatches watch turn");
    early_swap_check(42);
    check(watch_calls == 1 && idle_calls == 1 && sh.told[1].load() == 0, "negative slot dispatches idle turn");
    early_swap_check(42);
    check(watch_calls == 1 && idle_calls == 1, "empty slots dispatch nothing");
    g_early_swap = nullptr;
    g_early_swap_own = nullptr;
  }
  {
    long pct = 7, idle = 3;
    check(parse_early_swap("0", &pct, &idle) && pct == 0 && parse_early_swap("100", &pct, &idle) && pct == 100 && idle == 3,
          "0 to 100 are taken, and the wait stays");
    check(parse_early_swap("40,1", &pct, &idle) && pct == 40 && idle == 1, "a wait may follow");
    bool none = true;
    for (const char* bad : {"101", "-1", "5x", "", "5,", "5,0", "5,61", "5;1", "5,1x"})
      none = none && !parse_early_swap(bad, &pct, &idle);
    check(none && pct == 40 && idle == 1, "anything else is not");
  }
  printf(failures ? "%d FAILED\n" : "done\n", failures);
  return failures != 0;
}
