// SPDX-License-Identifier: GPL-3.0-or-later
// The far end of gaze.m where the records have no gaze, for tests: a client of ARKit's gaze service, as visionOS's shell
// is one. It says when "on the head" changes, and every ten seconds how many samples came, how many of them had anything
// in them besides that flag, their time and their number, and how old they were. Of such a sample it would say how many
// bytes, never which values. With a gaze every sample has more in it: that is probe-gaze.m's to look at.
// A test's tool: no build and no app takes it along (scripts/build-arkit-probe.sh).
//
// The names are ARKitCore's and ARKitFoundation's exported ones, visionOS 27.3 (24N311).
#import <Foundation/Foundation.h>

#include <dlfcn.h>
#include <mach/mach_time.h>
#include <stdatomic.h>

typedef struct { float a, b; bool c; } Enrollment;  // ARGazeLatestEnrollmentResult
@interface Questions : NSObject  // ARGazeTrackingRemoteService
- (void)getConfigurationWithCompletionHandler:(void (^)(id, id))answer;
- (void)getLatestGazeEnrollmentResultWithCompletionHandler:(void (^)(BOOL, Enrollment))answer;
- (void)getAccessibilityMode:(void (^)(unsigned, NSError *, BOOL))answer;
- (void)getClipOnConfiguration:(void (^)(id))answer;
- (void)getClipOnPoseAsync:(void (^)(id))answer;
@end

static Questions *(*Create)(void);
static void (*OnHead)(id, void (^)(bool worn, double seconds));
static void (*Status)(id, void (^)(bool present, double seconds));
static void (*Tracking)(id, void (^)(const void *gaze));
static bool (*Eyebox)(id, unsigned eye, void *a, void *b);
static size_t (*SampleSize)(void);
static bool (*Worn)(const void *);
static double (*Time)(const void *);
static uint64_t (*Frame)(const void *);
static void (*SetTime)(void *, double);
static void (*SetFrame)(void *, uint64_t);
static void (*Update)(void *, NSDictionary *);

static double g_tick;
static double now(void) { return mach_absolute_time() * g_tick; }
#define SAY(format, ...) printf("%10.3f " format "\n", now(), ##__VA_ARGS__)

static atomic_uint g_samples, g_more, g_present;
static _Atomic double g_oldest;

// What a sample may have in it, made with the same functions: everything else counts.
static void look(const void *gaze) {
  const size_t size = SampleSize();
  uint8_t *allowed = calloc(1, size);
  if (Worn(gaze)) Update(allowed, @{@"isDeviceOnHead" : @YES});
  SetTime(allowed, Time(gaze));
  SetFrame(allowed, Frame(gaze));
  unsigned other = 0;
  for (size_t i = 0; i < size; i++) other += allowed[i] != ((const uint8_t *)gaze)[i];
  free(allowed);
  if (other && !atomic_fetch_add(&g_more, 1)) SAY("a sample with %u bytes of something else", other);
  const double age = now() - Time(gaze);
  if (age > g_oldest) g_oldest = age;
  if (!atomic_fetch_add(&g_samples, 1)) SAY("first sample");
}

int main(void) {
  setvbuf(stdout, NULL, _IOLBF, 0);
  mach_timebase_info_data_t base;
  mach_timebase_info(&base);
  g_tick = (double)base.numer / base.denom / 1e9;
  void *arkit = dlopen("/System/Library/PrivateFrameworks/ARKitCore.framework/ARKitCore", RTLD_NOW);
  if (!arkit) arkit = dlopen("/System/Library/Frameworks/ARKit.framework/ARKit", RTLD_NOW);
  struct { void *to; const char *name; } names[] = {
      {&Create, "ARCGazeServiceCreate"}, {&OnHead, "ARCGazeSetDeviceOnHeadStatusChangeCallback"},
      {&Status, "ARCGazeSetStatusDidChangeCallback"}, {&Tracking, "ARCGazeTrackingServiceSetTrackingCallback"},
      {&Eyebox, "ARCGazeTrackingServiceGetEyeboxExtent"}, {&SampleSize, "ARGazeGetSize"}, {&Worn, "ARGazeGetIsDeviceOnHead"},
      {&Time, "ARGazeGetUpdateTimestamp"}, {&Frame, "ARGazeGetFrameId"}, {&SetTime, "ARGazeSetUpdateTimestamp"},
      {&SetFrame, "ARGazeSetFrameId"}, {&Update, "ARGazeUpdateWithDictionary"}};
  for (size_t i = 0; i < sizeof names / sizeof *names; i++)
    if (!(*(void **)names[i].to = dlsym(RTLD_DEFAULT, names[i].name))) return SAY("%s is not there", names[i].name), 1;
  @autoreleasepool {
    Questions *service = Create();
    SAY("service: %s", service ? "made" : "none");
    OnHead(service, ^(bool worn, double seconds) { SAY("on head: %s, %.0f ms ago", worn ? "yes" : "no", (now() - seconds) * 1e3); });
    Status(service, ^(bool present, double seconds) { atomic_fetch_add(&g_present, 1), SAY("gaze status: %d", present); });
    Tracking(service, ^(const void *gaze) { look(gaze); });
    // Whoever serves the gaze has to answer the client's questions, or a client that waits hangs: the shell asks for the
    // eyebox without a time limit.
    [NSThread detachNewThreadWithBlock:^{
      sleep(8);
      __block atomic_uint answers = 0;
      [service getConfigurationWithCompletionHandler:^(id a, id b) { atomic_fetch_add(&answers, 1); }];
      [service getLatestGazeEnrollmentResultWithCompletionHandler:^(BOOL there, Enrollment e) { atomic_fetch_add(&answers, 1); }];
      [service getAccessibilityMode:^(unsigned mode, NSError *e, BOOL b) { atomic_fetch_add(&answers, 1); }];
      [service getClipOnConfiguration:^(id a) { atomic_fetch_add(&answers, 1); }];
      [service getClipOnPoseAsync:^(id a) { atomic_fetch_add(&answers, 1); }];
      uint8_t a[256] = {0}, b[256] = {0};
      SAY("asked for the eyebox");
      const bool got = Eyebox(service, 0, a, b);
      SAY("the eyebox: %s", got ? "there is one" : "there is none");
      sleep(1);
      SAY("%u of 5 other questions answered", answers);
    }];
    for (unsigned before = 0;;) {
      sleep(10);
      const unsigned n = g_samples;
      SAY("%u samples (%.1f/s), %u with something else in them, gaze status said %u times, the oldest %.0f ms", n, (n - before) / 10.0,
          g_more, g_present, atomic_exchange(&g_oldest, 0) * 1e3);
      before = n;
    }
  }
}
