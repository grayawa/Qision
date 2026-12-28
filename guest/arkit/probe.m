// SPDX-License-Identifier: GPL-3.0-or-later
// A probe for arkitd (visionOS): do algorithms of ours run in it, and does Polaris carry their samples, without a camera?
//
// arkitd loads this bundle through its own loader for added algorithms (docs/vision/tracking.md, "The
// bundle in arkitd"). The bundle names two algorithms, each with one output that nothing of Apple's knows:
//
//   timer:  a task that Polaris runs at a fixed rate, woken by Polaris's own timer stream
//   writer: a thread of ours publishes a sample when it has one, as a device would
//
// and with ikernel's service for the headset's tracking (full VR's) a third, on the base our real algorithms
// have (algorithm.h): a sample for every record of the headset, with the record's number in it and nothing else of it.
//
// Some seconds after loading, the probe asks arkitd's scheduler for both outputs the way polarisd does for another
// process, so everything after that is Apple's code: finding the algorithm, making it, its graphs, their commit and
// the observer that gets the samples. It lets go of them once and asks again. It reads no sensor and no tracking
// data: a sample holds a count and a time.
//
// Every step is written to the log as it is reached, and the watcher names the last one, so a count of zero says where
// it stopped. A plain timer of the same rate runs beside it: if that one is late too, it is not Polaris.
//
// Interface names of ARKitDaemon and Polaris are from the Objective-C metadata and the exported symbols of visionOS
// 27.3 (24N311).
#import "algorithm.h"

#include <fcntl.h>
#include <mach/mach_time.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <unistd.h>

@interface ARPolarisGraphScheduler : NSObject
- (void)_handleRequestWithAddedKeys:(NSSet *)added removedKeys:(NSSet *)removed;
@end
@interface PSTaskInput : NSObject
+ (instancetype)inputWithKey:(NSString *)key;
@end
@interface PSGraphFrequencyFixed : NSObject
+ (instancetype)fixedFrequency:(unsigned long long)hz;
@end
@interface PSTask : NSObject
- (instancetype)initWithName:(NSString *)name computeAgent:(long long)agent inputs:(NSArray *)in outputs:(NSArray *)out
                    function:(void *)f userdata:(void *)data;
@end
@interface PSGraph (Probe)
- (void)addTask:(PSTask *)task;
@end

extern void ps_resource_set_valid(ps_resource *r, bool valid);
extern bool ps_resource_is_item_valid(ps_resource *r, unsigned long long i);

#define CLASS(name) NSClassFromString(@#name)

enum { kRate = 90, kKeep = 16384 };
static NSString *const kKeys[] = {@"com.pision.arkit.probe.timer", @"com.pision.arkit.probe.writer", @"com.pision.arkit.probe.record"};

typedef struct {
  uint64_t count, made;  // the sample's number, the mach time it was made at
} Sample;

static int g_log = -1;
static double g_ms;  // a tick of the mach clock

__attribute__((format(printf, 1, 2))) static void say(const char *format, ...) {
  char line[2048];
  int n = snprintf(line, sizeof line, "%9.3f ", mach_absolute_time() * g_ms / 1000);
  va_list args;
  va_start(args, format);
  n += vsnprintf(line + n, sizeof line - n - 1, format, args);
  va_end(args);
  if (n > (int)sizeof line - 2) n = sizeof line - 2;
  line[n++] = '\n';
  if (g_log >= 0) write(g_log, line, n);
}
// A description on one line.
static const char *text(id what) {
  NSArray *words = [[what description] componentsSeparatedByCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
  words = [words filteredArrayUsingPredicate:[NSPredicate predicateWithFormat:@"length > 0"]];
  return [words componentsJoinedByString:@" "].UTF8String ?: "NULL";
}

static BOOL in_arkitd(void) { return !strcmp(getprogname(), "arkitd"); }

// What ran, when, and how old its sample was. One thread at a time writes each.
typedef struct {
  const char *name;
  _Atomic uint64_t count;
  uint64_t at[kKeep], age[kKeep];
  uint64_t reported, last, missed;
} Beat;
static Beat g_task = {.name = "timer: task"}, g_timer_sink = {.name = "timer: observer"},
            g_publish = {.name = "writer: published"}, g_writer_sink = {.name = "writer: observer"},
            g_record_sink = {.name = "record: observer"}, g_plain = {.name = "plain timer"};

static void beat(Beat *b, uint64_t since) {
  uint64_t n = atomic_load_explicit(&b->count, memory_order_relaxed), now = mach_absolute_time();
  if (!n) say("first run of \"%s\"", b->name);
  b->at[n % kKeep] = now;
  b->age[n % kKeep] = since && now > since ? now - since : 0;
  atomic_store_explicit(&b->count, n + 1, memory_order_release);
}

static int by_value(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return (x > y) - (x < y);
}

static void report(Beat *b, double seconds) {
  uint64_t n = atomic_load_explicit(&b->count, memory_order_acquire), from = b->reported;
  b->reported = n;
  if (n - from > kKeep - 256) from = n - (kKeep - 256);
  static double gaps[kKeep], ages[kKeep];
  int k = 0, m = 0;
  for (uint64_t i = from; i < n; i++) ages[m++] = b->age[i % kKeep] * g_ms;
  for (uint64_t i = from + 1; i < n; i++) gaps[k++] = (b->at[i % kKeep] - b->at[(i - 1) % kKeep]) * g_ms;
  if (!k) return say("  %-18s total %llu, %d in these %.0f s", b->name, n, m, seconds);
  qsort(gaps, k, sizeof *gaps, by_value);
  qsort(ages, m, sizeof *ages, by_value);
  say("  %-18s total %llu, %.1f/s; ms apart: median %.2f, 95 %% %.2f, most %.2f; ms old: median %.2f, 95 %% %.2f, most "
      "%.2f; missed %llu",
      b->name, n, m / seconds, gaps[k / 2], gaps[k * 95 / 100], gaps[k - 1], ages[m / 2], ages[m * 95 / 100], ages[m - 1],
      b->missed);
}

// The timer's side: Polaris's task function gets its context, the inputs and the outputs.
static void timer_task(void *context, ps_resource_array *inputs, ps_resource_array *outputs) {
  (void)context;
  static uint64_t count;
  uint64_t due = ps_resource_get_timestamp(ps_resource_array_get_resource(inputs, 0), 0), now = mach_absolute_time();
  ps_resource *r = ps_resource_array_get_resource(outputs, 0);
  Sample s = {++count, now};
  memcpy(ps_resource_data_get_bytes(ps_resource_get_data_item(r, 0)), &s, sizeof s);
  ps_resource_set_timestamp(r, 0, due);
  if (count == 1) say("timer: its output is valid already: %d", ps_resource_is_item_valid(r, 0));
  ps_resource_set_valid(r, true);
  beat(&g_task, due);
}

// Both sides' end: Apple's sink task hands the samples to the algorithm's observers.
@interface PisionProbeObserver : NSObject
@end
@implementation PisionProbeObserver {
  Beat *_beat;
}
- (instancetype)initWithBeat:(Beat *)beat {
  if ((self = [super init])) _beat = beat;
  return self;
}
- (void)resultResourceObserverDidUpdateResourceArray:(ps_resource_array *)all forKey:(NSString *)key {
  Sample s;
  memcpy(&s, ps_resource_data_get_bytes(ps_resource_get_data_item(ps_resource_array_get_resource(all, 0), 0)), sizeof s);
  if (_beat->last && s.count > _beat->last + 1) _beat->missed += s.count - _beat->last - 1;
  _beat->last = s.count;
  beat(_beat, s.made);
}
@end

/// What both algorithms share: they say what arkitd asks of them.
@interface PisionProbeAlgorithm : ARAlgorithm
+ (int)which;
- (PSGraph *)graph;
@end
@implementation PisionProbeAlgorithm {
  PisionProbeObserver *_observer;
  PSGraph *_graph;
}
+ (int)which { return 0; }
+ (NSString *)key { return kKeys[self.which]; }
+ (NSSet *)outputDescriptors {
  if (self == PisionProbeAlgorithm.class) return [NSSet set];
  static atomic_int asked[2];
  if (!atomic_fetch_add(&asked[self.which], 1)) say("%s: registered, arkitd asks for its outputs", class_getName(self));
  return [NSSet setWithObject:[CLASS(PSTaskOutput) outputWithKey:self.key]];
}
// arkitd_objecttracking loads the same bundles: there these algorithms are none.
+ (BOOL)isDeviceSupported { return in_arkitd(); }
+ (long long)supportedStatus {
  long long status = [super supportedStatus];
  static atomic_int asked[2];
  if (!atomic_fetch_add(&asked[self.which], 1)) say("%s: supported %lld", class_getName(self), status);
  return status;
}
+ (void)prepopulatePolarisContext:(PSContext *)context executionContext:(id)execution {
  PSOptions options = {1, 1};  // as Apple's algorithms have it for data that stays in arkitd
  [context addResourceStream:[CLASS(PSDataStream) dataStreamWithResourceKey:self.key options:&options length:sizeof(Sample)]];
  say("%s: stream in the context: %s", class_getName(self), text([context resourceStreamForKey:self.key]));
}
- (instancetype)initWithParameters:(id)parameters {
  if (!(self = [super initWithParameters:parameters])) return nil;
  _observer = [[PisionProbeObserver alloc] initWithBeat:self.class.which ? &g_writer_sink : &g_timer_sink];
  BOOL ok = [self addResultResourceObserver:_observer forKey:self.class.key];
  say("%s: made; observer added: %d", object_getClassName(self), ok);
  return self;
}
- (PSGraph *)graph { return nil; }
- (NSSet *)createGraphs:(id)context forResourceKeys:(NSSet *)keys {
  // Any change of demand asks every running algorithm again. The same graph as before says that nothing changed; a new
  // one would take the writer away under the thread that publishes to it.
  BOOL kept = _graph != nil;
  if (!kept) _graph = [self graph];
  say("%s: %s graph for %s: %s", object_getClassName(self), kept ? "the same" : "a new", text(keys.allObjects), text(_graph));
  return [NSSet setWithObject:_graph];
}
- (void)didSubmitGraphsToPolaris {
  say("%s: graphs submitted", object_getClassName(self));
  [super didSubmitGraphsToPolaris];
}
- (void)willRemoveGraphsFromPolaris {
  say("%s: graphs about to be removed", object_getClassName(self));
  _graph = nil;
  [super willRemoveGraphsFromPolaris];
}
- (void)dealloc { say("%s: gone", object_getClassName(self)); }
@end

@interface PisionProbeTimerAlgorithm : PisionProbeAlgorithm
@end
@implementation PisionProbeTimerAlgorithm
- (PSGraph *)graph {
  PSGraph *graph = [[CLASS(PSGraph) alloc] initWithName:@"pision-probe-timer"];
  [graph setGraphFrequency:[CLASS(PSGraphFrequencyFixed) fixedFrequency:kRate]];
  // The rate alone wakes nothing: a task must wait for an input. Polaris knows the name "timer", makes the stream behind
  // it for the graph's rate and calls that timer090.
  [graph addTask:[[CLASS(PSTask) alloc] initWithName:@"pision-probe-timer-task" computeAgent:0
                                              inputs:@[ [CLASS(PSTaskInput) inputWithKey:@"timer"] ]
                                             outputs:@[ [CLASS(PSTaskOutput) outputWithKey:self.class.key] ]
                                            function:timer_task userdata:NULL]];
  return graph;
}
@end

@interface PisionProbeWriterAlgorithm : PisionProbeAlgorithm
@end
@implementation PisionProbeWriterAlgorithm {
  PSWriter *_writer;
  atomic_bool _running;
}
+ (int)which { return 1; }
- (PSGraph *)graph {
  _writer = [[CLASS(PSWriter) alloc] initWithName:@"pision-probe-writer" withOutput:[CLASS(PSTaskOutput) outputWithKey:self.class.key]];
  PSGraph *graph = [[CLASS(PSGraph) alloc] initWithName:@"pision-probe-writer-graph"];
  [graph setGraphFrequency:[CLASS(PSGraphFrequencyVariable) variableFrequency]];
  [graph addWriter:_writer];
  return graph;
}
// Stands for the device's read: a sample every 1/90 s, published by the thread that got it.
- (void)publishTo:(PSWriter *)writer {
  static uint64_t count;
  uint64_t step = 1e3 / kRate / g_ms, next = mach_absolute_time(), refused = 0;
  unsigned long last = 0;
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
  say("writer: publishing starts, its context %s", writer.getContext ? "there" : "NULL");
  while (atomic_load(&_running)) {
    mach_wait_until(next += step);
    void *w = writer.getContext;
    ps_resource *r = NULL;
    unsigned long error = w ? ps_writer_acquire(w, &r) : ~0ul;
    if (error || !r) {
      refused++;
      if (error != last) say("writer: acquire says %#lx, resource %s", error, r ? "there" : "NULL");
      last = error;
      continue;
    }
    if (refused && last) say("writer: acquire works after %llu refused", refused);
    last = 0;
    uint64_t now = mach_absolute_time();
    Sample s = {++count, now};
    memcpy(ps_resource_data_get_bytes(ps_resource_get_data_item(r, 0)), &s, sizeof s);
    ps_resource_set_timestamp(r, 0, now);
    error = ps_writer_relinquish(w);
    unsigned long published = ps_writer_publish(w, count);
    if (error || published) say("writer: relinquish says %#lx, publish %#lx", error, published);
    beat(&g_publish, now);
  }
  say("writer: publishing ends, %llu refused in all", refused);
}
- (void)didSubmitGraphsToPolaris {
  [super didSubmitGraphsToPolaris];
  if (atomic_exchange(&_running, true)) return;
  PSWriter *writer = _writer;
  [NSThread detachNewThreadWithBlock:^{ [self publishTo:writer]; }];
}
- (void)willRemoveGraphsFromPolaris {
  atomic_store(&_running, false);
  [super willRemoveGraphsFromPolaris];
}
@end

/// The headset's records through the base of our real algorithms.
@interface PisionProbeRecordAlgorithm : ARAlgorithm <PisionAlgorithm>
@end
@implementation PisionProbeRecordAlgorithm {
  PisionProbeObserver *_observer;
}
PISION_ALGORITHM
+ (uint32_t)kinds { return kIdtrHead; }
+ (NSDictionary *)outputs { return @{kKeys[2] : @(sizeof(Sample))}; }
- (void)made {
  _observer = [[PisionProbeObserver alloc] initWithBeat:&g_record_sink];
  say("record: made; observer added: %d", [self addResultResourceObserver:_observer forKey:kKeys[2]]);
}
- (BOOL)fill:(void *)sample ofKey:(NSString *)key from:(const IdtrRecord *)record {
  static atomic_int silent;
  if (!record) {
    if (!atomic_fetch_add(&silent, 1)) say("record: half a second without one");
    return NO;
  }
  Sample s = {record->number, record->made_mach};
  memcpy(sample, &s, sizeof s);
  return YES;
}
- (void)dealloc { say("record: gone"); }
@end

static ARPolarisGraphScheduler *g_scheduler;

// Two calls of Apple's are watched, and go on unchanged: the scheduler's start, to know which one it is, and each
// commit, as arkitd aborts after a refused one before anybody could ask why.
static void watch_apple(void) {
  Class scheduler = CLASS(ARPolarisGraphScheduler), session = CLASS(PSExecutionSession);
  SEL start = NSSelectorFromString(@"startHandlingResourceRequests");
  SEL commit = NSSelectorFromString(@"commitAddedGraphs:removedGraphs:option:error:");
  Method m = class_getInstanceMethod(scheduler, start), c = class_getInstanceMethod(session, commit);
  if (!m || !c) return say("not this version's arkitd: scheduler %d, commit %d", m != NULL, c != NULL);
  void (*was_start)(id, SEL) = (void *)method_getImplementation(m);
  method_setImplementation(m, imp_implementationWithBlock(^(ARPolarisGraphScheduler *me) {
    say("arkitd's scheduler takes requests");
    was_start(me, start);
    g_scheduler = me;
  }));
  BOOL (*was_commit)(id, SEL, NSSet *, NSSet *, unsigned long long, NSError **) = (void *)method_getImplementation(c);
  method_setImplementation(c, imp_implementationWithBlock(^BOOL(id me, NSSet *added, NSSet *removed, unsigned long long option,
                                                                NSError **error) {
    say("commit: adds %s, removes %s, option %llu", text([[added valueForKey:@"name"] allObjects]),
        text([[removed valueForKey:@"name"] allObjects]), option);
    NSError *mine = nil;
    uint64_t t = mach_absolute_time();
    BOOL ok = was_commit(me, commit, added, removed, option, &mine);
    say("commit: answer %d after %.0f ms, error: %s", ok, (mach_absolute_time() - t) * g_ms, text(mine));
    if (error) *error = mine;
    return ok;
  }));
}

static void hold(const char *what, int seconds) {
  for (int left = seconds; left > 0; left -= 10) {
    int now = left < 10 ? left : 10;
    sleep(now);
    say("-- %s, %d s of %d", what, seconds - left + now, seconds);
    report(&g_task, now);
    report(&g_timer_sink, now);
    report(&g_publish, now);
    report(&g_writer_sink, now);
    if (PisionProbeRecordAlgorithm.isDeviceSupported) report(&g_record_sink, now);
    report(&g_plain, now);
  }
}

static void ask(NSSet *added, NSSet *removed) {
  say("asking arkitd's scheduler: add %s, remove %s", text(added.allObjects), text(removed.allObjects));
  uint64_t t = mach_absolute_time();
  [g_scheduler _handleRequestWithAddedKeys:added removedKeys:removed];
  say("it returns after %.0f ms", (mach_absolute_time() - t) * g_ms);
}

static void records(int seconds) {
  NSSet *record = [NSSet setWithObject:kKeys[2]], *none = [NSSet set];
  if (!PisionProbeRecordAlgorithm.isDeviceSupported) say("no service with the headset's tracking");
  else
    for (int i = 0; i < 2; i++) {
      ask(record, none);
      hold("the headset's records", seconds);
      ask(none, record);
      hold("none of them", 2);
    }
  say("end");
}

static void run(int seconds) {
  @autoreleasepool {
    for (int i = 0; i < 60 && !g_scheduler; i++) sleep(1);  // a slow machine's start
    if (!g_scheduler) return say("no scheduler was seen: nothing to ask");
    sleep(2);
    NSSet *timer = [NSSet setWithObject:kKeys[0]], *writer = [NSSet setWithObject:kKeys[1]];
    NSSet *both = [NSSet setWithObjects:kKeys count:2], *none = [NSSet set];
    if ([[[NSBundle bundleForClass:PisionProbeAlgorithm.class] objectForInfoDictionaryKey:@"PisionProbeRecordsOnly"] boolValue])
      return records(seconds);
    ask(writer, none);
    hold("the writer alone", seconds);
    ask(timer, none);
    hold("both", seconds);
    ask(none, both);
    hold("neither", 5);
    ask(both, none);
    hold("both again", seconds);
    ask(none, both);
    hold("neither again", 5);
    records(seconds);
  }
}

__attribute__((constructor)) static void loaded(void) {
  mach_timebase_info_data_t base;
  mach_timebase_info(&base);
  g_ms = (double)base.numer / base.denom / 1e6;
  g_log = open("/private/var/idroid/arkit-probe.log", O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
  say("loaded into %s, process %d", getprogname(), getpid());
  if (!in_arkitd()) return;
  watch_apple();
  // How long each part lasts, so that a short and a long run need no other build.
  int seconds = [[[NSBundle bundleForClass:PisionProbeAlgorithm.class] objectForInfoDictionaryKey:@"PisionProbeSeconds"] intValue];
  if (seconds <= 0) seconds = 10;
  // arkitd's start goes on after this: its services are open long before.
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC), dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    static dispatch_source_t timer;
    timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, DISPATCH_TIMER_STRICT,
                                   dispatch_queue_create("pision.probe.timer", DISPATCH_QUEUE_SERIAL));
    dispatch_source_set_timer(timer, DISPATCH_TIME_NOW, NSEC_PER_SEC / kRate, 0);
    dispatch_source_set_event_handler(timer, ^{ beat(&g_plain, 0); });
    dispatch_resume(timer);
    [NSThread detachNewThreadWithBlock:^{
      run(seconds);
      dispatch_source_cancel(timer);
    }];
  });
}
