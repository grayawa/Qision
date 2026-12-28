// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: how far ARKit's answers for the head are from the made-up path (made_up.h) that tools/made-up-tracking.c
// sends. The room's place in the world is not known here: it is what fits the answers best, one for each part of the
// run, and it is printed. It may turn about the upright axis only.
#pragma once
#include <mach/mach_time.h>
#include <simd/simd.h>
#include <stdio.h>
#include <time.h>
#include "made_up.h"

enum { kAheads = 4, kPart = 300, kRate = 100 };
static const double kAhead[kAheads] = {0, 0.015, 0.030, 0.045};
typedef struct { simd_quatd turn; simd_double3 at; } Pose;
static Pose got[kAheads][kPart], real[kAheads][kPart];

static Pose from_matrix(simd_float4x4 m) {
  simd_double3x3 r = {{simd_double(m.columns[0].xyz), simd_double(m.columns[1].xyz), simd_double(m.columns[2].xyz)}};
  return (Pose){simd_normalize(simd_quaternion(r)), simd_double(m.columns[3].xyz)};
}
// The made-up path goes by the time of day.
static double day_from_mach;
static void clocks(double tick) {
  double least = 1;
  for (int i = 0; i < 100; i++) {
    const double a = mach_absolute_time() * tick;
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    const double b = mach_absolute_time() * tick;
    if (b - a < least) least = b - a, day_from_mach = made_up_time((double)t.tv_sec) + t.tv_nsec / 1e9 - (a + b) / 2;
  }
}
static Pose made_up(double seconds) {
  IdtrPose p;
  made_up_head(made_up_time(seconds + day_from_mach), &p);
  const float *q = p.orientation;
  return (Pose){simd_normalize(simd_quaternion((double)q[0], (double)q[1], (double)q[2], (double)q[3])),
                {p.position[0], p.position[1], p.position[2]}};
}

static void judge(FILE *out) {
  simd_double4 sum = {0};
  for (int i = 0; i < kPart; i++) {
    simd_double4 q = simd_mul(got[0][i].turn, simd_inverse(real[0][i].turn)).vector;
    sum += simd_dot(sum, q) < 0 ? -q : q;
  }
  const simd_quatd room = simd_normalize(simd_quaternion(sum));
  simd_double3 at = {0};
  for (int i = 0; i < kPart; i++) at += (got[0][i].at - simd_act(room, real[0][i].at)) / kPart;
  const simd_double3 up = simd_act(room, (simd_double3){0, 1, 0});
  fprintf(out, "the room is at %.4f %.4f %.4f, turned %.2f degrees, leaning %.3f degrees\n", at.x, at.y, at.z,
          2 * atan2(room.vector.y, room.vector.w) * 180 / M_PI, acos(fmin(up.y, 1)) * 180 / M_PI);
  for (int a = 0; a < kAheads; a++) {
    double far = 0, far_most = 0, off = 0, off_most = 0;
    for (int i = 0; i < kPart; i++) {
      const double d = simd_length(got[a][i].at - at - simd_act(room, real[a][i].at)) * 1000;
      const simd_quatd e = simd_mul(simd_inverse(simd_mul(room, real[a][i].turn)), got[a][i].turn);
      const double r = 2 * atan2(simd_length(e.vector.xyz), fabs(e.vector.w)) * 180 / M_PI;
      far += d * d, off += r * r, far_most = fmax(far_most, d), off_most = fmax(off_most, r);
    }
    fprintf(out, "  %2.0f ms ahead: %.3f mm (most %.3f), %.3f degrees (most %.3f)\n", kAhead[a] * 1000, sqrt(far / kPart),
            far_most, sqrt(off / kPart), off_most);
  }
  fflush(out);
}
