// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: the pictures paced slowly while the app says so (kernel/display_link.h, 'IXSW';
// docs/vision/gpu.md, "A slow pace without the focus").
//
// The app's word is a period, the least time from one picture to the next, and for how long the
// word holds. A present that comes sooner after the one before it waits, at its very beginning,
// where a present for an app without a surface waits too: the guest's swap waits with it, so the
// guest draws at that pace and the GPU has none of its work in between. The picture then goes
// on as any other and is shown.
//
// A word ends by a word of period 0, by its own time, and with the app's link. A present that
// waits is woken for each of them, and goes on at once where the pace is the full one again: so
// the first picture after the slow pace is at most a period old, and the next one is drawn at
// the guest's own pace.
//
// Plain C with no clock and no lock of its own, for its test (tests/host/displayslowtest.c).
#pragma once
#include <stdbool.h>
#include <stdint.h>

// No word asks for less than one picture a second, and none holds for longer than ten seconds
// without being said again: a host that is told nothing more is never left slow.
#define DISPLAY_SLOW_MOST_PERIOD_NS 1000000000LL
#define DISPLAY_SLOW_MOST_FOR_NS 10000000000LL

struct DisplaySlow {
  int64_t period_ns;  // the least time from one picture to the next (0: the full pace)
  int64_t until_ns;   // the word holds until then
  int64_t passed_ns;  // when the last present went on
};

static inline bool display_slow_on(const struct DisplaySlow* s, int64_t now_ns) {
  return s->period_ns > 0 && now_ns < s->until_ns;
}

// The app's word. Whether the pace is another than before it: for the log's one line a change.
static inline bool display_slow_told(struct DisplaySlow* s, uint32_t period_ms, uint32_t for_ms, int64_t now_ns) {
  const bool was = display_slow_on(s, now_ns);
  const int64_t before = was ? s->period_ns : 0;
  int64_t period = (int64_t)period_ms * 1000000, lasts = (int64_t)for_ms * 1000000;
  if (period > DISPLAY_SLOW_MOST_PERIOD_NS) period = DISPLAY_SLOW_MOST_PERIOD_NS;
  if (lasts > DISPLAY_SLOW_MOST_FOR_NS) lasts = DISPLAY_SLOW_MOST_FOR_NS;
  s->period_ns = lasts > 0 ? period : 0;
  s->until_ns = s->period_ns ? now_ns + lasts : 0;
  return s->period_ns != before;
}

// The app is gone, or another one has connected. Whether the pace was a slow one.
static inline bool display_slow_gone(struct DisplaySlow* s, int64_t now_ns) {
  const bool was = display_slow_on(s, now_ns);
  s->period_ns = s->until_ns = 0;
  return was;
}

// Until when a present that comes now waits (0: it goes on). Asked again after each word and
// each wait: the wait ends early with the word.
static inline int64_t display_slow_until(const struct DisplaySlow* s, int64_t now_ns) {
  if (!display_slow_on(s, now_ns)) return 0;
  const int64_t next = s->passed_ns + s->period_ns;
  if (next <= now_ns) return 0;
  return next < s->until_ns ? next : s->until_ns;
}

// A present goes on.
static inline void display_slow_passed(struct DisplaySlow* s, int64_t now_ns) { s->passed_ns = now_ns; }
