// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of the rules of memory pressure notes (kernel/memory_notes.h).
//   scripts/test-host.sh
#include <cstdio>

#include "../../kernel/memory_notes.h"
#include "../../kernel/purgeable.h"

namespace {

using namespace idroid::memory_notes;

int failures;

void check(bool ok, const char* what) {
  printf("%s %s\n", ok ? "ok" : "FAIL", what);
  if (!ok) ++failures;
}

constexpr int64_t kSecond = 1'000'000'000;

}  // namespace

int main() {
  const Levels levels;  // 20 and 15
  {
    State s;
    int64_t t = 100 * kSecond;
    check(s.sample(20, false, levels, t) == kNormal, "20% is normal");
    check(s.sample(19, false, levels, t) == kWarn, "under it is a warning, at once");
    check(s.sample(14, false, levels, t) == kCritical, "under 15% is critical, at once");
    check(s.sample(16, false, levels, t += 60 * kSecond) == kCritical, "16% does not end critical");
    s.sample(17, false, levels, t += kSecond);
    check(s.sample(17, false, levels, t += 4 * kSecond) == kCritical, "17% does not after 4 s");
    s.sample(14, false, levels, t += kSecond);
    s.sample(17, false, levels, t += kSecond);
    check(s.sample(17, false, levels, t += 4 * kSecond) == kCritical, "and a dip starts the 5 s again");
    check(s.sample(17, false, levels, t += kSecond) == kWarn, "after 5 s it does");
    check(s.sample(21, false, levels, t += 60 * kSecond) == kWarn, "21% does not end the warning");
    s.sample(40, false, levels, t += kSecond);
    check(s.sample(40, false, levels, t += 5 * kSecond) == kNormal, "normal again");
    check(s.sample(30, true, levels, t) == kWarn, "ending processes is a warning");
    s.sample(30, false, levels, t += kSecond);
    check(s.sample(30, false, levels, t += 5 * kSecond) == kNormal, "until it stops");
    check(s.sample(1, false, {0, 0}, t) == kNormal, "levels of 0 are off");
  }
  {
    State s;
    int64_t t = 100 * kSecond;
    check(!s.look(20, false, levels, t) && s.look(19, false, levels, t) && s.level() == kNormal, "a quick look finds that a warning is due, and changes nothing");
    s.sample(19, false, levels, t);
    check(!s.look(19, false, levels, t) && !s.look(40, false, levels, t), "not that one stands, or could end");
    check(s.look(14, false, levels, t), "and that critical is due");
    check(kQuickPct > levels.warn_pct + kMarginPct, "quick looks begin before the warning, and go on until it ends");
  }
  {
    State s(kStandsNs);
    int64_t t = 100 * kSecond;
    const int64_t quarter = kSecond / 4;
    check(s.sample(14, false, levels, t) == kNormal, "for the programs a level has to stand first");
    for (int i = 1; i <= 7; ++i) check(!s.look(14, false, levels, t + i * quarter), "1.75 s are not enough");
    s.look(25, false, levels, t += 8 * quarter);
    check(s.critical_for(t) == 0 && s.sample(14, false, levels, t += quarter) == kNormal, "one look above the mark, and it begins again");
    check(s.look(14, false, levels, t + 2 * kSecond) && s.sample(14, false, levels, t + 2 * kSecond) == kCritical, "after 2 s it is due");
    check(s.critical_for(t + 3 * kSecond) == 3 * kSecond, "how long critical has stood");
    State w(kStandsNs);
    w.sample(18, false, levels, t);
    check(w.sample(18, false, levels, t += 2 * kSecond) == kWarn, "a warning that stands");
    w.look(14, false, levels, t += kSecond);
    check(w.sample(14, false, levels, t += kSecond) == kWarn && w.sample(18, false, levels, t += kSecond) == kWarn && w.critical_for(t) == 0,
          "a second of critical does not change it");
    w.sample(14, false, levels, t += kSecond);
    w.sample(16, false, levels, t += kSecond);
    check(w.sample(14, false, levels, t += kSecond) == kWarn, "nor do two with a break");
    State both(kStandsNs);
    both.sample(18, false, levels, t);
    check(both.sample(14, false, levels, t += 2 * kSecond) == kWarn && both.sample(14, false, levels, t += 2 * kSecond) == kCritical,
          "each level by its own time");
    check(both.force(kNormal) == kNormal && both.critical_for(t) == 0 && both.force(kCritical) == kCritical && both.critical_for(t) == INT64_MAX,
          "by hand it is there at once");
    check(both.sample(30, false, levels, t += kSecond) == kCritical && both.critical_for(t) == 0, "and is measured again afterwards");
  }
  {
    const long total = 1000000;
    check(missing(kNormal, total, 0, levels) == 0, "no volatile memory is taken with enough there");
    check(missing(kWarn, total, 190000, levels) == 30000 * 1024, "at a warning what is missing until it ends");
    check(missing(kCritical, total, 140000, levels) == 80000 * 1024, "and at critical");
    check(missing(kWarn, total, 400000, levels) == 1, "one surface where a level stands for another reason");
  }
  {
    namespace p = idroid::purgeable;
    p::State s;
    bool empties;
    check(p::change(s, p::kVolatile, 5, &empties) == p::kNonVolatile && !empties && s.since == 5, "made volatile");
    check(p::change(s, p::kKeepCurrent, 6, &empties) == p::kVolatile && s.since == 5, "asked for, it stays as old");
    check(p::change(s, p::kVolatile, 7, &empties) == p::kVolatile && s.since == 7, "made so again it is the newest");
    check(p::change(s, p::kEmpty, 8, &empties) == p::kVolatile && empties, "emptied by hand");
    check(p::change(s, p::kVolatile, 9, &empties) == p::kEmpty && s.now == p::kEmpty && !empties, "empty stays empty");
    check(p::change(s, p::kNonVolatile, 10, &empties) == p::kEmpty && s.now == p::kNonVolatile,
          "until it is needed again, which says that it was");
    check(p::valid(0x141) && !p::valid(4) && !p::valid(8) && !p::valid(UINT32_MAX), "orders and groups are taken, other states not");
  }
  {
    State s;
    bool again;
    int64_t t = 100 * kSecond;
    s.sample(19, false, levels, t);
    check(s.may_tell(t, &again) && !again, "a new level is told");
    s.all_told(t);
    check(!s.may_tell(t + 24 * kSecond, &again), "then there is a rest");
    s.sample(14, false, levels, t + kSecond);
    check(s.may_tell(t + kSecond, &again) && !again, "which is none for another level");
    s.all_told(t + kSecond);
    s.sample(18, false, levels, t + 2 * kSecond);
    s.sample(18, false, levels, t + 7 * kSecond);
    check(!s.may_tell(t + 24 * kSecond, &again), "back at the first, its rest still stands");
    check(s.may_tell(t + 25 * kSecond, &again) && again, "after it all are told again");
    check(s.may_tell(t + 26 * kSecond, &again) && !again, "once");
    s.all_told(t + 26 * kSecond);
    s.force(kNormal);
    s.force(kWarn);
    check(s.may_tell(t + 27 * kSecond, &again), "a level set by hand waits for no rest");
  }
  {
    Client c[] = {{0, kWarn | kNormal, 0, 9000},     {1, kWarn, 0, 90000},  {2, kCritical, 0, 99999},
                  {3, kWarn | kCritical, kWarn, 80000}, {4, kWarn, 0, 5000}, {5, kWarn, kCritical, 10000}};
    const int n = choose(c, 6, kWarn);
    check(n == 3 && c[0].slot == 1 && c[1].slot == 5 && c[2].slot == 0,
          "the largest first; not who did not ask, was told already or is small");
  }
  {
    Client c[] = {{0, kNormal, 0, 90000}, {1, kNormal | kWarn, kWarn, 100}, {2, kWarn, kWarn, 90000}};
    const int n = choose(c, 3, kNormal);
    check(n == 1 && c[0].slot == 1, "normal goes to who was told of pressure, however small");
  }
  printf("%s\n", failures ? "FAILED" : "passed");
  return failures != 0;
}
