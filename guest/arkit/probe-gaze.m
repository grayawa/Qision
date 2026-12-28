// SPDX-License-Identifier: GPL-3.0-or-later
// The far end of gaze.m, for tests: a client of ARKit's gaze service, as backboardd is one. It makes the made-up gaze
// again that tools/made-up-tracking.c sends (guest/vision/tracking-test/made_up.h) and says every ten seconds how far
// every field of the samples is from it: counts, times and distances, never where somebody looks. With a person's gaze
// it would find no clock and say so.
// A test's tool: no build and no app takes it along (scripts/build-arkit-probe.sh).
//
// The names are ARKitCore's and ARKitFoundation's exported ones, visionOS 27.3 (24N311).
#import <Foundation/Foundation.h>

#include <dlfcn.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <simd/simd.h>

#include "../vision/tracking-test/measure.h"
#include "gaze_ray.h"

#define NAMES(X)                                                   \
  X(id, ARCGazeServiceCreate, (void))                              \
  X(void, ARCGazeTrackingServiceSetTrackingCallback, (id, void (^)(const void *))) \
  X(size_t, ARGazeGetSize, (void))                                 \
  X(bool, ARGazeGetIsDeviceOnHead, (const void *))                 \
  X(bool, ARGazeGetIsEnrolled, (const void *))                     \
  X(int, ARGazeGetMotionState, (const void *))                     \
  X(double, ARGazeGetUpdateTimestamp, (const void *))              \
  X(uint64_t, ARGazeGetFrameId, (const void *))                    \
  X(simd_float4x4, ARGazeGetWorldFromDevice, (const void *))       \
  X(unsigned, ARGazeGetBinocularGazeTrackingState, (const void *)) \
  X(float, ARGazeGetBinocularGazeValidity, (const void *))         \
  X(simd_float3, ARGazeGetBinocularGazeOrigin, (const void *))     \
  X(simd_float3, ARGazeGetBinocularGazeDirection, (const void *))  \
  X(simd_float3, ARGazeGetBinocularGazePerceivedOrigin, (const void *))    \
  X(simd_float3, ARGazeGetBinocularGazePerceivedDirection, (const void *)) \
  X(const void *, ARGazeGetEyeRefForEyeFromConst, (const void *, unsigned)) \
  X(double, AREyeGetTimestamp, (const void *))                     \
  X(unsigned, AREyeGetGazeEyeType, (const void *))                 \
  X(unsigned, AREyeGetGazeTrackingState, (const void *))           \
  X(float, AREyeGetGazeValidity, (const void *))                   \
  X(float, AREyeGetEyeOpenness, (const void *))                    \
  X(float, AREyeGetPupilDiameter, (const void *))                  \
  X(bool, AREyeGetIsEnrolled, (const void *))                      \
  X(simd_float3, AREyeGetGazeOrigin, (const void *))               \
  X(simd_float3, AREyeGetGazeDirection, (const void *))            \
  X(simd_float3, AREyeGetGazePerceivedOrigin, (const void *))      \
  X(simd_float3, AREyeGetGazePerceivedDirection, (const void *))   \
  X(simd_float3, AREyeGetGazeSmarterPerceivedOrigin, (const void *))    \
  X(simd_float3, AREyeGetGazeSmarterPerceivedDirection, (const void *)) \
  X(simd_float3, AREyeGetPupilCenter, (const void *))              \
  X(simd_float3, AREyeGetEyeballCenter, (const void *))
#define X(r, n, a) static r(*n) a;
NAMES(X)
#undef X

static double g_tick;
static double now(void) { return mach_absolute_time() * g_tick; }
#define SAY(format, ...) printf("%10.3f " format "\n", now(), ##__VA_ARGS__)

// What came since it was last looked at.
enum { kMost = 2048 };
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t *g_came;
static double g_when[kMost];
static unsigned g_count, g_left_out;

static RigV3 plain(simd_float3 v) { return rig_v3(v.x, v.y, v.z); }
static float apart(simd_float3 a, RigV3 b) { return rig_length(rig_sub(plain(a), b)); }

// The sender's clock: what to add to this one, so that the rays look as they were made. How far off they are then.
static float off(const uint8_t *all, unsigned count, size_t size, double add, float enough) {
  float sum = 0;
  unsigned n = 0;
  for (unsigned i = 0; i < count; i += count / 100 + 1) {
    const void *gaze = all + i * size;
    if (!ARGazeGetBinocularGazeTrackingState(gaze)) continue;
    RigV3 look;
    made_up_look(made_up_time(ARGazeGetUpdateTimestamp(gaze) + add), &look);
    sum += apart(ARGazeGetBinocularGazeDirection(gaze), look);
    if (++n >= 60 || sum / 60 > enough) break;
  }
  return n >= 60 ? sum / 60 : INFINITY;
}
static float find(const uint8_t *all, unsigned count, size_t size, double *add) {
  float best = INFINITY;
  double at = 0, step = 0.01;
  for (double a = 0; a < kMadeUpSeconds; a += step) {
    const float is = off(all, count, size, a, best);
    if (is < best) best = is, at = a;
  }
  *add = at;
  return best;
}
// Finer, from `add` on. The two clocks do not run alike to the millionth: so each time again.
static float refine(const uint8_t *all, unsigned count, size_t size, double step, double *add) {
  float best = off(all, count, size, *add, INFINITY);
  while ((step /= 2) > 1e-6)
    for (int way = -1; way <= 1; way += 2) {
      const float is = off(all, count, size, *add + way * step, best);
      if (is < best) best = is, *add += way * step;
    }
  return best;
}

typedef struct {
  unsigned samples, rays, without, edges;
  unsigned presence, states, times, order, numbers, other;  // that are wrong
  float direction, place, turn, at;                              // the worst
} Tally;

static simd_float4x4 g_world;  // the sender's room in visionOS's world, from the first sample
static bool g_has_world;

static void compare(const void *gaze, double add, Tally *t, double *before, uint64_t *number) {
  const double seconds = ARGazeGetUpdateTimestamp(gaze), when = made_up_time(seconds + add);
  t->samples++;
  t->order += seconds <= *before;
  t->numbers += *number && ARGazeGetFrameId(gaze) != *number + 1;
  *before = seconds, *number = ARGazeGetFrameId(gaze);
  const bool has = ARGazeGetBinocularGazeTrackingState(gaze) != 0;
  t->other += !ARGazeGetIsDeviceOnHead(gaze);
  for (unsigned i = 0; i < 2; ++i) t->times += AREyeGetTimestamp(ARGazeGetEyeRefForEyeFromConst(gaze, i)) != seconds;

  IdtrPose pose;
  made_up_head(when, &pose);
  float m[16];
  simd_float4x4 made;
  rig_matrix(rig_of_quaternion(pose.orientation), rig_v3(pose.position[0], pose.position[1], pose.position[2]), m);
  memcpy(&made, m, sizeof made);
  const simd_float4x4 is = ARGazeGetWorldFromDevice(gaze);
  if (!g_has_world) g_world = simd_mul(is, simd_inverse(made)), g_has_world = true;
  made = simd_mul(g_world, made);
  for (int c = 0; c < 3; ++c) t->turn = fmaxf(t->turn, simd_distance(is.columns[c], made.columns[c]));
  t->at = fmaxf(t->at, simd_distance(is.columns[3], made.columns[3]));

  RigV3 look, soon;
  const bool here = made_up_look(when, &look);
  if (here != made_up_look(made_up_time(when + 0.001), &soon) || here != made_up_look(made_up_time(when - 0.001), &soon)) {
    t->edges++;  // the clock found is not that good
    return;
  }
  t->presence += here != has;
  t->rays += has, t->without += !has;
  if (!has) {
    // Nothing of a ray is left in it.
    float left = simd_length(ARGazeGetBinocularGazeDirection(gaze)) + simd_length(ARGazeGetBinocularGazePerceivedDirection(gaze)) +
                 ARGazeGetBinocularGazeValidity(gaze);
    for (unsigned i = 0; i < 2; ++i) {
      const void *eye = ARGazeGetEyeRefForEyeFromConst(gaze, i);
      left += simd_length(AREyeGetGazeDirection(eye)) + simd_length(AREyeGetGazePerceivedDirection(eye)) +
              simd_length(AREyeGetGazeSmarterPerceivedDirection(eye)) + AREyeGetGazeValidity(eye) + AREyeGetGazeTrackingState(eye);
    }
    t->states += left != 0;
    return;
  }
  bool right = ARGazeGetBinocularGazeTrackingState(gaze) == 1 && ARGazeGetBinocularGazeValidity(gaze) == 1 && ARGazeGetIsEnrolled(gaze) &&
               ARGazeGetMotionState(gaze) == -1;
#define WAY(f, from) t->direction = fmaxf(t->direction, apart(f(from), look))
#define AT(f, from, where) t->place = fmaxf(t->place, apart(f(from), where))
  WAY(ARGazeGetBinocularGazeDirection, gaze), WAY(ARGazeGetBinocularGazePerceivedDirection, gaze);
  AT(ARGazeGetBinocularGazeOrigin, gaze, kMadeUpEyes), AT(ARGazeGetBinocularGazePerceivedOrigin, gaze, kMadeUpEyes);
  for (unsigned i = 0; i < 2; ++i) {
    const void *eye = ARGazeGetEyeRefForEyeFromConst(gaze, i);
    const RigV3 place = rig_add(kMadeUpEyes, rig_v3((i ? 0.5f : -0.5f) * kGazeEyesApart, 0, 0));
    right = right && AREyeGetGazeEyeType(eye) == i && AREyeGetGazeTrackingState(eye) == 1 && AREyeGetGazeValidity(eye) == 1 &&
            AREyeGetEyeOpenness(eye) == 1 && AREyeGetPupilDiameter(eye) > 0 && AREyeGetIsEnrolled(eye);
    WAY(AREyeGetGazeDirection, eye), WAY(AREyeGetGazePerceivedDirection, eye), WAY(AREyeGetGazeSmarterPerceivedDirection, eye);
    AT(AREyeGetGazeOrigin, eye, place), AT(AREyeGetGazePerceivedOrigin, eye, place), AT(AREyeGetGazeSmarterPerceivedOrigin, eye, place);
    AT(AREyeGetPupilCenter, eye, place), AT(AREyeGetEyeballCenter, eye, place);
  }
  t->states += !right;
}

int main(void) {
  setvbuf(stdout, NULL, _IOLBF, 0);
  mach_timebase_info_data_t base;
  mach_timebase_info(&base);
  g_tick = (double)base.numer / base.denom / 1e9;
  if (!dlopen("/System/Library/PrivateFrameworks/ARKitCore.framework/ARKitCore", RTLD_NOW)) dlopen("/System/Library/Frameworks/ARKit.framework/ARKit", RTLD_NOW);
#define X(r, n, a) \
  if (!(*(void **)&n = dlsym(RTLD_DEFAULT, #n))) return SAY("%s is not there", #n), 1;
  NAMES(X)
#undef X
  const size_t size = ARGazeGetSize();
  g_came = malloc(kMost * size);
  uint8_t *all = malloc(kMost * size);
  id service = ARCGazeServiceCreate();
  SAY("service: %s", service ? "made" : "none");
  ARCGazeTrackingServiceSetTrackingCallback(service, ^(const void *gaze) {
    pthread_mutex_lock(&g_lock);
    if (g_count < kMost) g_when[g_count] = now(), memcpy(g_came + g_count++ * size, gaze, size);
    else g_left_out++;
    pthread_mutex_unlock(&g_lock);
  });
  double add = NAN, first = 0, before = 0, began = now();
  uint64_t number = 0;
  Beat beat = {0};
  for (;;) {
    sleep(10);
    pthread_mutex_lock(&g_lock);
    const unsigned count = g_count, left_out = g_left_out;
    memcpy(all, g_came, count * size);
    for (unsigned i = 0; i < count; ++i) beat_add(&beat, g_when[i], ARGazeGetUpdateTimestamp(all + i * size));
    g_count = g_left_out = 0;
    const BeatNumbers n = beat_take(&beat, now(), now() - began);
    began = now();
    pthread_mutex_unlock(&g_lock);
    SAY("%u samples (%.1f a second), %u more; %.0f ms old (95%%: %.0f ms), %.0f ms at most without one", count, n.rate, left_out, n.age_ms, n.age_95_ms, n.gap_ms);
    if (!count) continue;
    if (isnan(add)) {
      double found;
      find(all, count, size, &found);
      const float is = refine(all, count, size, 0.01, &found);
      if (!(is < 0.002f)) {
        SAY("  %s", isinf(is) ? "no rays to find the clock with" : "not the made-up gaze");
        continue;
      }
      SAY("  the sender's clock found: %.4f s, off by %.6f on average", found, is);
      add = first = found;
    } else {
      const float is = refine(all, count, size, 0.004, &add);
      if (!isinf(is)) SAY("  the sender's clock has gone %.3f ms from where it was first, off by %.6f on average", (add - first) * 1e3, is);
    }
    Tally t = {0};
    for (unsigned i = 0; i < count; ++i) compare(all + i * size, add, &t, &before, &number);
    SAY("  %u with a ray, %u without, %u at an edge; wrong: %u rays that are there or not, %u states, %u eyes' times, %u not worn", t.rays, t.without,
        t.edges, t.presence, t.states, t.times, t.other);
    SAY("  the worst direction: %.6f, place: %.6f m, turn of the head: %.6f, its place: %.6f m; %u not after the one before, %u numbers left out",
        t.direction, t.place, t.turn, t.at, t.order, t.numbers);
  }
}
