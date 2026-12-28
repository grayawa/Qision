// SPDX-License-Identifier: GPL-3.0-or-later

// The OpenXR host's pointing (xr_host.c), as plain functions with no OpenXR or Android in them,
// so that app/xr/tests/ray_test.c checks them on a computer: a ray against a quad, the gaze
// smoothed, when a hand pinches, and whether someone wears the headset.
#pragma once
#include <math.h>
#include <stdbool.h>

typedef struct {
  float x, y, z;
} XrayV3;

typedef struct {
  float x, y, z, w;
} XrayQuat;

static inline XrayV3 xray_v3(float x, float y, float z) { return (XrayV3){x, y, z}; }
static inline XrayV3 xray_sub(XrayV3 a, XrayV3 b) { return xray_v3(a.x - b.x, a.y - b.y, a.z - b.z); }
static inline XrayV3 xray_add(XrayV3 a, XrayV3 b) { return xray_v3(a.x + b.x, a.y + b.y, a.z + b.z); }
static inline XrayV3 xray_scale(XrayV3 a, float s) { return xray_v3(a.x * s, a.y * s, a.z * s); }

// q * v * q^-1 for a unit quaternion.
static inline XrayV3 xray_rotate(XrayQuat q, XrayV3 v) {
  const XrayV3 u = xray_v3(q.x, q.y, q.z);
  const float s = q.w;
  const XrayV3 c1 = xray_v3(u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x);
  const XrayV3 c2 = xray_v3(u.y * c1.z - u.z * c1.y, u.z * c1.x - u.x * c1.z, u.x * c1.y - u.y * c1.x);
  return xray_add(v, xray_add(xray_scale(c1, 2 * s), xray_scale(c2, 2)));
}

static inline XrayQuat xray_conj(XrayQuat q) { return (XrayQuat){-q.x, -q.y, -q.z, q.w}; }

// A ray (origin, unit direction) against a quad of width x height metres centred at `centre`,
// facing +z of `facing` (as an OpenXR quad layer). False where the ray runs parallel to it,
// away from it or from behind it. Else the quad's coordinates of the hit, u right and v down
// from the top left corner (0..1 on it, beyond that off it), and the hit in the
// quad's own frame (z = 0).
static inline bool xray_hit(XrayV3 centre, XrayQuat facing, float width, float height, XrayV3 origin, XrayV3 dir,
                            float* u, float* v, XrayV3* local) {
  const XrayQuat inv = xray_conj(facing);
  const XrayV3 o = xray_rotate(inv, xray_sub(origin, centre));
  const XrayV3 d = xray_rotate(inv, dir);
  if (o.z <= 0 || d.z >= -1e-4f) return false;
  const float t = -o.z / d.z;
  const XrayV3 p = xray_add(o, xray_scale(d, t));
  *u = p.x / width + 0.5f;
  *v = 0.5f - p.y / height;
  if (local) *local = xray_v3(p.x, p.y, 0);
  return true;
}

// A controller's trigger is pulled above PRESS_ON and let go again below PRESS_OFF.
#define XRAY_PRESS_ON 0.55f
#define XRAY_PRESS_OFF 0.35f

// ---- gaze and pinch ----

// A One Euro filter (Casiez, Roussel and Vogel, CHI 2012) on a unit direction: a still gaze
// barely moves the cursor, and a saccade is followed within a frame or two, with no dwell.
// Cutoffs in Hz; beta scales the cutoff with the direction's speed in radians a second.
struct XrayOneEuro {
  bool primed;
  XrayV3 x, dx;
  double t;
  float min_cutoff, beta, d_cutoff;
};

#define XRAY_GAZE_MIN_CUTOFF 1.0f
#define XRAY_GAZE_BETA 4.0f
#define XRAY_GAZE_D_CUTOFF 1.0f

static inline void xray_one_euro_init(struct XrayOneEuro* f, float min_cutoff, float beta, float d_cutoff) {
  *f = (struct XrayOneEuro){false, {0, 0, 0}, {0, 0, 0}, 0, min_cutoff, beta, d_cutoff};
}

static inline float xray_alpha(float cutoff, float dt) {
  const float tau = 1.0f / (2.0f * (float)M_PI * cutoff);
  return 1.0f / (1.0f + tau / dt);
}

static inline float xray_length(XrayV3 v) { return sqrtf(v.x * v.x + v.y * v.y + v.z * v.z); }

static inline XrayV3 xray_normalize(XrayV3 v) {
  const float n = xray_length(v);
  return n > 0 ? xray_scale(v, 1 / n) : v;
}

static inline XrayV3 xray_lerp(XrayV3 a, XrayV3 b, float t) { return xray_add(a, xray_scale(xray_sub(b, a), t)); }

// The filtered point for sample `at` at time `t` (seconds); the speed is in units of it a second.
static inline XrayV3 xray_one_euro_point(struct XrayOneEuro* f, XrayV3 at, double t) {
  const float dt = (float)(t - f->t);
  if (!f->primed || dt <= 0 || dt > 0.5f) {  // first sample, or a gap: start again here
    f->primed = true;
    f->x = at;
    f->dx = xray_v3(0, 0, 0);
    f->t = t;
    return at;
  }
  const XrayV3 dx = xray_scale(xray_sub(at, f->x), 1 / dt);
  f->dx = xray_lerp(f->dx, dx, xray_alpha(f->d_cutoff, dt));
  const float cutoff = f->min_cutoff + f->beta * xray_length(f->dx);
  f->x = xray_lerp(f->x, at, xray_alpha(cutoff, dt));
  f->t = t;
  return f->x;
}

// The filtered direction for sample `dir` (unit).
static inline XrayV3 xray_one_euro(struct XrayOneEuro* f, XrayV3 dir, double t) {
  return f->x = xray_normalize(xray_one_euro_point(f, dir, t));
}

// A pinch is matched with the gaze a moment before it, since the eyes often move on as the fingers close.
#define XRAY_PINCH_LOOKBACK 0.06  // seconds

// A pinch by a strength 0..1 (XR_EXT_hand_interaction's pinch_ext/value), with hysteresis.
#define XRAY_PINCH_ON 0.9f
#define XRAY_PINCH_OFF 0.5f

static inline int xray_pinch_value(bool* down, float value) {
  const bool was = *down;
  *down = was ? value > XRAY_PINCH_OFF : value > XRAY_PINCH_ON;
  return *down == was ? 0 : *down ? 1 : -1;
}

// A thumb-index pinch from the distance between the two fingertips (metres). It closes at a fixed one, and opens once
// they have parted from where they were closest: who taps a few times in a row, or lets the hand rest, does not spread
// the fingers, and with a wide opening distance the taps become one long pinch.
//
// Tips that are near each other are no pinch yet: those of a resting hand can be. The runtime knows more of the hand,
// and its strength has to be 0 for a relaxed one (OpenXR, "Pinch action"). So where it says "relaxed" for a while the
// pinch is over, and one that it never took for a pinch was none: called off, and no tap. While it says "touching" the
// tips may be further apart, so that a drag holds. It counts only once it has said "touching" of either hand, for a
// runtime whose strength never gets there would allow no pinch at all.
#define XRAY_PINCH_CLOSE 0.015f
#define XRAY_PINCH_PART 0.010f  // from the closest
#define XRAY_PINCH_OPEN 0.020f  // but at least so far apart
#define XRAY_PINCH_WIDE 0.030f  // open, whatever the runtime says
#define XRAY_PINCH_RELAXED 0.1  // seconds: its strength is of now and the tips are of a moment ahead, so it comes late

struct XrayPinch {
  bool down;
  bool meant;     // since the pinch closed, the strength was above "relaxed"
  bool spent;     // it ended with the tips still together: they have to part, or the runtime to say "touching"
  bool called_off;  // the last one was none
  float closest;
  double relaxed;  // since when the strength is at "relaxed" (or the pinch closed); below 0: it is not
  // The runtime's own pinch while this one is closed, for the log.
  bool theirs;
  int times;
  double at, seconds;
};

// At `t` seconds; strength: below 0 where the runtime does not say; says: whether it has said "touching" before, of
// either hand. Returns +1 as it closes, -1 as it opens, else 0.
static inline int xray_pinch_tips(struct XrayPinch* p, bool* says, double t, float distance, float strength) {
  const bool touching = strength > XRAY_PINCH_ON;
  if (touching) *says = true;
  const bool relaxed = *says && strength >= 0 && strength < XRAY_PINCH_OFF;
  const bool closes = !p->down;
  if (closes) {
    if (p->spent && (distance > XRAY_PINCH_OPEN || touching)) p->spent = false;
    if (p->spent || !(distance < XRAY_PINCH_CLOSE)) return 0;
    p->down = true, p->meant = p->called_off = p->theirs = false;
    p->closest = distance, p->relaxed = -1, p->times = 0, p->at = t, p->seconds = 0;
  }
  if (p->theirs && t > p->at) p->seconds += t - p->at;
  p->at = t;
  if (xray_pinch_value(&p->theirs, strength) > 0) ++p->times;
  if (strength >= XRAY_PINCH_OFF) p->meant = true;
  if (!relaxed) p->relaxed = -1;
  else if (p->relaxed < 0) p->relaxed = t;
  if (closes) return 1;
  p->closest = fminf(p->closest, distance);
  const float open = touching ? XRAY_PINCH_WIDE : fmaxf(p->closest + XRAY_PINCH_PART, XRAY_PINCH_OPEN);
  const bool apart = distance > open, over = relaxed && t - p->relaxed > XRAY_PINCH_RELAXED;
  if (!apart && !over) return 0;
  p->down = false;
  p->spent = !apart;
  p->called_off = !apart && !p->meant;
  return -1;
}

// Whether someone wears the headset, so that one that lies on a table takes no input: from the eyes the
// tracking sees, and from the runtime where it says (XR_EXT_user_presence). The eyes come first, for a gaze
// needs a wearer whatever the runtime says. A headset whose eyes were never seen has no eye tracking for
// this app, and the head points for it. Its "not worn" counts only once it has said "worn".
#define XRAY_NO_EYES 0.5       // seconds: a blink, and most gaps of the tracking, are shorter
#define XRAY_NO_EYES_HELD 1.5  // while a pinch holds something, which needs the hand alone

enum { kXrayWorn = 0, kXrayNoEyes = 1, kXrayNobody = 2 };
struct XrayWearer {
  bool eyes;       // seen before
  double eyes_at;  // and when last
  bool worn, off;  // what the runtime said last
};

static inline void xray_wearer_told(struct XrayWearer* w, bool worn) {
  w->off = !worn && (w->worn || w->off);
  w->worn = worn;
}

static inline int xray_wearer(struct XrayWearer* w, double now, bool eye, bool held) {
  if (eye) {
    w->eyes = true, w->eyes_at = now;
    return kXrayWorn;
  }
  if (w->off) return kXrayNobody;
  return w->eyes && now - w->eyes_at > (held ? XRAY_NO_EYES_HELD : XRAY_NO_EYES) ? kXrayNoEyes : kXrayWorn;
}

// Whether the head points: for good without eye tracking, and for the host's own buttons where the eyes
// are lost and the runtime still says "worn", so that such a wearer can leave.
static inline bool xray_head_points(const struct XrayWearer* w, int who) {
  return who == kXrayWorn ? !w->eyes : who == kXrayNoEyes && w->worn;
}
