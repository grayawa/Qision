// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: asks ARKit for the head as visionOS's compositor does, through Apple's predictor in this process, while
// tools/made-up-tracking.c plays a head whose path is known (made_up.h), and says how far the answers are from it.
//   predictor [SECONDS] [FILE]
//
// Interface names are the exported symbols of visionOS 27.3 (24N311).
#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include "head_meter.h"

static id (*create)(void) NS_RETURNS_RETAINED;
static void (*update)(id predictor);
// The status is 2 when there is no pose.
static long (*get_pose)(id predictor, double seconds, simd_float4x4 *pose, double *state_time, double *imu_time);
static bool find(void) {
  void *kit = dlopen("/System/Library/PrivateFrameworks/ARKitCore.framework/ARKitCore", RTLD_NOW);
  create = kit ? dlsym(kit, "ARCFastPathPredictorCreate") : NULL;
  update = kit ? dlsym(kit, "ARCFastPathPredictorUpdateStates") : NULL;
  get_pose = kit ? dlsym(kit, "ARCFastPathPredictorGetPose") : NULL;
  return create && update && get_pose;
}

int main(int argc, char **argv) {
  const double asked = argc > 1 ? atof(argv[1]) : 0, seconds = asked > 0 ? asked : 60;  // the job of vision-install has a word here
  FILE *out = argc > 2 && asked > 0 ? fopen(argv[2], "w") : stdout;
  if (!out) return 2;
  mach_timebase_info_data_t base;
  mach_timebase_info(&base);
  const double tick = (double)base.numer / base.denom / 1e9, start = mach_absolute_time() * tick;
  clocks(tick);
  id predictor = find() ? create() : nil;
  fprintf(out, "predictor %s\n", predictor ? "made" : "missing"), fflush(out);
  if (!predictor) return 1;
  long last = -1;
  int parts = 0;
  for (int n = 0; mach_absolute_time() * tick < start + seconds; usleep(1000000 / kRate)) {
    @autoreleasepool {
      update(predictor);
      const double now = mach_absolute_time() * tick;
      long status = 0;
      double state = 0, imu = 0;
      for (int a = 0; a < kAheads; a++) {
        simd_float4x4 m;
        status = get_pose(predictor, now + kAhead[a], &m, &state, &imu);
        if (status == 2) break;
        got[a][n] = from_matrix(m), real[a][n] = made_up(now + kAhead[a]);
      }
      if (status != last) fprintf(out, "%.2f s: status %ld, state %.1f ms ago, sensor %.1f ms ago\n", now - start, status, (now - state) * 1e3, (now - imu) * 1e3), fflush(out);
      last = status;
      n = status == 2 ? 0 : n + 1;
      if (n == kPart) judge(out), n = 0, parts++;
    }
  }
  fprintf(out, "%d parts\n", parts);
  if (out != stdout) fclose(out);
  return !parts;
}
