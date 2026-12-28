// SPDX-License-Identifier: GPL-3.0-or-later
// The world for apps (docs/vision/tracking.md, "The world for apps"): whether the tracking is good, and the anchors.
//
// arkitd's world tracking service asks for the output below and then talks to the algorithm that makes it, by calls and
// not by samples. The headset keeps its room in place by itself, and ikernel keeps that room in place in visionOS's
// world, also when the headset is recentred. So an anchor stays where it was put, and all there is to do is to
// remember it. It is remembered as long as arkitd lives: after that nothing says where the old world was, and an anchor
// in a wrong place is worse than none.
//
// Interface names are from the Objective-C metadata and the exported symbols of visionOS 27.3 (24N311).
#import "algorithm.h"

#include <mach/mach_time.h>
#include <objc/runtime.h>
#include <os/lock.h>
#include <os/log.h>
#include <simd/simd.h>

extern simd_float4x4 ARVisionToRenderingCoordinateTransform(void), ARRenderingToVisionCoordinateTransform(void);
// Apple's anchor is no object of Core Foundation's: it has its own retain and release.
typedef const struct Anchor *Anchor;
extern Anchor CV3DSLAMAnchorCreateWithGroupIDString(CFUUIDRef name, CFStringRef group, CFErrorRef *error,
                                                    simd_float4x4 anchor_from_world);
extern bool CV3DSLAMAnchorSetType(Anchor anchor, uint8_t type, CFErrorRef *error);
extern void CV3DSLAMAnchorRetain(Anchor anchor), CV3DSLAMAnchorRelease(Anchor anchor);

typedef struct { int lost; BOOL turns_only, travels, spare; } State;  // of didUpdateTrackingState:

@protocol WorldObserver <NSObject>
@optional
- (void)didUpdateTrackingState:(State)state;
- (void)didUpdateSLAMAnchors:(NSArray *)updated removedAnchors:(NSArray *)removed externalAnchors:(NSArray *)external
                requestInfos:(NSArray *)answered loadedPinnedAreas:(NSSet *)areas removedPinnedAreas:(NSSet *)gone
                   timestamp:(double)seconds;
@end
@interface ARSLAMState : NSObject
+ (NSString *)resourceKey;
@end
@interface ARWorldTrackingAlgorithm : ARAlgorithm
@end

/// What the service takes for the answer to a question for all anchors: it looks at the identifier alone.
@interface PisionAnswered : NSObject
@property(readonly) NSUUID *identifier;
@end
@implementation PisionAnswered
- (instancetype)initWith:(NSUUID *)identifier {
  if ((self = [super init])) _identifier = identifier;
  return self;
}
@end

/// One of Apple's anchors, for our own collections.
@interface PisionAnchor : NSObject {
 @public
  Anchor anchor;
}
@end
@implementation PisionAnchor
- (void)dealloc { CV3DSLAMAnchorRelease(anchor); }
@end

static const void *keep(CFAllocatorRef a, const void *anchor) { return CV3DSLAMAnchorRetain(anchor), anchor; }
static void let_go(CFAllocatorRef a, const void *anchor) { CV3DSLAMAnchorRelease(anchor); }
/// An array of the anchors themselves, as Apple's tracker hands them out. Nothing may be done with its elements here.
static NSArray *bare(NSArray<PisionAnchor *> *all) {
  static const CFArrayCallBacks calls = {.retain = keep, .release = let_go};
  CFMutableArrayRef out = CFArrayCreateMutable(NULL, 0, &calls);
  for (PisionAnchor *one in all) CFArrayAppendValue(out, one->anchor);
  return CFBridgingRelease(out);
}

@interface PisionWorldAlgorithm : ARWorldTrackingAlgorithm <PisionAlgorithm>
@end

// The anchors outlive the algorithm, which goes away whenever no app asks for the world. By group, which is an app.
static NSMutableDictionary<NSString *, NSMutableDictionary<NSUUID *, PisionAnchor *> *> *g_anchors;
static os_unfair_lock g_lock = OS_UNFAIR_LOCK_INIT;

@implementation PisionWorldAlgorithm {
  NSHashTable *_states, *_places;  // who wants to hear of the state, and of the anchors; both under g_lock
  dispatch_queue_t _tell;          // the observers are called here, in order, and without the lock
  PisionTracking *_now;
  double _tick;  // seconds
  State _state;
  BOOL _known;   // _state is what was last seen
}
PISION_ALGORITHM
+ (uint32_t)kinds { return kIdtrHead | kIdtrNow; }
// Nothing is ever published of it: what it holds is a state of Apple's tracker, and there is none.
+ (NSDictionary *)outputs { return @{[NSClassFromString(@"ARSLAMState") resourceKey] : @8}; }

- (void)made {
  // As for the gaze (gaze.m): what is not answered here goes to a manager, which is nil.
  Ivar cache = class_getInstanceVariable(ARWorldTrackingAlgorithm.class, "_algorithmCache");
  if (cache) object_setIvarWithStrongDefault(self, cache, [NSClassFromString(@"ARWorldTrackingAlgorithmCache") new]);
  mach_timebase_info_data_t base;
  mach_timebase_info(&base);
  _tick = (double)base.numer / base.denom / 1e9;
  _states = [NSHashTable weakObjectsHashTable];
  _places = [NSHashTable weakObjectsHashTable];
  _tell = dispatch_queue_create("dev.pision.arkit.world", DISPATCH_QUEUE_SERIAL);
  static dispatch_once_t once;
  dispatch_once(&once, ^{ g_anchors = [NSMutableDictionary dictionary]; });
}

- (void)reads:(PisionTracking *)tracking {
  os_unfair_lock_lock(&g_lock);
  _now = tracking;
  os_unfair_lock_unlock(&g_lock);
}

// Each record, only to see whether the tracking is as good as before.
- (BOOL)fill:(void *)sample ofKey:(NSString *)key from:(const IdtrRecord *)record {
  State s = {.lost = 1};
  if (record && record->head_flags & kIdtrOrientationValid && record->state != kIdtrStateLost) {
    s.lost = 0;
    s.turns_only = !(record->head_flags & kIdtrPositionValid);
  }
  os_unfair_lock_lock(&g_lock);
  BOOL news = !_known || s.lost != _state.lost || s.turns_only != _state.turns_only;
  _state = s, _known = YES;
  NSArray *who = news ? _states.allObjects : nil;
  os_unfair_lock_unlock(&g_lock);
  if (news) [self say:s to:who];
  return NO;
}

- (void)say:(State)s to:(NSArray *)who {
  dispatch_async(_tell, ^{
    for (id<WorldObserver> o in who)
      if ([o respondsToSelector:@selector(didUpdateTrackingState:)]) [o didUpdateTrackingState:s];
  });
}

- (void)updated:(NSArray<PisionAnchor *> *)updated removed:(NSArray<PisionAnchor *> *)removed answered:(NSArray *)answered
             to:(NSArray *)who {
  NSArray *there = bare(updated), *gone = bare(removed);
  double seconds = mach_absolute_time() * _tick;
  dispatch_async(_tell, ^{
    for (id<WorldObserver> o in who)
      if ([o respondsToSelector:@selector(didUpdateSLAMAnchors:removedAnchors:externalAnchors:requestInfos:loadedPinnedAreas:removedPinnedAreas:timestamp:)])
        [o didUpdateSLAMAnchors:there removedAnchors:gone externalAnchors:@[] requestInfos:answered
              loadedPinnedAreas:[NSSet set] removedPinnedAreas:[NSSet set] timestamp:seconds];
  });
}

static NSError *cannot(NSString *what) {
  return [NSError errorWithDomain:@"dev.pision.arkit" code:1 userInfo:@{NSLocalizedDescriptionKey : what}];
}

#pragma mark - What the service calls

- (void)addObserver:(id)observer {
  if (!observer) return;
  os_unfair_lock_lock(&g_lock);
  [_states addObject:observer];
  BOOL known = _known;
  State s = _state;
  os_unfair_lock_unlock(&g_lock);
  if (known) [self say:s to:@[ observer ]];
}
- (void)addAnchorObserver:(id)observer {
  if (!observer) return;
  os_unfair_lock_lock(&g_lock);
  [_places addObject:observer];
  os_unfair_lock_unlock(&g_lock);
}

// An app is there (again): it hears of all its anchors. The service passes on those of its own group only.
- (BOOL)addAnchorGroup:(NSString *)group {
  os_unfair_lock_lock(&g_lock);
  NSArray *all = group ? g_anchors[group].allValues : nil, *who = _places.allObjects;
  os_unfair_lock_unlock(&g_lock);
  if (all.count) [self updated:all removed:@[] answered:@[] to:who];
  return group != nil;
}
- (BOOL)removeAnchorGroup:(NSString *)group { return group != nil; }  // it is not there now; its anchors stay

- (void)getAllAnchorsWithGroupID:(NSString *)group requestID:(NSUUID *)request reply:(void (^)(NSError *))reply {
  os_unfair_lock_lock(&g_lock);
  NSArray *all = group ? g_anchors[group].allValues : nil, *who = _places.allObjects;
  os_unfair_lock_unlock(&g_lock);
  if (reply) reply(nil);
  [self updated:all ?: @[] removed:@[] answered:request ? @[ [[PisionAnswered alloc] initWith:request] ] : @[] to:who];
}

- (void)addAnchorWithID:(NSUUID *)name groupID:(NSString *)group anchorType:(uint8_t)type
        renderTransform:(simd_float4x4)place reply:(void (^)(NSError *))reply {
  // Apple's own anchor object holds the world as the anchor sees it, in the tracker's axes.
  simd_float4x4 m = simd_mul(simd_mul(ARRenderingToVisionCoordinateTransform(), place), ARVisionToRenderingCoordinateTransform());
  [self addAnchorWithID:name groupID:group anchorType:type visionTransform:simd_inverse(m) reply:reply];
}
- (void)addAnchorWithID:(NSUUID *)name groupID:(NSString *)group anchorType:(uint8_t)type
        visionTransform:(simd_float4x4)world reply:(void (^)(NSError *))reply {
  PisionAnchor *anchor = nil;
  if (name && group && isfinite(simd_determinant(world))) {
    uuid_t bytes;
    [name getUUIDBytes:bytes];
    CFUUIDRef cf = CFUUIDCreateFromUUIDBytes(NULL, *(CFUUIDBytes *)bytes);
    CFErrorRef error = NULL;
    Anchor made = CV3DSLAMAnchorCreateWithGroupIDString(cf, (__bridge CFStringRef)group, &error, world);
    CFRelease(cf);
    if (made) (anchor = [PisionAnchor new])->anchor = made;
    if (made && !CV3DSLAMAnchorSetType(made, type, &error)) anchor = nil;
    if (error) CFRelease(error);
  }
  if (!anchor) {
    if (reply) reply(cannot(@"The anchor cannot be made."));
    return;
  }
  os_unfair_lock_lock(&g_lock);
  if (!g_anchors[group]) g_anchors[group] = [NSMutableDictionary dictionary];
  g_anchors[group][name] = anchor;
  NSArray *who = _places.allObjects;
  os_unfair_lock_unlock(&g_lock);
  if (reply) reply(nil);
  [self updated:@[ anchor ] removed:@[] answered:@[] to:who];
}
- (BOOL)removeAnchorWithID:(NSUUID *)name groupID:(NSString *)group outError:(NSError **)error {
  os_unfair_lock_lock(&g_lock);
  PisionAnchor *anchor = name && group ? g_anchors[group][name] : nil;
  if (anchor) [g_anchors[group] removeObjectForKey:name];
  NSArray *who = _places.allObjects;
  os_unfair_lock_unlock(&g_lock);
  if (!anchor) {
    if (error) *error = cannot(@"There is no such anchor.");
    return NO;
  }
  [self updated:@[] removed:@[ anchor ] answered:@[] to:who];
  return YES;
}
- (void)deleteAnchorGroup:(NSString *)group reply:(void (^)(NSError *))reply {
  os_unfair_lock_lock(&g_lock);
  NSArray *all = group ? g_anchors[group].allValues : nil, *who = _places.allObjects;
  if (group) [g_anchors removeObjectForKey:group];
  os_unfair_lock_unlock(&g_lock);
  if (reply) reply(nil);
  if (all.count) [self updated:@[] removed:all answered:@[] to:who];
}
- (NSSet *)getAllPersistedAnchorGroups { return [NSSet set]; }  // none is kept over a restart

- (BOOL)is3DOFTracking {
  os_unfair_lock_lock(&g_lock);
  BOOL turns_only = _known && !_state.lost && _state.turns_only;
  os_unfair_lock_unlock(&g_lock);
  return turns_only;
}

// Recentring for travelling, and sharing the world with others nearby: there is neither. A block that nobody calls
// would keep the client waiting.
- (void)requestTravelModeRecenteringWithReply:(void (^)(BOOL))reply { if (reply) reply(NO); }
- (void)getAllLoadedPinnedAreas:(void (^)(NSSet *))reply { if (reply) reply([NSSet set]); }
- (void)removeEmptyPinnedAreaOrPinnedAreaWithUUID:(NSUUID *)area reply:(void (^)(BOOL, NSError *))reply {
  if (reply) reply(NO, cannot(@"There is no such area."));
}

// The head at a time near now, carried there by its velocities. 2: not known.
- (NSInteger)getRenderPose:(simd_float4x4 *)out atTimestamp:(double)seconds lastInertialTimestamp:(double *)inertial
     currentStateTimestamp:(double *)state {
  IdtrNow now;
  os_unfair_lock_lock(&g_lock);
  bool there = _now && pision_tracking_now(_now, &now);
  os_unfair_lock_unlock(&g_lock);
  const uint32_t needed = kIdtrOrientationValid | kIdtrPositionValid;
  double made = there ? now.time_mach * _tick : 0, ahead = seconds - made;
  if (inertial) *inertial = made;
  if (state) *state = made;
  if (out) *out = matrix_identity_float4x4;
  if (!there || (now.flags & needed) != needed || !now.world_known || fabs(ahead) > 0.1 || !out) return 2;
  simd_quatf room = simd_quaternion(now.world.orientation[0], now.world.orientation[1], now.world.orientation[2], now.world.orientation[3]);
  simd_quatf head = simd_quaternion(now.head.orientation[0], now.head.orientation[1], now.head.orientation[2], now.head.orientation[3]);
  simd_float3 at = simd_make_float3(now.head.position[0], now.head.position[1], now.head.position[2]);
  if (now.flags & kIdtrVelocityValid) at += simd_make_float3(now.velocity[0], now.velocity[1], now.velocity[2]) * (float)ahead;
  if (now.flags & kIdtrAngularVelocityValid) {
    simd_float3 turn = simd_make_float3(now.angular_velocity[0], now.angular_velocity[1], now.angular_velocity[2]) * (float)ahead;
    float angle = simd_length(turn);
    if (angle > 1e-6f) head = simd_mul(simd_quaternion(angle, turn / angle), head);
  }
  *out = simd_matrix4x4(simd_normalize(simd_mul(room, head)));
  out->columns[3] = simd_make_float4(simd_make_float3(now.world.position[0], now.world.position[1], now.world.position[2]) + simd_act(room, at), 1);
  return 0;
}
@end
