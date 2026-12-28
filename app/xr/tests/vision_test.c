// SPDX-License-Identifier: GPL-3.0-or-later

// Checks what the OpenXR host tells visionOS (app/xr/jni/xr_vision.h) on a computer:
//   cc -O1 -Wall -o /tmp/vision_test app/xr/tests/vision_test.c -lm && /tmp/vision_test
#include <stdio.h>

#include "../jni/xr_vision.h"

static int failures;

#define CHECK(cond)                                         \
  do {                                                      \
    if (!(cond)) {                                          \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++failures;                                           \
    }                                                       \
  } while (0)

static int near(float a, float b) { return fabsf(a - b) < 1e-4f; }

static const XrayV3 kEyes = {0, 0, 0};
static const XrayV3 kHand = {0.15f, -0.3f, -0.35f};
static float f[kXvisFloats];
static double clock_s;  // seconds; every frame is 1/90 s after the one before

// A look so far across and down a field 90 degrees wide and 59 high.
static struct XvisRay at(float u, float v) {
  return (struct XvisRay){0, {0, 0, 0}, xray_normalize(xray_v3(2 * u - 1, (1 - 2 * v) * 0.5625f, -1))};
}
static int looks(const struct XvisInput* s, float u, float v) {
  return xray_length(xray_sub(s->along, at(u, v).along)) < 1e-4f;
}

// One frame with the right hand (and no left one).
static int step(struct XvisInput* s, float u, float v, bool tracked, bool pinching, XrayV3 hand) {
  const struct XvisRay g = at(u, v);
  const struct XvisHand hands[2] = {{false, false, {0, 0, 0}}, {tracked, pinching, hand}};
  return xvis_step(s, clock_s += 1 / 90.0, &g, &g, &kEyes, hands, f);
}

static void test_gaze(void) {
  struct XvisInput s = {0};
  // The middle: straight ahead from visionOS's head.
  CHECK(step(&s, 0.5f, 0.5f, false, false, kHand) == kXvisRoom);
  CHECK(near(f[0], 0) && near(f[1], 0) && near(f[2], 0) && near(f[3], 0) && near(f[4], 0) && near(f[5], -1));
  // The top left corner: a unit vector, 45 degrees left.
  step(&s, 0, 0, false, false, kHand);
  CHECK(near(f[3] / -f[5], -1) && near(f[4] / -f[5], 0.5625f));
  CHECK(near(f[3] * f[3] + f[4] * f[4] + f[5] * f[5], 1));
  // Without a ray the look stays where it was; before any look there is nothing to say.
  const struct XvisHand none[2] = {{0}};
  CHECK(xvis_step(&s, clock_s += 1 / 90.0, NULL, NULL, &kEyes, none, f) == kXvisRoom && near(f[3] / -f[5], -1));
  struct XvisInput fresh = {0};
  CHECK(xvis_step(&fresh, clock_s += 1 / 90.0, NULL, NULL, NULL, none, f) == -1);
  CHECK(xvis_end(&fresh, f) == -1);
}

static void test_pinch(void) {
  struct XvisInput s = {0};
  CHECK(step(&s, 0.3f, 0.4f, true, false, kHand) == (kXvisRoom | kXvisRight));
  // The hand is where it is in the room.
  CHECK(near(f[6], kHand.x) && near(f[7], kHand.y) && near(f[8], kHand.z));
  CHECK(near(f[12], 1) && near(f[19], 0));
  // The pinch closes: at what the eyes rested on a moment before, not at what they moved on to.
  const struct XvisRay now = at(0.8f, 0.8f), before = at(0.3f, 0.4f);
  const struct XvisHand hands[2] = {{false, false, {0, 0, 0}}, {true, true, kHand}};
  CHECK(xvis_step(&s, clock_s += 1 / 90.0, &now, &before, &kEyes, hands, f) == (kXvisRoom | kXvisRight | kXvisRightPinch));
  CHECK(looks(&s, 0.3f, 0.4f));
  // A drag: the look stays; the hand moves, and the head's own movement is no drag.
  const XrayV3 stepped = {0.5f, 0, 0};
  xvis_step(&s, clock_s += 1 / 90.0, &now, &now, &stepped, hands, f);
  CHECK(looks(&s, 0.3f, 0.4f) && near(f[6], kHand.x) && near(f[7], kHand.y));
  // It opens at the look it closed at; the frame after, the look is the eyes' again.
  CHECK(step(&s, 0.8f, 0.8f, true, false, kHand) == (kXvisRoom | kXvisRight) && looks(&s, 0.3f, 0.4f));
  CHECK(step(&s, 0.8f, 0.8f, true, false, kHand) == (kXvisRoom | kXvisRight) && looks(&s, 0.8f, 0.8f));
}

static void test_lost_hand(void) {
  struct XvisInput s = {0};
  CHECK(step(&s, 0.5f, 0.5f, true, true, kHand) == (kXvisRoom | kXvisRight | kXvisRightPinch));
  // Lost while it pinches: it holds for a moment, opens where it was, then is gone.
  CHECK(step(&s, 0.5f, 0.5f, false, false, kEyes) == (kXvisRoom | kXvisRight | kXvisRightPinch));
  clock_s += XVIS_LOST;
  CHECK(step(&s, 0.5f, 0.5f, false, false, kEyes) == (kXvisRoom | kXvisRight) && near(f[8], kHand.z));
  CHECK(step(&s, 0.5f, 0.5f, false, false, kEyes) == kXvisRoom);
}

// ---- drags: XVIS_REACH ----

static float apart(XrayV3 a, XrayV3 b) { return xray_length(xray_sub(a, b)); }
static XrayV3 sent(void) { return xray_v3(f[6], f[7], f[8]); }  // the right hand, as visionOS gets it

// A pinch that moves by `way` in `frames` frames and then rests for a second. Returns what was sent for it.
static XrayV3 drag(struct XvisInput* s, XrayV3* hand, XrayV3 way, int frames) {
  const XrayV3 from = sent();
  for (int i = 0; i < frames + 90; ++i) {
    if (i < frames) *hand = xray_add(*hand, xray_scale(way, 1.0f / frames));
    step(s, 0.5f, 0.5f, true, true, *hand);
  }
  return xray_sub(sent(), from);
}

static const XrayV3 kArm = {0, -0.3f, -0.4f};  // half a metre from the eyes

static void test_reach(void) {
  // By its angle: 20 cm at half a metre are 76 cm at 1.9 m, less what the first 1.5 cm go as they are.
  struct XvisInput s = {0};
  XrayV3 hand = kArm;
  step(&s, 0.5f, 0.5f, true, true, hand);
  CHECK(apart(sent(), hand) < 1e-4f && near(s.times[1], 3.8f));
  XrayV3 way = drag(&s, &hand, xray_v3(0.2f, 0, 0), 45);
  CHECK(way.x > 0.70f && way.x < 0.7601f && fabsf(way.y) < 1e-3f && fabsf(way.z) < 1e-3f);
  // The factor stays the pinch's own, however far away the hand is by now; and the way back is as long.
  hand = xray_add(hand, xray_v3(0, 0.2f, 0));
  drag(&s, &hand, xray_v3(0, 0, 0), 1);
  CHECK(near(s.times[1], 3.8f));
  way = drag(&s, &hand, xray_v3(-0.1f, 0, 0), 30);
  CHECK(fabsf(way.x + 0.38f) < 2e-3f);
  // It opens where it held, and is where the hand is after that.
  const XrayV3 held = sent();
  CHECK(step(&s, 0.5f, 0.5f, true, false, hand) == (kXvisRoom | kXvisRight) && apart(sent(), held) < 1e-4f);
  step(&s, 0.5f, 0.5f, true, false, hand);
  CHECK(apart(sent(), hand) < 1e-4f);
  // A tap that slips by a centimetre is sent as it is.
  struct XvisInput tap = {0};
  hand = kArm;
  step(&tap, 0.5f, 0.5f, true, true, hand);
  way = drag(&tap, &hand, xray_v3(0.01f, 0, 0), 5);
  CHECK(way.x < 0.0101f && way.x > 0.009f);
  // A hand close to the eyes or an arm away is taken to be no nearer and no further.
  CHECK(near(xvis_times(&kEyes, xray_v3(0, 0, -0.1f)), XVIS_CONTENT / XVIS_HAND_NEAR));
  CHECK(near(xvis_times(&kEyes, xray_v3(0, 0, -2)), XVIS_CONTENT / XVIS_HAND_FAR));
  CHECK(xvis_times(NULL, kArm) == 1);
}

// In no frame does what is held go much further than the factor times the hand's way.
static void test_no_jump(void) {
  struct XvisInput s = {0};
  const struct XvisRay g = at(0.5f, 0.5f);
  struct XvisHand hands[2] = {{true, false, {-0.2f, -0.3f, -0.4f}}, {true, true, kArm}};
  const float pace = 0.3f / 90;
  XrayV3 last = kArm;
  float most = 0;
  for (int i = 0; i < 270; ++i) {
    hands[0].pinching = i >= 60 && i < 120;            // the other hand joins, and leaves again
    hands[1].tracked = !(i >= 150 && i < 160);         // a tenth of a second not seen
    hands[1].pinching = hands[1].tracked;
    if (i) hands[1].at.x += i < 135 ? pace : -pace;
    const int flags = xvis_step(&s, clock_s += 1 / 90.0, &g, &g, &kEyes, hands, f);
    CHECK(flags & kXvisRightPinch);
    const float now = apart(sent(), last);
    if (now > most) most = now;
    if (i >= 150 && i <= 160) CHECK(now < 1e-6f);  // held while it is not seen, and as it is back
    if (i > 80 && i < 120) CHECK(now < 1.1f * pace);  // a zoom is as the hands are
    last = sent();
  }
  printf("  the longest step: %.2f times the hand's\n", most / pace);
  CHECK(most > 3 * pace && most < 3.8f * pace * 1.4f);  // more than 3.8: the filter catching up as a hand sets off
  // Back with open fingers: it opens where it held.
  hands[1].tracked = hands[1].pinching = false;
  xvis_step(&s, clock_s += 1 / 90.0, &g, &g, &kEyes, hands, f);
  hands[1].tracked = true;
  hands[1].at.x += 0.1f;
  CHECK(!(xvis_step(&s, clock_s += 1 / 90.0, &g, &g, &kEyes, hands, f) & kXvisRightPinch));
  CHECK(apart(sent(), last) < 1e-6f);
}

// A hand's tremor (8 to 12 Hz, 1 mm to each side) with the noise of its tracking, after a drag: what it
// holds stands still. And at a quick drag what is held is hardly late.
static void test_tremor(void) {
  struct XvisInput s = {0};
  XrayV3 hand = kArm;
  step(&s, 0.5f, 0.5f, true, true, hand);
  drag(&s, &hand, xray_v3(0.1f, 0, 0), 30);
  float low = 9, high = -9;
  unsigned noise = 1;
  for (int i = 0; i < 270; ++i) {
    const float t = i / 90.0f;
    noise = noise * 1103515245u + 12345u;
    const float shake = 0.0005f * (sinf(2 * (float)M_PI * 8 * t) + sinf(2 * (float)M_PI * 11.3f * t)) +
                        0.0005f * ((noise >> 16 & 0x7fff) / 16384.0f - 1);
    step(&s, 0.5f, 0.5f, true, true, xray_add(hand, xray_v3(shake, 0, 0)));
    if (i < 45) continue;
    low = f[6] < low ? f[6] : low, high = f[6] > high ? f[6] : high;
  }
  printf("  tremor of 2 mm (7.6 mm at the window): %.1f mm there\n", 1000 * (high - low));
  CHECK(high - low < 0.002f);  // 0.06 degrees at 1.9 m
  // How late: the way still to come at a steady pace, as a time.
  const float paces[] = {0.1f, 0.5f, 1.0f};
  for (int k = 0; k < 3; ++k) {
    struct XvisInput q = {0};
    hand = kArm;
    step(&q, 0.5f, 0.5f, true, true, hand);
    for (int i = 0; i < 45; ++i) {
      hand.x += paces[k] / 90;
      step(&q, 0.5f, 0.5f, true, true, hand);
    }
    const float late = (hand.x - q.seen[1].x) / paces[k];
    printf("  a drag at %.1f m/s: %.0f ms late\n", paces[k], 1000 * late);
    CHECK(late < (k ? 0.03f : 0.08f));
  }
}

// One pinch brings what it holds no nearer and no further than it may, and it comes back at once.
static void test_depth(void) {
  struct XvisInput s = {0};
  XrayV3 hand = kArm;
  step(&s, 0.5f, 0.5f, true, true, hand);
  XrayV3 way = drag(&s, &hand, xray_v3(0.05f, 0, 0.35f), 45);
  CHECK(near(way.z, XVIS_PULL) && way.x > 0.1f);  // sideways goes on
  way = drag(&s, &hand, xray_v3(0, 0, -0.1f), 45);
  CHECK(fabsf(way.z + 0.38f) < 3e-3f);
  way = drag(&s, &hand, xray_v3(0, 0, -0.8f), 45);
  CHECK(near(f[8] - kArm.z, -XVIS_PUSH));
  // Along the look, not along the room's axis: 45 degrees to the left.
  struct XvisInput left = {0};
  hand = kArm;
  step(&left, 0, 0.5f, true, true, hand);
  for (int i = 0; i < 180; ++i) {
    if (i < 45) hand = xray_add(hand, xray_v3(0.4f / 45, 0, 0.4f / 45));
    step(&left, 0, 0.5f, true, true, hand);
  }
  CHECK(fabsf(apart(sent(), kArm) - XVIS_PULL) < 2e-3f);
}

static void test_both_hands(void) {
  struct XvisInput s = {0};
  const struct XvisRay g = at(0.5f, 0.5f), later = at(0.9f, 0.5f);
  struct XvisHand hands[2] = {{true, true, {-0.15f, -0.3f, -0.35f}}, {true, false, kHand}};
  CHECK(xvis_step(&s, clock_s += 1 / 90.0, &g, &g, &kEyes, hands, f) == (kXvisRoom | kXvisLeft | kXvisLeftPinch | kXvisRight));
  CHECK(near(f[13], -0.15f) && near(f[6], 0.15f) && near(f[19], 1));
  // The second hand joins (a zoom): the look stays until both have opened.
  hands[1].pinching = true;
  CHECK(xvis_step(&s, clock_s += 1 / 90.0, &later, &later, &kEyes, hands, f) == (kXvisRoom | 15) && looks(&s, 0.5f, 0.5f));
  hands[0].pinching = false;
  CHECK(xvis_step(&s, clock_s += 1 / 90.0, &later, &later, &kEyes, hands, f) == (kXvisRoom | 7) && looks(&s, 0.5f, 0.5f));
}

static void test_cut_off(void) {
  struct XvisInput s = {0};
  step(&s, 0.5f, 0.5f, true, true, kHand);
  // A recentre: ended once, with no hand.
  CHECK(xvis_end(&s, f) == (kXvisRoom | kXvisEnded) && xvis_end(&s, f) == -1);
  // The fingers are still closed: no new pinch until they have opened.
  CHECK(step(&s, 0.6f, 0.5f, true, true, kHand) == (kXvisRoom | kXvisRight) && looks(&s, 0.6f, 0.5f));
  CHECK(step(&s, 0.6f, 0.5f, true, false, kHand) == (kXvisRoom | kXvisRight));
  CHECK(step(&s, 0.6f, 0.5f, true, true, kHand) == (kXvisRoom | kXvisRight | kXvisRightPinch));
  // The same for a pinch before the eyes were ever found.
  struct XvisInput blind = {0};
  const struct XvisHand closed[2] = {{false, false, {0, 0, 0}}, {true, true, kHand}};
  CHECK(xvis_step(&blind, clock_s += 1 / 90.0, NULL, NULL, &kEyes, closed, f) == -1);
  CHECK(step(&blind, 0.5f, 0.5f, true, true, kHand) == (kXvisRoom | kXvisRight));
}

int main(void) {
  test_gaze();
  test_pinch();
  test_lost_hand();
  test_both_hands();
  test_cut_off();
  test_reach();
  test_no_jump();
  test_tremor();
  test_depth();
  if (failures) {
    fprintf(stderr, "vision_test: %d failed\n", failures);
    return 1;
  }
  printf("vision_test: ok\n");
  return 0;
}
