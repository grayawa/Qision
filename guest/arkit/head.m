// SPDX-License-Identifier: GPL-3.0-or-later
// The head (docs/vision/tracking.md, "The head").
//
// Who asks ARKit for the head's pose has a predictor of Apple's in its own process. It wants two things: now and then
// the state of the head from arkitd, and the samples of the headset's inertial sensor since then, which it reads by
// itself (kernel/vision_imu.h). This algorithm makes the first from where the headset has the head at this moment.
//
// Interface names are from the Objective-C metadata and the exported symbols of visionOS 27.3 (24N311).
#import "algorithm.h"

#include <mach/mach_time.h>
#include <objc/runtime.h>
#include <os/log.h>
#include <simd/simd.h>

#include "predictor_state.h"

extern NSString *const kSLAMPLS_PredictorStateKey;
extern size_t CV3DPosePredictorStateGetSize(void);
extern simd_float4x4 ARVisionToRenderingCoordinateTransform(void);  // from its world, z up, to visionOS's, y up

typedef struct { int from, to; } Nodes;  // of CVCalibration; the device, which is what a head's pose is of, is 0
@interface ARCalibrationSnapshot : NSObject
- (BOOL)getSimdTransformBetween:(Nodes)nodes transform:(simd_float4x4 *)out;
@end
@interface ARCalibrationManager : NSObject
+ (ARCalibrationSnapshot *)currentSnapshot;
@end
@interface ARSLAMCameraParameters : NSObject
- (int)calibrationNode;
- (int)imuCalibrationNode;
@end
@interface ARSLAMOptions : NSObject
+ (instancetype)optionsForRegularSLAM;
- (NSArray<ARSLAMCameraParameters *> *)cameraParameters;
@end
@interface ARWorldTrackingAlgorithm : ARAlgorithm
@end

@interface PisionHeadAlgorithm : ARWorldTrackingAlgorithm <PisionAlgorithm>
@end
@implementation PisionHeadAlgorithm {
  PisionTracking *_tracking;
  double _tick;            // seconds
  BOOL _placed;            // the two below are known, and ikernel knows where the sensor is
  const char *_missing;    // the last thing said to be missing
  simd_double3 _sensor;    // on the head, in the head's axes
  simd_quatd _axes;        // the sensor's, in the head's
  double _camera_axes[9];  // as predictor_state wants them
  double _camera[3];
  simd_quatd _world;       // visionOS's axes in the predictor's world
}
PISION_ALGORITHM
+ (uint32_t)kinds { return kIdtrNow; }
+ (unsigned)rate { return 90; }
+ (NSDictionary *)outputs { return @{kSLAMPLS_PredictorStateKey : @(kPredictorStateSize)}; }

- (void)made {
  // As for the gaze (gaze.m): what a service calls on Apple's algorithm goes to a manager, which is nil here.
  Ivar cache = class_getInstanceVariable(ARWorldTrackingAlgorithm.class, "_algorithmCache");
  if (cache) object_setIvarWithStrongDefault(self, cache, [NSClassFromString(@"ARWorldTrackingAlgorithmCache") new]);
  mach_timebase_info_data_t base;
  mach_timebase_info(&base);
  _tick = (double)base.numer / base.denom / 1e9;
}

- (void)reads:(PisionTracking *)tracking { _tracking = tracking; }

static simd_quatd turn_of(simd_float4x4 m) {
  simd_double3x3 r = {{simd_double(m.columns[0].xyz), simd_double(m.columns[1].xyz), simd_double(m.columns[2].xyz)}};
  return simd_normalize(simd_quaternion(r));
}

static os_log_t log_to(void) { return os_log_create("dev.pision.arkit", "head"); }

// The predictor takes the sensor's place from the calibration, so it is asked here too. There may be none yet.
- (BOOL)place {
  if (_placed) return YES;
  const char *missing = NULL;
  simd_float4x4 m = matrix_identity_float4x4, eye = m;
  int node = -1;
  if (!_tracking) missing = "the headset's tracking";
  else if (CV3DPosePredictorStateGetSize() != kPredictorStateSize) missing = "a state of the size we know";
  else {
    ARSLAMCameraParameters *camera = [[NSClassFromString(@"ARSLAMOptions") optionsForRegularSLAM] cameraParameters].firstObject;
    ARCalibrationSnapshot *calibration = [NSClassFromString(@"ARCalibrationManager") currentSnapshot];
    if (camera) node = camera.imuCalibrationNode;
    if (!camera) missing = "ARKit's options for its cameras";
    else if (!calibration) missing = "a calibration";
    else if (![calibration getSimdTransformBetween:(Nodes){node, 0} transform:&m]) missing = "the sensor in the calibration";
    else if (![calibration getSimdTransformBetween:(Nodes){camera.calibrationNode, node} transform:&eye]) missing = "the first camera in the calibration";
  }
  if (!missing) {
    _sensor = simd_double(m.columns[3].xyz);
    _axes = turn_of(m);
    const simd_double3x3 turned = simd_matrix3x3(turn_of(eye));
    for (int i = 0; i < 3; i++) {
      for (int j = 0; j < 3; j++) _camera_axes[3 * i + j] = turned.columns[j][i];
      _camera[i] = eye.columns[3][i];
    }
    _world = simd_inverse(turn_of(ARVisionToRenderingCoordinateTransform()));
    simd_float4 q = simd_float(_axes.vector);
    IdtrPose place = {{m.columns[3].x, m.columns[3].y, m.columns[3].z}, {q.x, q.y, q.z, q.w}};
    if (pision_tracking_sensor(_tracking, &place)) {
      os_log(log_to(), "the inertial sensor (node %d) is at %.4f %.4f %.4f, turned %.4f %.4f %.4f %.4f", node, place.position[0],
             place.position[1], place.position[2], q.x, q.y, q.z, q.w);
      return _placed = YES;
    }
    missing = "ikernel's word that it knows where the sensor is";
  }
  if (missing != _missing) os_log_error(log_to(), "no state for the predictor yet: there is not %{public}s", missing);
  _missing = missing;
  return NO;
}

static simd_double3 vector(const float *f) { return simd_make_double3(f[0], f[1], f[2]); }
static simd_quatd turn(const float *f) { return simd_normalize(simd_quaternion((double)f[0], (double)f[1], (double)f[2], (double)f[3])); }

- (BOOL)fill:(void *)sample ofKey:(NSString *)key now:(const IdtrNow *)now {
  const uint32_t needed = kIdtrOrientationValid | kIdtrPositionValid;
  if (!now || (now->flags & needed) != needed || !now->world_known || ![self place]) return NO;
  // From the headset's room into visionOS's world, and on into the predictor's.
  simd_quatd room = simd_mul(_world, turn(now->world.orientation)), head = simd_mul(room, turn(now->head.orientation));
  simd_double3 arm = simd_act(head, _sensor), velocity = {0};
  if (now->flags & kIdtrVelocityValid) velocity = simd_act(room, vector(now->velocity));
  if (now->flags & kIdtrAngularVelocityValid) velocity += simd_cross(simd_act(room, vector(now->angular_velocity)), arm);
  simd_double3 position = simd_act(_world, vector(now->world.position)) + simd_act(room, vector(now->head.position)) + arm;
  simd_quatd sensor = simd_mul(head, _axes);
  double axes[9], at[3] = {position.x, position.y, position.z}, speed[3] = {velocity.x, velocity.y, velocity.z};
  for (int i = 0; i < 3; i++) {
    simd_double3 a = simd_act(sensor, (simd_double3){i == 0, i == 1, i == 2});
    axes[3 * i] = a.x, axes[3 * i + 1] = a.y, axes[3 * i + 2] = a.z;
  }
  predictor_state(sample, now->time_mach * _tick, axes, at, speed, _camera_axes, _camera);
  return YES;
}
- (BOOL)fill:(void *)sample ofKey:(NSString *)key from:(const IdtrRecord *)record { return NO; }
@end
