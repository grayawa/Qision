// SPDX-License-Identifier: GPL-3.0-or-later
// A client of the hands service that takes no "no" for an answer, for tests: it does without ARKit's session, starts the
// service's own object, and then looks straight into the four channels that arkitd gives it, whatever ARKit's code
// would say about permission. It tells every five seconds how many messages came through each of them. A client that may
// not see hands has to get none, and least of all states, which carry the hands to any moment.
// Counts only, never a value. A test's tool: no build and no app takes it along (scripts/build-arkit-probe.sh).
//
// Interface names are from the Objective-C metadata and the exported symbols of visionOS 27.3 (24N311).
#import <Foundation/Foundation.h>
#import <objc/message.h>
#import <objc/runtime.h>

#include <dlfcn.h>
#include <mach/mach_time.h>

@interface NSObject (ARRemoteService)
- (void)_startService;
- (BOOL)isDataAccessAllowed;
@end

static double g_tick;
static double now(void) { return mach_absolute_time() * g_tick; }
#define SAY(format, ...) printf("%10.3f " format "\n", now(), ##__VA_ARGS__)

static const char *const kChannels[] = {"_reader", "_upsampled_reader", "_hands_state_v2_reader", "_hands_correction_reader"};
static const char *const kNames[] = {"message", "message, more often", "state", "correction"};
enum { kCount = sizeof kChannels / sizeof *kChannels };

int main(int argc, char **argv) {
  setvbuf(stdout, NULL, _IOLBF, 0);
  mach_timebase_info_data_t base;
  mach_timebase_info(&base);
  g_tick = (double)base.numer / base.denom / 1e9;
  if (!dlopen("/System/Library/PrivateFrameworks/ARKitCore.framework/ARKitCore", RTLD_NOW)) return SAY("no ARKitCore: %s", dlerror()), 1;
  Class service = objc_getClass("ARHandTrackingRemoteService");
  bool (*latest)(void *reader, void *to) = dlsym(RTLD_DEFAULT, "ar_rt_reader_get_latest");
  ptrdiff_t at[kCount];
  for (int i = 0; i < kCount; ++i) {
    Ivar ivar = service ? class_getInstanceVariable(service, kChannels[i]) : NULL;
    if (!ivar || !latest) return SAY("the names are not there"), 1;
    at[i] = ivar_getOffset(ivar);
  }
  static char buffer[1 << 16];
  @autoreleasepool {
    NSObject *hands = [[service alloc] init];
    SAY("the service's object: %s", hands ? "made" : "none");
    if (!hands) return 1;
    [hands _startService];
    for (;;) {
      unsigned got[kCount] = {0}, open = 0;
      const double until = now() + 5;
      while (now() < until) {
        for (int i = 0; i < kCount; ++i) {
          char *reader = (char *)(__bridge void *)hands + at[i];
          if (!*(void **)reader) continue;
          open |= 1u << i;
          got[i] += latest(reader, buffer);
        }
        usleep(4000);
      }
      char line[256] = "";
      for (int i = 0; i < kCount; ++i)
        snprintf(line + strlen(line), sizeof line - strlen(line), "; %s: %s, %u", kNames[i], open >> i & 1 ? "open" : "closed", got[i]);
      SAY("ARKit says that data is %s%s", [hands isDataAccessAllowed] ? "allowed" : "not allowed", line);
    }
  }
}
