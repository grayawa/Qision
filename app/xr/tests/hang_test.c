// SPDX-License-Identifier: GPL-3.0-or-later

// Checks when a visionOS counts as hung (app/xr/jni/xr_hang.h) on a computer:
//   cc -O1 -Wall -o /tmp/hang_test app/xr/tests/hang_test.c -lm && /tmp/hang_test
#include <stdio.h>

#include "../jni/xr_hang.h"

static int failures;

#define CHECK(cond)                                         \
  do {                                                      \
    if (!(cond)) {                                          \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++failures;                                           \
    }                                                       \
  } while (0)

static struct Xhang h;
static struct XhangInput in;

static void begin(void) {
  in = (struct XhangInput){.now = 100, .ready = true, .front = true, .worn = true, .known = true, .head = {{0, 0, 0, 1}, {0, 1.6f, 0}}};
  h = (struct Xhang){.last = in.now, .anew = in.now - XHANG_ANEW};  // a visionOS that has been up for a while
}

// Goes on at 90 frames a second. every: a picture each so many frames (0: none), signs: how many of them are signs of
// life. turn: how far the head turns meanwhile. The verdict, or none; more than one is an error.
static int held, held_how, helds;  // what `held` said in the last run, and how often
static int run(double seconds, int every, int signs, float turn) {
  const int n = (int)(seconds * 90 + 0.5);
  int verdict = kXhangNot;
  held = kXheldNot, held_how = kXhangNot, helds = 0;
  for (int i = 0; i < n; ++i) {
    in.now += 1 / 90.0;
    in.head.turn = xroom_facing(turn * i / n, 0);
    in.picture = every && i % every == 0;
    in.lives = in.picture && signs > 0;
    if (in.lives) --signs;
    const int now = xhang_step(&h, &in);
    CHECK(!now || !verdict);
    if (now) verdict = now;
    if (h.held) {
      CHECK(!now);
      held = h.held, held_how = h.held_how, ++helds;
    }
  }
  in.picture = in.lives = false;
  return verdict;
}

int main(void) {
  // Nothing comes at all: after 10 s, not before; and again after as long, should nothing be done about it.
  begin();
  CHECK(run(9.9, 0, 0, 0.5f) == kXhangNot);
  CHECK(run(0.2, 0, 0, 0.5f) == kXhangNoPicture);
  CHECK(run(9.7, 0, 0, 0.5f) == kXhangNot);
  CHECK(run(0.4, 0, 0, 0.5f) == kXhangNoPicture);

  // In the middle of its use, however long it has lived: the hang of 26 December.
  begin();
  CHECK(run(100, 5, 1000000, 0.5f) == kXhangNot);
  CHECK(run(9.9, 0, 0, 0.5f) == kXhangNot);
  CHECK(run(0.3, 0, 0, 0.5f) == kXhangNoPicture);

  // The compositor hands over the same picture: backboardd does not draw.
  begin();
  CHECK(run(29.9, 5, 0, 0.5f) == kXhangNot);
  CHECK(run(0.2, 5, 0, 0.5f) == kXhangOldPictures);
  // The same with a head that keeps still says nothing, however long; once it moves it does.
  begin();
  CHECK(run(300, 5, 0, 0.01f) == kXhangNot);
  CHECK(run(1, 5, 0, 0.5f) == kXhangOldPictures);
  // It stops altogether after some of those: 10 s from the last.
  begin();
  CHECK(run(8, 5, 0, 0.5f) == kXhangNot);
  CHECK(run(9.8, 0, 0, 0.5f) == kXhangNot);
  CHECK(run(0.4, 0, 0, 0.5f) == kXhangNoPicture);

  // The pictures that were on their way as it hung put it off by no more than they took.
  begin();
  CHECK(run(9, 5, 3, 0.5f) == kXhangNot);
  CHECK(run(9.8, 0, 0, 0.5f) == kXhangNot);
  CHECK(run(0.4, 0, 0, 0.5f) == kXhangNoPicture);
  // One that is slow lives.
  begin();
  for (int i = 0; i < 40; ++i) CHECK(run(9, 1, 1, 0.5f) == kXhangNot);

  // A start takes its time, and so does what follows it for a minute. What came before counts for nothing.
  begin();
  CHECK(run(9, 0, 0, 0.5f) == kXhangNot);
  in.ready = false;
  CHECK(run(600, 0, 0, 0.5f) == kXhangNot);
  in.ready = true;
  CHECK(run(29.9, 0, 0, 0.5f) == kXhangNot);
  CHECK(run(0.3, 0, 0, 0.5f) == kXhangNoPicture);
  // As long for a visionOS that has lost gpu-host.
  begin();
  CHECK(run(9, 0, 0, 0.5f) == kXhangNot);
  xhang_anew(&h, in.now);
  CHECK(run(29.9, 0, 0, 0.5f) == kXhangNot);
  CHECK(run(0.3, 0, 0, 0.5f) == kXhangNoPicture);
  // And 10 s again once that minute is over.
  xhang_anew(&h, in.now);
  CHECK(run(61, 5, 1000, 0.5f) == kXhangNot);
  CHECK(run(10.1, 0, 0, 0.5f) == kXhangNoPicture);

  // Not worn, or not in front: the time does not count, and what did stays. The hang of 26 December again: worn, not,
  // and worn, off and on within a second as it was put on.
  begin();
  CHECK(run(7, 0, 0, 0.5f) == kXhangNot);
  in.worn = false;
  CHECK(run(25, 0, 0, 0.5f) == kXhangNot);
  for (int i = 0; i < 3; ++i) {
    in.worn = true;
    CHECK(run(0.3, 0, 0, 0.5f) == kXhangNot);
    in.worn = false;
    CHECK(run(0.3, 0, 0, 0.5f) == kXhangNot);
  }
  in.worn = true;
  CHECK(run(2, 0, 0, 0.5f) == kXhangNot);
  CHECK(run(0.3, 0, 0, 0.5f) == kXhangNoPicture);
  // It goes dark as the headset is taken off, and has a picture 1.3 s after the return: never a hang, however often.
  begin();
  for (int i = 0; i < 30; ++i) {
    in.worn = false;
    CHECK(run(40, 0, 0, 0.5f) == kXhangNot);
    in.worn = true;
    CHECK(run(1.3, 0, 0, 0.5f) == kXhangNot);
    CHECK(run(1, 5, 1000, 0.5f) == kXhangNot);
  }
  // Nor does a pause without frames count.
  begin();
  CHECK(run(5, 0, 0, 0.5f) == kXhangNot);
  in.now += 1000;
  CHECK(run(4.8, 0, 0, 0.5f) == kXhangNot);

  // Nothing comes at all, and the head keeps still: enough where the runtime says "worn". Where it does not, only a head
  // that moves is, and the reason is said once.
  begin();
  in.told = true;
  CHECK(run(9.9, 0, 0, 0) == kXhangNot && !helds);
  CHECK(run(0.2, 0, 0, 0) == kXhangNoPicture && !helds);
  begin();
  CHECK(run(9.9, 0, 0, 0) == kXhangNot && !helds);
  CHECK(run(300, 0, 0, 0) == kXhangNot && helds == 1 && held == kXheldStill && held_how == kXhangNoPicture);
  CHECK(run(1, 0, 0, 0.5f) == kXhangNoPicture);
  // As long as a start and a lost gpu-host are given.
  begin();
  in.told = true;
  xhang_anew(&h, in.now);
  CHECK(run(29.9, 0, 0, 0) == kXhangNot && !helds);
  CHECK(run(0.3, 0, 0, 0) == kXhangNoPicture);
  // Pictures of one pose before a head that keeps still are no hang, whatever the runtime says.
  begin();
  in.told = true;
  CHECK(run(29.8, 5, 0, 0) == kXhangNot && !helds);
  CHECK(run(300, 5, 0, 0) == kXhangNot && helds == 1 && held == kXheldStill && held_how == kXhangOldPictures);
  // Then they end: 10 s from the last.
  CHECK(run(9.8, 0, 0, 0) == kXhangNot);
  CHECK(run(0.4, 0, 0, 0) == kXhangNoPicture);

  // Nobody wears it, or the pose is not known: neither counts, both are said, once until the next sign of life.
  begin();
  in.worn = false;
  CHECK(run(9.9, 0, 0, 0.5f) == kXhangNot && !helds);
  CHECK(run(300, 0, 0, 0.5f) == kXhangNot && helds == 1 && held == kXheldNobody && held_how == kXhangNoPicture);
  CHECK(run(1, 5, 1, 0) == kXhangNot);
  CHECK(run(30, 0, 0, 0.5f) == kXhangNot && helds == 1);
  begin();
  in.told = true, in.known = false;
  CHECK(run(60, 0, 0, 0.5f) == kXhangNot && helds == 1 && held == kXheldNoPose);
  // Not in front no picture is wanted, and nothing is said.
  begin();
  in.told = true, in.front = false;
  CHECK(run(300, 0, 0, 0.5f) == kXhangNot && !helds);
  in.front = true;
  CHECK(run(9.9, 0, 0, 0) == kXhangNot && !helds);
  // Off for most of the time and then worn again: its time is not over, so nothing holds it back.
  begin();
  in.told = true, in.worn = false;
  CHECK(run(9, 0, 0, 0) == kXhangNot && !helds);
  in.worn = true;
  CHECK(run(9.9, 0, 0, 0) == kXhangNot && !helds);
  CHECK(run(0.2, 0, 0, 0) == kXhangNoPicture && !helds);

  // The driver makes pipelines: 13 of 8 s one after another, in the minute after a start and long after it, with a head that
  // moves and one that does not. The seconds before and after count together, and nothing is said meanwhile.
  for (int k = 0; k < 4; ++k) {
    begin();
    in.told = true;
    if (k & 1) xhang_anew(&h, in.now);
    const float turn = k & 2 ? 0.5f : 0;
    const double patience = k & 1 ? 29.9 : 9.9;
    CHECK(run(5, 0, 0, turn) == kXhangNot);
    in.making = true;
    CHECK(run(k & 1 ? 20 : 104, 0, 0, turn) == kXhangNot && !helds);
    in.making = false;
    CHECK(run(patience - 5, 0, 0, turn) == kXhangNot && !helds);
    CHECK(run(0.3, 0, 0, turn) == kXhangNoPicture);
  }
  // Also where old pictures come meanwhile.
  begin();
  in.making = true;
  CHECK(run(100, 5, 0, 0.5f) == kXhangNot);
  in.making = false;
  CHECK(run(29.8, 5, 0, 0.5f) == kXhangNot);
  CHECK(run(0.4, 5, 0, 0.5f) == kXhangOldPictures);

  if (failures) return 1;
  printf("hang_test: ok\n");
  return 0;
}
