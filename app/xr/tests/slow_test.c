// SPDX-License-Identifier: GPL-3.0-or-later

// When visionOS is paced slowly (app/xr/jni/xr_slow.h), on a computer:
//   cc -O1 -Wall -o /tmp/slow_test app/xr/tests/slow_test.c && /tmp/slow_test
#include <stdio.h>

#include "../jni/xr_slow.h"

static int failures;
#define CHECK(x) ((x) ? (void)0 : (void)(++failures, printf("%s:%d: %s\n", __FILE__, __LINE__, #x)))

static const int64_t kFrame = 11111111, kIdle = 50000000;  // the host's loop: an XR frame, or 50 ms without a session
static struct Xslow s;
static int64_t now;
static int tells, ends, lost, paces, back, over;
static int period, pace;  // as gpu-host was told last (0: the full pace), and the rule's reason at the last turn
static int front;         // what our own page says
static double without;
static int64_t at[600];   // how long gpu-host was at each period, in ns

// The session's states as the runtime numbers them: the rule only compares them.
enum { kIdleState = 1, kReady, kSynchronized, kVisible, kFocused, kStopping };

// One turn of the host's loop.
static void turn_in(int state) {
  const bool running = state >= kReady && state <= kFocused;
  now += running ? kFrame : kIdle;
  at[period] += running ? kFrame : kIdle;
  const struct XslowLook look = {running, state == kVisible || state == kFocused, state == kFocused, state, front};
  const struct XslowStep step = xslow_step(&s, &look, now);
  tells += step.tell == kXslowTell, ends += step.tell == kXslowEnd;
  lost += step.change == kXslowLost, paces += step.change == kXslowPace;
  back += step.change == kXslowBack, over += step.change == kXslowOver;
  if (step.change != kXslowSame) without = step.without;
  if (step.tell == kXslowTell) period = step.period_ms;
  if (step.tell == kXslowEnd) period = 0;
  pace = step.pace;
  // The period follows its reason in the same turn.
  CHECK(step.period_ms == period);
  // The log has a line only where gpu-host is told something new, and gpu-host is told at once.
  CHECK(step.change == kXslowSame || step.tell != kXslowNothing);
  CHECK((step.tell == kXslowEnd) == (step.change == kXslowBack || step.change == kXslowOver));
  CHECK(step.tell != kXslowTell || step.period_ms == XSLOW_PERIOD_MS || step.period_ms == XSLOW_OURS_MS || step.period_ms == XSLOW_HALF_MS);
  CHECK(s.slow == (period != 0));
}
static void turn(bool running, bool focused) { turn_in(focused ? kFocused : running ? kVisible : kIdleState); }
static void run_in(double seconds, int state) {
  for (const int64_t until = now + (int64_t)(seconds * 1e9); now < until;) turn_in(state);
}
static void run(double seconds, bool running, bool focused) {
  for (const int64_t until = now + (int64_t)(seconds * 1e9); now < until;) turn(running, focused);
}
static void begin(void) {
  s = (struct Xslow){0};
  now = 1000000000000LL;
  tells = ends = lost = paces = back = over = 0;
  period = 0, pace = kXpaceFull, front = kXfrontNone;
  without = -1;
  for (unsigned i = 0; i < sizeof at / sizeof *at; ++i) at[i] = 0;
}
static double seconds_at(int ms) { return at[ms] / 1e9; }

int main(void) {
  // The numbers VisionFront.java says.
  CHECK(kXfrontNone == 0 && kXfrontPage == 1 && kXfrontChild == 2 && kXfrontClosed == 3);

  // A session that waits for the focus at its start, for however long, and one that never gets it: the full pace.
  // Whatever our own page says meanwhile.
  begin();
  run(1, false, false);
  run(60, true, false);
  front = kXfrontPage;
  run(60, true, false);
  CHECK(!s.slow && !tells && !ends && !lost);
  run(1, false, false);
  CHECK(!s.slow && !tells && !ends);

  // The focus comes, and goes: slow in that very turn, two pictures a second, said again every quarter of a second.
  // After 2.5 s half the pace, with one line, for as long as the focus is away.
  front = kXfrontNone;
  run(3, true, true);
  CHECK(!s.slow && !tells);
  turn(true, false);
  CHECK(s.slow && tells == 1 && lost == 1 && !ends && period == XSLOW_PERIOD_MS && pace == kXpaceFront);
  run(2.45, true, false);
  CHECK(period == XSLOW_PERIOD_MS && !paces && tells >= 9 && tells <= 11);
  run(0.1, true, false);
  CHECK(period == XSLOW_HALF_MS && pace == kXpaceBetween && paces == 1 && without > 2.49 && without < 2.53);
  run(7.45, true, false);
  CHECK(s.slow && lost == 1 && paces == 1 && tells >= 38 && tells <= 43 && !ends && period == XSLOW_HALF_MS);
  CHECK(seconds_at(XSLOW_PERIOD_MS) > 2.48 && seconds_at(XSLOW_PERIOD_MS) < 2.52);
  // The word holds for longer than until it is said again, with room for a frame that is late.
  CHECK(XSLOW_AGAIN_NS + 10 * kFrame < XSLOW_FOR_MS * 1000000LL);
  // The focus is back: the full pace in that very turn, with the time without it, and nothing is said after it.
  const int said = tells;
  turn(true, true);
  CHECK(!s.slow && ends == 1 && back == 1 && without > 10.0 && without < 10.1);
  run(5, true, true);
  CHECK(tells == said && ends == 1 && back == 1);

  // A loss shorter than a quarter of a second: slow at once, and not a turn longer than the loss.
  begin();
  run(1, true, true);
  run(0.2, true, false);
  CHECK(s.slow && tells == 1 && lost == 1);
  turn(true, true);
  CHECK(!s.slow && ends == 1 && back == 1 && without > 0.19 && without < 0.24);
  run(60, true, true);
  CHECK(!s.slow && tells == 1 && ends == 1);

  // An ipa is added, as on 27 December: "Pision Apps" opens and the session keeps the focus for 2.1 s, until the
  // wearer first points at the page; 3.7 s later the page opens the file picker, which is gone after 2.2 s; 20.6 s
  // later the page closes, and the focus is back after 0.04 s. Two pictures a second for the 2.5 s after the focus
  // went, ten a second from the picker's coming until 2.5 s after its going, and half the pace for the rest.
  begin();
  run(5, true, true);
  front = kXfrontPage;  // our page says so at each of its resumes: the same thing twice is no change
  run(2.1, true, true);
  CHECK(!s.slow && !tells);  // never slow with the focus
  turn(true, false);
  CHECK(period == XSLOW_PERIOD_MS && lost == 1);
  run(3.7, true, false);
  CHECK(period == XSLOW_HALF_MS && paces == 1);
  front = kXfrontChild;
  turn(true, false);
  CHECK(period == XSLOW_OURS_MS && pace == kXpaceOurs && paces == 2);
  run(2.2, true, false);
  CHECK(period == XSLOW_OURS_MS && paces == 2);
  front = kXfrontPage;
  run(2.4, true, false);
  CHECK(period == XSLOW_OURS_MS && paces == 2);  // one spell, made longer: no line
  run(0.2, true, false);
  CHECK(period == XSLOW_HALF_MS && paces == 3);
  run(18, true, false);
  CHECK(period == XSLOW_HALF_MS && paces == 3);
  front = kXfrontClosed;
  run(0.04, true, false);
  CHECK(period == XSLOW_OURS_MS && paces == 4);
  turn(true, true);
  CHECK(!s.slow && ends == 1 && back == 1 && without > 26.5 && without < 26.7);
  CHECK(seconds_at(XSLOW_PERIOD_MS) > 2.48 && seconds_at(XSLOW_PERIOD_MS) < 2.52);
  CHECK(seconds_at(XSLOW_OURS_MS) > 4.7 && seconds_at(XSLOW_OURS_MS) < 4.8);
  CHECK(seconds_at(XSLOW_HALF_MS) > 19.2 && seconds_at(XSLOW_HALF_MS) < 19.4);
  // And PICO's menu after it, with our page closed: two a second, not ten.
  run(5, true, true);
  turn(true, false);
  CHECK(period == XSLOW_PERIOD_MS && pace == kXpaceFront && lost == 2);
  run(2.6, true, false);
  CHECK(period == XSLOW_HALF_MS);

  // A sign of our own page within the 2.5 s after the focus went does not make those gentler: two a second until
  // they are over, then ten for what is left of the page's own 2.5 s.
  begin();
  front = kXfrontPage;
  run(1, true, true);
  turn(true, false);
  run(1, true, false);
  front = kXfrontChild;
  run(1.45, true, false);
  CHECK(period == XSLOW_PERIOD_MS && !paces);
  run(0.1, true, false);
  CHECK(period == XSLOW_OURS_MS && paces == 1);
  run(0.9, true, false);
  CHECK(period == XSLOW_OURS_MS);
  run(0.1, true, false);
  CHECK(period == XSLOW_HALF_MS && paces == 2);

  // Something that is not ours covers our page, without the session hearing of anything: two a second for 2.5 s.
  begin();
  front = kXfrontPage;
  run(1, true, true);
  turn(true, false);
  run(5, true, false);
  CHECK(period == XSLOW_HALF_MS);
  front = kXfrontNone;
  turn(true, false);
  CHECK(period == XSLOW_PERIOD_MS && pace == kXpaceFront);
  run(2.45, true, false);
  CHECK(period == XSLOW_PERIOD_MS);
  run(0.1, true, false);
  CHECK(period == XSLOW_HALF_MS);

  // The session is not shown any more: two a second for as long as that is so, and for 2.5 s after it shows again.
  begin();
  run(1, true, true);
  turn(true, false);
  run(5, true, false);
  CHECK(period == XSLOW_HALF_MS);
  turn_in(kSynchronized);
  CHECK(period == XSLOW_PERIOD_MS);
  run_in(30, kSynchronized);
  CHECK(period == XSLOW_PERIOD_MS && pace == kXpaceUnseen && s.slow);
  turn_in(kVisible);
  CHECK(period == XSLOW_PERIOD_MS && pace == kXpaceFront);
  run_in(2.45, kVisible);
  CHECK(period == XSLOW_PERIOD_MS);
  run_in(0.1, kVisible);
  CHECK(period == XSLOW_HALF_MS);
  turn_in(kFocused);
  CHECK(!s.slow && back == 1);

  // The session stops without the focus (the headset is taken off, or the wearer leaves through PICO's menu), also
  // after a long while at half the pace: two a second for five seconds more, said again all the while, then the full
  // pace, and the next session begins as a first one.
  begin();
  run(1, true, true);
  run(8, true, false);
  CHECK(s.slow && lost == 1 && period == XSLOW_HALF_MS);
  turn(false, false);
  CHECK(period == XSLOW_PERIOD_MS && pace == kXpaceStopped);
  const int before = tells;
  run(4.9, false, false);
  CHECK(s.slow && !ends && tells >= before + 18 && period == XSLOW_PERIOD_MS);
  run(0.2, false, false);
  CHECK(!s.slow && ends == 1 && over == 1 && !back && without > 13.0 && without < 13.3);
  const int after = tells;
  run(600, false, false);
  run(30, true, false);  // it begins again and waits for its focus
  CHECK(!s.slow && tells == after && ends == 1);
  run(1, true, true);
  turn(true, false);
  CHECK(s.slow && lost == 2);

  // It stops and begins again within the five seconds (the display went off and on): slow until it has the focus,
  // two a second until 2.5 s after it began again, then half the pace.
  begin();
  run(1, true, true);
  turn(true, false);
  run(2, false, false);
  CHECK(period == XSLOW_PERIOD_MS);
  run(2.4, true, false);
  CHECK(period == XSLOW_PERIOD_MS);
  run(17.6, true, false);
  CHECK(s.slow && !ends && lost == 1 && period == XSLOW_HALF_MS);
  turn(true, true);
  CHECK(!s.slow && ends == 1 && back == 1 && without > 22 && without < 22.2);

  // It stops in the same look in which it lost the focus: each state is a step of its own, so it is slow.
  begin();
  run(1, true, true);
  turn(true, false);
  turn(false, false);
  CHECK(s.slow && lost == 1 && period == XSLOW_PERIOD_MS);

  // The host's loop ends. Slow: the word is said once for what is left of the five seconds, all of them where the
  // session still ran. Not slow: nothing is said.
  begin();
  run(1, true, true);
  CHECK(xslow_leave(&s, now) == 0);
  turn(true, false);
  CHECK(xslow_leave(&s, now) == 5000 && !s.slow);
  begin();
  run(1, true, true);
  turn(true, false);
  run(2, false, false);
  const uint32_t left = xslow_leave(&s, now);
  CHECK(left >= 2950 && left <= 3050 && !s.slow && !s.had_focus);  // the stop was seen a turn after it began

  if (failures) return printf("slow_test: %d FAILED\n", failures), 1;
  printf("slow_test: ok\n");
  return 0;
}
