// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: a ray (gaze_ray.h) as a sample of ARKit's gaze, by ARKitFoundation's exported functions: visionOS 27.3 (24N311).
// gaze.m fills arkitd's samples with it, and probe-judge.m has visionOS's own judge of the eyes look at them.
#pragma once
#import <Foundation/Foundation.h>
#include <simd/simd.h>

#include "gaze_ray.h"

extern bool ARGazeUpdateWithDictionary(void *gaze, NSDictionary *values);
extern void ARGazeSetBinocularGazeOrigin(void *gaze, const simd_float3 *origin);
extern void ARGazeSetBinocularGazeDirection(void *gaze, const simd_float3 *direction);
extern void ARGazeSetBinocularGazeValidity(void *gaze, float validity);
extern void ARGazeSetBinocularGazeTrackingState(void *gaze, unsigned state);
extern void *ARGazeGetEyeRefForEye(void *gaze, unsigned eye);
extern void AREyeSetEyeType(void *eye, unsigned which);
extern void AREyeSetGazeOrigin(void *eye, const simd_float3 *origin);
extern void AREyeSetGazeDirection(void *eye, const simd_float3 *direction);
extern void AREyeSetGazeSmarterPerceivedOrigin(void *eye, const simd_float3 *origin);
extern void AREyeSetGazeSmarterPerceivedDirection(void *eye, const simd_float3 *direction);
extern void AREyeSetEyeballCenter(void *eye, const simd_float3 *place);
extern void AREyeSetPupilCenter(void *eye, const simd_float3 *place);
extern void AREyeSetPupilDiameter(void *eye, float metres);
extern void AREyeSetEyeOpenness(void *eye, float openness);
extern void AREyeSetGazeValidity(void *eye, float validity);
extern void AREyeSetGazeTrackingState(void *eye, unsigned state);

enum { kTracked = 1, kMotionUnknown = -1 };  // ARGaze's states: 0 is "no gaze"; whether the eye rests or jumps

// The size of a pupil, in metres, which PICO does not say: an ordinary one. visionOS moves its ray only while the eye
// rests, and works that out with a small network that has the pupils' sizes among its values
// (docs/vision/tracking.md, "The gaze"). Without them an eye never rests for it, and the ray stays
// where the first look was. Which size it is makes no difference, from 2 to 6 mm (probe-judge.m).
static const float kPupil = 0.0035f;

static NSArray *numbers(RigV3 v) { return @[ @(v.x), @(v.y), @(v.z) ]; }
static simd_float3 vector(RigV3 v) { return simd_make_float3(v.x, v.y, v.z); }

// Fills a sample that says "on the head" and has the ray. Some fields have no setter and go through ARKit's own function
// for a dictionary, which makes all of the sample zero that the dictionary does not name. So that is the first thing.
static inline BOOL put_gaze(void *sample, const GazeRay *ray) {
  NSArray *way = numbers(ray->direction);
  NSDictionary *eyes[2];
  for (int i = 0; i < 2; ++i)
    eyes[i] = @{@"gazePerceivedOrigin" : numbers(ray->eyes[i]), @"gazePerceivedDirection" : way, @"eyeIsEnrolled" : @YES};
  if (!ARGazeUpdateWithDictionary(sample, @{
        @"isDeviceOnHead" : @YES,
        @"isGazeEnrolled" : @YES,
        @"gazeMotionState" : @(kMotionUnknown),
        @"binocularGazePerceivedOrigin" : numbers(ray->origin),
        @"binocularGazePerceivedDirection" : way,
        @"leftEye" : eyes[0],
        @"rightEye" : eyes[1],
      }))
    return NO;
  const simd_float3 origin = vector(ray->origin), direction = vector(ray->direction);
  ARGazeSetBinocularGazeOrigin(sample, &origin);
  ARGazeSetBinocularGazeDirection(sample, &direction);
  ARGazeSetBinocularGazeValidity(sample, 1);
  ARGazeSetBinocularGazeTrackingState(sample, kTracked);
  for (unsigned i = 0; i < 2; ++i) {
    void *eye = ARGazeGetEyeRefForEye(sample, i);
    const simd_float3 place = vector(ray->eyes[i]);
    AREyeSetEyeType(eye, i);
    AREyeSetGazeOrigin(eye, &place);
    AREyeSetGazeDirection(eye, &direction);
    AREyeSetGazeSmarterPerceivedOrigin(eye, &place);
    AREyeSetGazeSmarterPerceivedDirection(eye, &direction);
    AREyeSetEyeballCenter(eye, &place);
    AREyeSetPupilCenter(eye, &place);
    AREyeSetPupilDiameter(eye, kPupil);
    AREyeSetEyeOpenness(eye, 1);
    AREyeSetGazeValidity(eye, 1);
    AREyeSetGazeTrackingState(eye, kTracked);
  }
  return YES;
}
