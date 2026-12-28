// SPDX-License-Identifier: GPL-3.0-or-later
// Exercise RealitySimulation's __refreshPose without a GPU or a running ARKit service.
// The method names, addresses and render loop fields are from visionOS 27.3 (24N311), slide 0.
#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <mach/mach_time.h>
#include <objc/runtime.h>
#include <ptrauth.h>

@interface NSObject (Pose)
- (id)initWithDeviceAnchor:(id)anchor;
- (void)deviceAnchorDidUpdate;
- (unsigned)state;
@end

// Only the fields read during refresh. A nil controller leaves the main layer in the world.
@interface TestLoop : NSObject {
@public
  char before[0xd8 - sizeof(void *)];
  NSObject *next, *last;
  char between[0x2a0 - 0xe8];
  id headset;
}
@end
@implementation TestLoop
- (id)compositorController { return nil; }
@end

int main(void) {
  @autoreleasepool {
    void *rs = dlopen("/System/Library/PrivateFrameworks/RealitySimulation.framework/RealitySimulation", RTLD_NOW);
    if (!rs) return fprintf(stderr, "%s\n", dlerror()), 2;
    Class pose = NSClassFromString(@"RSXRPose"), headset = NSClassFromString(@"RSARCXRHeadset");
    id (*anchor)(void) = dlsym(rs, "ar_device_anchor_create");
    void (*track)(id, long) = dlsym(rs, "ar_device_anchor_set_tracking_state");
    if (!pose || !headset || !anchor || !track ||
        (uintptr_t)ptrauth_strip(class_getMethodImplementation(pose, @selector(state)), ptrauth_key_function_pointer) != 0x26333e568)
      return fprintf(stderr, "expected 24N311 at slide 0\n"), 2;
    id (*refresh)(TestLoop *, uint64_t) = ptrauth_sign_unauthenticated((void *)0x2633068a8, ptrauth_key_function_pointer, 0);
    // Keep the fixture alive until process exit. Headset teardown expects a live eye tracking service.
    static TestLoop *loop;
    loop = [TestLoop new];
    // Plain init sets up the pose cache but leaves the predictor unset. The new device
    // anchor has no tracking at either requested time.
    loop->headset = [headset new];
    bool failed = false;
    for (unsigned old = 1; old <= 2; old++) {
      id previous = anchor();
      track(previous, old == 1 ? 2 : 1);
      loop->last = [[pose alloc] initWithDeviceAnchor:previous];
      [loop->last deviceAnchorDidUpdate];
      if ([loop->last state] != old) return 2;
      loop->next = [[pose alloc] initWithDeviceAnchor:anchor()];
      NSObject *result = refresh(loop, mach_absolute_time());
      printf("miss after tracking: %u -> %u\n", old, [result state]);
      if (result != loop->last || [result state] != old) failed = true;
    }
    loop->last = nil;
    loop->next = [[pose alloc] initWithDeviceAnchor:anchor()];
    NSObject *result = refresh(loop, mach_absolute_time());
    printf("miss without a previous pose: %u\n", [result state]);
    return failed || [result state] != 3;
  }
}
