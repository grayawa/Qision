// SPDX-License-Identifier: GPL-3.0-or-later
// The hands as PICO tracks them, in place of Apple's own from the cameras (docs/vision/tracking.md, "The hands").
//
// arkitd's hands service asks for a message with all joints, which "the latest hands" are read from; a state that
// clients carry to another moment themselves (hands_state.h); and how far the hands have to be moved to look right to
// the wearer, which is not at all. All three are made from one record, so they and the head belong together, and they
// carry the moment that PICO's poses are for. No value of a hand is said anywhere, and none is kept but the last.
//
// Interface names are from the Objective-C metadata and the exported symbols of visionOS 27.3 (24N311).
#import "algorithm.h"

#include <mach/mach_time.h>
#include <simd/simd.h>

#include "hands_state.h"

extern NSString *const ARHandsMessageKey, *const ARHandsMessageUpsampledKey, *const ARHandsCorrectionDataOutputKey;
extern NSString *const HandsKalmanFilterStateOutput;

extern size_t ARHandsMessageSize(void);
extern void *ARHandsMessageGetUncorrectedData(void *message);
extern void *ARHandsMessageGetCorrectedData(void *message);
extern void ARHandsMessageSetAllTimestamps(void *message, double seconds);
extern void ARHandsMessageSetMidExpsoureTimestamp(void *message, double seconds);  // so spelt
extern void ARHandsMessageSetMessageId(void *message, uint64_t number);
extern void ARHandsCopy(void *to, const void *from);
extern void ARHandsSetDeviceToWorldTransform(void *hands, const simd_float4x4 *device);
extern void ARHandsSetSourceFrequencyDivider(void *hands, unsigned divider);
extern void ARHandsSetSystemPulseRate(void *hands, uint64_t pulse);
extern void ARHandsSetHandValidByType(void *hands, long side, bool valid);
extern void *ARHandsGetHandByTypeNoCheck(void *hands, long side);
extern void ARHandSetChirality(void *hand, long side);
extern void ARHandSetIdentifier(void *hand, uint64_t identifier);
extern void ARHandSetWristTransform(void *hand, const simd_float4x4 *wrist);
extern void ARHandSetWristConfidence(void *hand, float confidence);
extern void ARHandSetPalmCenter(void *hand, const simd_float3 *palm);
extern void ARHandSetAction(void *hand, uint64_t actions);
extern void ARHandSetActionCancelled(void *hand, bool cancelled);
extern void ARHandSetTrackingHealthScore(void *hand, float score);
extern void ARHandSetForearmJointTransformByType(void *hand, unsigned joint, const simd_float4x4 *transform);
extern void ARHandSetForearmConfidenceByType(void *hand, unsigned joint, float confidence);
extern void ARHandSetForearmJointUncertaintyByType(void *hand, unsigned joint, float uncertainty);
extern void *ARHandGetFingerByType(void *hand, long finger);
extern void ARFingerSetJointTransformByIndex(void *finger, int joint, const simd_float4x4 *transform);
extern void ARFingerSetJointConfidenceByIndex(void *finger, int joint, float confidence);
extern size_t ARHandsCorrectionSize(void);
extern void ARHandsCorrectionSetOffsets(void *correction, const void *corrected, const void *uncorrected);
extern void ARHandsCorrectionSetTimestamp(void *correction, double seconds);
extern void ARHandsCorrectionSetDataId(void *correction, uint64_t number);
extern size_t hands_state_v2_get_size(void);
extern void getRigTransformsFromEulerPose(const float *angles, const float *lengths, int side, simd_float4x4 *out, float scale,
                                          simd_float4 turn, simd_float4 knuckle);

static RigM3 axes(const float m[16]) { return (RigM3){{m[0], m[1], m[2]}, {m[4], m[5], m[6]}, {m[8], m[9], m[10]}}; }
static RigV3 place(const float m[16]) { return rig_v3(m[12], m[13], m[14]); }
static simd_float4x4 matrix(RigM3 turn, RigV3 at) {
  float all[16];
  rig_matrix(turn, at, all);
  simd_float4x4 m;
  memcpy(&m, all, sizeof m);
  return m;
}
// `b` as seen from `a`.
static simd_float4x4 from(const float a[16], const float b[16]) {
  return matrix(rig_times(rig_flip(axes(a)), axes(b)), rig_back(axes(a), rig_sub(place(b), place(a))));
}

@interface HandsAlgorithm : ARAlgorithm
@end

@interface PisionHandsAlgorithm : HandsAlgorithm <PisionAlgorithm>
@end
@implementation PisionHandsAlgorithm {
  HandRig _rigs[2];  // the right one, the left one, as everything of ARKit's
  BOOL _ready;
  double _tick;      // seconds
  NSMutableData *_message, *_correction, *_state;
  HandsPast _past[2];
  uint32_t _found[2], _room;
  uint32_t _number;  // the record that they are made from
  BOOL _made;        // from a record at all
  double _seconds, _stated;
  BOOL _due;         // whether this record makes a state
  float _device[16];
}
PISION_ALGORITHM
+ (uint32_t)kinds { return kIdtrHands; }
// Clients carry a hand on at its last speed until they are told that it is gone, and in half a second that is far.
+ (unsigned)patience { return 100; }
// Natural input divides by the time from one state to the next: the same one twice, and the hand is nowhere until it is lost.
+ (BOOL)waits { return YES; }
+ (NSDictionary *)outputs {
  // The service takes one of the two messages, as the client wants it. There is no slower one here.
  return @{
    ARHandsMessageKey : @(ARHandsMessageSize()),
    ARHandsMessageUpsampledKey : @(ARHandsMessageSize()),
    ARHandsCorrectionDataOutputKey : @(ARHandsCorrectionSize()),
    HandsKalmanFilterStateOutput : @(hands_state_v2_get_size()),
  };
}

- (void)made {
  pision_watch_withdrawals();
  mach_timebase_info_data_t base;
  mach_timebase_info(&base);
  _tick = (double)base.numer / base.denom / 1e9;
  _message = [NSMutableData dataWithLength:ARHandsMessageSize()];
  _correction = [NSMutableData dataWithLength:ARHandsCorrectionSize()];
  _state = [NSMutableData dataWithLength:sizeof(HandsState)];
  rig_matrix(rig_euler(0, 0, 0), rig_v3(0, 0, 0), _device);
  _ready = hands_state_v2_get_size() == sizeof(HandsState);
  for (int side = 0; side < 2; ++side) {
    float none[kRigAngles] = {0}, one[kRigJoints], rest[kRigJoints][16];
    for (int j = 0; j < kRigJoints; ++j) one[j] = 1;
    simd_float4x4 out[kRigJoints];
    getRigTransformsFromEulerPose(none, one, side, out, 1, simd_make_float4(0, 0, 0, 1), simd_make_float4(0, 0, 0, 1));
    memcpy(rest, out, sizeof rest);
    _ready = hand_rig_learn(&_rigs[side], side, rest) && _ready;
  }
}

- (void)dealloc {
  memset(_message.mutableBytes, 0, _message.length);
  memset(_correction.mutableBytes, 0, _correction.length);
  memset(_state.mutableBytes, 0, _state.length);
}

- (void)putHand:(const RigHand *)h of:(const IdtrHand *)hand side:(int)side in:(void *)hands head:(const float *)head {
  void *to = ARHandsGetHandByTypeNoCheck(hands, side);
  simd_float4x4 wrist = from(head, h->wrist);
  ARHandSetChirality(to, side);
  ARHandSetIdentifier(to, (uint64_t)hand->found << 1 | (unsigned)side);
  ARHandSetWristTransform(to, &wrist);
  ARHandSetWristConfidence(to, 1);
  ARHandSetTrackingHealthScore(to, 1);
  ARHandSetAction(to, (hand->flags & kIdtrPinching) != 0);
  ARHandSetActionCancelled(to, (hand->flags & kIdtrPinchCutOff) != 0);
  // Every joint is given in the one before it.
  for (int j = kRigThumb; j < kRigJoints; ++j) {
    const simd_float4x4 m = from(h->joints[rig_parent(j)], h->joints[j]);
    if (j >= kRigForearm) {
      ARHandSetForearmJointTransformByType(to, j - kRigForearm, &m);
      ARHandSetForearmConfidenceByType(to, j - kRigForearm, 0);  // guessed (hand_rig.h)
      ARHandSetForearmJointUncertaintyByType(to, j - kRigForearm, 1);
    } else {
      void *finger = ARHandGetFingerByType(to, j / 5);
      ARFingerSetJointTransformByIndex(finger, j < 5 ? j - kRigThumb : j % 5, &m);
      ARFingerSetJointConfidenceByIndex(finger, j < 5 ? j - kRigThumb : j % 5, 1);
    }
  }
  // Where Apple's predictor has the palm's middle: between the wrist and three knuckles, nearer to those.
  RigV3 palm = rig_scale(rig_add(rig_add(place(h->joints[6]), place(h->joints[11])), place(h->joints[16])), 2 / 7.0f);
  palm = rig_back(axes(head), rig_sub(rig_add(place(h->wrist), rig_turn(axes(h->wrist), palm)), place(head)));
  const simd_float3 middle = {palm.x, palm.y, palm.z};
  ARHandSetPalmCenter(to, &middle);
}

// Makes all three from a record, or from none: then no hand is there, and clients are told so.
- (void)take:(const IdtrRecord *)record {
  const double seconds = (record ? record->time_mach : mach_absolute_time()) * _tick;
  // The outputs are filled one after the other, each time from the same record or the same lack of one.
  if (record ? _made && record->number == _number : !_made && seconds - _seconds < 0.05) return;
  _due = !record || hands_state_due(_stated, seconds);
  if (_due) _stated = seconds;
  _made = record != NULL, _number = record ? record->number : _number + 1, _seconds = seconds;
  const unsigned pulse = record && record->display_rate >= 1 ? (unsigned)lroundf(record->display_rate) : 90;
  const IdtrPose nowhere = {{0, 0, 0}, {0, 0, 0, 1}};
  const IdtrPose *world = record && record->world_known ? &record->world : &nowhere;
  float head[16];
  const BOOL headed = record && (record->head_flags & 3) == 3;  // without it the hands are said from the room's middle
  const IdtrPose *h = headed ? &record->head : &nowhere;
  rig_matrix(rig_of_quaternion(h->orientation), rig_place(h), head);
  if (record) {
    const RigM3 room = rig_of_quaternion(world->orientation);
    rig_matrix(rig_times(room, axes(head)), rig_add(rig_place(world), rig_turn(room, place(head))), _device);
  }

  void *message = _message.mutableBytes, *correction = _correction.mutableBytes;
  HandsState *state = _state.mutableBytes;
  memset(message, 0, _message.length), memset(correction, 0, _correction.length), memset(state, 0, sizeof *state);
  void *hands = ARHandsMessageGetUncorrectedData(message);
  if (record && record->room != _room) memset(_past, 0, sizeof _past), _room = record->room;
  for (int side = 0; side < 2; ++side) {
    const IdtrHand *hand = record && record->kinds & kIdtrHands ? &record->hands[side == kRigRight] : NULL;
    RigHand is;
    if (hand && hand_rig_solve(&_rigs[side], hand, &is)) {
      if (hand->found != _found[side]) memset(&_past[side], 0, sizeof _past[side]), _found[side] = hand->found;
      ARHandsSetHandValidByType(hands, side, true);
      [self putHand:&is of:hand side:side in:hands head:head];
      if (_due) hands_state_hand(&_past[side], &state->hands[side], &_rigs[side], &is, hand, world, seconds);
      memset(&is, 0, sizeof is);
    } else {
      memset(&_past[side], 0, sizeof _past[side]);
    }
  }
  simd_float4x4 device;
  memcpy(&device, _device, sizeof device);
  ARHandsSetDeviceToWorldTransform(hands, &device);
  ARHandsSetSourceFrequencyDivider(hands, 1);
  ARHandsSetSystemPulseRate(hands, pulse);
  void *corrected = ARHandsMessageGetCorrectedData(message);
  ARHandsCopy(corrected, hands);
  ARHandsMessageSetAllTimestamps(message, seconds);
  ARHandsMessageSetMidExpsoureTimestamp(message, seconds);
  ARHandsMessageSetMessageId(message, _number);
  ARHandsCorrectionSetOffsets(correction, corrected, hands);
  ARHandsCorrectionSetTimestamp(correction, seconds);
  ARHandsCorrectionSetDataId(correction, _number);
  hands_state_times(state, seconds, _device, pulse);
}

- (BOOL)fill:(void *)sample ofKey:(NSString *)key from:(const IdtrRecord *)record {
  if (!_ready) return NO;
  [self take:record];
  if (!_due && [key isEqualToString:HandsKalmanFilterStateOutput]) return NO;
  NSData *made = [key isEqualToString:HandsKalmanFilterStateOutput]       ? _state
                 : [key isEqualToString:ARHandsCorrectionDataOutputKey] ? _correction
                                                                        : _message;
  memcpy(sample, made.bytes, made.length);
  return YES;
}
- (uint64_t)timeOfKey:(NSString *)key from:(const IdtrRecord *)record { return record ? record->time_mach : mach_absolute_time(); }

// What the hands service calls on Apple's algorithm, which hands it on to a hand model that is not there.
- (void)reconfigureWithConfigJSON:(id)json {}
- (void)reconfigureWithUseCase:(int)use {}
- (void)enableEmitRoyaUserEvents:(BOOL)on {}
- (void)userActivityChanged:(NSInteger)activity {}
- (id)flushLogBuffers { return nil; }
- (BOOL)shouldEnableVisualLoggers { return NO; }
- (void)setShouldEnableVisualLoggers:(BOOL)on {}
- (id)findGraphWithHandOutput:(id)graphs { return nil; }
@end
