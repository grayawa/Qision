// SPDX-License-Identifier: GPL-3.0-or-later

// Checks what the full VR mode shows when (app/xr/jni/xr_scene.h) on a computer:
//   cc -O1 -Wall -o /tmp/scene_test app/xr/tests/scene_test.c -lm && /tmp/scene_test
#include <stdio.h>

#include "../jni/xr_recentre.h"
#include "../jni/xr_scene.h"
#include "../jni/xr_buttons.h"

static int failures;

#define CHECK(cond)                                         \
  do {                                                      \
    if (!(cond)) {                                          \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++failures;                                           \
    }                                                       \
  } while (0)

#define RAD 0.01745329f
static struct Xscene s;
static struct XsceneInput in;

// Goes on for some seconds at 90 frames a second, visionOS's own coming every `every`th (0: none).
static void run(double seconds, int every) {
  const int n = (int)(seconds * 90 + 0.5);
  for (int i = 0; i < n; ++i) {
    in.now += 1 / 90.0;
    in.alive = every && i % every == 0;
    xscene_step(&s, &in);
  }
  in.alive = false;
}

static void begin(bool wants_room) {
  in = (struct XsceneInput){.now = 100, .tracked = true, .wants_room = wants_room};
  xscene_init(&s, in.now);
}

static void test_start(void) {
  begin(false);
  // Frames come long before the Home View does: nothing of them is seen. With the room switched off there is black, from
  // the first frame on, also where the head's first pose takes a moment.
  in.tracked = false;
  for (int i = 0; i < 40; ++i) {
    run(1 / 90.0, 0);
    CHECK(!s.room && s.words == kXsceneStarting);
  }
  in.tracked = true;
  for (int i = 0; i < 40; ++i) {
    run(1, 4);
    CHECK(s.opacity == 0 && !s.room && s.words == kXsceneStarting && !s.began);
  }
  // The head is lost meanwhile: the room, until it is found.
  in.tracked = false;
  run(0.45, 4);
  CHECK(!s.room);
  run(0.1, 4);
  CHECK(s.room);
  in.tracked = true;
  run(1 / 90.0, 4);
  CHECK(!s.room);
  in.ready = true;
  run(0.1, 4);
  CHECK(s.opacity > 0.2f && s.opacity < 0.6f && !s.room && s.words == kXsceneWordsNone);
  run(0.3, 4);
  CHECK(s.opacity == 1);
  // A Home View without a frame yet is not one.
  begin(true);
  in.ready = true;
  run(5, 0);
  CHECK(s.opacity == 0 && s.words == kXsceneStarting && s.room);
  // The switch is on: the room from the first frame on.
  begin(true);
  run(1 / 90.0, 0);
  CHECK(s.room);
  // Nobody finds the head as the session begins: the room, in half a second.
  begin(false);
  in.tracked = false;
  run(0.45, 0);
  CHECK(!s.room);
  run(0.1, 0);
  CHECK(s.room);
  run(60, 0);
  CHECK(s.room);
}

static void test_halt(void) {
  begin(false);
  in.ready = true;
  // At rest visionOS draws about 20 frames a second: that is not a halt.
  run(10, 5);
  CHECK(s.opacity == 1);
  run(0.34, 0);
  CHECK(s.opacity == 1);
  run(0.16, 0);  // half a second: gone
  CHECK(s.opacity == 0 && !s.room && s.words == kXsceneWordsNone);
  run(1.4, 0);
  CHECK(s.words == kXsceneWordsNone);
  run(0.2, 0);
  CHECK(s.words == kXsceneSilent);
  run(60, 0);
  CHECK(s.opacity == 0 && s.words == kXsceneSilent && !s.room);
  // The head is lost as well: the room.
  in.tracked = false;
  run(0.52, 0);
  CHECK(s.room);
  in.tracked = true;
  // It comes back by itself.
  run(0.5, 2);
  CHECK(s.opacity == 1 && s.words == kXsceneWordsNone && !s.room);
}

static void test_lost(void) {
  begin(true);
  in.ready = true;
  run(1, 2);
  CHECK(s.opacity == 1 && s.room);  // the wearer's switch: the room behind visionOS
  in.tracked = false;
  run(0.52, 2);  // frames go on, but nobody knows where the head is
  CHECK(s.opacity == 0);
  run(2, 2);
  CHECK(s.words == kXsceneLost);
  in.tracked = true;
  run(0.4, 2);
  CHECK(s.opacity == 1);
  // The switch is off: the room as the picture goes, no sooner, and black again behind the picture that comes back.
  begin(false);
  in.ready = true;
  run(1, 2);
  in.tracked = false;
  run(0.45, 2);
  CHECK(!s.room && s.opacity > 0);
  run(0.07, 2);
  CHECK(s.room && s.opacity == 0);
  in.tracked = true;
  run(1 / 90.0, 1);
  CHECK(!s.room && s.opacity > 0);
}

// The host paces visionOS slowly while the session is without the focus (xr_slow.h): a picture every half second.
static void test_paced(void) {
  begin(false);
  in.ready = true;
  run(1, 2);
  CHECK(s.opacity == 1);
  // Without the word of the pace such pictures are gone again and again, and the room or black shows in their place.
  double gone = 0;
  for (int i = 0; i < 360; ++i) {
    run(1 / 90.0, 0);
    in.alive = i % 45 == 44;
    gone += s.opacity < 1;
  }
  CHECK(gone > 30);
  in.alive = false;
  run(1, 2);
  CHECK(s.opacity == 1);
  // With it the picture on show stays, whole, for as long as the pace is ours: with a picture every half second, and
  // with none for a minute.
  in.paced = true;
  for (int i = 0; i < 360; ++i) {
    run(1 / 90.0, 0);
    in.alive = i % 45 == 44;
    CHECK(s.opacity == 1 && s.words == kXsceneWordsNone && !s.room);
  }
  in.alive = false;
  run(60, 0);
  CHECK(s.opacity == 1 && s.words == kXsceneWordsNone && !s.room);
  // The pace ends: visionOS has its half second from then, as after any picture. Its pictures come: nothing is seen
  // of the change.
  in.paced = false;
  for (int i = 0; i < 90; ++i) {
    run(1 / 90.0, i % 2 == 0);
    CHECK(s.opacity == 1);
  }
  // Or they do not come: gone after the half second, no sooner and no later.
  in.paced = true;
  run(5, 0);
  in.paced = false;
  run(0.38, 0);
  CHECK(s.opacity == 1);
  run(0.14, 0);
  CHECK(s.opacity == 0);
  // What was gone for a cause of its own is not brought back by the pace: only a picture does that.
  in.paced = true;
  run(10, 0);
  CHECK(s.opacity == 0 && s.words == kXsceneSilent);
  run(0.5, 45);
  CHECK(s.opacity == 1);
  run(10, 0);
  CHECK(s.opacity == 1);
  // The head is not known: no picture can stand in the room, so it goes, paced or not.
  in.tracked = false;
  run(0.52, 0);
  CHECK(s.opacity == 0 && s.room);
  in.tracked = true;
  // A picture that changes its place is not kept across the change.
  run(0.5, 45);
  CHECK(s.opacity == 1);
  in.cut = true;
  run(1 / 90.0, 0);
  in.cut = false;
  CHECK(s.opacity == 0);
  run(3, 0);
  CHECK(s.opacity == 0);
}

static void test_cut(void) {
  begin(false);
  in.ready = true;
  run(1, 2);
  in.cut = true;
  run(1 / 90.0, 1);
  in.cut = false;
  CHECK(s.opacity < 0.1f);
  run(0.4, 2);
  CHECK(s.opacity == 1);
}

// A session begins, and visionOS is about to move its windows: the first picture waits for that, and only the first.
static void test_settling(void) {
  begin(false);
  in.ready = true;
  in.settling = true;
  run(1.2, 2);
  CHECK(s.opacity == 0 && s.waits && !s.room && s.words == kXsceneWordsNone);
  in.settling = false;
  run(0.4, 2);
  CHECK(s.opacity == 1 && !s.waits && !s.room);
  // A recentre in the middle: the picture stays, and one that is cut fades in at once.
  in.settling = true;
  run(0.5, 2);
  CHECK(s.opacity == 1);
  in.cut = true;
  run(1 / 90.0, 1);
  in.cut = false;
  run(0.4, 2);
  CHECK(s.opacity == 1 && !s.waits);
  // The display was off for a minute. The one long step after it is none of the wait.
  in.now += 60;
  xscene_anew(&s, in.now - 0.01);
  in.tracked = false;  // its first pose takes a moment again
  run(0.1, 0);
  CHECK(!s.room);
  in.tracked = true;
  run(1.1, 2);
  CHECK(s.opacity == 0 && s.waits && s.words == kXsceneWordsNone);
  // visionOS stops meanwhile: then there is nothing to wait for, and the words say so.
  run(2.2, 0);
  CHECK(!s.waits && s.opacity == 0 && s.words == kXsceneSilent);
  // Nobody lets go of the key: it shows all the same.
  run(1.2, 2);
  CHECK(s.waits);
  run(0.7, 2);
  CHECK(s.opacity == 1 && !s.waits);
}

static void test_near(void) {
  const XroomPose head = {xroom_facing(10 * RAD, 0), {0, 0, 0}};
  XroomPose drawn = {xroom_facing(40 * RAD, 0), {0.1f, 0, 0}};
  CHECK(xscene_near(drawn, head));
  drawn.turn = xroom_facing(60 * RAD, 0);
  CHECK(!xscene_near(drawn, head));
  drawn = (XroomPose){head.turn, {0, 0, 0.6f}};
  CHECK(!xscene_near(drawn, head));
}

// The direction from the head to a button's middle: how far up and to the left.
static void to_button(const struct Xboard* b, XroomPose head, int button, float* yaw, float* up, XrayV3* along) {
  float x, y;
  xbtn_place(button, XBOARD_HEIGHT, &x, &y);
  const XrayV3 at = xroom_point(b->pose, xray_v3(x * XBOARD_SCALE, y * XBOARD_SCALE, 0));
  *along = xray_normalize(xray_sub(at, head.at));
  *yaw = atan2f(-along->x, -along->z);
  *up = asinf(along->y);
}

static void test_board(void) {
  float x, y, yaw, up, u, v;
  XrayV3 along;
  xbtn_place(kXbtnHome, XBOARD_HEIGHT, &x, &y);
  const float row = -y;
  struct Xboard b = {0};
  XroomPose head = {xroom_facing(100 * RAD, 5 * RAD), {1, 0.2f, -3}};
  // Waiting: ahead of the wearer, wherever they look, and Leave is where a look at it lands.
  xboard_step(&b, head, true, true, false, row, 0);
  CHECK(b.shown);
  to_button(&b, head, kXbtnLeave, &yaw, &up, &along);
  CHECK(fabsf(yaw - 100 * RAD) < 1 * RAD && fabsf(up - XBOARD_AHEAD) < 1 * RAD);
  CHECK(xboard_hit(&b, head.at, along, &u, &v, NULL));
  CHECK(xbtn_at(kXbtnOffersLeave, u, v, XBOARD_WIDTH, XBOARD_HEIGHT) == kXbtnLeave);
  // The words are above it, not under a button.
  CHECK(xboard_hit(&b, head.at, xray_rotate(xroom_facing(100 * RAD, 0), xray_v3(0, 0, -1)), &u, &v, NULL));
  CHECK(xbtn_at(kXbtnOffersLeave, u, v, XBOARD_WIDTH, XBOARD_HEIGHT) == kXbtnNone);
  // It stays while the wearer looks about, also far away for a moment, and comes along when it has been out of
  // view for a while, but not from a press.
  double t = 0;
  for (; t < 10; t += 0.01) {
    head.turn = xroom_facing((100 + 55 * sinf((float)t * 2)) * RAD, 0);
    xboard_step(&b, head, true, true, false, row, t);
  }
  head.turn = xroom_facing(10 * RAD, 0);
  for (int k = 0; k < 3; ++k) {
    for (double end = t + XBOARD_AWAY_FOR - 0.1; t < end; t += 0.01) xboard_step(&b, head, true, true, false, row, t);
    head.turn = xroom_facing(70 * RAD, 0);
    xboard_step(&b, head, true, true, false, row, t);
    head.turn = xroom_facing(10 * RAD, 0);
  }
  CHECK(fabsf(b.yaw - 100 * RAD) < 1e-3f);
  xboard_step(&b, head, true, true, true, row, t += 20);
  CHECK(fabsf(b.yaw - 100 * RAD) < 1e-3f);
  xboard_step(&b, head, true, true, false, row, t += XBOARD_AWAY_FOR - 0.1);
  CHECK(fabsf(b.yaw - 100 * RAD) < 1e-3f);
  xboard_step(&b, head, true, true, false, row, t += 0.2);
  CHECK(fabsf(b.yaw - 10 * RAD) < 1e-3f);
  // Walked past, it is behind a head that has not turned.
  const XrayV3 there = head.at;
  head.at = xray_add(there, xray_rotate(xroom_facing(10 * RAD, 0), xray_v3(0, 0, -2)));
  xboard_step(&b, head, true, true, false, row, t += XBOARD_AWAY_FOR + 0.1);
  CHECK(xray_length(xray_sub(b.pose.at, head.at)) < 1.1f);
  head.at = there;
  // A recentre brings it at once.
  head.turn = xroom_facing(50 * RAD, 0);
  xboard_anew(&b);
  xboard_step(&b, head, true, true, false, row, t);
  CHECK(fabsf(b.yaw - 50 * RAD) < 1e-3f);

  // visionOS shows: they go down, unseen until the head looks down.
  xboard_step(&b, head, true, false, false, row, t);
  CHECK(!b.shown);
  // Clear of visionOS's own keyboard, whose keys end 52 degrees down (measured).
  for (int k = 0; k < kXbtnCount; ++k) {
    if (!xbtn_offered(kXbtnOffersVision, k)) continue;
    to_button(&b, head, k, &yaw, &up, &along);
    CHECK(up < -60 * RAD);
    CHECK((k == kXbtnHome) == (yaw > 50 * RAD));  // Home is on the left
    CHECK(xboard_hit(&b, head.at, along, &u, &v, NULL));
    CHECK(xbtn_at(kXbtnOffersVision, u, v, XBOARD_WIDTH, XBOARD_HEIGHT) == k);
  }
  // Typing takes a head 30 degrees down: still none.
  head.turn = xroom_facing(50 * RAD, -30 * RAD);
  xboard_step(&b, head, true, false, false, row, t);
  CHECK(!b.shown);
  head.turn = xroom_facing(65 * RAD, -40 * RAD);
  xboard_step(&b, head, true, false, false, row, t);
  CHECK(b.shown && fabsf(b.yaw - 50 * RAD) < 1e-3f);  // it holds still while looked for
  head.turn = xroom_facing(65 * RAD, -30 * RAD);
  xboard_step(&b, head, true, false, false, row, t);
  CHECK(b.shown);
  head.turn = xroom_facing(65 * RAD, 0);
  xboard_step(&b, head, true, false, false, row, t);
  CHECK(!b.shown && fabsf(b.yaw - 65 * RAD) < 1e-3f);
  // The way round behind the wearer is short, not a whole turn.
  head.turn = xroom_facing(175 * RAD, 0);
  xboard_step(&b, head, true, true, false, row, t);
  head.turn = xroom_facing(-175 * RAD, 0);
  xboard_step(&b, head, true, true, false, row, t);
  CHECK(fabsf(b.yaw - 175 * RAD) < 1e-3f);
  // visionOS stops with the tracking gone: there is a board all the same.
  struct Xboard c = {0};
  xboard_step(&c, xroom_none(), false, true, false, row, t);
  CHECK(c.placed && c.shown);
  // It was put anywhere then: it goes to where the wearer looks as soon as that is known.
  xboard_step(&c, head, true, true, false, row, t);
  CHECK(fabsf(c.yaw - remainderf(-175 * RAD, 2 * 3.14159265f)) < 1e-3f);
}

// The key held for visionOS's own recentre: once for each, never short, never left down.
static double now;
static int downs, ups;
static void hold(struct Xrecentre* r, double seconds, bool lives) {
  for (int i = 0; i < (int)(seconds * 90 + 0.5); ++i) {
    now += 1 / 90.0;
    const int k = xrecentre_step(r, now, (int64_t)(now * 1e9), lives);
    downs += k == kXrecentreDown, ups += k == kXrecentreUp;
  }
}
static void test_recentre(void) {
  struct Xrecentre r;
  now = 50;
  xrecentre_init(&r, now);
  hold(&r, 2, true);
  CHECK(!downs && !ups && xrecentre_end(&r) < 0);
  // Told of a jump 0.1 s ahead.
  xrecentre_told(&r, (int64_t)((now + 0.1) * 1e9));
  hold(&r, 0.05, true);
  CHECK(!downs);
  hold(&r, 0.1, true);
  CHECK(downs == 1 && !ups && !xrecentre_home(&r, now));
  hold(&r, 1, true);
  CHECK(!ups);
  hold(&r, 0.3, true);
  CHECK(downs == 1 && ups == 1);
  hold(&r, 5, true);
  CHECK(downs == 1 && ups == 1);
  // visionOS stalls in the middle: the time it does not live is none of the hold.
  xrecentre_told(&r, 0);
  hold(&r, 0.3, true);
  hold(&r, 20, false);
  CHECK(downs == 2 && ups == 1);
  hold(&r, 0.7, true);
  CHECK(ups == 1);
  // A second one meanwhile: another hold, a while after.
  xrecentre_told(&r, 0);
  hold(&r, 0.4, true);
  CHECK(downs == 2 && ups == 2);
  hold(&r, 0.7, true);
  CHECK(downs == 2);
  hold(&r, 2, true);
  CHECK(downs == 3 && ups == 3);
  // Not while it does not live, and not right after a press of Home.
  xrecentre_told(&r, 0);
  hold(&r, 3, false);
  CHECK(downs == 3 && xrecentre_home(&r, now));
  hold(&r, 0.9, true);
  CHECK(downs == 3);
  hold(&r, 0.3, true);
  CHECK(downs == 4);
  // The end of the session a moment later: it stays down for the rest.
  const double left = xrecentre_end(&r);
  CHECK(left > 0.9 && left < 1.2 && xrecentre_end(&r) < 0);
  // A key that could not be sent is tried again.
  xrecentre_init(&r, now);
  xrecentre_told(&r, 0);
  CHECK(xrecentre_step(&r, now, 1, true) == kXrecentreDown);
  xrecentre_missed(&r);
  CHECK(xrecentre_step(&r, now, 2, true) == kXrecentreDown);
}

// Asked for by the board's Home View: the key waits until the head is up, for a while, and is forgotten after that.
static void look(struct Xrecentre* r, double seconds, bool tracked, float up) {
  for (int i = 0; i < (int)(seconds * 90 + 0.5); ++i) {
    xrecentre_look(r, now, tracked, up);
    hold(r, 1 / 90.0, true);
  }
}
static void test_recentre_asked(void) {
  struct Xrecentre r;
  downs = ups = 0;
  xrecentre_init(&r, now);
  look(&r, 2, true, 0);
  CHECK(!downs);
  xrecentre_ask(&r, now);
  look(&r, 3, true, -60 * RAD);
  look(&r, 1, false, 0);     // not known: not up
  look(&r, 0.1, true, 0);    // no more than a nod
  look(&r, 2, true, -25 * RAD);
  CHECK(!downs && r.asked && !xrecentre_moves(&r));  // the picture is not held back for it
  look(&r, 0.3, true, 5 * RAD);
  CHECK(downs == 1 && !ups && !r.asked);
  look(&r, 3, true, -60 * RAD);  // the hold goes on, wherever the head goes
  CHECK(downs == 1 && ups == 1);
  // Down for good: nothing, also as the head comes up at last.
  xrecentre_ask(&r, now);
  look(&r, XRECENTRE_FORGET + 0.1, true, -60 * RAD);
  CHECK(!r.asked);
  look(&r, 3, true, 0);
  CHECK(downs == 1);
  // Home meanwhile is what the wearer wants instead.
  xrecentre_ask(&r, now);
  look(&r, 1, true, -60 * RAD);
  CHECK(xrecentre_home(&r, now));
  look(&r, 3, true, 0);
  CHECK(downs == 1);
  // The session ends before: nothing is held.
  xrecentre_ask(&r, now);
  CHECK(xrecentre_end(&r) < 0 && !r.asked);
}

int main(void) {
  test_start();
  test_halt();
  test_lost();
  test_paced();
  test_cut();
  test_settling();
  test_near();
  test_board();
  test_recentre();
  test_recentre_asked();
  if (failures) return fprintf(stderr, "scene_test: %d failed\n", failures), 1;
  puts("scene_test: ok");
  return 0;
}
