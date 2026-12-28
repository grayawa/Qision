// SPDX-License-Identifier: GPL-3.0-or-later

// The wearer's two eyes (kernel/vision_eyes.cpp): the option, wakeboardd's configuration, a point of the
// panel as a ray, and from where a composite was drawn.
//   scripts/test-host.sh, or on any computer:
//   c++ -std=c++20 tests/host/visioneyestest.cpp kernel/vision_eyes.cpp kernel/vision_pose.cpp -o t && ./t
#include "../../kernel/vision_eyes.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace idroid::vision_eyes;
using idroid::vision_pose::Pose;

static int g_failed = 0;
#define CHECK(c) \
  do { \
    if (!(c)) printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c), ++g_failed; \
  } while (0)

static bool near(double a, double b, double by = 1e-6) { return std::fabs(a - b) < by; }

// An eye that looks 10 degrees outward: cos and sin of 5 degrees.
static const char* kLeft = "1.2,0.9,1.1,1.3,-0.032,0.01,-0.02,0,0.0871557,0,0.9961947";
static const char* kRight = "0.9,1.2,1.1,1.3,0.032,0.01,-0.02,0,-0.0871557,0,0.9961947";

static void option() {
  Eyes e;
  CHECK(!e.two && parse("default", &e) && e.two && e.eye[0].left == 1 && near(e.eye[1].pose.position[0], 0.0315));
  const std::string l = kLeft, r = kRight;
  CHECK(parse((l + ";" + r).c_str(), &e) && e.two);
  CHECK(near(e.eye[0].left, 1.2) && near(e.eye[0].right, 0.9) && near(e.eye[0].up, 1.1) && near(e.eye[1].down, 1.3));
  CHECK(near(e.eye[0].pose.position[2], -0.02) && near(e.eye[1].pose.orientation[1], -0.0871557));
  const Eyes before = e;
  for (const std::string& bad :
       {std::string(), l, l + ";", l + "," + r, l + ";" + r + ";", l + ";" + r + " ", r + ";" + l, std::string("x"),
        "nan" + l.substr(3) + ";" + r, "-1" + l.substr(3) + ";" + r, "99" + l.substr(3) + ";" + r,
        l.substr(0, l.size() - 9) + "0;" + r})
    CHECK(!parse(bad.c_str(), &e));
  CHECK(!memcmp(&e, &before, sizeof e));  // left alone
}

static void configuration() {
  Eyes e;
  CHECK(parse((std::string(kLeft) + ";" + kRight).c_str(), &e));
  std::vector<uint8_t> c(kConfigSize + 16, 0xaa);
  configure(e, c.data());
  auto f = [&](size_t at) {
    float v;
    memcpy(&v, &c[at], 4);
    return static_cast<double>(v);
  };
  for (size_t at : {size_t{0}, size_t{0x320}})
    CHECK(near(f(at), 1.2) && near(f(at + 4), 0.9) && near(f(at + 8), 1.1) && near(f(at + 12), 1.3) &&
          near(f(at + 16), 0.9) && near(f(at + 20), 1.2));
  // The transforms: a column each for x, y, z and the place.
  CHECK(near(f(0x120 + 0x30), -0.032) && near(f(0x120 + 0x34), 0.01) && near(f(0x120 + 0x3c), 1));
  CHECK(near(f(0x160 + 0x30), 0.032) && near(f(0x160 + 0x38), -0.02));
  CHECK(near(-f(0x120 + 0x20), -std::sin(10 * 3.14159265 / 180)) && near(-f(0x160 + 0x20), std::sin(10 * 3.14159265 / 180)));
  size_t written = 0;  // nothing else of it
  for (uint8_t b : c) written += b != 0xaa;
  CHECK(written <= 2 * 16 + 2 * 16 + 2 * 64 && c[0x20] == 0xaa && c[0x11f] == 0xaa && c[0x1a0] == 0xaa && c[0x340] == 0xaa);
}

static void rays() {
  double o[3], d[3], across, down;
  Eyes e;
  ray(e, 0.75, 0.25, o, d, &across, &down);  // one view: the whole panel, from the head
  CHECK(o[0] == 0 && near(d[0] / -d[2], 0.5) && near(d[1] / -d[2], 0.5) && across == 2 && down == 2);
  CHECK(parse("1.2,0.8,1.1,1.3,-0.03,0,0,0,0,0,1;0.8,1.2,1.1,1.3,0.03,0,0,0,0.0871557,0,0.9961947", &e));
  ray(e, 0.3, 0, o, d, &across, &down);  // 0.6 across the left eye's: straight ahead; the top
  CHECK(near(o[0], -0.03) && near(d[0], 0) && near(d[1] / -d[2], 1.1) && near(across, 4) && near(down, 2.4));
  ray(e, 0, 0.5, o, d, &across, &down);
  CHECK(near(d[0] / -d[2], -1.2) && near(d[1] / -d[2], -0.1));
  ray(e, 0.7, 1.1 / 2.4, o, d, &across, &down);  // the right eye's own axis, 10 degrees to the left
  CHECK(near(o[0], 0.03) && near(d[0], -std::sin(10 * 3.14159265 / 180)) && near(d[1], 0));
  ray(e, 1, 1, o, d, &across, &down);
  CHECK(near(d[0] * d[0] + d[1] * d[1] + d[2] * d[2], 1));
}

static void frames() {
  std::vector<uint8_t> d(kDescriptorSize, 0);
  Pose p;
  CHECK(drawn_from(d.data(), &p) == kFrameViewHeadLocked);  // empty
  auto layer = [&](int i, const Pose& at, uint8_t tracking) {
    d[0x80 + i] = 1;
    float m[16];
    idroid::vision_pose::matrix_of(at, m);
    memcpy(&d[0x1610 + 0x4a0 * i + 0x90], m, sizeof m);
    d[0x1610 + 0x4a0 * i + 0x90 + 0xe9] = tracking;
  };
  Pose at;
  at.position[0] = 1, at.position[1] = 0.25, at.position[2] = -2;
  at.orientation[1] = std::sin(0.3), at.orientation[3] = std::cos(0.3);
  layer(1, at, 2);
  CHECK(drawn_from(d.data(), &p) == kFrameViewRoom);
  CHECK(near(p.position[0], 1) && near(p.position[2], -2) && near(p.orientation[1], std::sin(0.3)));
  layer(0, Pose{}, 0);  // a head-locked one under it
  Composite c;
  CHECK(drawn_from(d.data(), &p, &c) == kFrameViewRoom && c.present == 3 && c.room == 2 && c.selected == 2);
  CHECK(near(p.position[0], 1));
  layer(0, at, 2);
  memset(&d[0x1610 + 0x90], 0, 64);  // malformed main anchor, valid second layer
  CHECK(drawn_from(d.data(), &p, &c) == kFrameViewRoom && c.selected == 2);
  d[0x81] = 0;
  CHECK(drawn_from(d.data(), &p) == kFrameViewNone);
  d[0x81] = 1;
  layer(0, Pose{}, 2);
  float alpha = 1;
  memcpy(&d[0x1ab0 + 0x80], &alpha, sizeof alpha);
  CHECK(drawn_from(d.data(), &p, &c) == kFrameViewRoom && c.room == 3 && c.selected == 2);
  memcpy(&d[0x1610 + 0x80], &alpha, sizeof alpha);
  CHECK(drawn_from(d.data(), &p, &c) == kFrameViewRoom && c.selected == 1 && near(p.position[0], 0));
  d[0x1610 + 0x1a1] = 1;  // explicitly head-locked, despite the tracked matrix
  CHECK(drawn_from(d.data(), &p, &c) == kFrameViewRoom && c.selected == 2);
  d[0x81] = 0;
  CHECK(drawn_from(d.data(), &p) == kFrameViewHeadLocked);
  d[0x1610 + 0x1a1] = 0;
  layer(0, at, 1);  // limited tracking
  CHECK(drawn_from(d.data(), &p) == kFrameViewRoom && near(p.position[0], 1));
  d[0x80] = 0;
  d[0x85] = 1;
  CHECK(drawn_from(d.data(), &p, &c) == kFrameViewRoom && c.selected == 32 && near(p.position[0], 1));
  Composite before = c;
  CHECK(c.changed(before) == 0);
  d[0x1610 + 0x68] = 7;  // a fresh frame for the same pose
  CHECK(drawn_from(d.data(), &p, &c) == kFrameViewRoom && c.changed(before) == 32);
  before = c;
  layer(4, at, 2);
  CHECK(drawn_from(d.data(), &p, &c) == kFrameViewRoom && c.changed(before) == 16);
  d[0x84] = d[0x85] = 0;
  layer(0, at, 3);
  CHECK(drawn_from(d.data(), &p) == kFrameViewHeadLocked);
}

int main() {
  option();
  configuration();
  rays();
  frames();
  if (!g_failed) printf("visioneyestest: ok\n");
  return g_failed != 0;
}
