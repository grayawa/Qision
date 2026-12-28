// SPDX-License-Identifier: GPL-3.0-or-later

// visionOS's Digital Crown, turned by a hand in full VR (xr_full.h): PICO OS keeps the headset's own
// crown for itself. The wearer pinches the board's Immersion (xr_buttons.h) and moves the hand to the
// right for more, to the left for less, or along the round dial: clockwise for more, back for less. A
// controller's trigger and its hand do the same. What comes out are units of the crown, as ikernel counts
// them.
//
// Which way is more: at first to the right. It turns with the hand, a little with each bit of way, so that
// an arc counts in nearly all its length and what goes back along it is less. Only a way that is mostly
// along it turns it, and never a hand that rests. It starts as right, so an arc is clockwise if it goes
// over the top or begins there: a hand that starts at the dial's right edge and goes straight down has not
// said yet which way round it means, and its way on to the left is less, as any way to the left is.
//
// visionOS (docs/vision/full-vr.md) shows a dial once the crown turns and hides it half a second
// after the last turn. Beside it is the volume's, which takes the turns while it is looked at, so the
// eyes are visionOS's again while this is held. A dial moves after the first 70 units, then by 0.003 of
// its range for each. On a crown that is a flick of the finger, for a hand it would be 5 cm in which nothing
// answers: they are sent along with the hand's first way. A hand that rests goes on turning by one unit,
// there and back, which keeps the dial open and those 70 paid. Plain functions, checked by
// app/xr/tests/buttons_test.c.
#pragma once
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>

#include "xr_ray.h"

#define XCROWN_NOTCH 20       // units (kCrownUnitsPerNotch, kernel/vision_input.h)
#define XCROWN_UNIT 0.00075f  // the hand's way for one (metres): the dial's whole range is 25 cm
#define XCROWN_FIRST 70       // units before a dial moves (SurfBoardUI's DialInitialRotationThreshold)
#define XCROWN_START 0.005f   // the hand has set out: further than closing the fingers moves it
#define XCROWN_PLAY 0.0015f   // a hand's tremor turns nothing
#define XCROWN_JUMP 0.15f     // further than this from one frame to the next is the tracking's jump, not the hand's
#define XCROWN_REST 0.25      // seconds without a turn: well within the dial's half second
#define XCROWN_LOST 0.5       // seconds a hand may be out of sight without letting go
#define XCROWN_LINE 0.006f    // which way the hand goes is told by what it pulls behind it on a line so long: no tremor turns that
#define XCROWN_BEND 0.01f     // the way of it (metres) in which "more" comes round to the hand's by two thirds
#define XCROWN_ALONG 1.05f    // radians: a way further off than this turns nothing round
#define XCROWN_PI 3.14159265f
#define XCROWN_ARC 0.6f       // radians: an arc, by what the log says

struct Xcrown {
  bool on, turned;
  bool moved;          // the hand has set out, and the dial's first units are owed or paid
  XrayV3 from;         // follows the hand, by the play behind it
  XrayV3 line;         // and by the line behind it
  XrayV3 right, up;    // what an arc is measured on
  float bend;          // how far "more" has turned from right (radians, clockwise)
  float most;          // and the furthest it ever had, either way
  float at;            // how far the hand has gone for more
  float owed;          // units not sent yet
  double said;         // when the last ones went
  bool gone;           // out of sight
  double since;        // from when on
};

static inline float xcrown_dot(XrayV3 a, XrayV3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

// right: a level direction, the wearer's. Up is up and away from the wearer alike, so that an arc counts in an upright
// circle, as the dial is, in a flat one, as a hand's over a table, and in all between.
static inline void xcrown_begin(struct Xcrown* c, XrayV3 at, XrayV3 right) {
  const XrayV3 ahead = {right.z, 0, -right.x};
  *c = (struct Xcrown){.on = true, .from = at, .line = at, .right = right,
                       .up = xray_add(xray_v3(0, 0.95f, 0), xray_scale(ahead, 0.8f))};
}

// Whether a hand that is out of sight still holds on.
static inline bool xcrown_waits(struct Xcrown* c, bool tracked, double now) {
  if (!c->on || tracked) return c->gone = false;
  if (!c->gone) c->since = now;
  c->gone = true;
  return now - c->since < XCROWN_LOST;
}

// What pulls a point behind it on a line so long, on x and y: how far the point has moved with it. Negative: a jump.
static inline float xcrown_pull(const struct Xcrown* c, XrayV3 at, XrayV3* point, float line, float* x, float* y) {
  const XrayV3 d = xray_sub(at, *point);
  *x = xcrown_dot(d, c->right), *y = xcrown_dot(d, c->up);
  const float off = sqrtf(*x * *x + *y * *y);
  if (off > XCROWN_JUMP) return -1;
  if (off <= line) return 0;
  *point = xray_add(*point, xray_scale(d, (off - line) / off));
  return off - line;
}

// The hand's way since the last frame: how much of it is for more (metres).
static inline float xcrown_way(struct Xcrown* c, XrayV3 at) {
  float x, y;
  const float way = xcrown_pull(c, at, &c->from, XCROWN_PLAY, &x, &y);
  if (way < 0) c->line = c->from = at;  // no way of the hand's
  if (way <= 0) return 0;
  const float along = way * cosf(atan2f(-y, x) - c->bend);  // clockwise is down from right
  const float pulled = xcrown_pull(c, at, &c->line, XCROWN_LINE, &x, &y);
  if (pulled <= 0) return along;
  float to = remainderf(atan2f(-y, x) - c->bend, 2 * XCROWN_PI);
  const bool less = fabsf(to) > XCROWN_PI / 2;
  if (less) to = remainderf(to - XCROWN_PI, 2 * XCROWN_PI);
  if (fabsf(to) > XCROWN_ALONG) return along;
  // More goes round clockwise, less the other way, and either undoes what the other has turned.
  const float want = c->bend + to * (1 - expf(-pulled / XCROWN_BEND));
  c->bend = less ? fminf(want, fmaxf(c->bend, 0)) : fmaxf(want, fminf(c->bend, 0));
  if (fabsf(c->bend) > c->most) c->most = fabsf(c->bend);
  return along;
}

// One frame at time now (seconds), the hand at `at` (null: out of sight). Returns the units to send.
static inline int xcrown_step(struct Xcrown* c, const XrayV3* at, double now) {
  if (at) {
    const float way = xcrown_way(c, *at);
    c->at += way;
    c->owed += way / XCROWN_UNIT;
  }
  if (!c->moved && fabsf(c->at) >= XCROWN_START) {
    c->moved = true;
    c->owed += copysignf(XCROWN_FIRST, c->at);
  }
  int units = (int)c->owed;
  if (abs(units) > XCROWN_NOTCH) units = units < 0 ? -XCROWN_NOTCH : XCROWN_NOTCH;  // a notch at a time, as a wheel would
  // At rest: one unit, which is owed back and goes back in the next frame.
  if (!units && (!c->turned || now - c->said >= XCROWN_REST)) units = c->owed < 0 ? -1 : 1;
  if (!units) return 0;
  c->owed -= units;
  c->said = now;
  c->turned = true;
  return units;
}
