// SPDX-License-Identifier: GPL-3.0-or-later

// Checks the OpenXR host's pointing (app/xr/jni/xr_ray.h) on a computer:
//   cc -O1 -Wall -o /tmp/ray_test app/xr/tests/ray_test.c -lm && /tmp/ray_test
#include <stdio.h>

#include "../jni/xr_ray.h"

static int failures;

#define CHECK(cond)                                         \
  do {                                                      \
    if (!(cond)) {                                          \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++failures;                                           \
    }                                                       \
  } while (0)

static int near(float a, float b) { return fabsf(a - b) < 1e-4f; }

// A quad 1.6 m ahead, facing the person, 0.4 x 0.9 m.
static const XrayV3 kCentre = {0, 0, -1.6f};
static const XrayQuat kFacing = {0, 0, 0, 1};
static const float kW = 0.4f, kH = 0.9f;

static int hit(XrayV3 origin, XrayV3 dir, float* u, float* v) {
  return xray_hit(kCentre, kFacing, kW, kH, origin, dir, u, v, NULL);
}

static void test_hits(void) {
  float u, v;
  // Straight ahead from the eyes: its centre.
  CHECK(hit(xray_v3(0, 0, 0), xray_v3(0, 0, -1), &u, &v) && near(u, 0.5f) && near(v, 0.5f));
  // From a hand lower right, aimed at the top left corner.
  XrayV3 o = xray_v3(0.2f, -0.3f, -0.2f), target = xray_v3(-kW / 2, kH / 2, -1.6f);
  XrayV3 d = xray_sub(target, o);
  float n = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
  CHECK(hit(o, xray_scale(d, 1 / n), &u, &v) && near(u, 0) && near(v, 0));
  // Beyond the right edge: met, but off the quad.
  CHECK(hit(xray_v3(0.5f, 0, 0), xray_v3(0, 0, -1), &u, &v) && u > 1);
  // Pointing away, parallel, and from behind it: no hit.
  CHECK(!hit(xray_v3(0, 0, 0), xray_v3(0, 0, 1), &u, &v));
  CHECK(!hit(xray_v3(0, 0, 0), xray_v3(1, 0, 0), &u, &v));
  CHECK(!hit(xray_v3(0, 0, -2), xray_v3(0, 0, 1), &u, &v));
  // A quad turned 90 degrees about y (facing +x), ray from +x: centre.
  const XrayQuat turned = {0, sinf((float)M_PI / 4), 0, cosf((float)M_PI / 4)};
  CHECK(xray_hit(xray_v3(0, 0, 0), turned, kW, kH, xray_v3(1, 0, 0), xray_v3(-1, 0, 0), &u, &v, NULL) &&
        near(u, 0.5f) && near(v, 0.5f));
  // ...and its left edge (u = 0) is towards -z, the quad's own -x.
  CHECK(xray_hit(xray_v3(0, 0, 0), turned, kW, kH, xray_v3(1, 0, kW / 2), xray_v3(-1, 0, 0), &u, &v, NULL) &&
        near(u, 0) && near(v, 0.5f));
}

static float angle(XrayV3 a, XrayV3 b) {
  float d = a.x * b.x + a.y * b.y + a.z * b.z;
  return acosf(fminf(fmaxf(d, -1), 1));
}

static void test_gaze_smoothing(void) {
  struct XrayOneEuro f;
  xray_one_euro_init(&f, XRAY_GAZE_MIN_CUTOFF, XRAY_GAZE_BETA, XRAY_GAZE_D_CUTOFF);
  const XrayV3 ahead = xray_v3(0, 0, -1);
  // A steady gaze with 0.5 degree of jitter at 90 Hz: the output jitters far less.
  unsigned seed = 1;
  float worst = 0;
  XrayV3 out = ahead;
  for (int i = 0; i < 270; ++i) {
    seed = seed * 1103515245u + 12345u;
    float jx = ((seed >> 16) % 1000 / 1000.0f - 0.5f) * 0.0175f;
    seed = seed * 1103515245u + 12345u;
    float jy = ((seed >> 16) % 1000 / 1000.0f - 0.5f) * 0.0175f;
    out = xray_one_euro(&f, xray_normalize(xray_v3(jx, jy, -1)), i / 90.0);
    if (i > 90) worst = fmaxf(worst, angle(out, ahead));
  }
  CHECK(worst < 0.0175f * 0.35f);  // under about a third of the raw jitter's peak
  // A 15 degree saccade: followed to within 1 degree in 100 ms (9 frames), no dwell.
  const XrayV3 there = xray_normalize(xray_v3(sinf(0.2618f), 0, -cosf(0.2618f)));
  for (int i = 0; i < 9; ++i) out = xray_one_euro(&f, there, 3 + i / 90.0);
  CHECK(angle(out, there) < 0.0175f);
  // A gap restarts the filter at the new sample.
  out = xray_one_euro(&f, ahead, 10);
  CHECK(angle(out, ahead) < 1e-5f);
}

static void test_pinch(void) {
  bool down = false;
  CHECK(xray_pinch_value(&down, 0.6f) == 0 && xray_pinch_value(&down, 0.95f) == 1);
  CHECK(xray_pinch_value(&down, 0.6f) == 0 && xray_pinch_value(&down, 0.3f) == -1);
}

// The tips `mm` apart and the strength for so many frames; returns how often a pinch closed.
static double pinch_at;
static bool pinch_says;
static int pinch_for(struct XrayPinch* p, int frames, float mm, float strength) {
  int closed = 0;
  for (int i = 0; i < frames; ++i) closed += xray_pinch_tips(p, &pinch_says, pinch_at += 1 / 90.0, mm / 1000, strength) > 0;
  return closed;
}

static void test_pinch_tips(void) {
  // Without a word of the runtime: it closes at one distance, and opens as the tips part from where they were.
  struct XrayPinch p = {0};
  CHECK(!pinch_for(&p, 9, 50, -1) && !pinch_for(&p, 9, 17, -1) && !p.down);
  CHECK(pinch_for(&p, 9, 13, -1) == 1 && p.down && !pinch_for(&p, 9, 18, -1) && p.down);
  CHECK(!pinch_for(&p, 1, 24, -1) && !p.down && !p.spent && !p.called_off);
  // Three taps in a row by fingers that never spread are three: with an opening at 30 mm they were one long pinch.
  int taps = 0;
  for (int i = 0; i < 3; ++i) taps += pinch_for(&p, 12, 8, -1) + pinch_for(&p, 9, 25, -1);
  CHECK(taps == 3 && !p.down);
  // A strength that never says "touching" decides nothing.
  p = (struct XrayPinch){0};
  CHECK(pinch_for(&p, 90, 10, 0) == 1 && p.down && !pinch_says && !pinch_for(&p, 1, 40, 0) && !p.down && !p.called_off);

  // An ordinary tap. The strength comes some frames after the tips.
  p = (struct XrayPinch){0};
  CHECK(pinch_for(&p, 4, 9, 0) == 1 && !pinch_for(&p, 10, 9, 1) && p.down && pinch_says && p.meant);
  CHECK(!pinch_for(&p, 1, 32, 1) && !p.down && !p.called_off && p.times == 1 && p.seconds > 0.1 && p.seconds < 0.13);
  // The next one right after it, while the strength still tells of the gap: one pinch, that does not break.
  CHECK(!pinch_for(&p, 4, 32, 1) && pinch_for(&p, 5, 9, 0.2f) == 1 && !pinch_for(&p, 9, 9, 1) && p.down);
  // A drag: the tips part a little and the runtime says "touching". It holds, up to "wide".
  CHECK(!pinch_for(&p, 90, 26, 1) && p.down && !pinch_for(&p, 1, 31, 1) && !p.down);
  // The fingers let go and stay near each other: the runtime says so. It is a pinch that ended, and no new one.
  CHECK(pinch_for(&p, 20, 12, 1) == 1 && !pinch_for(&p, 200, 14, 0.1f) && !p.down && p.spent && !p.called_off);
  // From there a tap needs no spread fingers.
  CHECK(pinch_for(&p, 12, 9, 1) == 1 && p.down);
  // A hand at rest, its tips together, that the runtime takes for no pinch: called off within a moment, once. What
  // the runtime said of the other hand counts for this one, too: it may never have pinched.
  p = (struct XrayPinch){0};
  CHECK(pinch_for(&p, 9, 12, 0) == 1 && p.down && !pinch_for(&p, 900, 12, 0) && !p.down && p.called_off && !p.times);
  CHECK(!pinch_for(&p, 9, 40, 0) && !p.spent && pinch_for(&p, 9, 9, 1) == 1 && !p.called_off);
}

int main(void) {
  test_hits();
  test_gaze_smoothing();
  test_pinch();
  test_pinch_tips();
  if (failures) {
    fprintf(stderr, "ray_test: %d failed\n", failures);
    return 1;
  }
  printf("ray_test: ok\n");
  return 0;
}
