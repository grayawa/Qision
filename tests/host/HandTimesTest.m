// SPDX-License-Identifier: GPL-3.0-or-later
// No sample of the hands may be read twice: natural input divides by the time from one to the next. Here the hands' own
// writer (guest/arkit/algorithm.m, hands.m) runs against a small model of what arkitd does with its samples, as measured
// in visionOS 27.3: ps_writer_relinquish makes a sample the newest, ps_writer_publish wakes the graph that hands it to the
// services, and that graph takes the newest one, whichever it was woken for. The model comes late for every tenth sample
// and then looks at the worst moment, between those two calls for the next. scripts/test-hand-times.sh
#import "../../guest/arkit/algorithm.h"

#include <mach/mach_time.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdatomic.h>
#include <unistd.h>

enum { kRecords = 400, kEveryUs = 2000, kLateUs = 20000 };

struct ps_resource { uint64_t time, tracked; };
typedef void (*Observer)(void *array, void *data);

/// An output's stream and the graph that reads it.
@interface PSWriter () {
 @public
  pthread_mutex_t lock;
  pthread_cond_t change;
  ps_resource next, newest;
  BOOL woken, late, over;
  unsigned published, runs, reads, repeats, unknown;
  uint64_t last;
}
@end

static struct { void *first, *second, *data; } gObserver;  // of the output that is read
static _Atomic unsigned gStuckAfter;                            // runs after which the graph stands still; 0: never
static _Atomic BOOL gOver;
static NSMutableDictionary<NSString *, PSWriter *> *gWriters;

static void wait_us(PSWriter *w, unsigned us) {
  struct timespec t = {us / 1000000, us % 1000000 * 1000};
  pthread_cond_timedwait_relative_np(&w->change, &w->lock, &t);
}
static void graph(PSWriter *w) {
  pthread_mutex_lock(&w->lock);
  while (!w->over) {
    if (!w->woken || (gStuckAfter && w->runs >= gStuckAfter)) {
      wait_us(w, 10000);
      continue;
    }
    w->woken = NO;
    if (++w->runs % 10 == 0) {
      const uint64_t before = w->newest.time;
      const uint64_t until = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + kLateUs * 1000ull;
      w->late = YES;
      while (w->newest.time == before && clock_gettime_nsec_np(CLOCK_UPTIME_RAW) < until) wait_us(w, 1000);
    }
    ps_resource taken = w->newest;
    ++w->reads;
    w->repeats += taken.time == w->last;
    w->last = taken.time;
    w->late = NO;
    pthread_cond_broadcast(&w->change);
    pthread_mutex_unlock(&w->lock);
    if (gObserver.first) ((Observer)gObserver.first)(&taken, gObserver.data);
    if (gObserver.second) ((Observer)gObserver.second)(&taken, gObserver.data);
    pthread_mutex_lock(&w->lock);
  }
  pthread_mutex_unlock(&w->lock);
}

// Polaris, as far as the writer uses it.
ps_resource *ps_resource_array_get_resource(ps_resource_array *all, unsigned long long i) { return (ps_resource *)all + i; }
uint64_t ps_resource_get_timestamp(ps_resource *r, unsigned long long i) { return r->time; }
void *ps_resource_get_data_item(ps_resource *r, unsigned long long i) { return &r->tracked; }
void *ps_resource_data_get_bytes(void *item) { return item; }
void ps_resource_set_timestamp(ps_resource *r, unsigned long long i, uint64_t time) { r->time = time; }
unsigned long ps_writer_acquire(void *writer, ps_resource **out) { return *out = &((__bridge PSWriter *)writer)->next, 0; }
unsigned long ps_writer_relinquish(void *writer) {
  PSWriter *w = (__bridge PSWriter *)writer;
  pthread_mutex_lock(&w->lock);
  w->newest = w->next;
  pthread_cond_broadcast(&w->change);
  while (w->late) wait_us(w, 1000);  // a graph that is late looks now
  pthread_mutex_unlock(&w->lock);
  return 0;
}
unsigned long ps_writer_publish(void *writer, uint64_t frame) {
  PSWriter *w = (__bridge PSWriter *)writer;
  pthread_mutex_lock(&w->lock);
  w->woken = YES;
  ++w->published;
  w->unknown += !w->newest.tracked;
  pthread_cond_broadcast(&w->change);
  pthread_mutex_unlock(&w->lock);
  return 0;
}

@implementation PSTaskOutput
+ (instancetype)outputWithKey:(NSString *)key { return (id)[key copy]; }
@end
@implementation PSDataStream
+ (instancetype)dataStreamWithResourceKey:(NSString *)key options:(PSOptions *)o length:(unsigned long long)n { return nil; }
@end
@implementation PSGraphFrequencyVariable
+ (instancetype)variableFrequency { return nil; }
@end
@implementation PSGraph
- (instancetype)initWithName:(NSString *)name { return [super init]; }
- (void)setGraphFrequency:(id)frequency {}
- (void)addWriter:(PSWriter *)writer {}
@end
@implementation PSWriter
- (instancetype)initWithName:(NSString *)name withOutput:(PSTaskOutput *)output {
  if ((self = [super init])) {
    pthread_mutex_init(&lock, NULL), pthread_cond_init(&change, NULL);
    gWriters[(NSString *)output] = self;
    if ([(NSString *)output isEqualToString:@"read"]) [NSThread detachNewThreadWithBlock:^{ graph(self); }];
  }
  return self;
}
- (void *)getContext { return (__bridge void *)self; }
@end

// ARKitDaemon's part.
@implementation ARAlgorithm
+ (NSSet *)outputDescriptors { return nil; }
+ (long long)supportedStatus { return 0; }
+ (BOOL)isDeviceSupported { return NO; }
+ (void)prepopulatePolarisContext:(id)context executionContext:(id)execution {}
- (instancetype)initWithParameters:(id)parameters { return [super init]; }
- (NSSet *)createGraphs:(id)context forResourceKeys:(NSSet *)keys { return nil; }
- (BOOL)addResultResourceObserver:(id)observer forKey:(NSString *)key { return YES; }
- (BOOL)addRTObserverForService:(id)service key:(NSString *)key {
  typedef struct { void *first, *second, *data; } Functions;
  if (![key isEqualToString:@"read"]) return YES;
  Functions f = ((Functions(*)(id, SEL))[service methodForSelector:NSSelectorFromString(@"getObserverTaskData")])(service, NULL);
  gObserver.first = f.first, gObserver.second = f.second, gObserver.data = f.data;
  return YES;
}
- (void)didSubmitGraphsToPolaris {}
- (void)willRemoveGraphsFromPolaris {}
@end
@interface HandsAlgorithm : ARAlgorithm
@end
@implementation HandsAlgorithm
@end
NSString *const ARHandsMessageKey = @"", *const ARHandsMessageUpsampledKey = @"", *const ARHandsCorrectionDataOutputKey = @"";
NSString *const HandsKalmanFilterStateOutput = @"";
void pision_watch_withdrawals(void) {}

// The headset: a record every two milliseconds.
struct PisionTracking {
  uint64_t begun;
  _Atomic BOOL holdOpen, waiting, release, closed;
} gTracking, gReaders[2];
static unsigned gRun;
bool pision_tracking_there(void) { return true; }
PisionTracking *pision_tracking_open(uint32_t kinds) {
  if (kinds == kIdtrHead) {
    PisionTracking *t = &gReaders[gRun];
    if (t->holdOpen) {
      t->waiting = YES;
      while (!t->release) usleep(1000);
    }
    return t;
  }
  gTracking.begun = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
  return &gTracking;
}
void pision_tracking_close(PisionTracking *t) {
  if (t == &gTracking) gOver = YES;
  else t->closed = YES;
}
int pision_tracking_next(PisionTracking *t, uint64_t *have, unsigned ms, IdtrRecord *out) {
  if (t != &gTracking) {
    t->waiting = YES;
    while (!t->release) usleep(1000);
    return t == &gReaders[0] ? 0 : -1;
  }
  uint64_t now;
  while ((now = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t->begun) / (kEveryUs * 1000ull)) <= *have) usleep(100);
  if (now > kRecords) return -1;
  *have = now;
  memset(out, 0, sizeof *out);
  out->number = (uint32_t)now;
  out->time_mach = mach_absolute_time();
  return 1;
}
bool pision_tracking_now(PisionTracking *t, IdtrNow *out) { return false; }

/// The hands' algorithm with samples that say only whether there was a record. "read" is what a service reads, "unread" is
/// an output that nobody wants.
@interface PisionHandsAlgorithm : HandsAlgorithm <PisionAlgorithm>
@end
@interface Hands : PisionHandsAlgorithm
@end
@implementation Hands
+ (NSDictionary *)outputs { return @{@"read" : @8, @"unread" : @8}; }
- (void)made {}
- (BOOL)fill:(void *)sample ofKey:(NSString *)key from:(const IdtrRecord *)record { return *(uint64_t *)sample = record != NULL, YES; }
@end
@interface HandsAtOnce : Hands
@end
@implementation HandsAtOnce
+ (BOOL)waits { return NO; }
@end

static PSWriter *run(Class c, unsigned stuck_after) {
  gOver = NO, gStuckAfter = stuck_after;
  memset(&gObserver, 0, sizeof gObserver);
  gWriters = [NSMutableDictionary dictionary];
  id<PisionAlgorithm> a = [[c alloc] initWithParameters:nil];
  pision_graphs(a);
  pision_start(a);
  while (!gOver) usleep(1000);
  pision_stop(a);
  usleep(50000);
  PSWriter *w = gWriters[@"read"];
  pthread_mutex_lock(&w->lock);
  w->over = YES;
  pthread_mutex_unlock(&w->lock);
  printf("%s%s: %u samples, read %u times, %u of them twice, %u without a hand; nobody reads the other output: %u\n", class_getName(c),
         stuck_after ? ", the graph stands still" : "", w->published, w->reads, w->repeats, w->unknown, gWriters[@"unread"]->published);
  return w;
}

static int gFailed;
static void check(BOOL good, const char *what) {
  printf("%s %s\n", good ? "ok  " : "FAIL", what);
  gFailed += !good;
}

// Use the graph callbacks themselves. Keep the old reader inside tracking_next
// until the new graph has attached its own source.
@interface Reader : ARAlgorithm <PisionAlgorithm>
@property(atomic) PisionTracking *source;
@end
@implementation Reader
PISION_ALGORITHM
+ (NSDictionary *)outputs { return @{@"head" : @8}; }
+ (uint32_t)kinds { return kIdtrHead; }
- (void)reads:(PisionTracking *)t { self.source = t; }
- (BOOL)fill:(void *)sample ofKey:(NSString *)key from:(const IdtrRecord *)record { return NO; }
@end

static void await_flag(_Atomic BOOL *flag) {
  for (unsigned i = 0; i < 2000 && !*flag; ++i) usleep(1000);
  if (!*flag) abort();
}

static void restart(BOOL reuse, BOOL holdOpen) {
  Reader *a = [[Reader alloc] initWithParameters:nil];
  Reader *b = reuse ? a : [[Reader alloc] initWithParameters:nil];
  memset(gReaders, 0, sizeof gReaders);
  gRun = 0;
  gReaders[0].holdOpen = holdOpen;
  NSSet *graphs = [a createGraphs:nil forResourceKeys:nil];
  [a didSubmitGraphsToPolaris];
  await_flag(&gReaders[0].waiting);
  check(a.source == (holdOpen ? NULL : &gReaders[0]), "only an open reader is attached");
  [a willRemoveGraphsFromPolaris];
  check(!a.source, "removal detaches without waiting for the reader");
  gRun = 1;
  check(![graphs isEqual:[b createGraphs:nil forResourceKeys:nil]], "resubmission makes a new graph");
  [b didSubmitGraphsToPolaris];
  await_flag(&gReaders[1].waiting);
  check(b.source == &gReaders[1], "the next graph has its reader");
  gReaders[0].release = YES;
  await_flag(&gReaders[0].closed);
  check(b.source == &gReaders[1], reuse ? "a late reader leaves a reused algorithm alone" : "separate algorithms keep separate readers");
  gReaders[1].release = YES;
  await_flag(&gReaders[1].closed);
  check(!b.source, "a reader that loses tracking detaches before close");
  [b willRemoveGraphsFromPolaris];
}

int main(void) {
  @autoreleasepool {
    restart(YES, NO);
    restart(YES, YES);
    restart(NO, NO);
    PSWriter *w = run(HandsAtOnce.class, 0);
    check(w->repeats > 5, "a writer that does not wait has samples read twice (or this test tests nothing)");
    w = run(Hands.class, 0);
    check(w->repeats == 0, "no sample of the hands is read twice");
    check(w->published > 100 && w->reads >= w->published - 1, "and they come, each of them read");
    check(w->unknown == 0, "a graph that is late does not take the hands away");
    w = run(Hands.class, 20);
    check(w->unknown > 0 && w->published > 50, "when the graph stands still, the hands are said to be gone and go on");
  }
  return gFailed != 0;
}
