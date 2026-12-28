// SPDX-License-Identifier: GPL-3.0-or-later

// When visionOS is paced slowly, and how slowly: while the session is without the focus (docs/vision/gpu.md,
// "A slow pace without the focus"). Plain functions with no OpenXR or Android in them: app/xr/tests/slow_test.c checks
// them on a computer.
//
// PICO's menu, its system's windows and its alerts take the focus and leave the session visible, and so do a page of
// our own ("Pision Apps") and the file picker it opens. Someone else draws then, on the GPU that visionOS draws on, and
// the GPU's hangs with a recorded minute before them all came within 2.1 s of such a change of the front. So gpu-host
// lets one picture of visionOS's through in a period that the app says (kernel/display_link.h, 'IXSW'), and the guest
// draws no faster than that. It makes the two meet more rarely. It removes no cause.
//
// THE RULE: slow from the loss of the focus until the focus is back, and not a frame longer. How slow:
// - XSLOW_PERIOD_MS, two pictures a second, for XSLOW_SPELL_NS after the front changed: the focus went, or the
//   session came to another state without it. Whoever has the front then.
// - XSLOW_OURS_MS, ten a second, for XSLOW_SPELL_NS after a page of our own said that the front changed: it opened
//   another page or the file picker, came back from it, or closed (kXfront*). A head can follow ten pictures a
//   second badly and two not at all; nothing known says that our own page is safer than PICO's menu, so this is a
//   judgment for the wearer who looks around while they choose a file. Never within the spell above.
// - XSLOW_HALF_MS, about 30 pictures a second, for the rest of the time without the focus: a head can turn with that.
//   That is every third refresh of PICO's 90, and every second tick of visionOS's 60.
// - XSLOW_PERIOD_MS for as long as the session is not shown at all, or has stopped: nobody sees a picture.
// Several signs of one change are one spell, and a change within a spell makes that spell longer, not another one.
//
// And as before:
// - Never before a session has had the focus: one that waits for it at the start, or never gets it, keeps its pace.
// - A session that stops without the focus (the headset was taken off, or the wearer left through PICO's menu, which is
//   when PICO's home begins to draw) stays slow for XSLOW_AFTER_STOP_NS more, and has its pace again then: nobody is
//   shown a picture, and a visionOS that nobody wears is not to crawl. A session that begins again in that time stays
//   slow until it has the focus.
// - The word holds at gpu-host for XSLOW_FOR_MS and is said again every XSLOW_AGAIN_NS, so a host that nobody tells
//   any more (this process ended, the thread hangs) has its pace again within a second.
//
// Pacing only: visionOS is told nothing by it, no app of its goes to the background, and the head's poses go on.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define XSLOW_PERIOD_MS 500                 // gpu-host's own for an app without a surface (kHiddenPresentWaitMs)
#define XSLOW_OURS_MS 100                   // in a spell that a page of our own began
#define XSLOW_HALF_MS 33                    // between the spells
#define XSLOW_SPELL_NS 2500000000LL         // a spell: so long after the front changed
#define XSLOW_FOR_MS 1000                   // a word holds for so long
#define XSLOW_AGAIN_NS 250000000LL          // and is said again so often
#define XSLOW_AFTER_STOP_NS 5000000000LL    // slow for so long after a session stopped without the focus

// What a page of our own said last of the front (VisionFront.java, the same numbers). A change of it is a change of
// the front that the session's states do not tell.
enum {
  kXfrontNone,    // none of ours is known to be in front: none was opened, or one is behind something that is not ours
  kXfrontPage,    // our page
  kXfrontChild,   // what our page opened: the file picker, another page of ours
  kXfrontClosed,  // our page closed itself
};

enum { kXslowNothing, kXslowTell, kXslowEnd };  // what gpu-host is to be told
// What changed, for the log's one line: the focus went; the pace is another while it is away; the focus is back; the
// time after a stop is over.
enum { kXslowSame, kXslowLost, kXslowPace, kXslowBack, kXslowOver };
// Which part of the rule gives the pace.
enum { kXpaceFull, kXpaceFront, kXpaceOurs, kXpaceBetween, kXpaceUnseen, kXpaceStopped };

struct XslowLook {
  bool running;  // the session runs, between its begin and its end
  bool visible;  // it is shown: with the focus, or behind what has it
  bool focused;
  int state;     // its state as the runtime numbers it, only compared: another one without the focus is a change of the front
  int front;     // kXfront*
};

struct Xslow {
  bool had_focus;      // the session has had the focus since it began, or since the time after a stop was over
  bool slow;
  int state, front;    // as at the last look
  int period_ms;       // as gpu-host was told last
  int64_t lost_ns;     // when the focus went
  int64_t front_ns;    // when the front changed last, by the session's states
  int64_t ours_ns;     // and by a page of our own (0: not since the focus went)
  int64_t stopped_ns;  // when the session stopped without it (0: it runs)
  int64_t told_ns;     // when gpu-host was told last
};

struct XslowStep {
  int tell;        // kXslowTell: period_ms for XSLOW_FOR_MS; kXslowEnd: the full pace
  int change;      // for the log's one line
  int pace;        // kXpace*: why this period
  int period_ms;   // the pace now (0: the full one)
  double without;  // seconds since the focus went
};

// At each change of the session's state, and at each turn of the host's loop.
static inline struct XslowStep xslow_step(struct Xslow* s, const struct XslowLook* in, int64_t now) {
  const bool state_changed = in->state != s->state, front_changed = in->front != s->front;
  s->state = in->state, s->front = in->front;
  if (in->focused) {
    s->had_focus = true;
    s->stopped_ns = 0;
    if (!s->slow) return (struct XslowStep){kXslowNothing, kXslowSame, kXpaceFull, 0, 0};
    s->slow = false, s->period_ms = 0;
    return (struct XslowStep){kXslowEnd, kXslowBack, kXpaceFull, 0, (now - s->lost_ns) / 1e9};
  }
  int change = kXslowSame;
  if (!s->slow) {
    if (!in->running) s->had_focus = false;  // the next session begins without it
    if (!s->had_focus) return (struct XslowStep){kXslowNothing, kXslowSame, kXpaceFull, 0, 0};
    s->slow = true;
    s->lost_ns = s->front_ns = now;
    s->ours_ns = s->stopped_ns = 0;
    change = kXslowLost;
  } else {
    if (in->running) {
      s->stopped_ns = 0;
    } else {
      if (!s->stopped_ns) s->stopped_ns = now;
      if (now - s->stopped_ns >= XSLOW_AFTER_STOP_NS) {
        s->slow = s->had_focus = false, s->period_ms = 0;
        return (struct XslowStep){kXslowEnd, kXslowOver, kXpaceFull, 0, (now - s->lost_ns) / 1e9};
      }
    }
    // A page of ours that is behind something we do not know is a change like the session's own.
    if (state_changed || (front_changed && in->front == kXfrontNone)) s->front_ns = now;
    else if (front_changed) s->ours_ns = now;
  }
  const int pace = !in->running                                    ? kXpaceStopped
                   : !in->visible                                  ? kXpaceUnseen
                   : now - s->front_ns < XSLOW_SPELL_NS            ? kXpaceFront
                   : s->ours_ns && now - s->ours_ns < XSLOW_SPELL_NS ? kXpaceOurs
                                                                   : kXpaceBetween;
  const int period = pace == kXpaceOurs ? XSLOW_OURS_MS : pace == kXpaceBetween ? XSLOW_HALF_MS : XSLOW_PERIOD_MS;
  if (change == kXslowSame && period != s->period_ms) change = kXslowPace;
  if (change == kXslowSame && now - s->told_ns < XSLOW_AGAIN_NS)
    return (struct XslowStep){kXslowNothing, kXslowSame, pace, period, (now - s->lost_ns) / 1e9};
  s->period_ms = period;
  s->told_ns = now;
  return (struct XslowStep){kXslowTell, change, pace, period, (now - s->lost_ns) / 1e9};
}

// The host's loop ends, and nobody says the word again: for how many milliseconds it is to hold from now, at
// XSLOW_PERIOD_MS (0: nothing is to be said). What is left of the time after a stop, or all of it where the session
// still ran.
static inline uint32_t xslow_leave(struct Xslow* s, int64_t now) {
  if (!s->slow) return 0;
  const int64_t left = s->stopped_ns ? XSLOW_AFTER_STOP_NS - (now - s->stopped_ns) : XSLOW_AFTER_STOP_NS;
  *s = (struct Xslow){0};
  return left > 0 ? (uint32_t)(left / 1000000) : 0;
}
