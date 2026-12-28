// SPDX-License-Identifier: GPL-3.0-or-later

// Tests guest/arkit/gaze_ray.h: the made-up gaze goes into a record in the room's axes and comes out seen from the head,
// and where there is none, none comes out.
#include <stdio.h>

#include "../../guest/arkit/gaze_ray.h"
#include "../../guest/vision/tracking-test/made_up.h"

static int g_wrong;
#define CHECK(what, yes) ((yes) ? (void)0 : (void)(printf("not so: %s\n", what), ++g_wrong))
static float apart(RigV3 a, RigV3 b) { return rig_length(rig_sub(a, b)); }

int main(void) {
  float way = 0, place = 0;
  int there = 0, lost = 0, jumps = 0, wrong = 0;
  RigV3 before = {0, 0, 0};
  for (double t = 0; t < kMadeUpSeconds; t += 1 / 90.0) {
    IdtrRecord r;
    made_up_record(t, kIdtrGaze | kIdtrHead, &r);
    GazeRay ray;
    RigV3 look;
    const int has = made_up_look(t, &look);
    wrong += gaze_ray(&r, &ray) != has;
    if (!has) {
      ++lost;
      continue;
    }
    ++there;
    way = fmaxf(way, apart(ray.direction, look)), place = fmaxf(place, apart(ray.origin, kMadeUpEyes));
    place = fmaxf(place, fabsf(apart(ray.eyes[0], ray.eyes[1]) - kGazeEyesApart) + (ray.eyes[0].x < ray.eyes[1].x ? 0 : 1));
    jumps += apart(before, look) > 0.02f, before = look;
  }
  printf("%d rays, %d without, %d moments of a jump; off by %.7f (direction) and %.7f m (place)\n", there, lost, jumps, way, place);
  CHECK("a ray where one was made", !wrong);
  CHECK("rests, jumps and losses", there > 50000 && lost > 2000 && jumps > 1500 && jumps < 5000);
  CHECK("the same ray", way < 1e-5f && place < 1e-5f);

  IdtrRecord good, r;
  GazeRay ray;
  made_up_record(1, kIdtrGaze | kIdtrHead, &good);
  CHECK("good", gaze_ray(&good, &ray));
#define NOT(what, change) (r = good, change, CHECK(what, !gaze_ray(&r, &ray)))
  NOT("held back by ikernel", r.kinds = kIdtrHead);
  NOT("no direction", r.gaze.flags = kIdtrPositionValid);
  NOT("no place", r.gaze.flags = kIdtrOrientationValid);
  NOT("no head", r.head_flags = 0);
  NOT("taken off", r.flags = kIdtrWornKnown);
  NOT("not known whether worn", r.flags = 0);
  NOT("a direction of nothing", memset(r.gaze.direction, 0, sizeof r.gaze.direction));
  NOT("a head that is not turned any way", memset(r.head.orientation, 0, sizeof r.head.orientation));
  r = good, r.gaze.direction[0] *= 1.5f, r.gaze.direction[1] *= 1.5f, r.gaze.direction[2] *= 1.5f;
  CHECK("a longer direction is the same one", gaze_ray(&r, &ray) && fabsf(rig_length(ray.direction) - 1) < 1e-5f);
  puts(g_wrong ? "FAILED" : "ok");
  return g_wrong != 0;
}
