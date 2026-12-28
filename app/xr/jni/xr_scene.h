// SPDX-License-Identifier: GPL-3.0-or-later

// What the wearer sees in the full VR mode, and when (xr_host.c). Plain functions with no OpenXR or
// Android in them: app/xr/tests/scene_test.c checks them on a computer.
//
// THE RULE: visionOS's picture is seen only while it is alive. A wearer whose head moves in a
// picture that does not is unwell within seconds, and cannot see the room they stand in. So half a
// second after the last frame, or the last pose of the head, the picture is gone: the room shows, or
// black where the runtime has no passthrough, with the host's own words in front. Nothing here waits for visionOS.
//
// One case apart: while the host itself paces visionOS slowly (xr_slow.h: the session is without the focus, PICO's
// menu or an alert is in front), a picture comes every half second and says nothing by being late. The picture on show
// then stays, where it stands in the room: the runtime shows it for the pose it was drawn for, so it is a thing in the
// room and never goes with the head. Its half second begins as the slow pace ends.
//
// A wearer who has switched the room off sees black in its place, from the session's first frame on: nobody who
// records what they see shows their room by it. The room is for their safety then, in one case: where their head is
// is not known. However far they walk, black stays black: the boundary is PICO's to draw (docs/vision/full-vr.md).
#pragma once
#include "xr_room.h"

#define XSCENE_ALIVE 0.5     // seconds after the last frame or pose: the picture is gone by then
#define XSCENE_FADE_OUT 0.1  // of these, the last ones: it fades
#define XSCENE_FADE_IN 0.25
#define XSCENE_SETTLES 3.0   // a session's first picture waits this long at most for visionOS's recentre
#define XSCENE_WORDS 1.5     // gone for this long: the words say so (a short halt needs none)

// A frame drawn for a head this far from where the head is was drawn for no head of now: the poses do
// not get through, or visionOS hangs on an old one. A fast turn is 300 degrees a second and a frame
// 0.1 s old at the worst.
#define XSCENE_FAR_TURN 0.8f  // radians, 46 degrees
#define XSCENE_FAR 0.5f       // metres

enum { kXsceneWordsNone = -1, kXsceneStarting = 0, kXsceneSilent = 1, kXsceneLost = 2, kXsceneAgain = 3,
       kXsceneWords = 4 };  // kXsceneAgain: the start after a hang, in place of kXsceneStarting (xr_full.h)

struct XsceneInput {
  double now;       // seconds
  bool ready;       // visionOS has its Home View up (HomeReady.java)
  bool alive;       // a frame came that was drawn for where the head is
  bool cut;         // the picture changes its place at once (from head-locked to the room, a jump): fade in anew
  bool tracked;     // the runtime knows the head's pose
  bool wants_room;  // the wearer's switch: the room behind visionOS
  bool settling;    // visionOS is about to move its windows to the front of the wearer (xr_recentre.h)
  bool paced;       // the host paces visionOS slowly, and the picture on show stands in the room: it stays
};

struct Xscene {
  bool began;                // the first picture has been shown
  double frame_at, pose_at;  // the last ones
  double known_at;           // the last pose, or the session's beginning: the first pose comes some frames after that
  double gone_at;            // when the picture went (or the session began)
  double last;
  float opacity;  // of visionOS's picture
  bool fresh;     // none has been shown since the session began
  bool waits;     // there is one, held back until visionOS has moved its windows
  double waited;  // for so long
  bool room;      // the room shows behind it or in its place, where the runtime can
  int words;      // what the board says
};

static inline void xscene_init(struct Xscene* s, double now) {
  *s = (struct Xscene){.frame_at = -1e9, .pose_at = -1e9, .known_at = now, .gone_at = now, .last = now, .fresh = true};
  s->words = kXsceneStarting;
}

// The session begins, for the first time or again after the display was off. PICO recentres as the display comes on, and
// visionOS then moves its Home View, which the wearer would see jump. So this session's first picture waits for that.
static inline void xscene_anew(struct Xscene* s, double now) {
  s->opacity = 0;  // what showed before the display went off
  s->fresh = true;
  s->waited = 0;
  s->gone_at = s->known_at = now;
}

// Whether a frame drawn for one head is of now, for a head that is there.
static inline bool xscene_near(XroomPose drawn, XroomPose head) {
  return xroom_angle(drawn.turn, head.turn) <= XSCENE_FAR_TURN && xray_length(xray_sub(drawn.at, head.at)) <= XSCENE_FAR;
}

static inline void xscene_step(struct Xscene* s, const struct XsceneInput* in) {
  double dt = in->now - s->last;
  if (dt < 0) dt = 0;
  s->last = in->now;
  if (in->cut) s->frame_at = -1e9;  // the picture on show is not of the new place, unless one came now
  // A paced picture is as good as new for as long as the pace is ours. Not one that was gone already, for a
  // cause of its own, and not across a change of its place.
  if (in->alive || (in->paced && s->opacity > 0 && !in->cut)) s->frame_at = in->now;
  if (in->tracked) s->pose_at = s->known_at = in->now;
  const double frame_age = in->now - s->frame_at, pose_age = in->now - s->pose_at;
  const double age = frame_age > pose_age ? frame_age : pose_age;
  if (!in->ready) s->began = false;  // it starts, for the first time or again
  if (in->cut) s->opacity = 0;
  s->waits = false;
  if (!in->ready || age >= XSCENE_ALIVE) {
    s->opacity = 0;
  } else if (age >= XSCENE_ALIVE - XSCENE_FADE_OUT) {
    const float left = (float)((XSCENE_ALIVE - age) / XSCENE_FADE_OUT);
    if (s->opacity > left) s->opacity = left;
  } else if (in->settling && s->fresh && s->waited < XSCENE_SETTLES) {
    s->waits = true;
    s->waited += dt < 0.1 ? dt : 0.1;  // the first step after a pause is as long as that was
  } else {
    s->opacity += (float)(dt / XSCENE_FADE_IN);
    if (s->opacity > 1) s->opacity = 1;
  }
  if (s->opacity > 0) {
    s->began = true;
    s->fresh = false;
    s->gone_at = in->now;
  }
  // Without the wearer's wish the room is there only while nobody knows where their head is.
  s->room = in->wants_room || in->now - s->known_at >= XSCENE_ALIVE;
  if (s->opacity > 0 || s->waits) s->words = kXsceneWordsNone;
  else if (!s->began) s->words = pose_age >= XSCENE_WORDS && s->pose_at > 0 ? kXsceneLost : kXsceneStarting;
  else if (in->now - s->gone_at < XSCENE_WORDS) s->words = kXsceneWordsNone;
  else s->words = pose_age >= XSCENE_ALIVE ? kXsceneLost : kXsceneSilent;
}

// ---- the board: the host's words, or its buttons ----
//
// While visionOS shows, Home and Immersion lie low, below its own keyboard (whose keys are 42 to 52 degrees
// down), and are drawn only for a head that looks down. While it does not, the words stand ahead, with Leave below them.
// It keeps its place in the room, so that it can be looked at and pinched. The words stand where the wearer looked as
// they came, as a window of visionOS's would, and come along only once they have been out of view for a while; the
// buttons do as soon as the head no longer looks down. PICO's recentre brings either (xboard_anew).

#define XBOARD_DISTANCE 1.0f
// Its plane is said for two metres away, 1.08 x 0.5 m, as xr_buttons.h is. From one, half of it.
#define XBOARD_SCALE 0.5f
#define XBOARD_WIDTH 1.08f
#define XBOARD_HEIGHT 0.5f
#define XBOARD_LOW (-65 * 0.01745329f)    // where the buttons are while visionOS shows
#define XBOARD_AHEAD (-14 * 0.01745329f)  // and where Leave is while it does not: the words are 12 degrees higher
#define XBOARD_LOOK_DOWN (-35 * 0.01745329f)  // the head looks down: they show
#define XBOARD_KEEP (-20 * 0.01745329f)       // on the way there they have stopped following it
#define XBOARD_AWAY (60 * 0.01745329f)        // turned this far from the words, nothing of them is in view
#define XBOARD_AWAY_FOR 3.0                   // and for so many seconds: they come along

struct Xboard {
  bool placed, ahead, shown;
  bool guessed;    // it lies anywhere, and goes to where the wearer looks as soon as that is known
  double seen_at;  // when the words were last in view
  float yaw;       // which way it lay from the wearer as it was placed
  XroomPose pose;  // its middle, facing the wearer
};

// row: how far the buttons' middle is below the board's (xbtn_place), in its own metres.
static inline void xboard_place(struct Xboard* b, XrayV3 head, float yaw, bool ahead, float row) {
  const XrayQuat turn = xroom_facing(yaw, ahead ? XBOARD_AHEAD : XBOARD_LOW);
  const XrayV3 buttons = xray_add(head, xray_rotate(turn, xray_v3(0, 0, -XBOARD_DISTANCE)));
  b->pose = (XroomPose){turn, xray_add(buttons, xray_rotate(turn, xray_v3(0, row * XBOARD_SCALE, 0)))};
  b->yaw = yaw;
  b->ahead = ahead;
  b->placed = true;
}

// The room was recentred: the board is where the wearer looks then.
static inline void xboard_anew(struct Xboard* b) { b->guessed = true; }

// ahead: visionOS does not show. held: something of the wearer's is on it, so it stays. now: seconds.
static inline void xboard_step(struct Xboard* b, XroomPose head, bool tracked, bool ahead, bool held, float row, double now) {
  if (!tracked) {  // where it was, if it was anywhere
    if (!b->placed) {
      xboard_place(b, head.at, 0, ahead, row);
      b->guessed = true;
    }
    b->seen_at = now;
    b->shown = ahead || b->shown;
    return;
  }
  float yaw, up;
  xroom_look(head.turn, &yaw, &up);
  const XrayV3 to = xray_sub(b->pose.at, head.at);  // from where the head is now: it may have walked past the words
  const float off = fabsf(remainderf(yaw - atan2f(-to.x, -to.z), 2 * 3.14159265f));
  if (off <= XBOARD_AWAY || held) b->seen_at = now;
  const bool left = ahead ? now - b->seen_at >= XBOARD_AWAY_FOR : up > XBOARD_KEEP;
  if (!b->placed || ahead != b->ahead || (!held && (b->guessed || left))) {
    xboard_place(b, head.at, yaw, ahead, row);
    b->guessed = false;
    b->seen_at = now;
  }
  b->shown = ahead || up < XBOARD_LOOK_DOWN || (b->shown && up < XBOARD_KEEP);
}

// Where a ray meets the board's plane, as xbtn_at takes it (u, v of a screen XBOARD_WIDTH x
// XBOARD_HEIGHT), and the place in the room.
static inline bool xboard_hit(const struct Xboard* b, XrayV3 from, XrayV3 along, float* u, float* v, XrayV3* at) {
  XrayV3 on;
  if (!xray_hit(b->pose.at, b->pose.turn, XBOARD_WIDTH * XBOARD_SCALE, XBOARD_HEIGHT * XBOARD_SCALE, from, along, u, v, &on))
    return false;
  if (at) *at = xroom_point(b->pose, on);
  return true;
}
