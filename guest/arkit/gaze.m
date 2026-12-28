// SPDX-License-Identifier: GPL-3.0-or-later
// Where the wearer looks, and whether the headset is worn (docs/vision/tracking.md, "The gaze").
//
// visionOS learns both from arkitd's gaze service, in one sample. PICO gives one ray for both eyes, so each eye gets
// the same direction from its own place (gaze_sample.h). Without a ray the samples go on and say that there is none: a
// silence would look like a dead service.
//
// Whether there is a gaze at all is not decided here. ikernel leaves it out of the records unless it may be there, and
// then a sample has "worn" in it and nothing of the eyes. Nor who gets one: that is the list of services in arkitd
// (tools/fwprep/vision.go) and ikernel's answer to a lookup (kernel/vision_services.h). No value of it is said anywhere.
//
// Interface names are from the Objective-C metadata and the exported symbols of visionOS 27.3 (24N311).
#import "algorithm.h"

#include <mach/mach_time.h>
#include <objc/runtime.h>
#include <simd/simd.h>

#include "gaze_sample.h"

extern NSString *const ARGazeDataSharedResourceKey;
extern size_t ARGazeGetSize(void);
extern bool ARGazeGetIsDeviceOnHead(const void *gaze);
extern int ARGazeGetMotionState(const void *gaze);
extern simd_float3 ARGazeGetBinocularGazePerceivedDirection(const void *gaze);
extern void ARGazeSetUpdateTimestamp(void *gaze, double seconds);
extern void ARGazeSetAllTimestamps(void *gaze, double seconds);  // the eyes' too
extern void ARGazeSetFrameId(void *gaze, uint64_t frame);
extern void ARGazeSetWorldFromDevice(void *gaze, const simd_float4x4 *device);

typedef struct { float a, b; bool c; } Enrollment;  // ARGazeLatestEnrollmentResult

// The head in visionOS's world.
static simd_float4x4 device(const IdtrRecord *r) {
  RigM3 turn = rig_of_quaternion(r->head.orientation);
  RigV3 at = rig_place(&r->head);
  if (r->world_known) {
    const RigM3 room = rig_of_quaternion(r->world.orientation);
    at = rig_add(rig_place(&r->world), rig_turn(room, at)), turn = rig_times(room, turn);
  }
  float all[16];
  rig_matrix(turn, at, all);
  simd_float4x4 m;
  memcpy(&m, all, sizeof m);
  return m;
}

@interface ARGazeGraphAlgorithm : ARAlgorithm
@end

@interface PisionGazeAlgorithm : ARGazeGraphAlgorithm <PisionAlgorithm>
@end
@implementation PisionGazeAlgorithm {
  NSMutableData *_worn;  // a sample that says "on the head", made by ARKit's own function: the flag has no setter
  BOOL _eyes;            // a ray arrives in the sample as it should
  double _tick;          // seconds
  double _last;          // the last sample's time
}
PISION_ALGORITHM
+ (uint32_t)kinds { return kIdtrGaze; }  // the head comes with it
+ (NSDictionary *)outputs { return @{ARGazeDataSharedResourceKey : @(ARGazeGetSize())}; }

- (void)made {
  // What a service calls on Apple's algorithm goes to its manager of the eye cameras, which it takes out of this object
  // without looking whether there is one. With an empty one the manager is nil, and nil takes any call.
  Ivar cache = class_getInstanceVariable(ARGazeGraphAlgorithm.class, "_algorithmCache");
  if (cache) object_setIvarWithStrongDefault(self, cache, [NSClassFromString(@"ARGazeGraphAlgorithmCache") new]);
  mach_timebase_info_data_t base;
  mach_timebase_info(&base);
  _tick = (double)base.numer / base.denom / 1e9;
  _worn = [NSMutableData dataWithLength:ARGazeGetSize()];
  ARGazeUpdateWithDictionary(_worn.mutableBytes, @{@"isDeviceOnHead" : @YES});
  if (!ARGazeGetIsDeviceOnHead(_worn.bytes)) _worn = nil;  // another version's names
  // The same for the names of the fields without a setter: a ray that is none of anybody's.
  NSMutableData *one = [NSMutableData dataWithLength:ARGazeGetSize()];
  const GazeRay ray = {{0, 0, 0}, {0.6f, 0, -0.8f}, {{0, 0, 0}, {0, 0, 0}}};
  _eyes = put_gaze(one.mutableBytes, &ray) && ARGazeGetIsDeviceOnHead(one.bytes) && ARGazeGetMotionState(one.bytes) == kMotionUnknown &&
          simd_distance(ARGazeGetBinocularGazePerceivedDirection(one.bytes), vector(ray.direction)) < 1e-6f;
}

- (BOOL)fill:(void *)sample ofKey:(NSString *)key from:(const IdtrRecord *)record {
  // Not known is not "taken off": a headset that is silent for a moment must not lock visionOS.
  if (!_worn || !record || !(record->flags & kIdtrWornKnown)) return NO;
  // Whoever works out a speed divides by the time between two samples: none has the time of the one before, or an earlier.
  const double seconds = [self timeOfKey:key from:record] * _tick;
  if (seconds <= _last && seconds > _last - 1) return NO;
  _last = seconds;
  GazeRay ray;
  if (!(_eyes && gaze_ray(record, &ray) && put_gaze(sample, &ray))) {
    memset(sample, 0, ARGazeGetSize());
    if (record->flags & kIdtrWorn) memcpy(sample, _worn.bytes, _worn.length);
  }
  memset(&ray, 0, sizeof ray);
  if (record->kinds & kIdtrGaze) {
    // With a ray and without: natural input takes the eyes' time for the sample's, and works out speeds from it.
    ARGazeSetAllTimestamps(sample, seconds);
    if ((record->head_flags & 3) == 3) {
      const simd_float4x4 at = device(record);
      ARGazeSetWorldFromDevice(sample, &at);
    }
  } else {
    ARGazeSetUpdateTimestamp(sample, seconds);
  }
  ARGazeSetFrameId(sample, record->number);
  return YES;
}
// A gaze is for the moment that the poses are for, as the hands are, so that the head and the ray belong together.
- (uint64_t)timeOfKey:(NSString *)key from:(const IdtrRecord *)record {
  return record->kinds & kIdtrGaze ? record->time_mach : record->made_mach;
}

// The gaze service hands these to the algorithm with the client's block. Apple's hand them on to the manager, and a
// block that nobody calls keeps the client waiting for good. The answer is that there is none.
- (void)getConfigurationWithCompletionHandler:(void (^)(NSDictionary *, NSDictionary *))answer { answer(nil, nil); }
- (void)getLatestGazeEnrollmentResultWithCompletionHandler:(void (^)(BOOL, Enrollment))answer { answer(NO, (Enrollment){0}); }
- (void)getEyeboxExtentForEye:(unsigned)eye completion:(void (^)(BOOL, NSData *, NSData *))answer { answer(NO, nil, nil); }
- (void)getAccessibilityMode:(void (^)(unsigned, NSError *, BOOL))answer { answer(0, nil, NO); }
- (void)getClipOnConfiguration:(void (^)(NSDictionary *))answer { answer(nil); }
- (void)getClipOnPose:(void (^)(id))answer { answer(nil); }
@end
