// SPDX-License-Identifier: GPL-3.0-or-later
#import "algorithm.h"

#include <mach/mach_time.h>
#include <objc/runtime.h>
#include <os/log.h>
#include <pthread.h>
#include <ptrauth.h>
#include <stdatomic.h>

#define CLASS(name) NSClassFromString(@ #name)

static os_log_t log_to(void) {
  static os_log_t log;
  static dispatch_once_t once;
  dispatch_once(&once, ^{ log = os_log_create("dev.pision.arkit", "algorithm"); });
  return log;
}

/// Hears when arkitd's services have read a sample: one more observer beside them, in the graph that hands an output on.
///
/// That graph takes the newest sample each time it is woken. ps_writer_relinquish makes a sample the newest, and only
/// ps_writer_publish wakes the graph. If it comes late for one sample and looks between those two calls for the next, it
/// takes the next one, and takes it again when it is woken for it: one sample is missing, and one is read twice.
@interface PisionListener : NSObject {
 @public
  _Atomic uint64_t read;  // the time of the sample that was read last
  dispatch_semaphore_t reads;
}
@end
@implementation PisionListener
- (instancetype)init {
  if ((self = [super init])) reads = dispatch_semaphore_create(0);
  return self;
}
static void was_read(ps_resource_array *all, void *data) {
  PisionListener *l = (__bridge PisionListener *)data;
  atomic_store(&l->read, ps_resource_get_timestamp(ps_resource_array_get_resource(all, 0), 0));
  dispatch_semaphore_signal(l->reads);
}
- (ARObserverFunctions)getObserverTaskData {
  return (ARObserverFunctions){.second = ptrauth_strip((void *)was_read, ptrauth_key_function_pointer), .data = (__bridge void *)self};
}
@end
static const char kListeners;  // an algorithm's, by the output's key

/// One output: where its samples go.
@interface PisionOutput : NSObject {
 @public
  NSString *key;
  size_t size;
  PSWriter *writer;
  uint64_t frame;
  unsigned long error;  // the last one said, so that a lasting one is said once
  PisionListener *listener;  // of an algorithm that waits
  uint64_t sent;             // the time of the last sample; 0: there is none yet
  BOOL heard;                // its samples are read
}
@end
@implementation PisionOutput
@end

/// One time of running, from the graph's commit to its removal. A thread belongs to one, never to the next. The
/// algorithm that it belongs to holds it, as an associated object.
@interface PisionRun : NSObject {
 @public
  pthread_mutex_t publishing;  // held for a round of samples; stopping waits for it
  BOOL started, stopped, attached;
  PSGraph *graph;
  NSArray<PisionOutput *> *outputs;
}
@end
@implementation PisionRun
- (instancetype)init {
  if ((self = [super init])) pthread_mutex_init(&publishing, NULL);
  return self;
}
- (void)dealloc { pthread_mutex_destroy(&publishing); }
@end

static const char kRun;
static PisionRun *run_of(id a) { return objc_getAssociatedObject(a, &kRun); }

static void read_and_publish(PisionRun *run, __weak id<PisionAlgorithm> weak, uint32_t kinds, unsigned patience, NSString *name);

void pision_take_back(Class c) {
  Class theirs[] = {ARAlgorithm.class, object_getClass(ARAlgorithm.class)}, ours[] = {c, object_getClass(c)};
  for (int i = 0; i < 2; i++) {
    unsigned n = 0;
    Method *all = class_copyMethodList(theirs[i], &n);
    for (unsigned k = 0; k < n; k++) {
      SEL name = method_getName(all[k]);
      const char *text = sel_getName(name);
      if (text[0] == '.' || !strcmp(text, "load") || !strcmp(text, "initialize")) continue;
      IMP plain = method_getImplementation(all[k]);
      // Adds nothing where our class has the method itself.
      if (class_getMethodImplementation(ours[i], name) != plain)
        class_addMethod(ours[i], name, plain, method_getTypeEncoding(all[k]));
    }
    free(all);
  }
}

BOOL pision_supported(void) {
  // arkitd_objecttracking loads the same bundles, and is no reader of the service.
  return !strcmp(getprogname(), "arkitd") && pision_tracking_there();
}

NSSet *pision_output_keys(Class<PisionAlgorithm> c) { return [NSSet setWithArray:[c outputs].allKeys]; }

NSSet *pision_output_descriptors(Class<PisionAlgorithm> c) {
  NSMutableSet *all = [NSMutableSet set];
  for (NSString *key in [c outputs]) [all addObject:[CLASS(PSTaskOutput) outputWithKey:key]];
  return all;
}

void pision_add_streams(Class<PisionAlgorithm> c, PSContext *context) {
  unsigned long long storage = [(id)c respondsToSelector:@selector(shared)] && [c shared] ? 2 : 1;
  [[c outputs] enumerateKeysAndObjectsUsingBlock:^(NSString *key, NSNumber *size, BOOL *stop) {
    PSOptions options = {storage, 1};
    [context addResourceStream:[CLASS(PSDataStream) dataStreamWithResourceKey:key options:&options
                                                                       length:size.unsignedLongLongValue]];
  }];
}

id pision_init(__attribute__((ns_consumed)) id me, id parameters) {
  typedef __attribute__((ns_returns_retained)) id (*Init)(__attribute__((ns_consumed)) id, SEL, id);
  SEL init = @selector(initWithParameters:);
  id made = ((Init)class_getMethodImplementation(ARAlgorithm.class, init))(me, init, parameters);
  if ([made respondsToSelector:@selector(made)]) [made made];
  Class<PisionAlgorithm> c = [made class];
  if ([(id)c respondsToSelector:@selector(waits)] && [c waits]) {
    NSMutableDictionary *listeners = [NSMutableDictionary dictionary];
    for (NSString *key in [c outputs]) [made addRTObserverForService:listeners[key] = [PisionListener new] key:key];
    objc_setAssociatedObject(made, &kListeners, listeners, OBJC_ASSOCIATION_RETAIN);
  }
  return made;
}

NSSet *pision_graphs(id<PisionAlgorithm> a) {
  // Any change of demand asks every running algorithm again. The same graph as before says that nothing changed; a new
  // one would take the writers away under the thread that publishes to them.
  PisionRun *run = run_of(a);
  if (run) return [NSSet setWithObject:run->graph];
  run = [PisionRun new];
  Class<PisionAlgorithm> c = [a class];
  NSString *name = NSStringFromClass(c);
  run->graph = [[CLASS(PSGraph) alloc] initWithName:name];
  [run->graph setGraphFrequency:[CLASS(PSGraphFrequencyVariable) variableFrequency]];
  NSMutableArray *outputs = [NSMutableArray array];
  for (NSString *key in [c outputs]) {
    PisionOutput *o = [PisionOutput new];
    o->key = key;
    o->size = [c outputs][key].unsignedLongValue;
    o->writer = [[CLASS(PSWriter) alloc] initWithName:[name stringByAppendingFormat:@".%@", key]
                                          withOutput:[CLASS(PSTaskOutput) outputWithKey:key]];
    o->listener = ((NSDictionary *)objc_getAssociatedObject(a, &kListeners))[key];
    [run->graph addWriter:o->writer];
    [outputs addObject:o];
  }
  run->outputs = outputs;
  objc_setAssociatedObject(a, &kRun, run, OBJC_ASSOCIATION_RETAIN);
  return [NSSet setWithObject:run->graph];
}

void pision_start(id<PisionAlgorithm> a) {
  PisionRun *run = run_of(a);
  if (!run || run->started) return;
  run->started = YES;
  __weak id<PisionAlgorithm> weak = a;
  Class<PisionAlgorithm> c = [a class];
  uint32_t kinds = [c kinds];
  unsigned patience = [(id)c respondsToSelector:@selector(patience)] ? [c patience] : 500;
  NSString *name = NSStringFromClass([a class]);
  [NSThread detachNewThreadWithBlock:^{
    pthread_setname_np(name.UTF8String);
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    read_and_publish(run, weak, kinds, patience, name);
  }];
}

// With publishing held. Either stop or a reader that lost its connection
// detaches it, before another graph can attach a source on this algorithm.
static void detach_reader(PisionRun *run, id<PisionAlgorithm> a) {
  if (!run->attached) return;
  [a reads:NULL];
  run->attached = NO;
}

void pision_stop(id<PisionAlgorithm> a) {
  PisionRun *run = run_of(a);
  if (!run) return;
  // After this no thread of ours has a sample of these writers in its hands.
  pthread_mutex_lock(&run->publishing);
  run->stopped = YES;
  detach_reader(run, a);
  pthread_mutex_unlock(&run->publishing);
  objc_setAssociatedObject(a, &kRun, nil, OBJC_ASSOCIATION_RETAIN);
}

// A record or the head now, never both.
static void publish(PisionOutput *o, id<PisionAlgorithm> me, const IdtrRecord *record, const IdtrNow *now, BOOL of_now, void *sample) {
  memset(sample, 0, o->size);
  if (!(of_now ? [me fill:sample ofKey:o->key now:now] : [me fill:sample ofKey:o->key from:record])) return;
  void *w = o->writer.getContext;
  ps_resource *r = NULL;
  unsigned long error = w ? ps_writer_acquire(w, &r) : ~0ul;
  if (!error && r) {
    memcpy(ps_resource_data_get_bytes(ps_resource_get_data_item(r, 0)), sample, o->size);
    uint64_t time = now                                                                         ? now->time_mach
                    : !of_now && [me respondsToSelector:@selector(timeOfKey:from:)] ? [me timeOfKey:o->key from:record]
                    : record                                                                    ? record->made_mach
                                                                                                : mach_absolute_time();
    ps_resource_set_timestamp(r, 0, time);
    error = ps_writer_relinquish(w);
    if (!error) error = ps_writer_publish(w, ++o->frame);
    if (!error) o->sent = time;
  }
  if (error != o->error) os_log_error(log_to(), "%{public}@: Polaris says %#lx", o->key, error);
  o->error = error;
}

// Until the last sample of every output has been read. An output that nobody reads is not waited for, but once after its first
// sample. NO: nobody has read for half a second what was read before, and now it is not waited for either.
static BOOL all_read(NSArray<PisionOutput *> *outputs) {
  BOOL all = YES;
  for (PisionOutput *o in outputs) {
    PisionListener *l = o->listener;
    if (!l || !o->sent) continue;
    const dispatch_time_t until = dispatch_time(DISPATCH_TIME_NOW, (o->heard ? 500 : o->frame == 1 ? 100 : 0) * NSEC_PER_MSEC);
    BOOL read;
    while (!(read = atomic_load(&l->read) == o->sent) && !dispatch_semaphore_wait(l->reads, until)) {}
    if (o->heard && !read) all = NO;
    o->heard = read;
  }
  return all;
}

static void read_and_publish(PisionRun *run, __weak id<PisionAlgorithm> weak, uint32_t kinds, unsigned patience, NSString *name) {
  PisionTracking *t = pision_tracking_open(kinds);
  if (!t) os_log_error(log_to(), "%{public}@: the headset's tracking does not open", name);
  size_t most = 1;
  for (PisionOutput *o in run->outputs) most = MAX(most, o->size);
  void *sample = malloc(most);
  uint64_t have = 0;
  id<PisionAlgorithm> first = weak;
  unsigned rate = [[first class] respondsToSelector:@selector(rate)] ? [(id)[first class] rate] : 0;
  pthread_mutex_lock(&run->publishing);
  BOOL stopped = run->stopped || !first;
  if (!stopped && t && sample && [first respondsToSelector:@selector(reads:)]) {
    [first reads:t];
    run->attached = YES;
  }
  pthread_mutex_unlock(&run->publishing);
  first = nil;
  mach_timebase_info_data_t base;
  mach_timebase_info(&base);
  const uint64_t beat = rate ? 1000000000ull / rate * base.denom / base.numer : 0;
  uint64_t next = mach_absolute_time();
  while (t && sample && !stopped) {
    @autoreleasepool {
      IdtrRecord record;
      IdtrNow now;
      int got = 0;
      if (rate) {
        next = MAX(next + beat, mach_absolute_time());
        mach_wait_until(next);
        got = pision_tracking_now(t, &now);
      } else if (all_read(run->outputs)) {  // or the samples say that nothing is known
        got = pision_tracking_next(t, &have, patience, &record);
      }
      if (got < 0) {
        os_log_error(log_to(), "%{public}@: the headset's tracking has closed", name);
        break;
      }
      id<PisionAlgorithm> me = weak;
      pthread_mutex_lock(&run->publishing);
      stopped = run->stopped || !me;
      if (!stopped)
        for (PisionOutput *o in run->outputs) publish(o, me, got > 0 && !rate ? &record : NULL, got > 0 && rate ? &now : NULL, rate != 0, sample);
      pthread_mutex_unlock(&run->publishing);
      memset(&record, 0, sizeof record);  // hands and gaze stay on no stack
    }
  }
  pthread_mutex_lock(&run->publishing);
  detach_reader(run, weak);
  pthread_mutex_unlock(&run->publishing);
  if (sample) memset(sample, 0, most);
  free(sample);
  pision_tracking_close(t);
}
