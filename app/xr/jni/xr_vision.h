// SPDX-License-Identifier: GPL-3.0-or-later

// visionOS's input on the OpenXR host (xr_host.c): the gaze and the hands as the panel link takes them ('IXNI',
// kernel/hostlink.h). visionOS knows where the head is, so they go to it as they are: a ray and two points in the room.
// The wearer's own reach it through arkitd (xr_record.h); what counts here is a controller's ray and a test's tap.
// Plain functions with no OpenXR or Android in them, as xr_ray.h's, so that app/xr/tests/vision_test.c checks them on a
// computer.
#pragma once
#include <string.h>

#include "xr_ray.h"

// How far a drag goes: 0, content goes the metres the hand goes; 1, by the hand's angle; more, faster.
#define XVIS_REACH 1.0f
// How far away (metres) a drag takes what it moves to be: visionOS opens an app's window at 2 m, and its
// bar is 1.9 m from the head (docs/vision/tracking.md, "Controllers and tests").
#define XVIS_CONTENT 1.9f
// A pinch that moves no further than this is a tap: the hand goes to visionOS as it is.
#define XVIS_STILL 0.015f
// And one that lasts no longer (seconds). Both are visionOS's own bounds for the tap of a hand it does not trust yet.
#define XVIS_SHORT 0.5
// The hand's distance from the head, for the above: nearer or further than this is no arm's length.
#define XVIS_HAND_NEAR 0.35f
#define XVIS_HAND_FAR 0.8f
// A drag nearer or further (along the look) ends here, in metres for one pinch: an app's window comes no
// nearer than an arm's length from where visionOS opens it, and goes no further than twice as far away.
#define XVIS_PULL 1.0f
#define XVIS_PUSH 2.0f
// A hand that is not seen for a moment (seconds) while it pinches still holds.
#define XVIS_LOST 0.2
// The filter on a hand that pinches, where its way is multiplied, as its tremor is then too: Hz, Hz for
// each metre a second, Hz. Held still it moves next to nothing; at half a metre a second it is 20 ms late.
#define XVIS_HAND_MIN_CUTOFF 1.0f
#define XVIS_HAND_BETA 14.0f
#define XVIS_HAND_D_CUTOFF 3.0f

// ---- The gaze and the hands ----

// 'IXNI' flags, and its floats: gaze origin[3], direction[3], then the right and the left hand's
// position[3], orientation[4]. Room: in the axes of the host's own room, those of the head poses it sends ('IXHP').
// Wearers: the eyes and fingers that the tracking records have too ('IXTR'), not a controller's ray.
enum { kXvisRight = 1, kXvisRightPinch = 2, kXvisLeft = 4, kXvisLeftPinch = 8, kXvisEnded = 16,
       kXvisRoom = 64, kXvisWearers = 128 };
enum { kXvisFloats = 20 };

// A hand this frame: whether it is tracked, whether it pinches, and where the pinch is (LOCAL).
struct XvisHand {
  bool tracked, pinching;
  XrayV3 at;
};

struct XvisInput {
  bool sent;            // visionOS holds a state of ours: it has to be ended
  bool gazed;           // from, along are known
  XrayV3 from, along;   // the gaze sent
  bool pinching[2];     // as sent; hand 0 is the left one, as in xr_host.c
  bool blocked[2];      // a pinch that was cut off: nothing until the fingers open
  XrayV3 at[2];         // where the hand was sent last
  XrayV3 seen[2];       // where the hand is, without its tremor
  XrayV3 closed[2];     // where it was as it pinched
  float times[2];       // what its way is multiplied by, from then on
  bool drags[2];        // it has gone further than a tap does
  bool gone[2];         // it pinches and is not seen
  double since[2];      // from when on
  struct XrayOneEuro still[2];
};

static inline bool xvis_pinching(const struct XvisInput* s) { return s->pinching[0] || s->pinching[1]; }

// Cuts off the pinches there are: they count again once the fingers have opened. For when someone
// else has the say (a controller's trigger) or the room has jumped (a recentre).
static inline void xvis_block(struct XvisInput* s) {
  s->pinching[0] = s->pinching[1] = false;
  s->blocked[0] = s->blocked[1] = true;
}

// What the way of a hand that pinches is multiplied by. visionOS moves a window by the metres the hand
// goes, however far away the window is: 20 cm are 6 degrees there. The headset's own hand tracking would
// scale the way about the wearer before visionOS sees it; that service is not here, so it is done here.
static inline float xvis_times(const XrayV3* head, XrayV3 hand) {
  if (!head) return 1;
  const float far = xray_length(xray_sub(hand, *head));
  const float d = far < XVIS_HAND_NEAR ? XVIS_HAND_NEAR : far > XVIS_HAND_FAR ? XVIS_HAND_FAR : far;
  const float times = XVIS_REACH * XVIS_CONTENT / d;
  return times < 1 ? 1 : times;
}

// `to`, but no nearer and no further along `away` (a unit vector) from `from` than one drag may go.
static inline XrayV3 xvis_reachable(XrayV3 from, XrayV3 to, XrayV3 away) {
  const XrayV3 way = xray_sub(to, from);
  const float deep = way.x * away.x + way.y * away.y + way.z * away.z;
  const float over = deep > XVIS_PUSH ? deep - XVIS_PUSH : deep < -XVIS_PULL ? deep + XVIS_PULL : 0;
  return xray_sub(to, xray_scale(away, over));
}

// This frame's hands, at time t (seconds): which of them pinch, and which are there. head: where it is;
// null, not known. away: where the look goes that a pinch holds.
//
// The factor is set as the pinch closes, and the way is multiplied step by step: nothing jumps when that
// begins or ends, or when a hand is seen again. With both hands pinching (a zoom) the way is as it is:
// what counts then is how far they are apart. All content has the one factor: whether visionOS moves or
// scrolls it is not known here. One for scrolling would go into `times` too.
static inline void xvis_hands(struct XvisInput* s, double t, const XrayV3* head, XrayV3 away,
                              const struct XvisHand hands[2], bool pinching[2], bool tracked[2]) {
  bool back[2] = {false, false};
  for (int h = 0; h < 2; ++h) {
    const struct XvisHand* hand = &hands[h];
    if (!hand->tracked || !hand->pinching) s->blocked[h] = false;
    pinching[h] = hand->tracked && hand->pinching && !s->blocked[h];
    // One lost for longer while it pinched opens where it was, before it goes: visionOS sees the pinch end.
    tracked[h] = hand->tracked || s->pinching[h];
    if (hand->tracked || !s->pinching[h]) {
      back[h] = s->gone[h];
      s->gone[h] = false;
    } else {
      if (!s->gone[h]) s->since[h] = t;
      s->gone[h] = true;
      pinching[h] = t - s->since[h] < XVIS_LOST;
    }
  }
  const bool zoom = pinching[0] && pinching[1];
  for (int h = 0; h < 2; ++h) {
    if (!hands[h].tracked) continue;
    const XrayV3 at = hands[h].at;
    const bool holds = pinching[h] && s->pinching[h];
    if (!holds || back[h])
      xray_one_euro_init(&s->still[h], XVIS_HAND_MIN_CUTOFF, XVIS_HAND_BETA, XVIS_HAND_D_CUTOFF);
    const XrayV3 seen = xray_one_euro_point(&s->still[h], at, t);
    if (holds && !back[h]) {
      const float times = s->drags[h] && !zoom ? s->times[h] : 1;
      s->at[h] = xray_add(s->at[h], xray_scale(xray_sub(seen, s->seen[h]), times));
      s->at[h] = xvis_reachable(s->closed[h], s->at[h], away);
      if (xray_length(xray_sub(s->at[h], s->closed[h])) > XVIS_STILL) s->drags[h] = true;
    } else if (!s->pinching[h]) {
      s->at[h] = s->closed[h] = at;
      s->times[h] = xvis_times(head, at);
      s->drags[h] = false;
    }  // else it opens now, or is back: where it held, so that what it holds stays there
    s->seen[h] = seen;
  }
}

// The gaze's past.
enum { kXvisRays = 32 };
struct XvisRay {
  double t;
  XrayV3 from, along;
};
struct XvisRays {
  struct XvisRay sample[kXvisRays];
  int count, next;
};

static inline void xvis_ray_push(struct XvisRays* r, double t, XrayV3 from, XrayV3 along) {
  r->sample[r->next] = (struct XvisRay){t, from, along};
  r->next = (r->next + 1) % kXvisRays;
  if (r->count < kXvisRays) ++r->count;
}

// The ray at time t: the newest one not after it, else the oldest there is. Null: none at all.
static inline const struct XvisRay* xvis_ray_at(const struct XvisRays* r, double t) {
  const struct XvisRay* best = NULL;
  for (int i = 0; i < r->count; ++i) {
    best = &r->sample[(r->next - 1 - i + 2 * kXvisRays) % kXvisRays];
    if (best->t <= t) break;
  }
  return best;
}

static inline int xvis_record(const struct XvisInput* s, const bool tracked[2], float* f) {
  int flags = kXvisRoom;
  memset(f, 0, kXvisFloats * sizeof *f);
  f[0] = s->from.x, f[1] = s->from.y, f[2] = s->from.z;
  f[3] = s->along.x, f[4] = s->along.y, f[5] = s->along.z;
  for (int h = 0; h < 2; ++h) {
    if (!tracked[h]) continue;
    flags |= h ? kXvisRight : kXvisLeft;
    if (s->pinching[h]) flags |= h ? kXvisRightPinch : kXvisLeftPinch;
    float* p = f + (h ? 6 : 13);
    p[0] = s->at[h].x, p[1] = s->at[h].y, p[2] = s->at[h].z;
    p[6] = 1;  // no turn: which way visionOS wants a hand's axes is not known, and a pinch needs none
  }
  return flags;
}

// One frame, at time t (seconds). `now` is the gaze, `before` the gaze a moment ago (XRAY_PINCH_LOOKBACK), which a pinch
// that closes now is matched with; null: there is none. Returns the record's flags, its floats in f, or -1: nothing to say
// yet. The gaze stays where it was as a pinch closed until it opens, so the eyes are free during a drag. The hands are
// where they are in the room, but for a drag's longer way (xvis_hands), so a head that turns drags nothing. head: where it
// is; null, not known.
static inline int xvis_step(struct XvisInput* s, double t, const struct XvisRay* now,
                                 const struct XvisRay* before, const XrayV3* head, const struct XvisHand hands[2], float* f) {
  const bool held = xvis_pinching(s);
  bool pinching[2], tracked[2];
  xvis_hands(s, t, head, xray_normalize(s->along), hands, pinching, tracked);
  if (!held) {
    const struct XvisRay* gaze = (pinching[0] || pinching[1]) && before ? before : now;
    if (gaze) {
      s->from = gaze->from, s->along = gaze->along;
      s->gazed = true;
    }
  }
  s->pinching[0] = pinching[0], s->pinching[1] = pinching[1];
  if (!s->gazed) {  // a pinch at nothing is none, also once the eyes are found
    xvis_block(s);
    return -1;
  }
  s->sent = true;
  return xvis_record(s, tracked, f);
}

// The session has nothing more to say for now (focus lost, a recentre, the end): the flags and
// floats of the last record, or -1 where visionOS holds nothing of ours.
static inline int xvis_end(struct XvisInput* s, float* f) {
  const bool none[2] = {false, false};
  xvis_block(s);
  if (!s->sent) return -1;
  s->sent = false;
  return xvis_record(s, none, f) | kXvisEnded;
}

// The eyes or a hand are on one of the host's own buttons (xr_buttons.h): visionOS gets nothing. Its
// state ends, and a pinch that is closed now will not be its own later either.
static inline int xvis_pause(struct XvisInput* s, const struct XvisHand hands[2], float* f) {
  const int flags = xvis_end(s, f);
  for (int h = 0; h < 2; ++h) s->blocked[h] = hands[h].tracked && hands[h].pinching;
  return flags;
}
