// SPDX-License-Identifier: GPL-3.0-or-later

// How exact the headset's eye tracking is for this wearer: nine points appear one after another, twice,
// the wearer looks at each, and the angle between the gaze and the point is measured (xr_host.c shows
// them and passes the result on). visionOS has no part in it, so what it says is of the headset and of
// this host's filter alone.
//
// The result tells three errors apart: one that is the same everywhere (a constant takes it out), one that
// depends on where the wearer looks (a map takes it out), and noise, which nothing takes out. Each point
// is looked at twice for that: what differs between the two looks is noise.
//
// Plain functions with no OpenXR or Android in them, as xr_ray.h's: app/xr/tests/gaze_check_test.c
// checks them on a computer. All places are LOCAL's.
#pragma once
#include <stdarg.h>
#include <stdio.h>

#include "xr_room.h"

enum { kGazePoints = 9, kGazeRounds = 2, kGazeLooks = kGazePoints * kGazeRounds };
#define XGAZE_ACROSS 15.0f  // degrees from the middle to the outer points
#define XGAZE_UP 10.0f
#define XGAZE_DISTANCE 1.5f  // metres
#define XGAZE_FIRST 2.0      // seconds: the first point stays longer, to be found
#define XGAZE_SETTLE 0.8     // the eyes' way to a point, which does not count
#define XGAZE_MEASURE 1.2

// One look at a point.
struct XgazeLook {
  int n;               // samples with a gaze
  int missed;          // and without
  double across, up;   // sums, then the mean: the filtered gaze less the point, degrees, right and up positive
  double raw_across, raw_up;  // the same before the filter
  double raw_squares;         // of the raw error, for the jitter
  float jitter;   // how far the raw gaze strays from its own mean (rms)
  float head;     // how far the point was from where the head pointed, at the last sample
};

// A point: its looks together.
struct XgazePoint {
  int looks;
  float across, up;  // their mean
  float apart;       // from one look to the other, where there are both
};

struct XgazeCheck {
  bool on;
  int look;
  double since;     // the look's first moment
  XroomPose head;   // where the head was as it began, upright: the points stand still in the room
  double from[3];   // sums, then the mean: the ray's origin from between the eyes, metres
  int origins;
  struct XgazeLook at[kGazeLooks];
  // The result, once it is off again. All in degrees.
  bool done;
  struct XgazePoint point[kGazePoints];
  int points, pairs;                    // points looked at, and those looked at twice
  float mean, worst;                    // of the points' errors
  float shift_across, shift_up;         // the constant part
  float shift, unsure;                  // its size, and how far off that may be (a standard error)
  float places;                         // what depends on the point (rms), without the noise in it
  float noise;                          // how far one look is off from the next at the same point (rms)
  float jitter;                         // the raw gaze within a look (rms)
};

// The points' order: the middle, then the others with no two neighbours in a row where that is
// possible. The second round goes on from the middle of the first.
static inline int xgaze_point(int look) { return look < kGazePoints ? look : (look + 4) % kGazePoints; }

static inline void xgaze_angles(int point, float* across, float* up) {
  static const signed char k[kGazePoints][2] = {{0, 0}, {-1, 1}, {1, -1}, {0, 1}, {-1, -1}, {1, 0}, {-1, 0}, {1, 1}, {0, -1}};
  *across = k[point][0] * XGAZE_ACROSS, *up = k[point][1] * XGAZE_UP;
}

static inline void xgaze_begin(struct XgazeCheck* c, double now, XroomPose head) {
  float yaw, up;
  xroom_look(head.turn, &yaw, &up);
  *c = (struct XgazeCheck){.on = true, .since = now, .head = {xroom_facing(yaw, 0), head.at}};
}

static inline XrayV3 xgaze_place(const struct XgazeCheck* c, int point) {
  float across, up;
  xgaze_angles(point, &across, &up);
  const XrayV3 to = xray_rotate(xroom_facing(-across * (float)M_PI / 180, up * (float)M_PI / 180), xray_v3(0, 0, -1));
  return xroom_point(c->head, xray_scale(to, XGAZE_DISTANCE));
}

// Where a direction points, seen from the check's upright head: degrees to the right and up.
static inline void xgaze_seen(const struct XgazeCheck* c, XrayV3 along, float* across, float* up) {
  const XrayV3 d = xray_normalize(xray_rotate(xray_conj(c->head.turn), along));
  *across = atan2f(d.x, -d.z) * 180 / (float)M_PI;
  *up = asinf(d.y > 1 ? 1 : d.y < -1 ? -1 : d.y) * 180 / (float)M_PI;
}

static inline void xgaze_result(struct XgazeCheck* c) {
  double squares = 0, apart = 0, between = 0;
  int looks = 0;
  for (int i = 0; i < kGazeLooks; ++i) {
    struct XgazeLook* l = &c->at[i];
    if (!l->n) continue;
    l->across /= l->n, l->up /= l->n, l->raw_across /= l->n, l->raw_up /= l->n;
    const double spread = l->raw_squares / l->n - l->raw_across * l->raw_across - l->raw_up * l->raw_up;
    l->jitter = spread > 0 ? (float)sqrt(spread) : 0;
    squares += l->jitter * l->jitter, ++looks;
    struct XgazePoint* p = &c->point[xgaze_point(i)];
    if (p->looks++) {  // the second
      p->apart = (float)hypot(l->across - p->across, l->up - p->up);
      apart += p->apart * p->apart, ++c->pairs;
      p->across = (p->across + (float)l->across) / 2, p->up = (p->up + (float)l->up) / 2;
    } else {
      p->across = (float)l->across, p->up = (float)l->up;
    }
  }
  for (int k = 0; k < 3 && c->origins; ++k) c->from[k] /= c->origins;
  for (int i = 0; i < kGazePoints; ++i) {
    const struct XgazePoint* p = &c->point[i];
    if (!p->looks) continue;
    const float error = hypotf(p->across, p->up);
    c->mean += error;
    if (error > c->worst) c->worst = error;
    c->shift_across += p->across, c->shift_up += p->up;
    ++c->points;
  }
  if (!c->points) return;
  const int n = c->points;
  c->mean /= n, c->shift_across /= n, c->shift_up /= n;
  c->shift = hypotf(c->shift_across, c->shift_up);
  c->jitter = (float)sqrt(squares / looks);
  c->noise = c->pairs ? (float)sqrt(apart / c->pairs / 2) : 0;  // two looks differ by both their noises
  for (int i = 0; i < kGazePoints; ++i) {
    const double x = c->point[i].across - c->shift_across, y = c->point[i].up - c->shift_up;
    if (c->point[i].looks) between += x * x + y * y;
  }
  if (n > 1) between /= n - 1;
  c->unsure = (float)sqrt(between / n);
  // The mean of a point's looks has the noise in it still.
  const double places = between - (double)c->noise * c->noise * n / looks;
  c->places = places > 0 ? (float)sqrt(places) : 0;
  c->done = true;
}

// Whether the constant part is one, and not what noise and the points' own errors add up to by chance.
static inline bool xgaze_constant(const struct XgazeCheck* c) {
  return c->done && c->points >= kGazePoints / 2 && c->shift > 2.5f * c->unsure && c->shift > 0.1f;
}

static inline void xgaze_print(char** at, size_t* left, const char* format, ...) __attribute__((format(printf, 3, 4)));
static inline void xgaze_print(char** at, size_t* left, const char* format, ...) {
  va_list a;
  va_start(a, format);
  const int n = vsnprintf(*at, *left, format, a);
  va_end(a);
  const size_t took = n < 0 ? 0 : (size_t)n < *left ? (size_t)n : *left ? *left - 1 : 0;
  *at += took, *left -= took;
}

// The result as lines of text (ASCII), for the log and for the file the app keeps: what there was of the check, and
// whether it found an offset. The angles are the wearer's own and are in the settings alone.
enum { kGazeText = 256 };
static inline void xgaze_text(const struct XgazeCheck* c, char* text, size_t size) {
  char* at = text;
  size_t left = size;
  if (!c->done) {
    xgaze_print(&at, &left, "no gaze from the eyes at any point\n");
    return;
  }
  int looks = 0, samples = 0, missed = 0;
  for (int i = 0; i < kGazeLooks; ++i)
    looks += c->at[i].n > 0, samples += c->at[i].n, missed += c->at[i].missed;
  xgaze_print(&at, &left, "constant offset: %s\n", xgaze_constant(c) ? "a real one" : "not told apart from chance");
  xgaze_print(&at, &left, "%d of %d points seen, %d of them twice; %d of %d looks, %d samples, %d frames without the eyes\n",
              c->points, (int)kGazePoints, c->pairs, looks, (int)kGazeLooks, samples, missed);
}

// One frame: the head, and the eyes' ray before and after the host's filter (eye: there is one). The
// point to show, or -1: the check is over, and `done` says whether it has a result.
static inline int xgaze_step(struct XgazeCheck* c, double now, XroomPose head, bool eye, XrayV3 from, XrayV3 raw,
                             XrayV3 filtered) {
  if (!c->on) return -1;
  double spent = now - c->since;
  if (spent >= (c->look ? XGAZE_SETTLE : XGAZE_FIRST) + XGAZE_MEASURE) {
    c->since = now, spent = 0;
    if (++c->look == kGazeLooks) {
      c->on = false;
      xgaze_result(c);
      return -1;
    }
  }
  if (spent < (c->look ? XGAZE_SETTLE : XGAZE_FIRST)) return xgaze_point(c->look);
  struct XgazeLook* p = &c->at[c->look];
  if (!eye) return ++p->missed, xgaze_point(c->look);
  float x, y, a, b;
  const XrayV3 to = xray_sub(xgaze_place(c, xgaze_point(c->look)), from);
  xgaze_seen(c, to, &x, &y);
  xgaze_seen(c, filtered, &a, &b);
  // Seen from the middle a degree across is less of an angle the higher up it is.
  const float k = cosf(y * (float)M_PI / 180);
  p->across += (a - x) * k, p->up += b - y;
  xgaze_seen(c, raw, &a, &b);
  const float dx = (a - x) * k, dy = b - y;
  p->raw_across += dx, p->raw_up += dy, p->raw_squares += dx * dx + dy * dy;
  ++p->n;
  const float cosine = -xray_normalize(xray_rotate(xray_conj(head.turn), to)).z;
  p->head = acosf(cosine > 1 ? 1 : cosine < -1 ? -1 : cosine) * 180 / (float)M_PI;
  const XrayV3 o = xray_rotate(xray_conj(head.turn), xray_sub(from, head.at));
  c->from[0] += o.x, c->from[1] += o.y, c->from[2] += o.z;
  ++c->origins;
  return xgaze_point(c->look);
}
