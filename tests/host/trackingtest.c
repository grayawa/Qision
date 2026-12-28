// SPDX-License-Identifier: GPL-3.0-or-later

// Tests what the ARKit test app measures with (guest/vision/tracking-test): scripts/test-tracking-app.sh.
#include <stdio.h>
#include <time.h>

#include "../../guest/vision/tracking-test/measure.h"

static int g_failed;
#define CHECK(what) ((what) ? (void)0 : (void)(printf("FAILED line %d: %s\n", __LINE__, #what), ++g_failed))

static void test_beat(void) {
  static Beat b;
  for (int i = 0; i < 90; ++i) beat_add(&b, 100 + i / 90.0, 100 + i / 90.0 - 0.02);
  BeatNumbers n = beat_take(&b, 101, 1);
  CHECK(n.count == 90 && fabsf(n.rate - 90) < 0.1f && fabsf(n.age_ms - 20) < 0.1f && n.back == 0);
  CHECK(n.gap_ms > 11 && n.gap_ms < 11.3f);
  n = beat_take(&b, 103, 2);  // nothing came
  CHECK(n.count == 0 && n.rate == 0 && n.gap_ms > 2000 && n.gap_ms < 2020);
  beat_add(&b, 103.5, 103.6);  // for a moment to come
  beat_add(&b, 103.6, 103.55);
  n = beat_take(&b, 104, 1);
  CHECK(n.count == 2 && n.back == 1 && n.gap_ms > 2500);
  for (int i = 0; i < 2000; ++i) beat_add(&b, 105, 105);
  CHECK(beat_take(&b, 105, 1).count == 2000);
  static Beat fresh;
  CHECK(beat_take(&fresh, 5, 1).gap_ms == 0);
}

static RigM3 g_turn;
static RigV3 g_move;
static void seen_at(double t, HandPlaces out[2], RigV3* head) {  // through another world's axes
  for (int s = 0; s < 2; ++s) {
    made_up_places(t, s, &out[s]);
    for (int j = 0; j < kSharedJoints; ++j) out[s].at[j] = rig_add(g_move, rig_turn(g_turn, out[s].at[j]));
  }
  IdtrPose p;
  made_up_head(t, &p);
  *head = rig_add(g_move, rig_turn(g_turn, rig_v3(p.position[0], p.position[1], p.position[2])));
}

static void test_made_up(void) {
  // Bones keep their length, turns are turns, the two hands are not in the same place, and it moves like a person.
  float fastest = 0;
  for (double t = 0; t < 60; t += 0.1) {
    IdtrRecord a, b, first;
    made_up_record(t, 7, &a);
    made_up_record(t + 0.001, 7, &b);
    made_up_record(0, 7, &first);
    for (int s = 0; s < 2; ++s)
      for (int j = 1; j < 26; ++j) {
        const float *p = a.hands[s].joints[j].pose.position, *q = b.hands[s].joints[j].pose.position, *o = a.hands[s].joints[j].pose.orientation;
        fastest = fmaxf(fastest, 1000 * rig_length(rig_sub(rig_v3(p[0], p[1], p[2]), rig_v3(q[0], q[1], q[2]))));
        CHECK(fabsf(o[0] * o[0] + o[1] * o[1] + o[2] * o[2] + o[3] * o[3] - 1) < 1e-4f);
        if (j < 3 || j == 6 || j == 11 || j == 16 || j == 21) continue;
        const float *r = a.hands[s].joints[j - 1].pose.position, *x = first.hands[s].joints[j].pose.position, *y = first.hands[s].joints[j - 1].pose.position;
        const float now = rig_length(rig_sub(rig_v3(p[0], p[1], p[2]), rig_v3(r[0], r[1], r[2])));
        const float then = rig_length(rig_sub(rig_v3(x[0], x[1], x[2]), rig_v3(y[0], y[1], y[2])));
        CHECK(fabsf(now - then) < 1e-5f);
        // -z runs along the bone.
        const RigM3 m = rig_of_quaternion(a.hands[s].joints[j - 1].pose.orientation);
        CHECK(rig_dot(rig_scale(m.z, -1), rig_sub(rig_v3(p[0], p[1], p[2]), rig_v3(r[0], r[1], r[2]))) > 0.999f * now);
      }
    CHECK(a.hands[0].joints[1].pose.position[0] < 0 && a.hands[1].joints[1].pose.position[0] > 0);
  }
  printf("made-up joints move at up to %.2f m/s\n", fastest);
  CHECK(fastest > 0.1f && fastest < 2);
  IdtrRecord r;
  made_up_record(3, kIdtrHead, &r);
  CHECK(r.head_flags == 15 && !r.hands[0].flags && !r.hands[1].joints[5].flags && r.version == kIdtrVersion);
  int pinches = 0, before = 0;
  for (double t = 0; t < 60; t += 0.01) {
    IdtrHand h;
    made_up_hand(t, 1, &h);
    const int now = (h.flags & kIdtrPinching) != 0;
    if (now && !before) ++pinches;
    before = now;
  }
  CHECK(pinches == 5);
}

static void test_apart(void) {
  g_turn = rig_euler(0.4f, 2, -0.3f), g_move = rig_v3(1, -2, 3);
  HandPlaces seen[2];
  RigV3 head;
  for (double t = 5; t < 40; t += 1.7) {
    seen_at(t, seen, &head);
    CHECK(hand_apart(t, 0, &seen[0]).worst < 2e-5f && hand_apart(t, 1, &seen[1]).worst < 2e-5f);
    CHECK(all_apart(t, seen, head).worst < 2e-5f);
    // The hand it is not.
    CHECK(hand_apart(t, 1, &seen[0]).worst > 0.01f);
    // One joint 6 mm off is seen, and is no more than that.
    HandPlaces off = seen[0];
    off.at[9].y += 0.006f;
    const Apart one = hand_apart(t, 0, &off);
    CHECK(one.worst > 0.004f && one.worst < 0.0061f);
    // A hand that is right in itself and 2 cm from its place.
    HandPlaces moved[2] = {seen[0], seen[1]};
    for (int j = 0; j < kSharedJoints; ++j) moved[1].at[j].x += 0.02f;
    CHECK(hand_apart(t, 1, &moved[1]).worst < 2e-5f && all_apart(t, moved, head).worst > 0.004f);
  }
}

static void test_clock(void) {
  HandPlaces seen[2];
  RigV3 head;
  double add = 0;
  struct timespec a, b;
  clock_gettime(CLOCK_MONOTONIC, &a);
  seen_at(200.1234, seen, &head);
  const Apart found = find_clock(4990, seen, &add);
  clock_gettime(CLOCK_MONOTONIC, &b);
  printf("the clock found in %.0f ms, off by %.2f ms\n", (double)(b.tv_sec - a.tv_sec) * 1e3 + (double)(b.tv_nsec - a.tv_nsec) / 1e6,
         (made_up_time(4990 + add) - 200.1234) * 1e3);
  CHECK(fabs(made_up_time(4990 + add) - 200.1234) < 1e-3 && found.worst < 5e-4f);
  // Hands that were not made here: the right one is another moment's.
  HandPlaces other[2];
  seen_at(220, other, &head);
  seen[1] = other[1];
  CHECK(find_clock(4990, seen, &add).worst > 0.01f);
}

int main(void) {
  test_beat();
  test_made_up();
  test_apart();
  test_clock();
  printf(g_failed ? "trackingtest: %d FAILED\n" : "trackingtest: ok\n", g_failed);
  return g_failed != 0;
}
