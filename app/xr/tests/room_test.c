// SPDX-License-Identifier: GPL-3.0-or-later

// Checks the full VR mode's geometry (app/xr/jni/xr_room.h) and its input (xr_vision.h, the last
// part) on a computer:
//   cc -O1 -Wall -o /tmp/room_test app/xr/tests/room_test.c -lm && /tmp/room_test
#include <stdio.h>

#include "../jni/xr_room.h"
#include "../jni/xr_vision.h"

static int failures;

#define CHECK(cond)                                         \
  do {                                                      \
    if (!(cond)) {                                          \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++failures;                                           \
    }                                                       \
  } while (0)

#define RAD 0.01745329f
static bool near(float a, float b) { return fabsf(a - b) < 1e-4f; }
static bool at(XrayV3 a, float x, float y, float z) { return near(a.x, x) && near(a.y, y) && near(a.z, z); }
static bool same(XroomPose a, XroomPose b) { return at(a.at, b.at.x, b.at.y, b.at.z) && xroom_angle(a.turn, b.turn) < 2e-3f; }
static XroomPose pose(float yaw, float up, float x, float y, float z) {
  return (XroomPose){xroom_facing(yaw * RAD, up * RAD), {x, y, z}};
}

static void test_poses(void) {
  // Left is a positive yaw, and up is up.
  CHECK(at(xray_rotate(xroom_facing(90 * RAD, 0), xray_v3(0, 0, -1)), -1, 0, 0));
  CHECK(at(xray_rotate(xroom_facing(0, 90 * RAD), xray_v3(0, 0, -1)), 0, 1, 0));
  float yaw, up;
  xroom_look(xroom_facing(50 * RAD, -30 * RAD), &yaw, &up);
  CHECK(near(yaw, 50 * RAD) && near(up, -30 * RAD));
  // Order: b is said in a's axes.
  const XroomPose a = pose(90, 0, 1, 2, 3), b = pose(0, 0, 0, 0, -1);
  CHECK(at(xroom_compose(a, b).at, 0, 2, 3));
  const XroomPose c = pose(37, -12, 0.3f, -0.2f, 1.1f);
  CHECK(same(xroom_compose(c, xroom_invert(c)), xroom_none()));
  CHECK(same(xroom_compose(xroom_invert(c), c), xroom_none()));
  CHECK(near(xroom_angle(a.turn, b.turn), 90 * RAD));
}

// Something that stands still, seen before, during and after two recentres.
static void test_recentre(void) {
  struct Xroom r;
  xroom_init(&r);
  const XrayV3 thing = {0.5f, 0.1f, -2};  // in the room, which begins as LOCAL
  CHECK(at(xroom_point(xroom_local(&r, 100), thing), 0.5f, 0.1f, -2));

  // The wearer has walked a metre back and turned left by 90 degrees, and recentres at time 200.
  const XroomPose first = pose(90, 0, 0, 0, 1);
  xroom_jumps(&r, 200, first);
  // Until then LOCAL is the old one, also for what is asked for after the event was told.
  CHECK(same(xroom_local(&r, 199), xroom_none()));
  const XrayV3 in_new = xroom_point(xroom_invert(first), thing);
  CHECK(at(xroom_point(xroom_local(&r, 200), in_new), thing.x, thing.y, thing.z));
  xroom_passed(&r, 150);
  CHECK(r.pending);
  xroom_passed(&r, 200);
  CHECK(!r.pending && same(xroom_local(&r, 0), first));

  // Two in a row, the second told before the first has come.
  xroom_jumps(&r, 300, pose(10, 0, 0.2f, 0, 0));
  xroom_jumps(&r, 310, pose(-40, 0, 0, 0.1f, 0.3f));
  const XroomPose both =
      xroom_compose(first, xroom_compose(pose(10, 0, 0.2f, 0, 0), pose(-40, 0, 0, 0.1f, 0.3f)));
  CHECK(same(xroom_local(&r, 310), both));
}

// Eyes as PICO's may be: more to the outside than to the nose, 63 mm apart, turned out by 3 degrees.
static struct XroomEye kEyes[2] = {{1.2f, 0.9f, 1.0f, 1.1f, {{0, 0, 0, 1}, {-0.0315f, 0, 0}}},
                                   {0.9f, 1.2f, 1.0f, 1.1f, {{0, 0, 0, 1}, {0.0315f, 0, 0}}}};

static void test_eyes(void) {
  struct XroomEye eye[2];
  float f[kXroomEyesFloats];
  kEyes[0].pose.turn = xroom_facing(3 * RAD, 0), kEyes[1].pose.turn = xroom_facing(-3 * RAD, 0);
  xroom_eyes_write(kEyes, f);
  CHECK(near(f[0], 1.2f) && near(f[4], -0.0315f) && near(f[10], cosf(1.5f * RAD)) && near(f[11], 0.9f) &&
        near(f[15], 0.0315f));
  CHECK(xroom_eyes_read(f, eye));
  CHECK(!memcmp(eye, kEyes, sizeof eye));
  struct {
    int i;
    float v;
  } bad[] = {{0, 0.05f}, {3, 12}, {4, -0.2f}, {4, 0.04f}, {10, 0.5f}, {1, NAN}, {16, INFINITY}};
  for (size_t k = 0; k < sizeof bad / sizeof *bad; ++k) {
    float g[kXroomEyesFloats];
    memcpy(g, f, sizeof g);
    g[bad[k].i] = bad[k].v;
    CHECK(!xroom_eyes_read(g, eye));
  }
}

// Where a direction from an eye lands on its half, as the runtime reads the fov, and back.
static void test_views(void) {
  struct XroomView v[2];
  const XroomPose head = pose(20, -10, 0.1f, 0.2f, 0.3f);
  xroom_views(kEyes, false, head, xroom_none(), 2880, 1440, v);
  CHECK(v[0].x == 0 && v[1].x == 1440 && v[0].width == 1440 && v[1].width == 1440 && v[0].height == 1440);
  CHECK(near(tanf(-v[0].left), 1.2f) && near(tanf(v[0].right), 0.9f) && near(tanf(v[0].up), 1.0f) &&
        near(tanf(-v[0].down), 1.1f));
  CHECK(v[1].left < 0 && v[1].right > 0 && near(tanf(v[1].right), 1.2f));
  // The eyes are 63 mm apart, along the head's own x.
  const XrayV3 between = xray_sub(v[1].pose.at, v[0].pose.at);
  CHECK(near(xray_length(between), 0.063f));
  const XrayV3 x = xray_rotate(head.turn, xray_v3(0.063f, 0, 0));
  CHECK(at(between, x.x, x.y, x.z));
  CHECK(near(xroom_angle(v[0].pose.turn, v[1].pose.turn), 6 * RAD));

  // A frame drawn before a recentre and shown after it is where it was in the room.
  const XroomPose local = pose(90, 0, 1, 0, 1);
  struct XroomView w[2];
  xroom_views(kEyes, false, head, local, 2880, 1440, w);
  CHECK(same(xroom_compose(local, w[0].pose), v[0].pose) && same(xroom_compose(local, w[1].pose), v[1].pose));

  // Head-locked: from the head itself, wherever it is.
  xroom_views(kEyes, true, head, local, 2880, 1440, w);
  CHECK(same(w[0].pose, kEyes[0].pose) && same(w[1].pose, kEyes[1].pose));
}

static void test_rays(void) {
  struct XvisRays r = {0};
  CHECK(!xvis_ray_at(&r, 1));
  for (int i = 0; i < 40; ++i) xvis_ray_push(&r, i * 0.01, xray_v3(0, 0, 0), xray_v3((float)i, 0, -1));
  CHECK(near(xvis_ray_at(&r, 0.39)->along.x, 39));
  CHECK(near(xvis_ray_at(&r, 0.334)->along.x, 33));
  CHECK(near(xvis_ray_at(&r, 0)->along.x, 8));  // the oldest kept
}

static void test_input(void) {
  struct XvisInput s = {0};
  float f[kXvisFloats];
  const XrayV3 eye = {0, 0.1f, 0};
  const struct XvisRay a = {0, eye, {0, 0, -1}}, b = {0, eye, {0.6f, 0, -0.8f}};
  struct XvisHand h[2] = {{false, false, {0, 0, 0}}, {true, false, {0.2f, -0.3f, -0.4f}}};
  // A pinch before there is any gaze is none, also once the eyes are found.
  h[1].pinching = true;
  CHECK(xvis_step(&s, 0, NULL, NULL, &eye, h, f) == -1);
  CHECK(xvis_step(&s, 0, &a, &a, &eye, h, f) == (kXvisRoom | kXvisRight));
  h[1].pinching = false;
  CHECK(xvis_step(&s, 0, &a, &a, &eye, h, f) == (kXvisRoom | kXvisRight));
  CHECK(near(f[1], 0.1f) && near(f[5], -1) && near(f[6], 0.2f) && near(f[7], -0.3f) && near(f[8], -0.4f) && near(f[12], 1));
  // The pinch goes to where the eyes were a moment ago, and stays there while the eyes go on.
  h[1].pinching = true;
  CHECK(xvis_step(&s, 0, &b, &a, &eye, h, f) == (kXvisRoom | kXvisRight | kXvisRightPinch));
  CHECK(near(f[3], 0));
  h[1].at.x = 0.35f;
  xvis_step(&s, 0, &b, &b, &eye, h, f);
  CHECK(near(f[3], 0) && near(f[6], 0.35f));  // and the hand is where it is
  // Lost for longer while it pinches: it opens where it was, then it is gone.
  h[1].tracked = false;
  CHECK(xvis_step(&s, 0, &b, &b, &eye, h, f) == (kXvisRoom | kXvisRight | kXvisRightPinch));
  CHECK(xvis_step(&s, 0.3, &b, &b, &eye, h, f) == (kXvisRoom | kXvisRight));
  CHECK(near(f[6], 0.35f));
  CHECK(xvis_step(&s, 0.3, &b, &b, &eye, h, f) == kXvisRoom);
  CHECK(near(f[3], 0.6f));
  // On the host's own buttons visionOS gets nothing, and a pinch that closed there stays theirs.
  h[1].tracked = h[1].pinching = true;
  CHECK(xvis_pause(&s, h, f) == (kXvisRoom | kXvisEnded));
  CHECK(xvis_pause(&s, h, f) == -1);
  CHECK(xvis_step(&s, 0, &a, &a, &eye, h, f) == (kXvisRoom | kXvisRight));
  CHECK(xvis_end(&s, f) == (kXvisRoom | kXvisEnded));
}

// A drag in the room: by the hand's angle about the head wherever that is, and no deeper than one may go.
static void test_drag(void) {
  struct XvisInput s = {0};
  float f[kXvisFloats];
  const XrayV3 eye = {3, 1.6f, 1};
  const struct XvisRay look = {0, eye, {-1, 0, 0}};  // they look along -x
  struct XvisHand h[2] = {{false, false, {0, 0, 0}}, {true, true, {2.5f, 1.6f, 1}}};
  double t = 0;
  xvis_step(&s, t, &look, &look, &eye, h, f);
  const float start = f[8];
  for (int i = 0; i < 180; ++i) {
    if (i < 45) h[1].at.z -= 0.1f / 45;
    xvis_step(&s, t += 1 / 90.0, &look, &look, &eye, h, f);
  }
  // 10 cm at half a metre are 38 at a window's 1.9 m, less what the first 1.5 cm go as they are.
  CHECK(start - f[8] > 0.33f && start - f[8] < 0.381f && fabsf(f[6] - 2.5f) < 1e-3f);
  for (int i = 0; i < 180; ++i) {
    if (i < 45) h[1].at.x += 0.4f / 45;  // towards the face: 1.5 m, if it were let
    xvis_step(&s, t += 1 / 90.0, &look, &look, &eye, h, f);
  }
  CHECK(fabsf(f[6] - (2.5f + XVIS_PULL)) < 1e-3f && start - f[8] > 0.33f);
}

int main(void) {
  test_poses();
  test_recentre();
  test_eyes();
  test_views();
  test_rays();
  test_input();
  test_drag();
  if (failures) return fprintf(stderr, "room_test: %d failed\n", failures), 1;
  puts("room_test: ok");
  return 0;
}
