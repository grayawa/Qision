// SPDX-License-Identifier: GPL-3.0-or-later
// Does an eye that rests count as one that rests? visionOS moves the ray that is looked along only while it does, and
// works that out with a small network (NaturalInputSupport's NISDodgeClassifier; docs/vision/tracking.md, "The
// gaze"). This has it look at the samples that gaze.m makes (gaze_sample.h), of made-up eyes that rest with a
// tremor, jump, blink and turn with the head, and says how often it is right. No arkitd, no headset: a program by itself.
// 0: right often enough; 1: not; 2: this visionOS has not the names.
// A test's tool: no build and no app takes it along (scripts/build-arkit-probe.sh).
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>

#include "gaze_sample.h"

extern size_t ARGazeGetSize(void);
extern void ARGazeSetAllTimestamps(void *gaze, double seconds);
extern void ARGazeSetWorldFromDevice(void *gaze, const simd_float4x4 *device);

@interface NSObject (NISDodgeClassifier)
- (unsigned)classifyWithARGaze:(const void *)gaze;
@end
enum { kRests = 1, kJumps = 2 };  // the network's answers

typedef struct {
  const char *name;
  float tremor, jump, lasts, head;  // degrees, degrees, ms, degrees to each side
  int same, blink;                  // so many records have one gaze; so many have none
} Eyes;
static const float kDegree = (float)M_PI / 180;
static float bell(void) { return (float)(drand48() + drand48() + drand48() + drand48() - 2) * 1.73f; }

// 20 s at 90 a second, a jump each two thirds of a second.
static bool right(const Eyes *e) {
  srand48(7);
  id judge = [NSClassFromString(@"NISDodgeClassifier") new];
  NSMutableData *sample = [NSMutableData dataWithLength:ARGazeGetSize()];
  void *gaze = sample.mutableBytes;
  unsigned rests = 0, resting = 0, seen = 0, jumps = 0, longest = 0;
  float yaw = 0, pitch = 0;
  bool saw = false, settled = false;
  for (int n = 0; n < 1800; ++n) {
    @autoreleasepool {
      const int in = n % 60, k = n / 60;
      const float frames = e->lasts * 0.09f, part = in < frames ? in / frames : 1, side = k & 1 ? 0.5f : -0.5f;
      if (n % e->same == 0) yaw = (side * (2 * part - 1) * e->jump + bell() * e->tremor) * kDegree, pitch = bell() * e->tremor * kDegree;
      const double time = 5000 + n / 90.0;
      memset(gaze, 0, sample.length);
      if (in < 30 || in >= 30 + e->blink) {
        const GazeRay ray = {{0, 0, 0}, {sinf(yaw) * cosf(pitch), sinf(pitch), -cosf(yaw) * cosf(pitch)},
                             {{-kGazeEyesApart / 2, 0, 0}, {kGazeEyesApart / 2, 0, 0}}};
        put_gaze(gaze, &ray);
      }
      ARGazeSetAllTimestamps(gaze, time);
      simd_float4x4 head = simd_matrix4x4(simd_quaternion(e->head * kDegree * sinf((float)n / 60), simd_make_float3(0, 1, 0)));
      head.columns[3] = simd_make_float4(0, 1.5f, 0, 1);
      ARGazeSetWorldFromDevice(gaze, &head);
      const unsigned is = [judge classifyWithARGaze:gaze];
      if (!k) continue;  // it wants ten samples first
      if (in == 0) saw = settled = false, ++jumps;
      if (in < frames + 3 && is == kJumps && !saw) saw = true, ++seen;
      if (in >= frames && in < 30 && is == kRests && !settled) settled = true, longest = MAX(longest, (unsigned)(in - frames));
      if (in == 29 && !settled) longest = 60;
      if (in > 15 && in < 30) ++resting, rests += is == kRests;
    }
  }
  const float share = 100.f * rests / resting;
  const bool good = share >= 80 && longest < 10 && (!e->jump || seen * 10 >= jumps * 9);
  printf("%-44s rests %3.0f %% of the time that it does; sees %2u of %2u jumps; rests again after %s%.0f ms at most%s\n", e->name, share,
         e->jump ? seen : 0, e->jump ? jumps : 0, longest == 60 ? "more than " : "", longest / 0.09f, good ? "" : "  WRONG");
  return good;
}

int main(void) {
  setvbuf(stdout, NULL, _IOLBF, 0);
  dlopen("/System/Library/PrivateFrameworks/NaturalInputSupport.framework/NaturalInputSupport", RTLD_NOW);
  if (!NSClassFromString(@"NISDodgeClassifier")) return puts("this visionOS has not the names"), 2;
  static const Eyes all[] = {
      {"still", 0, 0, 0, 0, 1, 0},
      {"20 degrees at once, as a test looks", 0, 20, 0, 0, 1, 0},
      {"a tremor, 5 degrees in 25 ms", .1f, 5, 25, 0, 1, 0},
      {"a tremor, 20 degrees in 40 ms", .1f, 20, 40, 0, 1, 0},
      {"a tremor, 50 degrees in 90 ms", .1f, 50, 90, 0, 1, 0},
      {"a tremor three times that", .3f, 20, 40, 0, 1, 0},
      {"with a turning head", .1f, 20, 40, 20, 1, 0},
      {"with blinks of 150 ms", .1f, 20, 40, 0, 1, 14},
      {"each gaze in two records", .1f, 20, 40, 0, 2, 0},
      {"each gaze in three records, a larger tremor", .3f, 20, 40, 0, 3, 0},
  };
  unsigned wrong = 0;
  for (unsigned i = 0; i < sizeof all / sizeof *all; ++i) wrong += !right(&all[i]);
  printf("%s\n", wrong ? "NOT RIGHT" : "all right");
  return wrong != 0;
}
