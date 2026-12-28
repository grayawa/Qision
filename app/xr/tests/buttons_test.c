// SPDX-License-Identifier: GPL-3.0-or-later

// Checks the OpenXR host's own controls (app/xr/jni/xr_buttons.h) on a computer:
//   cc -O1 -Wall -o /tmp/buttons_test app/xr/tests/buttons_test.c -lm && /tmp/buttons_test
#include <stdio.h>
#include <stdlib.h>

#include "../jni/xr_buttons.h"
#include "../jni/xr_crown.h"
#include "../jni/xr_vision.h"

static int failures;

#define CHECK(cond)                                         \
  do {                                                      \
    if (!(cond)) {                                          \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++failures;                                           \
    }                                                       \
  } while (0)

enum { kNone = kXbtnNone, kHome = kXbtnHome, kImmersion = kXbtnImmersion, kLeave = kXbtnLeave };

// The eyes on `look`, the right hand pinching or not, no controller.
static struct XbtnFrame gaze(int look, bool pinch) {
  return (struct XbtnFrame){.look = look, .look_before = look, .pinch = {false, pinch}, .lost = {true, false},
                            .aim = {kNone, kNone}, .free = true};
}

static int step(struct XbtnState* s, struct XbtnFrame f) { return xbtn_step(s, &f); }

static void test_place(void) {
  const float w = 1.08f, h = 0.5f;  // the board's (xr_scene.h)
  const int vision = kXbtnOffersVision, leave = kXbtnOffersLeave;
  float x, y;
  for (int b = 0; b < kXbtnCount; ++b) {
    const int offers = b == kLeave ? leave : vision;
    xbtn_place(b, h, &x, &y);
    const float u = x / w + 0.5f, v = 0.5f - y / h, out = b == kHome ? -1 : 1;
    CHECK(xbtn_at(offers, u, v, w, h) == b && (u < 0 || u > 1 || v < 0 || v > 1));
    // Where it is not offered there is none, or another that is.
    CHECK(xbtn_at(kXbtnOffersNone, u, v, w, h) == kNone);
    CHECK(xbtn_at(b == kLeave ? vision : leave, u, v, w, h) != b);
    CHECK(y + XBTN_HEIGHT / 2 < -h / 2);  // clear of the board
    // Past its outer side, but within the margin; and well past it.
    CHECK(xbtn_at(offers, (x + out * (XBTN_WIDTH / 2 + 0.03f)) / w + 0.5f, v, w, h) == b);
    CHECK(xbtn_at(offers, (x + out * (XBTN_WIDTH / 2 + 0.06f)) / w + 0.5f, v, w, h) == kNone);
  }
  // Between the two is one or the other, never both: the margins do not meet.
  CHECK(2 * XBTN_MARGIN <= XBTN_GAP);
  // The board, up to its bottom edge, is no button.
  CHECK(xbtn_at(vision, 0.45f, 1, w, h) == kNone && xbtn_at(vision, 0.5f, 0.5f, w, h) == kNone);
  CHECK(xbtn_at(leave, 0.5f, 1, w, h) == kNone && xbtn_at(leave, 0.5f, 0.5f, w, h) == kNone);
  // Home on the left, Immersion on the right.
  float home, immersion;
  xbtn_place(kHome, h, &home, &y);
  xbtn_place(kImmersion, h, &immersion, &y);
  CHECK(home == -0.5f * (XBTN_WIDTH + XBTN_GAP) && immersion == -home);
  // Leave below the middle of the words.
  xbtn_place(kLeave, h, &x, &y);
  CHECK(x == 0);
}

static void test_pinch(void) {
  struct XbtnState s;
  xbtn_init(&s);
  // The screen: nothing lit, visionOS has the input.
  CHECK(step(&s, gaze(kNone, false)) == kNone && !s.takes && !s.lit[kHome] && !s.lit[kImmersion]);
  // Looked at: lit, and the gaze is not visionOS's. Looking never acts.
  for (int i = 0; i < 200; ++i) CHECK(step(&s, gaze(kHome, false)) == kNone);
  CHECK(s.takes && s.lit[kHome] && !s.lit[kImmersion]);
  // It acts as the pinch opens, once, and that frame is not visionOS's either.
  CHECK(step(&s, gaze(kHome, true)) == kNone && s.takes);
  CHECK(step(&s, gaze(kHome, true)) == kNone);
  CHECK(step(&s, gaze(kHome, false)) == kHome && s.takes);
  CHECK(step(&s, gaze(kHome, false)) == kNone);
  // Closed on one, opened on the other or on the screen: nothing. Not lit meanwhile.
  step(&s, gaze(kImmersion, true));
  CHECK(step(&s, gaze(kHome, true)) == kNone && !s.lit[kHome] && !s.lit[kImmersion] && s.takes);
  CHECK(step(&s, gaze(kHome, false)) == kNone);
  step(&s, gaze(kImmersion, true));
  CHECK(step(&s, gaze(kNone, true)) == kNone && s.takes);  // still not visionOS's
  CHECK(step(&s, gaze(kNone, false)) == kNone && !s.takes);
  // Closed on the screen, opened on a button: nothing.
  step(&s, gaze(kNone, true));
  CHECK(step(&s, gaze(kHome, false)) == kNone);
}

static void test_eyes_move_on(void) {
  struct XbtnState s;
  xbtn_init(&s);
  // The eyes leave as the fingers close, and as they open: it was the button's.
  struct XbtnFrame f = gaze(kHome, true);
  f.look = kNone;
  CHECK(step(&s, f) == kNone && s.pointer == 1 && s.takes);
  f.pinch[1] = false;
  CHECK(step(&s, f) == kHome);
  // The other way about: a pinch meant for the screen goes to visionOS, though the eyes are on a
  // button already.
  f = gaze(kHome, true);
  f.look_before = kNone;
  CHECK(step(&s, f) == kNone && s.pointer < 0 && !s.takes);
}

static void test_drag_over(void) {
  struct XbtnState s;
  xbtn_init(&s);
  // A drag on the screen while the eyes pass over a button: visionOS keeps it, nothing lights.
  step(&s, gaze(kNone, true));
  struct XbtnFrame f = gaze(kHome, true);
  f.free = false;
  CHECK(step(&s, f) == kNone && !s.takes && !s.lit[kHome]);
  // The other hand cannot press meanwhile.
  f.lost[0] = false, f.pinch[0] = true;
  CHECK(step(&s, f) == kNone && s.pointer < 0);
  f.pinch[0] = false;
  CHECK(step(&s, f) == kNone);
}

static void test_lost_and_cancelled(void) {
  struct XbtnState s;
  xbtn_init(&s);
  step(&s, gaze(kImmersion, true));
  struct XbtnFrame f = gaze(kImmersion, false);
  f.lost[1] = true;
  CHECK(step(&s, f) == kNone && s.pointer < 0);
  // A recentre in the middle: the same pinch opening does nothing, the next one does.
  step(&s, gaze(kImmersion, true));
  xbtn_cancel(&s);
  CHECK(step(&s, gaze(kImmersion, true)) == kNone && s.pointer < 0);
  CHECK(step(&s, gaze(kImmersion, false)) == kNone);
  step(&s, gaze(kImmersion, true));
  CHECK(step(&s, gaze(kImmersion, false)) == kImmersion);
}

static void test_controller(void) {
  struct XbtnState s;
  xbtn_init(&s);
  // The left controller's ray on Home, the eyes on the screen: lit, and the look stays visionOS's.
  struct XbtnFrame f = gaze(kNone, false);
  f.aim[0] = kHome;
  CHECK(step(&s, f) == kNone && s.lit[kHome] && !s.takes);
  f.trigger[0] = true;
  CHECK(step(&s, f) == kNone && s.takes);
  // The right one's trigger on Immersion meanwhile is nothing.
  f.aim[1] = kImmersion, f.trigger[1] = true;
  CHECK(step(&s, f) == kNone && s.button == kHome && !s.lit[kImmersion]);
  f.trigger[1] = false;
  CHECK(step(&s, f) == kNone);
  f.trigger[0] = false;
  CHECK(step(&s, f) == kHome);
  // Slid off before letting go: nothing.
  f.trigger[0] = true;
  step(&s, f);
  f.aim[0] = kNone, f.trigger[0] = false;
  CHECK(step(&s, f) == kNone);
}

static void test_menu(void) {
  struct XmenuState m = {0};
  CHECK(!xmenu_step(&m, false));
  // Home, as it is let go, once.
  CHECK(!xmenu_step(&m, true) && !xmenu_step(&m, true));
  CHECK(xmenu_step(&m, false) && !xmenu_step(&m, false));
  // Focus lost in the middle: that press is nothing, the next one is Home.
  xmenu_step(&m, true);
  xmenu_cancel(&m);
  CHECK(!xmenu_step(&m, true) && !xmenu_step(&m, false));
  xmenu_step(&m, true);
  CHECK(xmenu_step(&m, false));
}

// The hand of test_crown, x metres to the right of where it took hold, for some 90ths of a second.
static double clock_;
static int turn(struct Xcrown* c, float x, int frames) {
  int sum = 0;
  for (int i = 0; i < frames; ++i) {
    const XrayV3 at = xray_v3(0.1f, 1.2f, -0.4f - x);
    sum += xcrown_step(c, &at, clock_ += 1 / 90.0);
  }
  return sum;
}

static void test_crown(void) {
  struct Xcrown c = {0};
  const XrayV3 from = {0.1f, 1.2f, -0.4f};
  clock_ = 10;
  xcrown_begin(&c, from, xray_v3(0, 0, -1));
  // Held and not moved: the dial opens at once and stays, a unit up and one down, never more.
  int ups = 0, sum = 0, worst = 0;
  double last = clock_, longest = 0;
  for (int i = 0; i < 900; ++i) {
    const XrayV3 at = xray_add(from, xray_v3(0, 0, i % 2 ? 0.001f : -0.001f));  // a tremor
    const int units = xcrown_step(&c, &at, clock_ += 1 / 90.0);
    if (!i) CHECK(units == 1);
    if (units) {
      if (clock_ - last > longest) longest = clock_ - last;
      last = clock_;
    }
    ups += units > 0, sum += units;
    if (abs(sum) > worst) worst = abs(sum);
  }
  CHECK(ups > 30 && worst == 1 && longest < 0.3);
  CHECK(!c.moved);
  // 2 cm to the right: the dial's first 70 units have gone, a notch at a time, and it has begun to move.
  for (int i = 1; i <= 27; ++i) {
    const int units = turn(&c, 0.02f * i / 27, 1);
    CHECK(units >= -1 && units <= XCROWN_NOTCH);
    sum += units;
  }
  CHECK(c.moved && abs(sum - XCROWN_FIRST - 25) <= 3);
  // On to 30 cm in a second and a half: step by step, and those 70 once.
  int most = 0;
  for (int i = 1; i <= 135; ++i) {
    const int units = turn(&c, 0.02f + 0.28f * i / 135, 1);
    CHECK(units >= 0 || units == -1);
    if (units > most) most = units;
    sum += units;
  }
  CHECK(abs(sum - XCROWN_FIRST - 400) <= 4 && most <= 4);  // 4 units: 1.2 % of the range
  // Back again, as far. What a hand does up, down or ahead is nothing but the play it had left (1.5 mm, and the unit of rest).
  for (int i = 134; i >= 0; --i) sum += turn(&c, 0.30f * i / 135, 1);
  CHECK(abs(sum - XCROWN_FIRST) <= 4);
  const XrayV3 up = xray_add(from, xray_v3(0.1f, 0.14f, 0));
  int off = 0;
  for (int i = 0; i < 90; ++i) off += xcrown_step(&c, &up, clock_ += 1 / 90.0);
  CHECK(abs(off) <= 3);
  // Out of sight for a moment: it holds on, the dial stays, and where the hand comes back, far away, is no turn.
  off = 0;
  for (int i = 0; i < 40; ++i) {
    CHECK(xcrown_waits(&c, false, clock_));
    off += xcrown_step(&c, NULL, clock_ += 1 / 90.0);
  }
  CHECK(xcrown_waits(&c, true, clock_) == false && !c.gone);
  off += turn(&c, 0.25f, 20);
  CHECK(abs(off) <= 1);
  CHECK(turn(&c, 0.30f, 10) > 60);  // and on from there
  // To the left first: the 70 are to the left.
  struct Xcrown less = {0};
  xcrown_begin(&less, from, xray_v3(0, 0, -1));
  CHECK(abs(turn(&less, -0.02f, 60) + XCROWN_FIRST + 25) <= 3);
  // For longer: it has let go.
  CHECK(xcrown_waits(&c, false, clock_) && !xcrown_waits(&c, false, clock_ + 0.51));
}

// A hand on a circle: lean radians back from upright (a quarter turn: flat, as over a table), from one hour of the dial by
// so many, clockwise, at 0.4 m/s. mm: its tremor.
static XrayV3 hand_;
static float tremble(float mm) { return mm * 0.001f * (2.0f * (float)rand() / (float)RAND_MAX - 1); }
static int still(struct Xcrown* c, float mm, int frames, int* worst) {
  int sum = 0;
  for (int i = 0; i < frames; ++i) {
    const XrayV3 at = xray_add(hand_, xray_v3(tremble(mm), tremble(mm), tremble(mm)));
    sum += xcrown_step(c, &at, clock_ += 1 / 90.0);
    if (worst && abs(sum) > *worst) *worst = abs(sum);
  }
  return sum;
}
static int arc(struct Xcrown* c, float radius, float lean, float from, float hours, float mm) {
  const float hour = 0.5235988f;
  const int frames = 1 + (int)(fabsf(hours) * hour * radius / 0.4f * 90);
  const XrayV3 start = hand_;
  int sum = 0;
  for (int i = 1; i <= frames; ++i) {
    const float a = (from + hours * i / frames) * hour, b = from * hour;
    const float x = radius * (sinf(a) - sinf(b)), y = radius * (cosf(a) - cosf(b));
    hand_ = xray_add(start, xray_v3(x, y * cosf(lean), -y * sinf(lean)));
    sum += still(c, mm, 1, NULL);
  }
  return sum + still(c, mm, 45, NULL);  // what is owed is sent, a notch a frame
}

// Along the round dial: clockwise is more, the way back less, whatever the plane and the size of the arc.
static void test_arc(void) {
  static const float radii[] = {0.03f, 0.04f, 0.06f, 0.10f};
  for (int k = 0; k < 4 * 4 * 2; ++k) {
    const float r = radii[k & 3], lean = (float)(k >> 2 & 3) * 0.5235988f, mm = k >> 4 ? 1 : 0;
    const float half = 3.14159f * r / XCROWN_UNIT;  // the units of half a round
    struct Xcrown c = {0};
    hand_ = xray_v3(0.1f, 1.2f, -0.4f);
    xcrown_begin(&c, hand_, xray_v3(1, 0, 0));
    const int there = arc(&c, r, lean, 0, 6, mm) - XCROWN_FIRST;
    CHECK(there > 0.70f * half && there < 1.15f * half);
    CHECK(c.most > XCROWN_ARC);
    const int back = arc(&c, r, lean, 6, -6, mm);
    CHECK(back < -0.70f * half && abs(there + back) < 0.05f * half + 4);
    // Two whole rounds, and none of it goes back.
    xcrown_begin(&c, hand_, xray_v3(1, 0, 0));
    CHECK(arc(&c, r, lean, 0, 24, mm) - XCROWN_FIRST > 4 * 0.70f * half);
    // Over the top from the left, and the other way round: less.
    xcrown_begin(&c, hand_, xray_v3(1, 0, 0));
    CHECK(arc(&c, r, lean, -3, 6, mm) - XCROWN_FIRST > 0.65f * half);
    xcrown_begin(&c, hand_, xray_v3(1, 0, 0));
    CHECK(arc(&c, r, lean, 0, -6, mm) + XCROWN_FIRST < -0.70f * half);
  }
}

// Where an arc has stopped the hand rests, and trembles: nothing turns by it, and more stays more.
static void test_arc_rests(void) {
  for (int hours = 0; hours <= 12; ++hours) {
    struct Xcrown c = {0};
    hand_ = xray_v3(0.1f, 1.2f, -0.4f);
    xcrown_begin(&c, hand_, xray_v3(1, 0, 0));
    arc(&c, 0.05f, 0.3f, 0, (float)hours, 0);
    const float bend = c.bend;
    int worst = 0;
    still(&c, 0.5f, 900, &worst);
    CHECK(worst <= 3);
    still(&c, 3, 900, &worst);
    CHECK(worst <= 12 && fabsf(c.bend - bend) < 0.2f);  // 9 mm
    if (hours) CHECK(arc(&c, 0.05f, 0.3f, (float)hours, 2, 0) > 40);
  }
}

// A straight move to the right is what it was: 25 cm for the whole range, also with a hand that trembles or goes a bit
// up or down on its way.
static void test_straight(void) {
  for (int slope = -2; slope <= 2; ++slope) {
    struct Xcrown c = {0};
    hand_ = xray_v3(0.1f, 1.2f, -0.4f);
    xcrown_begin(&c, hand_, xray_v3(1, 0, 0));
    int sum = 0;
    for (int i = 0; i < 90; ++i) {
      hand_ = xray_add(hand_, xray_v3(0.25f / 90, 0.25f / 90 * 0.15f * (float)slope, 0));
      sum += still(&c, 1, 1, NULL);
    }
    sum += still(&c, 1, 45, NULL) - XCROWN_FIRST;
    CHECK(abs(sum - 333) < 17);
    if (abs(slope) < 2) CHECK(c.most < XCROWN_ARC);
  }
}

// Home, held: once, after a while, and never where the press was too short, called off or another button's.
static void test_hold(void) {
  struct XbtnState s;
  struct XbtnHold h = {0};
  xbtn_init(&s);
  double now = 5;
  int holds = 0, homes = 0;
  for (int i = 0; i < 40; ++i) homes += step(&s, gaze(kHome, true)) == kHome, holds += xbtn_hold(&h, &s, now += 1 / 90.0);
  homes += step(&s, gaze(kHome, false)) == kHome, holds += xbtn_hold(&h, &s, now += 1 / 90.0);
  CHECK(homes == 1 && holds == 0);
  for (int i = 0; i < 180; ++i) {
    homes += step(&s, gaze(kHome, true)) == kHome;
    const bool held = xbtn_hold(&h, &s, now += 1 / 90.0);
    if (held) CHECK(i > 50 && i < 60);
    holds += held;
  }
  homes += step(&s, gaze(kHome, false)) == kHome, holds += xbtn_hold(&h, &s, now += 1 / 90.0);
  CHECK(homes == 1 && holds == 1);  // that press is no Home as well
  for (int i = 0; i < 180; ++i) step(&s, gaze(kImmersion, true)), holds += xbtn_hold(&h, &s, now += 1 / 90.0);
  CHECK(holds == 1 && s.button == kImmersion);
  step(&s, gaze(kImmersion, false));
  CHECK(!xbtn_hold(&h, &s, now += 1 / 90.0));
  CHECK(step(&s, gaze(kHome, true)) == kNone && !xbtn_hold(&h, &s, now += 1 / 90.0));  // the next one starts anew
  CHECK(!xbtn_hold(&h, &s, now += 0.5));
  CHECK(step(&s, gaze(kHome, false)) == kHome);
}

// Leave, as xr_full.h drives it: 90 frames a second, the eyes on `look`. How often it acted.
static struct XbtnState ls;
static struct XbtnLeave ll;
static double lt;
static int leave(int look, bool pinch, double seconds) {
  int acts = 0;
  for (int i = 0; i < (int)(seconds * 90 + 0.5); ++i) {
    lt += 1 / 90.0;
    struct XbtnFrame f = gaze(xbtn_leave_hears(&ll, true, lt) ? look : kNone, pinch);
    CHECK(step(&ls, f) == kNone);  // never by letting go
    acts += xbtn_leave(&ll, &ls, &f, lt);
    CHECK(ll.filled >= 0 && ll.filled <= 1 && !(ll.filled > 0 && ll.says));
  }
  return acts;
}
static void leave_comes(void) {
  xbtn_init(&ls);
  ll = (struct XbtnLeave){0};
  lt += 100;
}

static void test_leave(void) {
  // A pinch that began before it came, or as it came, however long it is held; and the next one counts.
  leave_comes();
  CHECK(!leave(kLeave, true, 10) && !ll.says && !ll.filled);
  CHECK(!leave(kLeave, false, 0.2) && ls.lit[kLeave] && !ll.filled);
  CHECK(!leave(kLeave, true, 1.4) && ll.filled > 0.9f);
  CHECK(leave(kLeave, true, 0.2) == 1);
  CHECK(!leave(kLeave, true, 5) && !leave(kLeave, false, 1) && !ll.says);  // once
  // One that begins in the first two seconds is nothing, and one after that is one.
  leave_comes();
  CHECK(!leave(kLeave, false, 1.8) && !leave(kLeave, true, 4) && !leave(kLeave, false, 0.1));
  CHECK(leave(kLeave, true, 1.6) == 1);
  // Short ones, as many as there are, only make it say how; the word goes again.
  leave_comes();
  leave(kLeave, false, 2.1);
  for (int i = 0; i < 20; ++i) {
    CHECK(!leave(kLeave, true, 0.3) && !ll.says);
    CHECK(!leave(kLeave, false, 0.3) && ll.says);
  }
  CHECK(!leave(kLeave, false, 3) && ll.says);
  CHECK(!leave(kLeave, false, 1) && !ll.says);
  // A blink on the way is nothing; the eyes elsewhere call it off, and looking back does not go on with it.
  CHECK(!leave(kLeave, true, 0.7) && !leave(kNone, true, 0.2) && leave(kLeave, true, 0.7) == 1);
  leave(kLeave, false, 0.5);
  CHECK(!leave(kLeave, true, 1) && !leave(kNone, true, 0.4) && ll.says && !leave(kLeave, true, 3));
  // The hand is lost: called off.
  leave(kLeave, false, 0.5);
  CHECK(!leave(kLeave, true, 1));
  struct XbtnFrame f = gaze(kLeave, false);
  f.lost[1] = true;
  step(&ls, f);
  CHECK(!xbtn_leave(&ll, &ls, &f, lt) && !ll.filled);
  // The display slept: it comes anew, and with it the two seconds.
  leave_comes();
  leave(kLeave, false, 3);
  lt += 60;
  CHECK(!leave(kLeave, true, 5));
  // A controller's trigger, the same.
  leave_comes();
  leave(kNone, false, 3);
  int acts = 0;
  for (int i = 0; i < 140; ++i) {
    f = gaze(kNone, false);
    f.aim[0] = kLeave, f.trigger[0] = true;
    lt += 1 / 90.0;
    xbtn_leave_hears(&ll, true, lt);
    step(&ls, f);
    const bool now = xbtn_leave(&ll, &ls, &f, lt);
    if (now) CHECK(i > 130);
    acts += now;
  }
  CHECK(acts == 1);
}

// With visionOS's side (xr_vision.h), as xr_host.c joins them: what reaches it around a press.
static void test_with_vision(void) {
  struct XvisInput in = {0};
  float f[kXvisFloats];
  const XrayV3 head = {0, 0, 0};
  const struct XvisRay g = {0, {0, 0, 0}, {0, 0, -1}};
  struct XvisHand hands[2] = {{false, false, {0, 0, 0}}, {true, false, {0.2f, -0.3f, -0.4f}}};
  CHECK(xvis_step(&in, 0, &g, &g, &head, hands, f) == (kXvisRoom | kXvisRight));
  // The eyes reach a button: the state ends, once.
  CHECK(xvis_pause(&in, hands, f) == (kXvisRoom | kXvisEnded) && xvis_pause(&in, hands, f) == -1);
  // A pinch that begins there is never visionOS's, also where the eyes leave before it opens.
  hands[1].pinching = true;
  CHECK(xvis_pause(&in, hands, f) == -1);
  CHECK(xvis_step(&in, 0, &g, &g, &head, hands, f) == (kXvisRoom | kXvisRight));
  hands[1].pinching = false;
  CHECK(xvis_step(&in, 0, &g, &g, &head, hands, f) == (kXvisRoom | kXvisRight));
  // One frame on a button with open fingers does not cost the pinch that comes right after it.
  xvis_pause(&in, hands, f);
  hands[1].pinching = true;
  CHECK(xvis_step(&in, 0, &g, &g, &head, hands, f) == (kXvisRoom | kXvisRight | kXvisRightPinch));
}

int main(void) {
  test_place();
  test_pinch();
  test_eyes_move_on();
  test_drag_over();
  test_lost_and_cancelled();
  test_controller();
  test_menu();
  test_crown();
  test_arc();
  test_arc_rests();
  test_straight();
  test_hold();
  test_leave();
  test_with_vision();
  if (failures) {
    fprintf(stderr, "buttons_test: %d failed\n", failures);
    return 1;
  }
  printf("buttons_test: ok\n");
  return 0;
}
