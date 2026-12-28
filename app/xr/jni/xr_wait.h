// SPDX-License-Identifier: GPL-3.0-or-later

// Until when an XR frame can still take a picture of visionOS's, and how long the pictures stay. Plain functions with no
// OpenXR or Android in them: app/xr/tests/wait_test.c checks them on a computer.
//
// xr_host.c takes the newest picture as its frame begins. One whose image the runtime has not given back by then, or that
// comes meanwhile, is taken by a second look before the layers are put together, which may wait for the image as long as
// xrEndFrame is not missed for it. How much time there is, is measured: the period, less the longest that the rest of the
// frame took lately, less a margin. A frame that has no picture to take waits for none.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define XWAIT_MARGIN 1500000LL  // ns, left free before the next frame's beginning
enum { kXwaitWork = 32 };       // in XR frames

struct Xwait {
  int64_t began, period;     // the XR frame that runs
  int64_t work[kXwaitWork];  // what the last frames still had to do after the second look: take the picture, and all up to xrEndFrame
  int works;
};

// An XR frame begins (xrWaitFrame has returned).
static inline void xwait_begin(struct Xwait* w, int64_t now, int64_t period) { w->began = now, w->period = period; }

// The latest moment at which this frame can still take a picture and be in time.
static inline int64_t xwait_latest(const struct Xwait* w) {
  int64_t most = 0;
  for (int i = 0; i < kXwaitWork; ++i)
    if (w->work[i] > most) most = w->work[i];
  const int64_t left = w->period - XWAIT_MARGIN - most;
  return w->began + (left > 0 ? left : 0);
}

// What this frame had to do after its second look.
static inline void xwait_worked(struct Xwait* w, int64_t ns) { w->work[w->works++ % kXwaitWork] = ns; }

// ---- the rhythm ----

// How many XR frames each picture stayed. Pictures that come evenly stay for one frame of 90 where visionOS draws 90 a
// second, for two at its half rate, 45, and for 1, 2, 1, 2 at 60: that is as even as this display can be. From how far apart two came follows how long the first can stay, a frame more or
// less; one that stays for longer or shorter was held up here or by the runtime, not by visionOS.
enum { kXstayMost = 5 };
struct Xstays {
  int64_t arrived, shown;  // the picture on show: when it came, and the display time of its first XR frame
  int stayed[kXstayMost];  // for 1, 2, 3, 4, more
  int odd;                 // stayed for longer or shorter than when they came explains
};

// Another picture is shown for the first time, at display time `shown`.
static inline void xstays_shown(struct Xstays* s, int64_t arrived, int64_t shown, int64_t period) {
  const int64_t gap = arrived - s->arrived, on = shown - s->shown, slack = 1000000;  // xrWaitFrame is not exact either
  const bool first = !s->arrived;
  s->arrived = arrived, s->shown = shown;
  if (first || period <= 0 || on <= 0 || gap < 0 || gap > 500000000) return;
  const int64_t frames = (on + period / 2) / period;
  ++s->stayed[frames < 1 ? 0 : frames > kXstayMost ? kXstayMost - 1 : frames - 1];
  const int64_t least = gap > slack ? (gap - slack) / period : 0, most = (gap + slack + period - 1) / period;
  s->odd += frames < least || frames > most;
}
