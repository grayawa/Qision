// SPDX-License-Identifier: GPL-3.0-or-later

// The OpenXR host's own controls (xr_host.c), for a gaze and a pinch or a controller's ray. While visionOS shows, two
// buttons low before the wearer (xr_scene.h): Home, which recentres when it is held (xr_recentre.h), and Immersion, which is
// held and moved, not pressed (xr_crown.h). While
// it does not, as it starts or does not answer, one below the words: Leave, which acts only when it is held. Nothing of visionOS's is needed for it, so
// whoever sees only black gets out, also without knowing the headset's own way. The controller's menu button is Home, too.
// Plain functions with no OpenXR or Android in them, as xr_ray.h's, so that app/xr/tests/buttons_test.c checks them on a
// computer.
#pragma once
#include <math.h>
#include <stdbool.h>

enum { kXbtnNone = -1, kXbtnHome = 0, kXbtnImmersion = 1, kXbtnLeave = 2, kXbtnCount = 3 };

// Which of them there are: none, those of a visionOS that shows, or the one below the words.
enum { kXbtnOffersNone = 0, kXbtnOffersVision = 1, kXbtnOffersLeave = 2 };
static inline bool xbtn_offered(int offers, int button) {
  return button == kXbtnLeave ? offers == kXbtnOffersLeave : offers == kXbtnOffersVision;
}

// Their place in the board's plane (metres): side by side about its middle. Four degrees tall
// from two metres away, since a gaze is only good to a degree or two.
#define XBTN_WIDTH 0.50f
#define XBTN_HEIGHT 0.20f
#define XBTN_GAP 0.08f     // between two of them
#define XBTN_BELOW 0.08f   // under the board's edge
#define XBTN_MARGIN 0.04f  // around a button, still counts as on it

// The middle of a button, from the board's middle (x right, y up), for a board this tall: Home on the left, Immersion on
// the right; Leave, which is there without them, between their places.
static inline void xbtn_place(int button, float height, float* x, float* y) {
  *x = button == kXbtnLeave ? 0 : (button == kXbtnHome ? -0.5f : 0.5f) * (XBTN_WIDTH + XBTN_GAP);
  *y = -height / 2 - XBTN_BELOW - XBTN_HEIGHT / 2;
}

// The offered button at a point of the board's plane (u, v as xray_hit's: past 1 below the board).
static inline int xbtn_at(int offers, float u, float v, float width, float height) {
  const float px = (u - 0.5f) * width, py = (0.5f - v) * height;
  for (int b = 0; b < kXbtnCount; ++b) {
    if (!xbtn_offered(offers, b)) continue;
    float x, y;
    xbtn_place(b, height, &x, &y);
    if (fabsf(px - x) <= XBTN_WIDTH / 2 + XBTN_MARGIN && fabsf(py - y) <= XBTN_HEIGHT / 2 + XBTN_MARGIN) return b;
  }
  return kXbtnNone;
}

// What can press: each hand's pinch, at the gaze, and each controller's trigger, at its ray.
struct XbtnFrame {
  int look;         // the button the eyes are on
  int look_before;  // and a moment ago, which a pinch that closes now is matched with
  bool pinch[2];    // of a hand that is tracked
  bool lost[2];     // the hand is not tracked
  bool trigger[2];
  int aim[2];       // the button a controller's ray is on
  bool free;        // nothing is held on the screen: no pinch of visionOS's, no finger
};

enum { kXbtnPointers = 4 };

struct XbtnState {
  bool down[kXbtnPointers];
  int pointer, button;  // what holds which button down (kXbtnNone: nothing)
  bool lit[kXbtnCount];
  bool takes;           // the gaze and the hands are the buttons' now, not visionOS's
};

static inline void xbtn_init(struct XbtnState* s) {
  *s = (struct XbtnState){.pointer = kXbtnNone, .button = kXbtnNone};
}

// One frame. Returns the button that acts now, or kXbtnNone. A button acts as the pinch or the
// trigger lets go, where that began on it and is still on it, but Leave, which is held. A hand that is lost lets go of
// nothing: its press is called off.
static inline int xbtn_step(struct XbtnState* s, const struct XbtnFrame* f) {
  int acts = kXbtnNone;
  bool elsewhere = false;  // a pinch closes now that was meant for the screen
  for (int p = 0; p < kXbtnPointers; ++p) {
    const bool hand = p < 2;
    const int i = p & 1;
    const bool down = hand ? f->pinch[i] && !f->lost[i] : f->trigger[i], was = s->down[p];
    s->down[p] = down;
    if (down && !was) {
      const int on = hand ? f->look_before : f->aim[i];
      if (on == kXbtnNone) {
        elsewhere |= hand;
      } else if (f->free && s->pointer < 0) {
        s->pointer = p;
        s->button = on;
      }
    } else if (!down && s->pointer == p) {
      const bool on = hand ? !f->lost[i] && (f->look == s->button || f->look_before == s->button)
                           : f->aim[i] == s->button;
      if (on && s->button != kXbtnLeave) acts = s->button;  // Leave is held (xbtn_leave)
      s->pointer = s->button = kXbtnNone;
    }
  }
  const bool held = s->pointer >= 0;
  s->takes = held || acts != kXbtnNone || (f->free && f->look != kXbtnNone && !elsewhere);
  for (int b = 0; b < kXbtnCount; ++b) {
    const bool at = f->look == b || f->aim[0] == b || f->aim[1] == b;
    s->lit[b] = at && (held ? s->button == b : f->free);
  }
  return acts;
}

// Calls a press off (a recentre, focus lost). What is still closed has to open first.
static inline void xbtn_cancel(struct XbtnState* s) {
  s->pointer = s->button = kXbtnNone;
  s->takes = false;
  for (int b = 0; b < kXbtnCount; ++b) s->lit[b] = false;
}

// ---- Home, held ----

#define XBTN_HOLD 0.6  // seconds; visionOS takes 0.5 for its crown

struct XbtnHold {
  bool on;
  double since;
};

// After xbtn_step. True once, as Home has been held for so long. That press is over then: its end is no Home.
static inline bool xbtn_hold(struct XbtnHold* h, struct XbtnState* s, double now) {
  const bool on = s->pointer >= 0 && s->button == kXbtnHome;
  if (on && !h->on) h->since = now;
  h->on = on;
  if (!on || now - h->since < XBTN_HOLD) return false;
  const bool takes = s->takes;
  xbtn_cancel(s);
  s->takes = takes;  // this frame is still the button's
  return true;
}

// ---- Leave, held ----
//
// It stands right before the wearer while visionOS starts, where a short pinch is easily one that was meant for something
// else: the first person who installed Pision from nothing left it three times that way, and took it for a crash.

#define XBTN_LEAVE_DEAF 2.0  // seconds after it came: a pinch that begins sooner was not meant for it
#define XBTN_LEAVE_HOLD 1.5
#define XBTN_LEAVE_OFF 0.3   // the gaze may be off it for so long: a blink, a glance
#define XBTN_LEAVE_SAYS 4.0  // after a press that was too short it says how
#define XBTN_LEAVE_GAP 1.0   // no frame for so long (the display slept): it comes anew

struct XbtnLeave {
  bool offered, on;
  double offered_at, last;      // when it came, and the last frame
  double since, seen_at;        // the press, and when it was last looked at
  double says_until;
  float filled;                 // how much of the hold is done, 0 to 1
  bool says;                    // it says that it wants to be held
};

// Before xbtn_step. Whether a press may begin on it now.
static inline bool xbtn_leave_hears(struct XbtnLeave* l, bool offered, double now) {
  if (!offered) {
    *l = (struct XbtnLeave){0};
    return false;
  }
  if (!l->offered || now - l->last > XBTN_LEAVE_GAP) *l = (struct XbtnLeave){.offered = true, .offered_at = now};
  l->last = now;
  return now - l->offered_at >= XBTN_LEAVE_DEAF;
}

// After xbtn_step. True once, as it has been held for long enough: the wearer leaves.
static inline bool xbtn_leave(struct XbtnLeave* l, struct XbtnState* s, const struct XbtnFrame* f, double now) {
  bool on = s->pointer >= 0 && s->button == kXbtnLeave, acts = false;
  if (on) {
    const bool at = s->pointer < 2 ? f->look == kXbtnLeave || f->look_before == kXbtnLeave : f->aim[s->pointer & 1] == kXbtnLeave;
    if (!l->on) l->since = now;
    if (!l->on || at) l->seen_at = now;
    acts = now - l->since >= XBTN_LEAVE_HOLD;
    if (acts || now - l->seen_at > XBTN_LEAVE_OFF) {
      xbtn_cancel(s);
      on = false;
    }
  }
  if (acts) l->on = false;  // done, and not too short
  if (l->on && !on) l->says_until = now + XBTN_LEAVE_SAYS;
  l->on = on;
  l->filled = on ? (float)((now - l->since) / XBTN_LEAVE_HOLD) : 0;
  l->says = !on && now < l->says_until;
  return acts;
}

// ---- the controller's menu button: Home ----

struct XmenuState {
  bool down, spent;  // spent: this press was called off
};

// Whether the button acts now: as it is let go.
static inline bool xmenu_step(struct XmenuState* s, bool down) {
  const bool was = s->down;
  s->down = down;
  if (down && !was) s->spent = false;
  return was && !down && !s->spent;
}

static inline void xmenu_cancel(struct XmenuState* s) { s->spent = true; }
