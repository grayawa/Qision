// SPDX-License-Identifier: GPL-3.0-or-later
// A test client for the world that ARKit gives apps (guest/arkit/world.m), with ARKit's public interface alone, where no
// app can run. It says the state of the tracking, asks where the head is while tools/made-up-tracking.c plays one, puts an
// anchor somewhere, waits until ARKit tells it back, compares the place, asks for all of them, removes it and waits for that.
//   world [SECONDS]
//   world SECONDS refused    as an installed app that is not in front: the tracking must not run, and nothing may be told
#import <ARKit/ARKit.h>
#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include "head_meter.h"

static int g_failed;
static void check(BOOL ok, NSString *what) {
  printf("%s %s\n", ok ? "ok  " : "FAIL", what.UTF8String);
  g_failed += !ok;
}
static BOOL wait_for(dispatch_semaphore_t s, double seconds) {
  return !dispatch_semaphore_wait(s, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(seconds * NSEC_PER_SEC)));
}
static NSString *text(simd_float4x4 m) {
  return [NSString stringWithFormat:@"%.4f %.4f %.4f", m.columns[3].x, m.columns[3].y, m.columns[3].z];
}
static float differ(simd_float4x4 a, simd_float4x4 b) {
  float most = 0;
  for (int c = 0; c < 4; c++) most = simd_max(most, simd_reduce_max(simd_abs(a.columns[c] - b.columns[c])));
  return most;
}

// What SurfBoard hears of the tracking, and shows no Home View before it is 1: a call of ARKit's that has no header.
// 0: not available. The names are the exported symbols of visionOS 27.3 (24N311).
static void hear_state(ar_world_tracking_provider_t world, dispatch_queue_t queue, dispatch_semaphore_t good) {
  void (*set)(ar_world_tracking_provider_t, dispatch_queue_t, void (^)(void *)) = dlsym(RTLD_DEFAULT, "ar_world_tracking_provider_set_state_update_handler");
  long (*status)(void *) = dlsym(RTLD_DEFAULT, "ar_world_tracking_state_get_status");
  if (!set || !status) {
    check(NO, @"ARKit has the calls for the state of the tracking");
    return;
  }
  set(world, queue, ^(void *state) {
    printf("the tracking's status is %ld\n", status(state));
    if (status(state) == 1) dispatch_semaphore_signal(good);
  });
}

int main(int argc, char **argv) {
  setvbuf(stdout, NULL, _IOLBF, 0);
  double patience = argc > 1 && atof(argv[1]) > 0 ? atof(argv[1]) : 10;
  const BOOL refused = argc > 2 && !strcmp(argv[2], "refused");
  dispatch_queue_t queue = dispatch_queue_create("world", DISPATCH_QUEUE_SERIAL);
  dispatch_semaphore_t runs = dispatch_semaphore_create(0), added = dispatch_semaphore_create(0), gone = dispatch_semaphore_create(0),
                       good = dispatch_semaphore_create(0);
  ar_session_t session = ar_session_create();
  ar_world_tracking_provider_t world = ar_world_tracking_provider_create(ar_world_tracking_configuration_create());
  ar_session_set_data_provider_state_change_handler(session, queue, ^(ar_data_providers_t providers, ar_data_provider_state_t state, ar_error_t error, ar_data_provider_t failed) {
    printf("the provider's state is %ld%s%s\n", (long)state, error ? ", " : "", error ? [(__bridge_transfer NSError *)ar_error_copy_cf_error(error) description].UTF8String : "");
    if (state == ar_data_provider_state_running) dispatch_semaphore_signal(runs);
  });

  uuid_t name;
  simd_float4x4 place = simd_matrix4x4(simd_quaternion(0.7f, simd_normalize(simd_make_float3(0.2f, 1, -0.3f))));
  place.columns[3] = simd_make_float4(0.25f, 1.5f, -2, 1);
  ar_world_anchor_t anchor = ar_world_anchor_create_with_origin_from_anchor_transform(place);
  ar_world_anchor_get_identifier(anchor, name);
  NSUUID *mine = [[NSUUID alloc] initWithUUIDBytes:name];
  __block simd_float4x4 told = matrix_identity_float4x4;
  __block BOOL tracked = NO;
  __block size_t heard = 0;
  ar_world_tracking_provider_set_anchor_update_handler(world, queue, ^(ar_world_anchors_t a, ar_world_anchors_t u, ar_world_anchors_t r) {
    printf("anchors: %zu new, %zu changed, %zu gone\n", ar_world_anchors_get_count(a), ar_world_anchors_get_count(u), ar_world_anchors_get_count(r));
    heard += ar_world_anchors_get_count(a) + ar_world_anchors_get_count(u) + ar_world_anchors_get_count(r);
    BOOL (^has)(ar_world_anchors_t, BOOL) = ^BOOL(ar_world_anchors_t all, BOOL keep) {
      __block BOOL yes = NO;
      ar_world_anchors_enumerate_anchors(all, ^bool(ar_world_anchor_t one) {
        uuid_t id;
        ar_world_anchor_get_identifier(one, id);
        if (![[[NSUUID alloc] initWithUUIDBytes:id] isEqual:mine]) return true;
        yes = YES;
        if (keep) told = ar_world_anchor_get_origin_from_anchor_transform(one), tracked = ar_world_anchor_is_tracked(one);
        return true;
      });
      return yes;
    };
    if (has(a, YES)) dispatch_semaphore_signal(added);
    if (has(u, YES)) printf("the anchor is said again\n");
    if (has(r, NO)) dispatch_semaphore_signal(gone);
  });

  if (!refused) hear_state(world, queue, good);
  ar_session_run(session, ar_data_providers_create_with_data_providers(world, nil));
  BOOL running = wait_for(runs, patience);
  check(running != refused, refused ? @"world tracking does not run" : @"world tracking runs");
  if (refused) {
    // It asks all the same.
    mach_timebase_info_data_t base;
    mach_timebase_info(&base);
    ar_device_anchor_t device = ar_device_anchor_create();
    int told_head = 0;
    for (int i = 0; i < 200; i++, usleep(10000))
      told_head += ar_world_tracking_provider_query_device_anchor_at_timestamp(
                       world, mach_absolute_time() * ((double)base.numer / base.denom / 1e9) + 0.03, device) == ar_device_anchor_query_status_success;
    check(!told_head, [NSString stringWithFormat:@"no answer says where the head is (%d of 200)", told_head]);
    __block size_t some_anchors = 0;
    dispatch_sync(queue, ^{ some_anchors = heard; });
    check(!some_anchors, [NSString stringWithFormat:@"it hears of no anchor of another app's (%zu)", some_anchors]);
  } else if (running) {
    check(wait_for(good, patience), @"the tracking is good, as the shell hears it");
    ar_device_anchor_t device = ar_device_anchor_create();
    mach_timebase_info_data_t base;
    mach_timebase_info(&base);
    const double tick = (double)base.numer / base.denom / 1e9;
    clocks(tick);
    // One part of ARKit's answers after another, until there is a whole one or the patience ends.
    long last = -1;
    int n = 0;
    for (const double start = mach_absolute_time() * tick; n < kPart && mach_absolute_time() * tick < start + patience + (double)kPart / kRate;) {
      usleep(1000000 / kRate);
      const double now = mach_absolute_time() * tick;
      long status = 0;
      for (int i = 0; i < kAheads && !status; i++) {
        status = ar_world_tracking_provider_query_device_anchor_at_timestamp(world, now + kAhead[i], device);
        got[i][n] = from_matrix(ar_device_anchor_get_origin_from_anchor_transform(device)), real[i][n] = made_up(now + kAhead[i]);
      }
      if (status != last) printf("%.2f s: the head's status is %ld, its state %ld\n", now - start, status, (long)ar_device_anchor_get_tracking_state(device));
      last = status;
      n = status ? 0 : n + 1;
    }
    check(n == kPart, @"ARKit says where the head is");
    if (n == kPart) judge(stdout);
    ar_world_tracking_provider_add_anchor(world, anchor, ^(ar_world_anchor_t one, bool ok, ar_error_t error) {
      printf("the answer to adding: %d%s%s\n", ok, error ? ", " : "", error ? [(__bridge_transfer NSError *)ar_error_copy_cf_error(error) description].UTF8String : "");
    });
    check(wait_for(added, patience), @"ARKit tells the anchor back");
    printf("asked for %s, told %s\n", text(place).UTF8String, text(told).UTF8String);
    check(differ(place, told) < 1e-4f, @"it is where it was put");
    check(tracked, @"it is tracked");
    dispatch_semaphore_t all = dispatch_semaphore_create(0);
    __block size_t count = 0;
    ar_world_tracking_provider_copy_all_world_anchors(world, ^(ar_world_anchors_t some) {
      count = some ? ar_world_anchors_get_count(some) : 0;
      dispatch_semaphore_signal(all);
    });
    check(wait_for(all, patience), @"a question for all anchors is answered");
    check(count == 1, [NSString stringWithFormat:@"there is one (%zu)", count]);
    ar_world_tracking_provider_remove_anchor(world, anchor, ^(ar_world_anchor_t one, bool ok, ar_error_t error) { printf("the answer to removing: %d\n", ok); });
    check(wait_for(gone, patience), @"ARKit tells that it is gone");
  }
  ar_session_stop(session);
  printf(g_failed ? "%d of the checks failed\n" : "all checks passed\n", g_failed);
  return g_failed != 0;
}
