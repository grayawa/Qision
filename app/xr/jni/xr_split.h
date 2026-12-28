// SPDX-License-Identifier: GPL-3.0-or-later

// Where an XR frame's time goes, from the moment xrWaitFrame returns until xrEndFrame has returned: the two calls into
// the runtime, the waits for a place for visionOS's picture, taking the picture, the tracking calls, and the rest. A
// frame that needs more than a period for this makes the next one late, and the wearer sees the old picture once more.
// Times and counts only, over the pacing line's five seconds: nothing of what was tracked. Plain functions with no
// OpenXR or Android in them: app/xr/tests/split_test.c checks them on a computer.
#pragma once

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
  kXsplitBegin,    // xrBeginFrame
  kXsplitSlot,     // waiting for the GPU to finish an earlier picture, whose slot the new one needs
  kXsplitImage,    // waiting for the runtime's swapchain image to be free
  kXsplitTake,     // taking the picture: the copy's commands and their submit, less the waits above
  kXsplitTrack,    // the tracking calls: the views, the head, the hands, the gaze, the actions
  kXsplitEnd,      // xrEndFrame
  kXsplitParts
};
enum { kXsplitFrames = 512 };  // five seconds at 90 a second, and some

struct Xsplit {
  int64_t began;               // when this frame's xrWaitFrame returned; 0: no frame is open
  int64_t part[kXsplitParts];  // this frame's
  // Since the last line. "Slow" is a frame that took more than a period.
  int frames, slow;
  int64_t whole[kXsplitFrames];  // each frame's time, the newest ones
  int64_t all, slow_all;         // their sum
  int64_t sum[kXsplitParts], slow_sum[kXsplitParts], most[kXsplitParts];
};

static inline void xsplit_begin(struct Xsplit* s, int64_t now) {
  s->began = now;
  memset(s->part, 0, sizeof s->part);
}

// `ns` of the open frame went to `part`. Outside a frame it counts for nothing.
static inline void xsplit_add(struct Xsplit* s, int part, int64_t ns) {
  if (s->began && ns > 0) s->part[part] += ns;
}

// What the open frame has waited so far for a place and for an image.
static inline int64_t xsplit_waited(const struct Xsplit* s) {
  return s->part[kXsplitSlot] + s->part[kXsplitImage];
}

// xrEndFrame has returned. A frame that never gets here (the session went) is not counted.
static inline void xsplit_end(struct Xsplit* s, int64_t now, int64_t period) {
  if (!s->began) return;
  const int64_t whole = now > s->began ? now - s->began : 0;
  const int slow = period > 0 && whole > period;
  s->whole[s->frames++ % kXsplitFrames] = whole;
  s->all += whole;
  s->slow += slow;
  if (slow) s->slow_all += whole;
  for (int i = 0; i < kXsplitParts; ++i) {
    s->sum[i] += s->part[i];
    if (slow) s->slow_sum[i] += s->part[i];
    if (s->part[i] > s->most[i]) s->most[i] = s->part[i];
  }
  s->began = 0;
}

static inline int xsplit_order(const void* a, const void* b) {
  const int64_t x = *(const int64_t*)a, y = *(const int64_t*)b;
  return (x > y) - (x < y);
}

// The line for the frames since the last one, which are then forgotten; an open frame stays open. Returns the line's
// length, 0 where there was no frame. Each part is the average of all frames, and in brackets of the slow ones.
static inline int xsplit_line(struct Xsplit* s, char* line, size_t size) {
  static const char* const name[kXsplitParts] = {"xrBeginFrame", "waiting for a copy to finish", "for the panel's image",
                                                 "taking the picture", "tracking", "xrEndFrame"};
  int n = 0;
  if (s->frames) {
    static int64_t sorted[kXsplitFrames];
    const int kept = s->frames < kXsplitFrames ? s->frames : kXsplitFrames;
    memcpy(sorted, s->whole, (size_t)kept * sizeof sorted[0]);
    qsort(sorted, (size_t)kept, sizeof sorted[0], xsplit_order);
    const double all = (double)s->frames * 1e6, slow = s->slow ? (double)s->slow * 1e6 : 1;
    n = snprintf(line, size, "the XR frame, from xrWaitFrame to xrEndFrame: p50 %.2f ms, p95 %.2f ms, max %.2f ms, %d of %d over a period; "
                             "of a frame (and of one over a period):",
                 sorted[kept / 2] / 1e6, sorted[(kept * 19) / 20 < kept ? (kept * 19) / 20 : kept - 1] / 1e6, sorted[kept - 1] / 1e6,
                 s->slow, s->frames);
    int64_t rest = s->all, slow_rest = s->slow_all;
    for (int i = 0; i < kXsplitParts && n > 0 && (size_t)n < size; ++i) {
      n += snprintf(line + n, size - (size_t)n, " %s %.2f ms (%.2f ms),", name[i], s->sum[i] / all, s->slow_sum[i] / slow);
      rest -= s->sum[i];
      slow_rest -= s->slow_sum[i];
    }
    if (n > 0 && (size_t)n < size)
      n += snprintf(line + n, size - (size_t)n, " the rest %.2f ms (%.2f ms); the longest wait for a copy %.2f ms, for the image "
                                                "%.2f ms, tracking %.2f ms, xrEndFrame %.2f ms",
                    (rest > 0 ? rest : 0) / all, (slow_rest > 0 ? slow_rest : 0) / slow, s->most[kXsplitSlot] / 1e6,
                    s->most[kXsplitImage] / 1e6, s->most[kXsplitTrack] / 1e6, s->most[kXsplitEnd] / 1e6);
    if (n < 0 || (size_t)n >= size) n = size ? (int)size - 1 : 0;
  }
  const int64_t began = s->began;
  int64_t part[kXsplitParts];
  memcpy(part, s->part, sizeof part);
  memset(s, 0, sizeof *s);
  s->began = began;
  memcpy(s->part, part, sizeof part);
  return n;
}
