// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: what the ARKit test app says of what it is given: how often, how old, with which gaps, and how far the
// joints of made-up hands (made_up.h) are from where they were made. Numbers only: no place leaves this file.
#pragma once
#include <stdlib.h>

#include "made_up.h"

// ---- One stream of data.
enum { kBeatMost = 1024 };
typedef struct {
  int count;       // since the last beat_take
  int dropped;     // that did not fit
  double last;     // when the last one came
  double newest;   // the newest time of data
  double gap;      // the longest between two
  int back;        // whose time was before the one before
  float ages[kBeatMost];
} Beat;
typedef struct {
  int count, back;
  float rate, gap_ms, age_ms, age_95_ms;  // the age's middle one and the one 95 % are under; negative: of a moment to come
} BeatNumbers;

static inline void beat_add(Beat* b, double now, double data) {
  if (b->last && now - b->last > b->gap) b->gap = now - b->last;
  if (b->newest && data < b->newest) ++b->back;
  if (data > b->newest) b->newest = data;
  b->last = now;
  if (b->count < kBeatMost) b->ages[b->count++] = (float)((now - data) * 1000);
  else ++b->dropped;
}
static inline int measure_order(const void* a, const void* b) {
  const float x = *(const float*)a, y = *(const float*)b;
  return (x > y) - (x < y);
}
// The numbers of the last `seconds`, and a new beginning. A stream that has stopped has its gap grow.
static inline BeatNumbers beat_take(Beat* b, double now, double seconds) {
  BeatNumbers n = {b->count + b->dropped, b->back, 0, 0, 0, 0};
  if (b->last && now - b->last > b->gap) b->gap = now - b->last;
  n.gap_ms = (float)(b->gap * 1000);
  n.rate = seconds > 0 ? (float)(n.count / seconds) : 0;
  if (b->count) {
    qsort(b->ages, (size_t)b->count, sizeof *b->ages, measure_order);
    n.age_ms = b->ages[b->count / 2];
    n.age_95_ms = b->ages[(b->count * 95) / 100];
  }
  b->count = b->dropped = b->back = 0;
  b->gap = 0;
  return n;
}

// ---- The joints. How far two sets of points are from each other when one is laid onto the other as well as it
// goes, turned and moved but not stretched: so neither the axes of ARKit's world nor those of the wrist matter.
typedef struct {
  float mean, worst;  // metres
} Apart;

// The turn is the greatest eigenvector of Horn's matrix (B. K. P. Horn, 1987), found with Jacobi's method.
static inline RigM3 fit_turn(const RigV3* a, const RigV3* b, int n, RigV3 am, RigV3 bm) {
  double s[3][3] = {{0}};
  for (int i = 0; i < n; ++i) {
    const RigV3 p = rig_sub(a[i], am), q = rig_sub(b[i], bm);
    const double x[3] = {p.x, p.y, p.z}, y[3] = {q.x, q.y, q.z};
    for (int r = 0; r < 3; ++r)
      for (int c = 0; c < 3; ++c) s[r][c] += x[r] * y[c];
  }
  double m[4][4] = {{s[0][0] + s[1][1] + s[2][2], s[1][2] - s[2][1], s[2][0] - s[0][2], s[0][1] - s[1][0]},
                    {0, s[0][0] - s[1][1] - s[2][2], s[0][1] + s[1][0], s[2][0] + s[0][2]},
                    {0, 0, s[1][1] - s[0][0] - s[2][2], s[1][2] + s[2][1]},
                    {0, 0, 0, s[2][2] - s[0][0] - s[1][1]}};
  double v[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
  for (int r = 0; r < 4; ++r)
    for (int c = 0; c < r; ++c) m[r][c] = m[c][r];
  for (int round = 0; round < 12; ++round)
    for (int p = 0; p < 3; ++p)
      for (int q = p + 1; q < 4; ++q) {
        if (fabs(m[p][q]) < 1e-18) continue;
        const double angle = 0.5 * atan2(2 * m[p][q], m[q][q] - m[p][p]), co = cos(angle), si = sin(angle);
        for (int k = 0; k < 4; ++k) {
          const double x = m[k][p], y = m[k][q];
          m[k][p] = co * x - si * y, m[k][q] = si * x + co * y;
        }
        for (int k = 0; k < 4; ++k) {
          const double x = m[p][k], y = m[q][k];
          m[p][k] = co * x - si * y, m[q][k] = si * x + co * y;
          const double e = v[k][p], f = v[k][q];
          v[k][p] = co * e - si * f, v[k][q] = si * e + co * f;
        }
      }
  int best = 0;
  for (int i = 1; i < 4; ++i)
    if (m[i][i] > m[best][best]) best = i;
  const float q[4] = {(float)v[1][best], (float)v[2][best], (float)v[3][best], (float)v[0][best]};
  return rig_of_quaternion(q);
}
static inline Apart fit(const RigV3* a, const RigV3* b, int n) {
  RigV3 am = {0, 0, 0}, bm = {0, 0, 0};
  for (int i = 0; i < n; ++i) am = rig_add(am, rig_scale(a[i], 1 / (float)n)), bm = rig_add(bm, rig_scale(b[i], 1 / (float)n));
  const RigM3 turn = fit_turn(a, b, n, am, bm);
  Apart apart = {0, 0};
  for (int i = 0; i < n; ++i) {
    const float off = rig_length(rig_sub(rig_turn(turn, rig_sub(a[i], am)), rig_sub(b[i], bm)));
    apart.mean += off / (float)n;
    if (off > apart.worst) apart.worst = off;
  }
  return apart;
}

// The 25 joints of a hand that ARKit and OpenXR both have, in ARKit's order (the forearm's two are not compared).
enum { kSharedJoints = 25 };
typedef struct {
  RigV3 at[kSharedJoints];
} HandPlaces;

static inline void made_up_places(double t, int side, HandPlaces* out) {
  IdtrHand hand;
  made_up_hand(t, side, &hand);
  for (int j = 0; j < kSharedJoints; ++j) {
    const float* p = hand.joints[rig_openxr(j)].pose.position;
    out->at[j] = rig_v3(p[0], p[1], p[2]);
  }
}
// One hand by itself; and both together with the head, which says whether they are in the right place too.
static inline Apart hand_apart(double t, int side, const HandPlaces* seen) {
  HandPlaces made;
  made_up_places(t, side, &made);
  return fit(seen->at, made.at, kSharedJoints);
}
static inline Apart all_apart(double t, const HandPlaces seen[2], RigV3 head) {
  RigV3 a[2 * kSharedJoints + 1], b[2 * kSharedJoints + 1];
  for (int side = 0; side < 2; ++side) {
    HandPlaces made;
    made_up_places(t, side, &made);
    memcpy(a + side * kSharedJoints, seen[side].at, sizeof made.at);
    memcpy(b + side * kSharedJoints, made.at, sizeof made.at);
  }
  IdtrPose pose;
  made_up_head(t, &pose);
  a[2 * kSharedJoints] = head, b[2 * kSharedJoints] = rig_v3(pose.position[0], pose.position[1], pose.position[2]);
  return fit(a, b, 2 * kSharedJoints + 1);
}

// The sender's clock is not visionOS's. What to add to `t` to get the sender's time (made_up_time of the sum), so that the
// hands look as they were made: first in steps, then finer. The distance that is left says whether these are made-up
// hands at all: a person's are not under a centimetre.
static inline Apart clock_apart(double t, const HandPlaces seen[2], float mean) {
  const Apart left = hand_apart(made_up_time(t), 0, &seen[0]);
  if (left.mean >= 2 * mean) return left;
  const Apart right = hand_apart(made_up_time(t), 1, &seen[1]);
  return (Apart){(left.mean + right.mean) / 2, fmaxf(left.worst, right.worst)};
}
static inline Apart find_clock(double t, const HandPlaces seen[2], double* add) {
  Apart best = {INFINITY, INFINITY};
  double at = 0, step = 0.02;
  for (double a = 0; a < kMadeUpSeconds; a += step) {
    const Apart apart = clock_apart(t + a, seen, best.mean);
    if (apart.mean < best.mean) best = apart, at = a;
  }
  while ((step /= 2) > 1e-5)
    for (int way = -1; way <= 1; way += 2) {
      const double a = at + way * step;
      const Apart apart = clock_apart(t + a, seen, best.mean);
      if (apart.mean < best.mean) best = apart, at = a;
    }
  *add = at;
  return best;
}
