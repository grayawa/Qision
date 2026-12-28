// SPDX-License-Identifier: GPL-3.0-or-later
// The far end of hands.m, for tests: a client of ARKit's hands, as an app is one, but one that asks for them in
// visionOS's world and so needs no world tracking. It makes the made-up hands again that tools/made-up-tracking.c sends
// (guest/vision/tracking-test/made_up.h), and says every ten seconds how far the joints it was given are from them: for
// the latest hands, and for hands asked for at a moment in time. It lets go of the hands after 25 seconds and takes them
// again after 5. Counts, times and distances only, never a place. With a person's hands it would find no clock and say so.
// A test's tool: no build and no app takes it along (scripts/build-arkit-probe.sh).
//
// ar_hand_anchor_get_world_from_anchor_transform is an exported name of ARKitCore, visionOS 27.3 (24N311); the rest is
// ARKit's public interface.
#import <ARKit/ARKit.h>
#import <Foundation/Foundation.h>

#include <dlfcn.h>
#include <mach/mach_time.h>
#include <stdatomic.h>

#include "../vision/tracking-test/measure.h"

static double g_tick;
static double now(void) { return mach_absolute_time() * g_tick; }
#define SAY(format, ...) printf("%10.3f " format "\n", now(), ##__VA_ARGS__)

static simd_float4x4 (*WorldFromAnchor)(ar_hand_anchor_t);

// What is asked for: the latest hands, or the hands so many seconds from now.
static const double kAhead[] = {NAN, 0, 0.011, 0.025, 0.040, -0.020};
enum { kAsks = sizeof kAhead / sizeof *kAhead };
typedef struct {
  unsigned asked, answered, hands, over;
  double sum;
  float worst, late;  // metres; seconds between the moment asked for and the anchor's
} Tally;
static Beat g_beat;  // of the latest hands

static double g_add = NAN;  // from this clock to the sender's

// The joints in the world, or NO: the hand is not there.
static BOOL places(ar_hand_anchor_t anchor, HandPlaces *out) {
  if (!ar_hand_anchor_is_tracked(anchor)) return NO;
  ar_hand_skeleton_t skeleton = ar_hand_anchor_get_hand_skeleton(anchor);
  if (!skeleton) return NO;
  const simd_float4x4 world = WorldFromAnchor(anchor);
  for (int j = 0; j < kSharedJoints; ++j) {
    ar_skeleton_joint_t joint = ar_hand_skeleton_get_joint_named(skeleton, (ar_hand_skeleton_joint_name_t)j);
    const simd_float4 at = simd_mul(world, ar_skeleton_joint_get_anchor_from_joint_transform(joint).columns[3]);
    out->at[j] = rig_v3(at.x, at.y, at.z);
  }
  return YES;
}

static void compare(double seconds, int side, const HandPlaces *seen, Tally *t) {
  const double when = made_up_time(seconds + g_add);
  if (when < 0.5 || when > kMadeUpSeconds - 0.1) return;  // the made-up hands begin again, somewhere else
  HandPlaces made;
  made_up_places(when, side, &made);
  float most = 0;
  for (int j = 0; j < kSharedJoints; ++j) most = fmaxf(most, rig_length(rig_sub(seen->at[j], made.at[j])));
  t->hands++, t->sum += most, t->worst = fmaxf(t->worst, most), t->over += most > 0.005f;
}

static void ask(ar_hand_tracking_provider_t provider, ar_hand_anchor_t __strong hands[2], int which, Tally *t, int *there) {
  t->asked++;
  const double at = now() + (isnan(kAhead[which]) ? 0 : kAhead[which]);
  const BOOL got = isnan(kAhead[which])
                       ? ar_hand_tracking_provider_get_latest_anchors(provider, hands[0], hands[1])
                       : ar_hand_tracking_provider_query_anchors_at_timestamp(provider, at, hands[0], hands[1]) == ar_hand_anchor_query_status_success;
  if (!got) return;
  t->answered++;
  HandPlaces seen[2];
  BOOL has[2];
  for (int side = 0; side < 2; ++side) has[side] = places(hands[side], &seen[side]);
  const int count = has[0] + has[1];
  if (!which && count != *there) SAY("hands: %d", *there = count);
  if (!count) return;
  const double stamp = ar_hand_anchor_get_timestamp(hands[!has[0]]);
  if (!which && stamp != g_beat.newest) beat_add(&g_beat, now(), stamp);
  if (!isnan(kAhead[which])) t->late = fmaxf(t->late, (float)fabs(stamp - at));
  if (isnan(g_add)) {
    if (count < 2) return;
    double add;
    const Apart apart = find_clock(stamp, seen, &add);
    if (apart.mean > 0.01f) {
      SAY("not the made-up hands");
      return;
    }
    g_add = add;
    struct timespec real;
    clock_gettime(CLOCK_REALTIME, &real);
    // The sender says how far its clock is from the same one: the hands' delay does not hide in the clock found.
    SAY("the sender's clock found: %.4f s; the calendar's by this one: %.4f s", add, fmod((double)real.tv_sec + real.tv_nsec / 1e9 - now(), kMadeUpSeconds));
    return;
  }
  for (int side = 0; side < 2; ++side)
    if (has[side]) compare(stamp, side, &seen[side], t);
}

static void watch(double seconds) {
  ar_session_t session = ar_session_create();
  ar_hand_tracking_provider_t provider = ar_hand_tracking_provider_create(ar_hand_tracking_configuration_create());
  dispatch_queue_t queue = dispatch_queue_create("dev.pision.hands-watch", DISPATCH_QUEUE_SERIAL);
  ar_session_set_data_provider_state_change_handler(
      session, queue, ^(ar_data_providers_t providers, ar_data_provider_state_t state, ar_error_t error, ar_data_provider_t failed) {
        SAY("hand tracking: %s%s", (const char *[]){"set up", "running", "paused", "stopped"}[state & 3], error ? ", with an error" : "");
      });
  __block atomic_uint updates = 0;
  ar_hand_tracking_provider_set_update_handler(provider, queue, ^(ar_hand_anchor_t left, ar_hand_anchor_t right) { atomic_fetch_add(&updates, 1); });
  ar_session_run(session, ar_data_providers_create_with_data_providers(provider, nil));
  ar_hand_anchor_t hands[2] = {ar_hand_anchor_create(), ar_hand_anchor_create()};
  Tally tally[kAsks] = {{0}};
  int there = -1;
  double began = now(), end = began + seconds;
  while (now() < end) {
    @autoreleasepool {
      for (int i = 0; i < kAsks; ++i) ask(provider, hands, i, &tally[i], &there);
    }
    usleep(11000);
    if (now() < began + 10 && now() < end) continue;
    const BeatNumbers beat = beat_take(&g_beat, now(), now() - began);
    SAY("%.1f updates a second; the latest hands: %.0f ms old (95%%: %.0f ms), %.0f ms at most without newer ones",
        atomic_exchange(&updates, 0) / (now() - began), beat.age_ms, beat.age_95_ms, beat.gap_ms);
    for (int i = 0; i < kAsks; ++i) {
      const Tally *t = &tally[i];
      char name[32] = "latest";
      if (!isnan(kAhead[i])) snprintf(name, sizeof name, "%+.0f ms", kAhead[i] * 1e3);
      SAY("  %-7s asked %4u, answered %4u, %4u hands, worst joint: %.2f mm at most, %.2f mm on average; over 5 mm: %u; %.1f ms from the moment asked for",
          name, t->asked, t->answered, t->hands, t->worst * 1e3f, t->hands ? t->sum / t->hands * 1e3 : 0, t->over, t->late * 1e3f);
    }
    memset(tally, 0, sizeof tally);
    began = now();
  }
  ar_session_stop(session);
  SAY("let go");
}

int main(void) {
  setvbuf(stdout, NULL, _IOLBF, 0);
  mach_timebase_info_data_t base;
  mach_timebase_info(&base);
  g_tick = (double)base.numer / base.denom / 1e9;
  if (!(*(void **)&WorldFromAnchor = dlsym(RTLD_DEFAULT, "ar_hand_anchor_get_world_from_anchor_transform"))) return SAY("the name is not there"), 1;
  SAY("supported: %s", ar_hand_tracking_provider_is_supported() ? "yes" : "no");
  [NSThread detachNewThreadWithBlock:^{
    for (;;) {
      watch(25);
      sleep(5);
    }
  }];
  dispatch_main();
}
