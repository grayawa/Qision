// SPDX-License-Identifier: GPL-3.0-or-later

// Checks the nine points of the eye tracking's check (app/xr/jni/xr_gaze_check.h) on a computer:
//   cc -O1 -Wall -o /tmp/gaze_check_test app/xr/tests/gaze_check_test.c -lm && /tmp/gaze_check_test
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../jni/xr_gaze_check.h"

static int failures;

#define CHECK(cond)                                         \
  do {                                                      \
    if (!(cond)) {                                          \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++failures;                                           \
    }                                                       \
  } while (0)
#define RAD 0.01745329f

static struct XgazeCheck c;
static double took;

// A wearer whose gaze is off by `across`, `up` degrees, by `places` more at each point (each its own way), by
// `looks` more at each look, and strays by `noise` before the filter; who sees `seen` looks of eighteen.
struct Wearer {
  float across, up, places, looks, noise;
  int seen;
  XrayV3 origin;
};
static void wearer(struct Wearer w) {
  XroomPose head = {xroom_times(xroom_facing(40 * RAD, -20 * RAD), (XrayQuat){0, 0, sinf(0.05f), cosf(0.05f)}), {1, 1.6f, -2}};
  double now = 100;
  xgaze_begin(&c, now, head);
  int point = 0, last = -1, shown = 0;
  while (point >= 0 && now < 200) {
    const XrayV3 from = xroom_point(head, w.origin), to = xray_sub(xgaze_place(&c, point), from);
    float a, b;
    xgaze_seen(&c, to, &a, &b);
    const float n = w.noise * ((rand() % 2) ? 1 : -1);
    // Nine ways evenly around the circle; the looks at a point go opposite ways, along up.
    const float x = w.across + w.places * cosf(40 * RAD * point);
    const float y = w.up + w.places * sinf(40 * RAD * point) + (c.look < kGazePoints ? w.looks : -w.looks);
    const XrayV3 filtered = xray_rotate(c.head.turn, xray_rotate(xroom_facing(-(a + x / cosf(b * RAD)) * RAD, (b + y) * RAD), xray_v3(0, 0, -1)));
    const XrayV3 raw = xray_rotate(c.head.turn, xray_rotate(xroom_facing(-(a + x / cosf(b * RAD)) * RAD, (b + y + n) * RAD), xray_v3(0, 0, -1)));
    point = xgaze_step(&c, now, head, c.look < w.seen, from, raw, filtered);
    if (point != last) ++shown, last = point;
    now += 1 / 90.0;
    head.turn = xroom_times(xroom_facing(0.0001f, 0), head.turn);  // the head is never quite still
  }
  CHECK(shown == kGazeLooks + 1 && !c.on);
  took = now - 100;
}

static int is(float a, float b) { return fabsf(a - b) < 0.06f; }

int main(void) {
  char text[kGazeText];
  // Every point comes twice, and never twice in a row.
  int times[kGazePoints] = {0};
  for (int i = 0; i < kGazeLooks; ++i) {
    ++times[xgaze_point(i)];
    CHECK(!i || xgaze_point(i) != xgaze_point(i - 1));
  }
  for (int i = 0; i < kGazePoints; ++i) CHECK(times[i] == 2);

  wearer((struct Wearer){.seen = 18});
  CHECK(c.done && c.worst < 0.05f && took < 39 && c.points == 9 && c.pairs == 9 && !xgaze_constant(&c));
  for (int i = 0; i < kGazeLooks; ++i) CHECK(c.at[i].n > 90 && c.at[i].n < 120 && !c.at[i].missed);
  // The origin is said from between the eyes, and where it is makes no error of its own.
  const XrayV3 off = {0.002f, -0.004f, 0.01f};
  wearer((struct Wearer){.seen = 18, .origin = off});
  CHECK(c.done && c.worst < 0.05f);
  CHECK(fabs(c.from[0] - off.x) < 1e-3 && fabs(c.from[1] - off.y) < 1e-3 && fabs(c.from[2] - off.z) < 1e-3);
  // A constant offset, with its sign: to the right and down.
  wearer((struct Wearer){.across = 1.5f, .up = -2, .seen = 18});
  CHECK(is(c.shift, 2.5f) && is(c.shift_across, 1.5f) && is(c.shift_up, -2) && xgaze_constant(&c));
  CHECK(is(c.places, 0) && is(c.noise, 0) && is(c.mean, 2.5f));
  // The same size of error, but another way at each point: no constant. (Nine points around a circle have a mean
  // square of 9/8 of it, as the mean is taken from the points too.)
  wearer((struct Wearer){.places = 1, .seen = 18});
  CHECK(is(c.shift, 0) && !xgaze_constant(&c) && is(c.places, sqrtf(9 / 8.0f)) && is(c.noise, 0) && is(c.mean, 1));
  // Noise from look to look: neither of the two. A look is off by 0.7 along one axis, one way and the other, so two are
  // 1.4 apart, which is what looks with a spread of 1 are.
  wearer((struct Wearer){.looks = 0.7071f, .seen = 18});
  CHECK(is(c.shift, 0) && is(c.places, 0) && is(c.noise, 1) && !xgaze_constant(&c));
  // All three at once.
  wearer((struct Wearer){.across = 1, .places = 0.5f, .looks = 0.2f, .noise = 0.7f, .seen = 18});
  CHECK(is(c.shift_across, 1) && is(c.shift_up, 0) && xgaze_constant(&c));
  CHECK(c.places > 0.45f && c.places < 0.58f && is(c.noise, 0.283f) && fabsf(c.jitter - 0.7f) < 0.1f);
  xgaze_text(&c, text, sizeof text);
  CHECK(strstr(text, "constant offset: a real one\n9 of 9 points seen, 9 of them twice; 18 of 18 looks, ") == text);
  CHECK(!strstr(text, "degrees") && !strstr(text, " mm") && !strchr(text, '.'));  // the wearer's own stay out
  if (getenv("SHOW")) fputs(text, stdout);
  char small[64];  // cut off, not over the end
  xgaze_text(&c, small, sizeof small);
  CHECK(strlen(small) == sizeof small - 1);
  // Looks with no gaze do not count; none at all is no result.
  wearer((struct Wearer){.across = 1, .seen = 5});
  CHECK(c.done && is(c.shift, 1) && c.points == 5 && !c.pairs && c.at[8].n == 0 && c.at[8].missed > 90);
  xgaze_text(&c, text, sizeof text);
  CHECK(strstr(text, "5 of 9 points seen, 0 of them twice; 5 of 18 looks"));
  wearer((struct Wearer){.seen = 0});
  CHECK(!c.done);
  xgaze_text(&c, text, sizeof text);
  CHECK(!strncmp(text, "no gaze", 7));
  // The points are where they are meant to be: the second up and to the left.
  xgaze_begin(&c, 0, xroom_none());
  const XrayV3 p = xgaze_place(&c, 1);
  CHECK(p.x < -0.3f && p.y > 0.2f && p.z < -1.3f && fabsf(xray_length(p) - XGAZE_DISTANCE) < 1e-3f);
  if (!failures) printf("gaze_check_test: ok\n");
  return failures != 0;
}
