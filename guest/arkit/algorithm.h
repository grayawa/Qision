// SPDX-License-Identifier: GPL-3.0-or-later
// An algorithm in arkitd whose result comes finished from the headset (docs/vision/tracking.md, "The bundle in arkitd").
//
// arkitd's scheduler makes one when somebody asks for its output and drops it when nobody does. In between a thread
// reads the headset's records (tracking.h) and publishes a sample of each output for every record, through a Polaris
// writer, as a device would. An algorithm says what its outputs are and fills them in:
//
//   @interface PisionGazeAlgorithm : ARGazeGraphAlgorithm <PisionAlgorithm>
//   @end
//   @implementation PisionGazeAlgorithm
//   PISION_ALGORITHM
//   + (uint32_t)kinds { return kIdtrGaze; }
//   + (NSDictionary *)outputs { return @{ARGazeDataOutputKey : @(kGazeDataSize)}; }
//   - (BOOL)fill:(void *)sample ofKey:(NSString *)key from:(const IdtrRecord *)record { ... }
//   @end
//
// and its name goes into ARAlgorithms in Info.plist. Without ikernel's service (full VR's) none of them is
// supported, and arkitd is as if this bundle was not there.
//
// The superclass is Apple's algorithm for the same output, because arkitd's services look for one of that kind; plain
// ARAlgorithm where no service does. Ours is made as a plain ARAlgorithm all the same, past Apple's init, so whatever
// that init makes is not there. For that reason every method that Apple's class has in place of ARAlgorithm's is
// taken back to ARAlgorithm's (pision_take_back): its inputs and assets, which want cameras, and the ones that arkitd
// calls on any algorithm, as its health report does with latestError. What Apple's class adds, and a service calls,
// stays Apple's and may trip over what is missing: an algorithm has to answer it itself.
#pragma once
#import "polaris.h"

#include "tracking.h"

@protocol PisionAlgorithm <NSObject>
/// The outputs: a resource's key and the size of its sample.
+ (NSDictionary<NSString *, NSNumber *> *)outputs;
/// What it needs of the headset: kIdtrHead, kIdtrHands, kIdtrGaze. The headset is asked for no more than that.
+ (uint32_t)kinds;
/// Fills one sample, which is all zeros before. The record is NULL when none came for half a second (or
/// `patience`): the headset sends nothing, and what depends on it is not known. NO: nothing is published of this output this time. On the
/// reader's thread.
- (BOOL)fill:(void *)sample ofKey:(NSString *)key from:(const IdtrRecord *)record;
@optional
/// Called once at the end of its init, for what an algorithm keeps.
- (void)made;
/// How many milliseconds without a record are none, if not 500.
+ (unsigned)patience;
/// Whether other processes can have the outputs. If it is not there, no: the samples stay in arkitd.
+ (BOOL)shared;
/// Whether a sample is held back until arkitd's services have read the one before. For what must never be read twice.
+ (BOOL)waits;
/// For an algorithm of the head at this moment (kIdtrNow): how many samples a second. Then it is not asked for records,
/// but fill:ofKey:now: is called at this rate, with the head or, while it is not known, NULL.
+ (unsigned)rate;
- (BOOL)fill:(void *)sample ofKey:(NSString *)key now:(const IdtrNow *)now;
/// Called when this run's reader opens, then with NULL at graph removal or before the reader closes,
/// whichever comes first. Serialized with sample publication.
- (void)reads:(PisionTracking *)tracking;
/// The sample's time, in ticks of mach_absolute_time. If it is not there, when the record was made; a pose is for
/// another moment (time_mach).
- (uint64_t)timeOfKey:(NSString *)key from:(const IdtrRecord *)record;
@end

/// What arkitd asks of an algorithm, for a class with the protocol above.
void pision_take_back(Class c);
BOOL pision_supported(void);
NSSet *pision_output_keys(Class<PisionAlgorithm> c);
NSSet *pision_output_descriptors(Class<PisionAlgorithm> c);
void pision_add_streams(Class<PisionAlgorithm> c, PSContext *context);
NSSet *pision_graphs(id<PisionAlgorithm> a);
void pision_start(id<PisionAlgorithm> a);
void pision_stop(id<PisionAlgorithm> a);
/// ARAlgorithm's own init, past that of the class in between. For `self = ` in an init only.
id pision_init(__attribute__((ns_consumed)) id me, id parameters) __attribute__((ns_returns_retained));
/// From now on, an app that loses the wearer's permission for the hands loses the hands (withdrawn.m).
void pision_watch_withdrawals(void);

#define PISION_ALGORITHM                                                                                               \
  +(void)load { pision_take_back(self); }                                                                              \
  +(BOOL)isDeviceSupported { return pision_supported(); }                                                              \
  +(NSSet *)outputKeys { return pision_output_keys(self); }                                                            \
  +(NSSet *)outputDescriptors { return pision_output_descriptors(self); }                                              \
  +(void)prepopulatePolarisContext:(id)c executionContext:(id)e { pision_add_streams(self, c); }                       \
  -(instancetype)initWithParameters:(id)p { return self = pision_init(self, p); }                                      \
  -(instancetype)initWithParameters:(id)p previousAlgorithm:(id)before { return [self initWithParameters:p]; }         \
  -(NSSet *)createGraphs:(id)context forResourceKeys:(NSSet *)keys { return pision_graphs(self); }                     \
  -(void)didSubmitGraphsToPolaris { pision_start(self); }                                                              \
  -(void)willRemoveGraphsFromPolaris { pision_stop(self); }
