// SPDX-License-Identifier: GPL-3.0-or-later

// A gaze and hands for visionOS (kernel/vision_input.cpp): the panel link's record,
// the panel's points as directions, and touches as a look and a pinch.
//   scripts/test-host.sh, or on any computer:
//   c++ -std=c++20 tests/host/visioninputtest.cpp kernel/vision_input.cpp kernel/vision_pose.cpp -o t && ./t
#include "../../kernel/vision_input.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#include "../../kernel/panel_reader.h"

using namespace idroid::vision_input;

static int g_failed = 0;
#define CHECK(c) \
  do { \
    if (!(c)) printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c), ++g_failed; \
  } while (0)

static bool near(double a, double b, double by = 1e-4) { return std::fabs(a - b) < by; }

static void record() {
  CHECK(idroid::hostlink::record_size(idroid::hostlink::kNaturalInputMagic) == 8 + 4 * kRecordFloats);
  float f[kRecordFloats] = {0, 1.6f, 0, 0, 0, -2, 0.2f, 1.2f, -0.4f, 0, 0, 0, 2, -0.2f, 1.1f, -0.3f, 0, 0, 0, 1};
  NaturalInput in;
  Axes axes;
  CHECK(from_record(1 | 2 | 4, f, &in, &axes));
  CHECK(near(in.origin[1], 1.6) && in.direction[2] == -1);  // made a unit vector
  CHECK(in.right.tracked && in.right.pinching && in.left.tracked && !in.left.pinching && !in.ended);
  CHECK(near(in.right.position[0], 0.2) && in.right.orientation[3] == 1 && near(in.left.position[1], 1.1));
  CHECK(from_record(16, f, &in, &axes) && in.ended && !in.right.tracked);
  CHECK(from_record(2, f, &in, &axes) && !in.right.pinching);  // no pinch without a hand
  CHECK(axes == Axes::kWorld && from_record(1 | 32, f, &in, &axes) && axes == Axes::kAtRest);
  CHECK(from_record(1 | 64, f, &in, &axes) && axes == Axes::kRoom);
  CHECK(!from_record(32 | 64, f, &in, &axes) && !from_record(256, f, &in, &axes));
  CHECK(from_record(1 | 64 | kWearers, f, &in, &axes) && axes == Axes::kRoom && in.right.tracked);
  f[19] = 0;  // no left hand's orientation
  CHECK(!from_record(4, f, &in, &axes) && from_record(1, f, &in, &axes));
  f[5] = 0;
  CHECK(!from_record(0, f, &in, &axes));  // no direction
  f[5] = NAN;
  CHECK(!from_record(0, f, &in, &axes));
}

// Two connections that both keep sending: one has the word at a time.
static void one_sender() {
  constexpr uint64_t ms = 1'000'000;
  NaturalInput open, closed, end;
  open.right.tracked = closed.right.tracked = closed.right.pinching = end.ended = true;
  {  // the app at every frame, and a script's look, pinch and look beside it: one tap
    OneSender s;
    int taps = 0, app = 0;
    bool was = false;
    auto say = [&](int source, const NaturalInput& in, uint64_t t) {
      if (!s.takes(source, in, false, t * ms)) return;
      taps += in.right.pinching && !was;
      was = in.right.pinching;
      app += source == 5;
    };
    for (uint64_t t = 1000; t < 3000; ++t) {
      if (t % 11 == 0) say(5, open, t);
      if (t >= 2000 && t < 2720 && t % 33 == 0) say(6, t >= 2500 && t < 2620 ? closed : open, t);
    }
    CHECK(taps == 1);
    CHECK(app == 93);          // 1001 to 2013; none from the script's first to its last
    CHECK(s.gone(6) > 60 && s.gone(6) == 0);
    CHECK(s.takes(5, open, false, 3001 * ms));  // and at once when it has left
  }
  {  // it falls silent: the app goes on after kSilence, and the script may begin again
    OneSender s;
    CHECK(s.takes(5, open, false, 0) && s.takes(6, open, false, 10 * ms) && !s.takes(5, open, false, 20 * ms));
    CHECK(!s.takes(5, open, false, 509 * ms) && s.takes(5, open, false, 510 * ms));
    CHECK(s.takes(6, open, false, 520 * ms) && !s.takes(5, open, false, 530 * ms));
    CHECK(s.takes(6, end, false, 540 * ms) && s.takes(5, open, false, 541 * ms));  // it ends: at once
  }
  {  // nobody takes the word from a closed pinch, nor ends it
    OneSender s;
    CHECK(s.takes(5, closed, false, 0) && !s.takes(6, open, false, 10 * ms) && !s.takes(6, end, false, 20 * ms));
    CHECK(!s.takes(6, closed, false, 30 * ms) && s.takes(5, open, false, 40 * ms));
    CHECK(s.takes(5, closed, false, 50 * ms) && s.takes(6, open, false, 551 * ms));  // but one whose sender is silent
  }
  {  // a finger on the panel is down until it lifts or its connection ends
    OneSender s;
    CHECK(s.takes(7, closed, true, 0) && !s.takes(5, open, false, 5000 * ms));
    CHECK(s.takes(7, open, true, 5010 * ms) && !s.takes(5, open, false, 5020 * ms) && s.takes(5, open, false, 5511 * ms));
    CHECK(s.takes(7, closed, true, 6000 * ms) && s.gone(7) == 2 && s.takes(5, open, false, 6001 * ms));
  }
}

static void directions() {
  double d[3];
  panel_direction(0.5, 0.5, d);
  CHECK(d[0] == 0 && d[1] == 0 && d[2] == -1);
  panel_direction(1, 0.5, d);  // the right edge: 45 degrees
  CHECK(near(d[0], std::sqrt(0.5)) && near(d[2], -std::sqrt(0.5)));
  panel_direction(0, 0, d);  // the top left corner
  CHECK(near(d[0] / d[2], 1.0) && near(d[1] / d[2], -0.5625) && d[1] > 0);
  // Where Safari's icon was in the boot that hit it: 1074, 818 of 2560x1440.
  panel_direction(1074 / 2560.0, 818 / 1440.0, d);
  CHECK(near(d[0] / -d[2], -0.16094) && near(d[1] / -d[2], -0.07656));
}

static bool same_look(const NaturalInput& a, const NaturalInput& b) {
  return !memcmp(a.origin, b.origin, sizeof a.origin) && !memcmp(a.direction, b.direction, sizeof a.direction);
}

static void touches() {
  PanelGaze g;
  NaturalInput e[2], look;
  // A tap: a look, the pinch at the same point, then the pinch open.
  CHECK(g.touch(7, 0, PanelGaze::kDown, 0.75, 0.25, e) == 2);
  look = e[0];
  double d[3];
  panel_direction(0.75, 0.25, d);
  CHECK(!memcmp(look.direction, d, sizeof d) && near(look.origin[1], 0));
  CHECK(look.right.tracked && !look.right.pinching && !look.left.tracked && !look.ended);
  CHECK(e[1].right.pinching && same_look(e[1], look));
  CHECK(near(e[1].right.position[0], 0.2) && near(e[1].right.position[1], -0.4) &&
        near(e[1].right.position[2], -0.4));
  CHECK(g.touch(7, 0, PanelGaze::kUp, 0.75, 0.25, e) == 1);
  CHECK(!e[0].right.pinching && same_look(e[0], look) && !e[0].ended);
  CHECK(g.touch(7, 0, PanelGaze::kUp, 0.75, 0.25, e) == 0);

  // A drag to the left and up: the look stays, the hand goes as far as
  // the finger does on a picture 1.2 m ahead, where the content is.
  CHECK(g.touch(7, 0, PanelGaze::kDown, 0.75, 0.5, e) == 2);
  look = e[1];
  CHECK(g.touch(7, 0, PanelGaze::kMove, 0.25, 0.25, e) == 1);
  CHECK(e[0].right.pinching && same_look(e[0], look));
  CHECK(near(e[0].right.position[0], 0.2 - 0.5 * 2 * 1.2) &&
        near(e[0].right.position[1], -0.4 + 0.25 * 2 * 0.5625 * 1.2) && near(e[0].right.position[2], -0.4));
  CHECK(g.touch(7, 1, PanelGaze::kDown, 0.1, 0.1, e) == 0);  // a second finger waits
  CHECK(g.touch(7, 1, PanelGaze::kMove, 0.2, 0.1, e) == 0 && g.touch(7, 1, PanelGaze::kUp, 0.2, 0.1, e) == 0);
  CHECK(g.touch(7, 0, PanelGaze::kHover, 0.9, 0.9, e) == 0);  // nor does a pointer take the look away
  CHECK(g.touch(7, 0, PanelGaze::kUp, 0.25, 0.25, e) == 1);
  CHECK(!e[0].right.pinching && near(e[0].right.position[0], -1.0));

  // Hovering only looks, and ends.
  CHECK(g.touch(7, 0, PanelGaze::kHover, 0.5, 0.5, e) == 1);
  CHECK(!e[0].right.pinching && e[0].direction[2] == -1 && near(e[0].right.position[0], 0.2));
  CHECK(g.touch(7, 0, PanelGaze::kHoverEnd, 0.5, 0.5, e) == 1 && e[0].ended);
  CHECK(g.touch(7, 0, PanelGaze::kHoverEnd, 0.5, 0.5, e) == 0);

  // A cancelled touch and a lost connection both end what was held, once.
  g.touch(7, 0, PanelGaze::kDown, 0.5, 0.5, e);
  CHECK(g.touch(7, 0, PanelGaze::kCancel, 0.5, 0.5, e) == 1 && e[0].ended && !e[0].right.pinching);
  g.touch(7, 0, PanelGaze::kDown, 0.5, 0.5, e);
  CHECK(!g.gone(8, &e[0]) && g.gone(7, &e[0]) && e[0].ended && !g.gone(7, &e[0]));

  // Another connection's touch takes over; the first one's end is then nobody's.
  g.touch(7, 0, PanelGaze::kDown, 0.5, 0.5, e);
  CHECK(g.touch(8, 0, PanelGaze::kDown, 0.6, 0.5, e) == 2 && !e[0].right.pinching && e[1].right.pinching);
  CHECK(g.touch(7, 0, PanelGaze::kUp, 0.5, 0.5, e) == 0 && !g.gone(7, &e[0]));
  CHECK(g.touch(8, 0, PanelGaze::kUp, 0.6, 0.5, e) == 1);

  // A client that sends the whole state is ended too if it goes without saying so.
  NaturalInput own;
  g.sent(9, own);
  CHECK(g.gone(9, &e[0]) && e[0].ended);
  own.ended = true;
  g.sent(9, own);
  CHECK(!g.gone(9, &e[0]));

  CHECK(g.touch(7, 0, 9, 0.5, 0.5, e) == 0 && g.touch(7, 0, PanelGaze::kDown, NAN, 0.5, e) == 0);
  CHECK(g.touch(7, 0, PanelGaze::kDown, 3, -1, e) == 2);  // outside: at the corner
  panel_direction(1, 0, d);
  CHECK(!memcmp(e[0].direction, d, sizeof d));
}

// A picture for each eye: the finger is on one of them, and stays there.
static void touches_on_two_eyes() {
  idroid::vision_eyes::Eyes eyes;
  CHECK(idroid::vision_eyes::parse("1,0.5,1,1,-0.03,0,0,0,0,0,1;0.5,1,1,1,0.03,0,0,0,0,0,1", &eyes));
  PanelGaze g(eyes);
  NaturalInput e[2];
  // Straight ahead is two thirds across the left half, and one third across the right one.
  CHECK(g.touch(7, 0, PanelGaze::kDown, 1 / 3.0, 0.5, e) == 2);
  CHECK(near(e[0].origin[0], -0.03) && near(e[0].direction[0], 0) && near(e[0].direction[2], -1));
  CHECK(near(e[1].right.position[0], 0.2));
  // 1.5 of a tangent over half the panel, at 1.2 m; past the middle it is the other eye's.
  CHECK(g.touch(7, 0, PanelGaze::kMove, 0.4, 0.25, e) == 1);
  CHECK(near(e[0].right.position[0], 0.2 + (0.4 - 1 / 3.0) * 3 * 1.2) && near(e[0].right.position[1], -0.4 + 0.25 * 2 * 1.2));
  CHECK(near(e[0].origin[0], -0.03) && near(e[0].direction[0], 0));
  CHECK(g.touch(7, 0, PanelGaze::kUp, 0.9, 0.5, e) == 1 && near(e[0].right.position[0], 0.2 + (0.5 - 1 / 3.0) * 3 * 1.2));
  CHECK(g.touch(7, 0, PanelGaze::kHover, 2 / 3.0, 0.5, e) == 1 && near(e[0].origin[0], 0.03) && near(e[0].direction[0], 0));
}

static void carried_by_the_head() {
  using idroid::vision_pose::Pose;
  const double s = std::sin(45 * 3.14159265358979 / 180);
  const Pose turned = {{1, 2, 3}, {0, s, 0, s}}, away = {{9, 9, 9}, {0, 0, 0, 1}};  // 90 degrees left
  auto look = [](bool pinching) {
    NaturalInput in;
    in.direction[2] = -1;
    in.right.tracked = true;
    in.right.pinching = pinching;
    in.right.position[0] = 0.2, in.right.position[1] = -0.4, in.right.position[2] = -0.5;
    return in;
  };
  auto is = [](const double (&v)[3], double x, double y, double z) { return near(v[0], x) && near(v[1], y) && near(v[2], z); };
  HeadFrame frame;
  NaturalInput in = look(false);
  frame.carry(Pose{}, &in);  // a head at rest changes nothing
  CHECK(is(in.origin, 0, 0, 0) && is(in.direction, 0, 0, -1) && is(in.right.position, 0.2, -0.4, -0.5));
  in = look(false);
  frame.carry(turned, &in);  // ahead is -x now, and the hand's right is -z
  CHECK(is(in.origin, 1, 2, 3) && is(in.direction, -1, 0, 0) && is(in.right.position, 0.5, 1.6, 2.8));
  CHECK(near(in.right.orientation[1], s) && near(in.right.orientation[3], s) && is(in.left.position, 0, 0, 0));
  // A pinch holds the frame while the head goes elsewhere, up to the event that opens it.
  in = look(true);
  frame.carry(turned, &in);
  for (bool pinching : {true, true, false}) {
    in = look(pinching);
    in.right.position[0] += 0.1;
    frame.carry(away, &in);
    CHECK(is(in.origin, 1, 2, 3) && is(in.right.position, 0.5, 1.6, 2.7));
  }
  in = look(false);
  frame.carry(away, &in);
  CHECK(is(in.origin, 9, 9, 9) && is(in.direction, 0, 0, -1));
  // An end lets go too.
  in = look(true);
  frame.carry(turned, &in);
  in = look(true);
  in.ended = true;
  frame.carry(away, &in);
  in = look(false);
  frame.carry(away, &in);
  CHECK(is(in.origin, 9, 9, 9));
}

// What a sender turns the crown by, in notches, comes out as whole units, and nothing of it is lost.
void crown() {
  constexpr int kNotch = kCrownUnitsPerNotch;
  Crown c;
  CHECK(c.turn(1) == kNotch && c.turn(-2) == -2 * kNotch);
  int sum = 0;
  for (int i = 0; i < 400; ++i) sum += c.turn(1 / 400.f);  // less than a unit each time
  CHECK(sum == kNotch);
  for (int i = 0; i < 20; ++i) sum += c.turn(-3 / 20.f);
  CHECK(sum == -2 * kNotch);
  const float half = 0.5f / kNotch;
  CHECK(c.turn(NAN) == 0 && c.turn(1e9f) == 0 && c.turn(half) == 0 && c.turn(half) == 1);
}

int main() {
  record();
  one_sender();
  directions();
  touches();
  touches_on_two_eyes();
  carried_by_the_head();
  crown();
  if (g_failed) return 1;
  puts("visioninputtest: all ok");
  return 0;
}
