// SPDX-License-Identifier: GPL-3.0-or-later

// Whether visionOS hangs, so that the app ends it and starts it again (xr_full.h, VisionHang.java). Plain functions with
// no OpenXR or Android in them: app/xr/tests/hang_test.c checks them on a computer.
//
// THE RULE: it is looked at all the time its Home View is up, and only the seconds count in which somebody wears the
// headset with Pision in front. It hangs if in 10 of them no picture came at all, or in 30 none that was drawn for another
// pose of the head than the one before it (its compositor hands over what it has, and backboardd does not draw). A picture
// that stands still says nothing while the head does too, so there the head must have moved. No picture at all says enough by
// itself where the runtime says "worn" (XR_EXT_user_presence); where it does not say so, only a head that moves tells of
// a wearer, and is asked for there too. Seconds not worn, or with PICO's menu in front, do not count, and do not begin the
// count anew either: only a sign of life does.
//
// Pision in front, the time over, and something of that missing: `held` says once what it is, until the next sign of life.
//
// Nor do the seconds count in which the GPU's driver makes pipelines, as gpu-host says (kernel/display_link.h, 'IXMK'):
// with an empty cache one takes up to 23 s, and there were 13 of 7 to 8 s one after another (docs/vision/starting.md).
// The first start and the first use of an app or an environment have such, long after the Home View is up. A driver that
// is stuck in one says so for a minute only (gpu/host/vulkan_making.h).
//
// The 10 s: in the logs kept until 2026-12-26 a visionOS that was well left no gap of more than 3 s once it was up, and
// had a picture 1.3 s after a return at the latest. In the minute after a start, and after gpu-host was lost, it has 30 s:
// it makes its graphics anew then, and took 17 s for that.
#pragma once
#include "xr_room.h"

#define XHANG_DARK 10.0      // seconds without a picture
#define XHANG_STANDS 30.0    // seconds without a sign of life
#define XHANG_ANEW 60.0      // so long after a start both are the longer
#define XHANG_MAKING 2.5     // so long the word of pipelines being made holds: it comes once a second
#define XHANG_TURN 0.0524f   // radians, 3 degrees: the head has moved
#define XHANG_MOVE 0.05f     // metres

enum { kXhangNot = 0, kXhangNoPicture = 1, kXhangOldPictures = 2 };
enum { kXheldNot = 0, kXheldNobody = 1, kXheldNoPose = 2, kXheldStill = 3 };  // why it is not started again: nobody wears the
                                                                            // headset, its pose is not known, it has not moved

struct Xhang {
  double last;    // the last step
  double anew;    // when visionOS last began with its graphics
  double dark;    // seconds since the last picture, the wearer's only
  double silent;  // and since the last sign of life
  double dark_all, silent_all;  // the same with the seconds of nobody and of no pose
  bool placed, moved;
  XroomPose from;  // the head as the silence began
  int held;        // kXheld..., in the one step that finds it
  int held_how;    // and which hang it would be (kXhang...)
  bool held_said;  // since the last sign of life
};

struct XhangInput {
  double now;     // seconds
  bool ready;     // visionOS has its Home View up: a start takes the time it takes
  bool front;     // Pision is in front (the display is on then)
  bool worn;      // nothing says that nobody wears the headset
  bool told;      // the runtime itself says that somebody does
  bool known;     // the head's pose is
  bool making;    // the driver is making pipelines
  bool picture;   // one came since the last step
  bool lives;     // and with a sign of life
  XroomPose head;
};

static inline void xhang_quiet(struct Xhang* h) {
  h->dark = h->silent = h->dark_all = h->silent_all = 0;
  h->placed = h->moved = false;
}

// visionOS starts, or has lost gpu-host.
static inline void xhang_anew(struct Xhang* h, double now) {
  h->anew = now;
  h->held_said = false;
  xhang_quiet(h);
}

// Each XR frame. After a verdict other than kXhangNot the time begins anew: should nothing be done about it, it comes again.
static inline int xhang_step(struct Xhang* h, const struct XhangInput* in) {
  double dt = in->now - h->last;
  dt = dt < 0 ? 0 : dt < 0.1 ? dt : 0.1;  // the first step after a pause is as long as that was
  h->last = in->now;
  h->held = kXheldNot;
  if (!in->ready) {
    xhang_anew(h, in->now);
    return kXhangNot;
  }
  if (in->lives) {
    h->held_said = false;
    xhang_quiet(h);
    return kXhangNot;
  }
  if (in->picture) h->dark = h->dark_all = 0;
  if (!in->front || in->making) return kXhangNot;
  const double patience = in->now - h->anew < XHANG_ANEW ? XHANG_STANDS : XHANG_DARK;
  const bool wearer = in->worn && in->known;
  h->dark_all += dt;
  h->silent_all += dt;
  if (wearer) {
    if (!h->placed) h->placed = true, h->from = in->head;
    if (xroom_angle(h->from.turn, in->head.turn) > XHANG_TURN || xray_length(xray_sub(h->from.at, in->head.at)) > XHANG_MOVE)
      h->moved = true;
    h->dark += dt;
    h->silent += dt;
    const int how = h->dark >= patience ? kXhangNoPicture : h->silent >= XHANG_STANDS ? kXhangOldPictures : kXhangNot;
    if (how != kXhangNot && (h->moved || (how == kXhangNoPicture && in->told))) {
      xhang_quiet(h);
      return how;
    }
    if (how == kXhangNot) return kXhangNot;  // its time is not over
  }
  const int would = h->dark_all >= patience ? kXhangNoPicture : h->silent_all >= XHANG_STANDS ? kXhangOldPictures : kXhangNot;
  if (would == kXhangNot || h->held_said) return kXhangNot;
  h->held_said = true;
  h->held_how = would;
  h->held = !in->worn ? kXheldNobody : !in->known ? kXheldNoPose : kXheldStill;
  return kXhangNot;
}
