// SPDX-License-Identifier: GPL-3.0-or-later

// The recentre in the full VR mode (xr_host.c), by PICO's own or by the board's Home View, held (xr_buttons.h): visionOS
// does its own. Holding the Digital Crown makes it bring its windows to the front of the wearer, wherever they were opened;
// here that is the Home key held down. The head's pose goes on as it was: only visionOS moves something.
//
// Who holds the board's Home View looks at the floor, and that is not where anything should go. visionOS levels the
// head's direction for some of its places, by a rule that differs for a head far down. So the key waits until the head
// is up again, and the button says so.
//
// A short press of the same key opens or closes the Home View, so a hold must never become one.
// visionOS measures the hold itself, by a timer that starts as it hears of the key. So the time
// counts only while its pictures come, the key goes down only then, and it is let go early by nobody,
// not even by the end of the session. Plain functions: app/xr/tests/scene_test.c checks them.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define XRECENTRE_HOLD 1.2  // seconds; visionOS takes 0.5 for a hold (read in its code)
// Between a press of Home and a hold, or two holds: no double press.
#define XRECENTRE_APART 1.0
#define XRECENTRE_UP (-15 * 0.01745329f)  // the head is up: past where the board has gone (XBOARD_KEEP)
#define XRECENTRE_UP_FOR 0.2              // and stays there for so long (seconds)
#define XRECENTRE_FORGET 10.0             // a wearer who goes on looking down has thought better of it

struct Xrecentre {
  bool wanted;    // the wearer has recentred, and visionOS has not been told
  int64_t jumps;  // the time it happens (XrTime)
  bool held;      // the key is down
  double lived;   // for how long, while visionOS lived
  bool asked;     // the wearer held the board's Home View and still looks down
  double asked_at, down_at;  // since when, and when they last did
  double key_at;  // when the key last did anything
  double last;
};

static inline void xrecentre_init(struct Xrecentre* r, double now) {
  *r = (struct Xrecentre){.key_at = now - XRECENTRE_APART, .last = now};
}

static inline void xrecentre_told(struct Xrecentre* r, int64_t jumps) {
  r->wanted = true;
  r->jumps = jumps;
}

static inline void xrecentre_ask(struct Xrecentre* r, double now) {
  r->asked = true;
  r->asked_at = r->down_at = now;
}

// Each frame: how far up the head looks (radians; what is not known is down). True as an asked one is on its way.
static inline bool xrecentre_look(struct Xrecentre* r, double now, bool tracked, float up) {
  if (!r->asked) return false;
  if (!tracked || !(up > XRECENTRE_UP)) r->down_at = now;
  if (now - r->asked_at >= XRECENTRE_FORGET) r->asked = false;
  if (!r->asked || now - r->down_at < XRECENTRE_UP_FOR) return false;
  r->asked = false;
  xrecentre_told(r, 0);
  return true;
}

// Whether Home may be pressed now for itself. It counts as pressed if so, and is what the wearer wants instead of a
// recentre that waits for their head.
static inline bool xrecentre_home(struct Xrecentre* r, double now) {
  if (r->held) return false;
  r->asked = false;
  r->key_at = now;
  return true;
}

enum { kXrecentreNone = 0, kXrecentreDown = 1, kXrecentreUp = 2 };

// What to do with the key in this frame. lives: visionOS's picture shows or could, and it hears us. A key that
// could not be pressed is taken back with xrecentre_missed.
static inline int xrecentre_step(struct Xrecentre* r, double now, int64_t frame, bool lives) {
  const double dt = now - r->last;
  r->last = now;
  if (r->held) {
    if (lives && dt > 0) r->lived += dt;
    if (r->lived < XRECENTRE_HOLD) return kXrecentreNone;
    r->held = false;
    r->key_at = now;
    return kXrecentreUp;
  }
  if (!r->wanted || frame < r->jumps || !lives || now - r->key_at < XRECENTRE_APART) return kXrecentreNone;
  r->wanted = false;
  r->held = true;
  r->lived = 0;
  return kXrecentreDown;
}

static inline void xrecentre_missed(struct Xrecentre* r) {
  r->held = false;
  r->wanted = true;
}

// visionOS has still to move its windows, or is at it. It does so half a second into the hold, and is done as the key is
// let go (measured on the PICO: the first picture after that has the Home View in its place).
static inline bool xrecentre_moves(const struct Xrecentre* r) { return r->wanted || r->held; }

// The session ends: how long the key has to stay down still (seconds; negative: it is not down). It
// is let go after that.
static inline double xrecentre_end(struct Xrecentre* r) {
  r->wanted = r->asked = false;
  if (!r->held) return -1;
  r->held = false;
  return XRECENTRE_HOLD - r->lived;
}
