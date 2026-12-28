// SPDX-License-Identifier: GPL-3.0-or-later

// visionOS, a part of xr_host.c: all around the wearer, in the room itself.
//
// - It is sent where the head is, every XR frame, and where the eyes look and the hands are, all in
//   the host's own room (xr_room.h). ikernel alone turns that into visionOS's world and back.
// - It draws a picture for each eye, side by side in one buffer, and says for which pose of the head
//   (kernel/frame_view.h). The pictures go to the runtime as a projection layer with that pose, and
//   the runtime makes good what the head has turned since. An XR frame with no new picture submits
//   the last one again, with the pose it was drawn for.
// - What the wearer sees, and when, is xr_scene.h's to say: never a picture that has stopped.
//
// It includes nothing, for it is no unit of its own: xr_host.c's state and helpers are above it.

// The test tap's frames: the look first, then the pinch.
enum { kTestLook = 36, kTestPinch = 24 };

static bool full_locked(const struct FrameView* v) {
  // Before a pose of ours has come through, visionOS's head rests, and its picture goes with ours.
  return v->kind != kFrameViewRoom || (!(v->flags & kFrameViewLive) && !g.full.was_live);
}

static XroomPose full_drawn(const struct FrameView* v) {
  return (XroomPose){xroom_unit((XrayQuat){v->orientation[0], v->orientation[1], v->orientation[2], v->orientation[3]}),
                     {v->position[0], v->position[1], v->position[2]}};
}

// Whether a frame is to be shown: before it is copied over the last one.
static bool full_takes(const struct Frame* f) {
  struct Full* u = &g.full;
  if (!atomic_load(&u->eyes_told)) return false;
  if (f->view.kind == kFrameViewNone || !(f->view.flags & kFrameViewTwoEyes)) {
    if (atomic_load(&u->ready) && ++u->flat_frames == 100)
      LOGW("100 of visionOS's frames did not say from where each eye's picture was drawn: nothing can show them");
    u->lives = true;  // of which head is not known, but it draws
    return false;
  }
  if (!u->two_eyes) LOGI("visionOS draws for each eye: its head follows from now on");
  u->two_eyes = true;
  u->flat_frames = 0;
  // Drawn before a jump of the room nobody can take out: where it belongs is not known any more.
  return f->view.room != u->old_room;
}

// It is the picture on show now.
static void full_shows(const struct FrameView* view) {
  struct Full* u = &g.full;
  const bool was = full_locked(&u->view);
  if (view->flags & kFrameViewLive) u->was_live = true;
  const bool locked = full_locked(view);
  if (locked != was) {
    u->cut = true;
    LOGI("visionOS's picture %s", locked ? "goes with the head" : "stands in the room");
  }
  const int64_t now = mono_ns();
  const bool posed = memcmp(view->position, u->view.position, sizeof view->position) ||
                     memcmp(view->orientation, u->view.orientation, sizeof view->orientation) || view->room != u->view.room;
  ++g_pace.pictures;
  if (posed || !g_pace.posed_ns) ++g_pace.posed, g_pace.posed_ns = now;
  if (now - g_pace.posed_ns > g_pace.stood_ns) g_pace.stood_ns = now - g_pace.posed_ns;
  u->view = *view;
  u->came = true;
  if (posed || locked) u->lives = true;
}

// ---- the room behind ----

// Running from the first.
static bool full_create_passthrough(void) {
  struct Full* u = &g.full;
  XrPassthroughCreateInfoFB ci = {XR_TYPE_PASSTHROUGH_CREATE_INFO_FB};
  ci.flags = XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB;
  XrResult r = u->create_passthrough(g.session, &ci, &u->passthrough);
  if (XR_SUCCEEDED(r)) {
    XrPassthroughLayerCreateInfoFB li = {XR_TYPE_PASSTHROUGH_LAYER_CREATE_INFO_FB};
    li.passthrough = u->passthrough;
    li.flags = XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB;
    li.purpose = XR_PASSTHROUGH_LAYER_PURPOSE_RECONSTRUCTION_FB;
    r = u->create_passthrough_layer(g.session, &li, &u->passthrough_layer);
  }
  if (XR_FAILED(r)) LOGW("no passthrough layer: %d", (int)r);
  return u->passthrough_on = XR_SUCCEEDED(r);
}

static int full_blend_way(void) {
  XrEnvironmentBlendMode modes[8];
  uint32_t n = 0;
  xrEnumerateEnvironmentBlendModes(g.instance, g.system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 8, &n, modes);
  for (uint32_t i = 0; i < n && i < 8; ++i)
    if (modes[i] == XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND) return kRoomBlend;
  return kRoomNone;
}

// As a passthrough is made PICO lays the cameras' picture behind all that the app shows, and pausing it does not end
// that (PICO's log, 24 December 2026). So for a wearer who has switched the room off none is made before it is needed.
static void full_make_passthrough(void) {
  struct Full* u = &g.full;
  u->passthrough_way = kRoomNone;
  if (u->has_passthrough) {
#define GET(field, name) xrGetInstanceProcAddr(g.instance, name, (PFN_xrVoidFunction*)&u->field)
    GET(create_passthrough, "xrCreatePassthroughFB");
    GET(destroy_passthrough, "xrDestroyPassthroughFB");
    GET(start_passthrough, "xrPassthroughStartFB");
    GET(pause_passthrough, "xrPassthroughPauseFB");
    GET(create_passthrough_layer, "xrCreatePassthroughLayerFB");
    GET(destroy_passthrough_layer, "xrDestroyPassthroughLayerFB");
    GET(resume_passthrough_layer, "xrPassthroughLayerResumeFB");
#undef GET
    if (!u->create_passthrough || !u->create_passthrough_layer) LOGW("no passthrough layer: its calls are missing");
    else if (!atomic_load(&u->wants_room) || full_create_passthrough()) u->passthrough_way = kRoomLayer;
  }
  if (u->passthrough_way == kRoomNone) u->passthrough_way = full_blend_way();
  LOGI("the room can be shown: %s", u->passthrough_way == kRoomLayer ? "a passthrough layer"
                                    : u->passthrough_way == kRoomBlend ? "the alpha blend mode" : "no, black instead");
}

// The cameras run while the room shows, and not without need.
static void full_run_passthrough(bool on) {
  struct Full* u = &g.full;
  if (u->passthrough_way != kRoomLayer || on == u->passthrough_on) return;
  if (!u->passthrough_layer) {  // the wearer has switched the room off, and needs it now for the first time
    const bool made = full_create_passthrough();
    LOGI("the room is needed: %s", made ? "a passthrough layer is made" : "no passthrough layer, the blend mode if there is one");
    if (!made) u->passthrough_way = full_blend_way();
    return;
  }
  XrResult r = XR_ERROR_FUNCTION_UNSUPPORTED;
  if (on && u->start_passthrough) {
    r = u->start_passthrough(u->passthrough);
    if (XR_SUCCEEDED(r) && u->resume_passthrough_layer) u->resume_passthrough_layer(u->passthrough_layer);
  } else if (!on && u->pause_passthrough) {
    r = u->pause_passthrough(u->passthrough);
  }
  if (XR_FAILED(r)) LOGW("passthrough not %s: %d", on ? "started" : "paused", (int)r);
  u->passthrough_on = on;
}

// Black, all around the view, under everything else while the room is not to be seen. As visionOS starts, or does not
// answer, there would be only the board, and no projection layer that covers what PICO has behind it.
#define FULL_BLACK_PIXELS 32
#define FULL_BLACK_HALF 1.31f  // radians to each side of an eye, 75 degrees: a quick turn uncovers no edge

static bool full_make_black(void) {
  uint8_t px[4 * FULL_BLACK_PIXELS * FULL_BLACK_PIXELS] = {0};
  for (size_t i = 3; i < sizeof px; i += 4) px[i] = 255;
  return make_picture(&g.full.black, FULL_BLACK_PIXELS, FULL_BLACK_PIXELS, px);
}

static void full_black(XrCompositionLayerProjection* layer, XrCompositionLayerProjectionView views[2]) {
  for (int i = 0; i < 2; ++i) {
    views[i].pose.orientation.w = 1;
    views[i].fov = (XrFovf){-FULL_BLACK_HALF, FULL_BLACK_HALF, FULL_BLACK_HALF, -FULL_BLACK_HALF};
    views[i].subImage.swapchain = g.full.black.handle;
    views[i].subImage.imageRect = (XrRect2Di){{0, 0}, {FULL_BLACK_PIXELS, FULL_BLACK_PIXELS}};
  }
  layer->space = g.view;  // it goes with the head
  layer->viewCount = 2;
  layer->views = views;
}

// ---- a session ----

static void full_begin(void) {
  struct Full* u = &g.full;
  xroom_init(&u->room);
  xscene_init(&u->scene, mono_ns() / 1e9);
  u->head = xroom_none();
  xrecentre_init(&u->recentre, mono_ns() / 1e9);
  record_begin();
  motion_start();
  u->old_room = -1;
  u->wand = -1;
  full_make_passthrough();
  if (!u->words_pixels ||
      !make_picture(&u->words, WORDS_PIXELS_WIDE, WORDS_PIXELS_TALL * u->words_rows, u->words_pixels))
    LOGW("no words, and no picture while visionOS starts");
  if (!full_make_black()) LOGW("no black layer: PICO may show the room where it is not to be seen");
}

static const XrTime kEyesAgain = 5000000000ll;  // nanoseconds between two looks at the eyes

// As eleven numbers an eye, for visionOS's next start: once a session, and again when they have changed. The
// visionOS that runs goes on with the ones it was started with, and so do its frames (g.full.eyes).
static void full_report_eyes(JNIEnv* env, const XrView views[2], const XrViewConfigurationView* size) {
  struct XroomEye eye[2];
  float f[kXroomEyesFloats];
  for (int i = 0; i < 2; ++i) {
    const XrFovf* a = &views[i].fov;
    eye[i] = (struct XroomEye){tanf(-a->angleLeft), tanf(a->angleRight), tanf(a->angleUp), tanf(-a->angleDown),
                               {xroom_unit(xq(views[i].pose.orientation)), xv(views[i].pose.position)}};
  }
  xroom_eyes_write(eye, f);
  const bool usable = xroom_eyes_read(f, eye);
  const bool again = g.full.eyes_reported;
  if (again && (!usable || xroom_eyes_same(eye, g.full.said))) return;
  g.full.eyes_reported = true;
  memcpy(g.full.said, eye, sizeof eye);
  // Without the numbers: they are the wearer's own.
  LOGI("the eyes, from the runtime's views, %s%s", again ? "have changed: for visionOS's next start" : "for visionOS's next start",
       usable ? "" : " (NOT usable)");
  if (usable) call_java_eyes(env, f, size->recommendedImageRectWidth, size->recommendedImageRectHeight,
                             g.full.passthrough_way != kRoomNone);
}

// The key that makes visionOS recentre never stays down, and never comes up so early that it would be a
// press of Home: the end of a session waits for that, for little more than a second.
static void full_let_go(JNIEnv* env) {
  const double left = xrecentre_end(&g.full.recentre);
  if (left < 0) return;
  if (left > 0) usleep((useconds_t)(left * 1e6));
  call_java_home_key(env, false);
  LOGI("visionOS's recentre: the key is let go, as the session ends");
}

static void full_recentre(const XrEventDataReferenceSpaceChangePending* e) {
  struct Full* u = &g.full;
  if (e->referenceSpaceType != XR_REFERENCE_SPACE_TYPE_LOCAL) return;
  xrecentre_told(&u->recentre, e->changeTime);
  if (e->poseValid) {
    xboard_anew(&u->board);
    const XroomPose to = {xroom_unit(xq(e->poseInPreviousSpace.orientation)), xv(e->poseInPreviousSpace.position)};
    xroom_jumps(&u->room, e->changeTime, to);
    motion_recentred(e->changeTime, to);
  } else {
    u->jump = true;
    u->jump_at = e->changeTime;
    record_jumps(e->changeTime);
  }
}

// Where the head is at this time, and off to visionOS with it.
static void full_track_head(JNIEnv* env, XrTime time) {
  struct Full* u = &g.full;
  XrSpaceVelocity v = {XR_TYPE_SPACE_VELOCITY};
  XrSpaceLocation loc = {XR_TYPE_SPACE_LOCATION};
  loc.next = &v;
  u->tracked = XR_SUCCEEDED(xrLocateSpace(g.view, g.local, time, &loc)) && located(&loc);
  if (!u->tracked) return;
  const XroomPose local = xroom_local(&u->room, time);
  u->head = xroom_compose(local, (XroomPose){xroom_unit(xq(loc.pose.orientation)), xv(loc.pose.position)});
  int flags = 0;
  if (u->jump && time >= u->jump_at) {
    flags = 1;
    u->old_room = u->view.room;
    u->cut = true;
    u->came = false;  // what came was drawn before
    u->rays.count = 0;
    g.gaze_filter.primed = false;
    end_touch(env);
    xboard_anew(&u->board);
  }
  // Only once visionOS draws for it.
  if (!u->two_eyes) {
    u->jump = u->jump && !flags;
    return;
  }
  const XrayV3 none = {0, 0, 0};
  const XrayV3 moves = v.velocityFlags & XR_SPACE_VELOCITY_LINEAR_VALID_BIT ? xray_rotate(local.turn, xv(v.linearVelocity)) : none;
  const XrayV3 turns = v.velocityFlags & XR_SPACE_VELOCITY_ANGULAR_VALID_BIT ? xray_rotate(local.turn, xv(v.angularVelocity)) : none;
  u->head_speed = xray_length(turns);
  const float f[13] = {u->head.at.x,   u->head.at.y,   u->head.at.z,   u->head.turn.x, u->head.turn.y, u->head.turn.z, u->head.turn.w,
                       moves.x,        moves.y,        moves.z,        turns.x,        turns.y,        turns.z};
  if (call_java_head(env, flags, xr_to_mono(time), f)) {
    ++u->heads;
    u->head_sent = u->heard = true;
    if (flags) u->jump = false;
  } else {
    u->heard = false;
    ++u->heads_refused;  // the flag goes with the next one
  }
}

// ---- the gaze and the hands ----

// The board's Immersion is held: the hand that holds it turns visionOS's crown (xr_crown.h). True from
// the second frame on, so that visionOS's own pinch, if there was one, has ended in the first.
static bool full_turn_crown(JNIEnv* env, const struct XvisHand seen[kHands], double now) {
  struct Full* u = &g.full;
  const bool was = u->crown.on, on = g.buttons.pointer >= 0 && g.buttons.button == kXbtnImmersion;
  if (!on) {
    if (was)
      LOGI("the crown is let go: the hand %s%s", !u->crown.moved ? "did not move" : u->crown.at > 0 ? "moved it, for more" : "moved it, for less",
           !u->crown.moved ? "" : u->crown.most > XCROWN_ARC ? ", along an arc" : ", straight");
    return u->crown.on = false;
  }
  const struct XvisHand* hand = &seen[g.buttons.pointer & 1];
  if (!was) {
    LOGI("the crown is held");
    xcrown_begin(&u->crown, hand->at, xray_rotate(u->board.pose.turn, xray_v3(1, 0, 0)));
  }
  const int units = xcrown_step(&u->crown, hand->tracked ? &hand->at : NULL, now);
  if (units) call_java_crown(env, (float)units / XCROWN_NOTCH);
  return was;
}

// What the board says: one of xr_scene.h's words, how long the first start has taken so far, or nothing.
static int full_says(void) {
  const struct Full* u = &g.full;
  if (u->scene.words != kXsceneStarting) return u->scene.words;
  const int minutes = u->words_rows == WORDS_ROWS ? atomic_load(&u->start_minutes) : 0;
  return atomic_load(&g_after_hang) ? kXsceneAgain : minutes ? kXsceneWords + minutes - 1 : kXsceneStarting;
}

static void full_track_input(JNIEnv* env, XrTime time) {
  struct Full* u = &g.full;
  u->cursor_shown = false;
  const bool showing = u->scene.opacity > 0;
  const int offers = showing ? kXbtnOffersVision : full_says() >= 0 ? kXbtnOffersLeave : kXbtnOffersNone;
  if (offers != u->offers) xbtn_cancel(&g.buttons);
  u->offers = offers;
  float row, x;
  xbtn_place(kXbtnHome, XBOARD_HEIGHT, &x, &row);
  row = -row;
  // A picture that only waits for visionOS's recentre is there in a second: no board comes up for that.
  xboard_step(&u->board, u->head, u->tracked, !showing && !u->scene.waits, g.buttons.pointer >= 0, row, time / 1e9);
  if (g.buttons.pointer < 0) u->crown.on = false;  // called off since (end_touch)
  if (!sync_input(env)) return;

  const double now = time / 1e9;
  const XroomPose local = xroom_local(&u->room, time);
  XrayV3 eye_from, eye_along;
  const bool eye = eyes_ray(time, &eye_from, &eye_along);
  const int test = atomic_load(&g.test_frames);
  const int who = test > 0 ? kXrayWorn : who_wears(env, now, eye);
  u->head_looks = !eye && who == kXrayWorn && u->tracked && xray_head_points(&g.wearer, who);
  struct XvisHand seen[kHands] = {{false, false, {0, 0, 0}}, {false, false, {0, 0, 0}}};
  struct XvisRay aim[kHands];  // of controllers
  bool aims[kHands] = {false, false};
  int pulled = -1;
  bool pinched = false;
  for (int h = 0; h < kHands; ++h) {
    XrActionStateGetInfo gi = {XR_TYPE_ACTION_STATE_GET_INFO};
    gi.action = g.select;
    gi.subactionPath = g.hands[h];
    XrActionStateFloat st = {XR_TYPE_ACTION_STATE_FLOAT};
    float value = 0;
    if (xrGetActionStateFloat(g.session, &gi, &st) == XR_SUCCESS && st.isActive) value = st.currentState;
    XrSpaceLocation loc = {XR_TYPE_SPACE_LOCATION};
    const bool aim_valid = XR_SUCCEEDED(xrLocateSpace(g.aim_space[h], g.local, time, &loc)) && located(&loc);
    bool tracked = false;
    XrayV3 at = {0, 0, 0};
    if (track_pinch(h, time, st.isActive ? value : -1, &loc, &at, &tracked) > 0) {
      ++g.pinches;
      pinched = true;
    }
    if (tracked) seen[h] = (struct XvisHand){true, g.pinch[h].down, xroom_point(local, at)};
    if (tracked || g.hand_profile[h]) {
      u->wand_pressed[h] = false;
      continue;
    }
    const bool was = u->wand_pressed[h];
    u->wand_pressed[h] = aim_valid && value > (was ? XRAY_PRESS_OFF : XRAY_PRESS_ON);
    if (!aim_valid || who == kXrayNobody) continue;
    aims[h] = true;
    aim[h] = (struct XvisRay){now, xroom_point(local, xv(loc.pose.position)),
                              xray_rotate(xroom_times(local.turn, xq(loc.pose.orientation)), xray_v3(0, 0, -1))};
    if (u->wand_pressed[h] && !was) pulled = h;
  }

  // Who points: the gaze, and a controller from its first pull of the trigger until a hand pinches.
  int wand = u->wand;
  if (wand >= 0 && !aims[wand]) wand = -1;
  if (pinched) wand = -1;
  if (pulled >= 0 && (wand < 0 || !u->wand_pressed[wand] || wand == pulled)) wand = pulled;
  if (wand != u->wand) {
    u->wand = wand;
    u->rays.count = 0;
    g.gaze_filter.primed = false;
  }

  // A tap from adb (XrActivity's test extra), seen from the head: U, V of a field 90 degrees each way.
  if (test > 0 && u->tracked) {
    atomic_fetch_sub(&g.test_frames, 1);
    const XrayV3 to = xray_normalize(xray_v3(2 * g.test_u - 1, 1 - 2 * g.test_v, -1));
    u->rays.count = 0;
    xvis_ray_push(&u->rays, now, u->head.at, xray_rotate(u->head.turn, to));
    seen[1] = (struct XvisHand){true, test > 1 && test <= kTestPinch, xroom_point(u->head, xray_v3(0.2f, -0.3f, -0.4f))};
  } else if (wand >= 0) {
    // The hand that turns the crown cannot point at visionOS's dial as well: the eyes do, if they are there.
    if (u->crown.on && eye)
      xvis_ray_push(&u->rays, now, xroom_point(local, eye_from), xray_rotate(local.turn, eye_along));
    else
      xvis_ray_push(&u->rays, now, aim[wand].from, aim[wand].along);
    seen[0] = seen[1] = (struct XvisHand){false, false, {0, 0, 0}};
    seen[wand] = (struct XvisHand){true, u->wand_pressed[wand], aim[wand].from};
  } else {
    eye ? ++g.eye_frames : ++g.head_frames;
    // A blink is no look at where the nose points: the last ray stays.
    if (eye || (u->tracked && xray_head_points(&g.wearer, who))) {
      const XrayV3 from = eye ? xroom_point(local, eye_from) : u->head.at;
      const XrayV3 along = eye ? xray_rotate(local.turn, eye_along) : xray_rotate(u->head.turn, xray_v3(0, 0, -1));
      xvis_ray_push(&u->rays, now, from, xray_one_euro(&g.gaze_filter, along, now));
    } else if (who != kXrayWorn) {
      u->rays.count = 0;
    }
  }
  const struct XvisRay* ray = xvis_ray_at(&u->rays, now);
  const struct XvisRay* before = xvis_ray_at(&u->rays, now - XRAY_PINCH_LOOKBACK);

  // The host's own buttons come first.
  struct XbtnFrame b = {.look = kXbtnNone, .look_before = kXbtnNone, .aim = {kXbtnNone, kXbtnNone}};
  float bu, bv;
  XrayV3 on_board = {0, 0, 0};
  bool at_board = false;
  const bool hears = u->offers != kXbtnOffersLeave || xbtn_leave_hears(&g.leave, true, now);
  if (u->offers != kXbtnOffersLeave) xbtn_leave_hears(&g.leave, false, now);
  if (u->offers && u->board.shown && g.button_picture.released && ray) {
    int look = kXbtnNone, look_before = kXbtnNone;
    if (xboard_hit(&u->board, ray->from, ray->along, &bu, &bv, &on_board))
      look = xbtn_at(u->offers, bu, bv, XBOARD_WIDTH, XBOARD_HEIGHT);
    at_board = look != kXbtnNone;
    if (xboard_hit(&u->board, before->from, before->along, &bu, &bv, NULL))
      look_before = xbtn_at(u->offers, bu, bv, XBOARD_WIDTH, XBOARD_HEIGHT);
    if (!hears) look = look_before = kXbtnNone;
    if (wand >= 0) b.aim[wand] = look;
    else b.look = look, b.look_before = look_before;
  }
  for (int h = 0; h < kHands; ++h) {
    b.pinch[h] = wand < 0 && seen[h].pinching && who != kXrayNobody;
    b.lost[h] = !seen[h].tracked || who == kXrayNobody || g.pinch[h].called_off;
    b.trigger[h] = wand == h && seen[h].pinching;
    if (g.buttons.pointer == h && who != kXrayNobody && xcrown_waits(&u->crown, seen[h].tracked, now))
      b.pinch[h] = true, b.lost[h] = false;
  }
  b.free = !xvis_pinching(&g.input);
  const int button = xbtn_step(&g.buttons, &b);
  if (xbtn_hold(&g.home_hold, &g.buttons, now)) {
    LOGI("Home View is held: visionOS recentres once the head is up");
    xrecentre_ask(&u->recentre, mono_ns() / 1e9);
  }
  const double said = g.leave.says_until;
  const bool leaves = xbtn_leave(&g.leave, &g.buttons, &b, now), short_press = g.leave.says_until > said;
  const bool turning = full_turn_crown(env, seen, now);

  // visionOS hears of the rest, while the wearer sees what they do.
  float f[kXvisFloats];
  // While the crown turns it gets the eyes, for its dial, and the hands, but no pinch.
  const bool dial = turning && !at_board;
  for (int h = 0; dial && h < kHands; ++h) g.input.blocked[h] = true;  // until the fingers open (xvis_hands)
  const bool theirs = !dial && (g.buttons.takes || (wand >= 0 && (at_board || g.buttons.pointer >= 0) && b.free));
  // Taken off by the runtime's word: visionOS has the same word, and takes nothing then. Eyes that are seen all the same
  // count for the buttons above only, should the word be wrong.
  const bool nobody = (test <= 0 && g.wearer.off) || (who != kXrayWorn && wand < 0);
  const XrayV3* eyes = u->tracked ? &u->head.at : NULL;
  int flags = theirs || nobody || !showing || !u->two_eyes ? xvis_pause(&g.input, seen, f)
                                                           : xvis_step(&g.input, now, ray, before, eyes, seen, f);
  // The wearer's own eyes and fingers are in the tracking's records, too; a controller and a test's tap are nowhere else.
  if (flags >= 0 && test <= 0 && wand < 0) flags |= kXvisWearers;
  send_natural_input(env, flags, f);
  if (button == kXbtnHome) press_home(env, "its button");  // Immersion acts while it is held
  if (short_press) LOGI("the button below the words was not held for long enough: nothing ends");
  if (leaves) {
    LOGI("the wearer leaves by the button below the words, held");
    call_java_exit(env, false);  // Java stops this thread
  }

  if (wand >= 0 && ray && !u->crown.on) {
    u->cursor.at = at_board ? xray_add(on_board, xray_scale(ray->along, -0.005f))
                            : xray_add(ray->from, xray_scale(ray->along, 1.5f));
    float yaw, up;
    xroom_look(xroom_unit((XrayQuat){u->head.turn.x, u->head.turn.y, u->head.turn.z, u->head.turn.w}), &yaw, &up);
    u->cursor.turn = at_board ? u->board.pose.turn : xroom_facing(yaw, up);
    u->cursor_shown = true;
  }
  input_report(mono_ns());
}

// ---- a frame ----

static XrPosef full_posef(XroomPose p) {
  return (XrPosef){{p.turn.x, p.turn.y, p.turn.z, p.turn.w}, {p.at.x, p.at.y, p.at.z}};
}

// A part of a picture on the board or in the room, for the time shown.
static XrCompositionLayerQuad full_quad(const struct Swapchain* s, int32_t x, int32_t y, int32_t w, int32_t h, XroomPose local,
                                        XroomPose at, float width, float height) {
  XrCompositionLayerQuad q = {XR_TYPE_COMPOSITION_LAYER_QUAD};
  q.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
  q.space = g.local;
  q.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
  q.subImage.swapchain = s->handle;
  q.subImage.imageRect = (XrRect2Di){{x, y}, {w, h}};
  q.pose = full_posef(xroom_compose(xroom_invert(local), at));
  q.size = (XrExtent2Df){width, height};
  return q;
}

static void full_frame(JNIEnv* env, const XrFrameState* fs) {
  struct Full* u = &g.full;
  const XrTime time = fs->predictedDisplayTime;
  if (atomic_exchange(&u->starts_again, false)) {
    LOGI("visionOS starts again");
    u->two_eyes = u->was_live = u->came = u->lives = false;
    u->view = (struct FrameView){0};
    u->old_room = -1;
    u->flat_frames = 0;
    u->recentre.held = u->recentre.asked = false;  // the key went with the visionOS it was held for
  }
  const int64_t heading = mono_ns();
  full_track_head(env, time);
  split(kXsplitTrack, heading);
  marker_at("full_track_head");

  bool locked = full_locked(&u->view);
  XroomPose drawn = full_drawn(&u->view);
  struct XsceneInput in = {.now = mono_ns() / 1e9, .ready = atomic_load(&u->ready), .cut = u->cut,
                           .tracked = u->tracked, .wants_room = atomic_load(&u->wants_room),
                           .settling = xrecentre_moves(&u->recentre)};
  in.alive = u->came && (locked || xscene_near(drawn, u->head));
  in.paced = g_slow_paced && !locked;  // one that goes with the head is never kept
  if (atomic_exchange(&u->host_gone, false)) xhang_anew(&u->hang, in.now);
  const long long made = atomic_load(&u->making_at);
  const bool making = made && (mono_ns() - made) / 1e9 < XHANG_MAKING;
  if (making != u->making) LOGI("the GPU's driver %s", making ? "makes pipelines: a picture may wait for them" : "has made its pipelines");
  u->making = making;
  const struct XhangInput life = {.now = in.now, .ready = in.ready, .front = g.focused, .worn = g.who == kXrayWorn, .told = g.wearer.worn, .known = u->tracked, .making = making,
                                  .picture = u->came, .lives = u->lives, .head = u->head};
  const int hung = xhang_step(&u->hang, &life);
  if (hung != kXhangNot) call_java_hung(env, hung);
  if (u->hang.held != kXheldNot)
    LOGI("visionOS %s, and is not started again for it: %s", u->hang.held_how == kXhangNoPicture ? "gives no picture" : "gives only pictures of one pose of the head",
         u->hang.held == kXheldNobody ? "nobody is seen to wear the headset" : u->hang.held == kXheldNoPose ? "the head's pose is not known"
         : u->hang.held_how == kXhangNoPicture ? "the head has not moved, and the runtime does not say \"worn\"" : "the head has not moved either");
  u->came = u->cut = u->lives = false;
  const bool shown = u->scene.opacity > 0, waited = u->scene.waits;
  const int words = u->scene.words;
  xscene_step(&u->scene, &in);
  if (shown != (u->scene.opacity > 0)) call_java_picture(env, !shown);
  if (shown != (u->scene.opacity > 0) || words != u->scene.words)
    LOGI("visionOS's picture %s; words %d; the last frame %.2f s ago, the last pose %.2f s; behind it %s", u->scene.opacity > 0 ? "shows" : "is hidden",
         u->scene.words, in.now - u->scene.frame_at, in.now - u->scene.pose_at,
         u->scene.room && u->passthrough_way != kRoomNone ? "the room" : "black");
  if (u->scene.waits && !waited) LOGI("visionOS's picture waits until visionOS has recentred");
  float yaw, up;
  xroom_look(u->head.turn, &yaw, &up);
  const bool asked = u->recentre.asked;
  if (xrecentre_look(&u->recentre, in.now, u->tracked, up)) LOGI("the head is up: visionOS recentres");
  else if (asked && !u->recentre.asked) LOGI("the head stayed down: no recentre");
  const int key = xrecentre_step(&u->recentre, in.now, time, (u->scene.opacity > 0 || u->scene.waits) && u->two_eyes && u->heard && u->tracked);
  if (key != kXrecentreNone) {
    const bool down = key == kXrecentreDown, taken = call_java_home_key(env, down);
    LOGI("visionOS's recentre: Home %s%s", down ? "held" : "let go", taken ? "" : " (not taken)");
    if (down && !taken) xrecentre_missed(&u->recentre);
  }
  const int64_t tracking = mono_ns();
  marker_at("the scene's and the recentre's steps");
  full_track_input(env, time);
  split(kXsplitTrack, tracking);
  marker_at("full_track_input");
  record_frame(env, fs, false);
  marker_at("record_frame");
  if (fs->shouldRender) second_picture();
  locked = full_locked(&u->view);
  drawn = full_drawn(&u->view);
  // The picture that came just now is of another place: the next frame's step deals with that.
  const bool elsewhere = u->cut;

  XrCompositionLayerPassthroughFB room = {XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB};
  XrCompositionLayerProjection black = {XR_TYPE_COMPOSITION_LAYER_PROJECTION};
  XrCompositionLayerProjectionView black_views[2] = {{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                                     {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
  XrCompositionLayerProjection picture = {XR_TYPE_COMPOSITION_LAYER_PROJECTION};
  XrCompositionLayerProjectionView views[2] = {{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                               {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
  XrCompositionLayerColorScaleBiasKHR fade = {XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR};
  XrCompositionLayerQuad board, buttons[kXbtnCount], filling, cursor, marker;
  const XrCompositionLayerBaseHeader* layers[6 + kXbtnCount];
  uint32_t count = 0;
  XrEnvironmentBlendMode blend = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
  const bool shows_room = u->scene.room;
  full_run_passthrough(shows_room);
  marker_at("full_run_passthrough");
  if (shows_room && u->passthrough_way == kRoomBlend) blend = XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND;
  if (fs->shouldRender) {
    const XroomPose local = xroom_local(&u->room, time);
    const bool behind = shows_room && u->passthrough_way != kRoomNone;
    if (behind && u->passthrough_way == kRoomLayer) {
      room.flags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
      room.layerHandle = u->passthrough_layer;
      layers[count++] = (const XrCompositionLayerBaseHeader*)&room;
    }
    if (!behind && u->black.released) {
      full_black(&black, black_views);
      layers[count++] = (const XrCompositionLayerBaseHeader*)&black;
    }
    const float left = u->scene.opacity;
    const float opacity = elsewhere ? 0 : g.has_color_scale ? left : left >= 0.5f ? 1 : 0;
    if (opacity > 0 && g.panel.handle && g.panel.released) {
      struct XroomView v[2];
      xroom_views(u->eyes, locked, drawn, local, g.panel.width, g.panel.height, v);
      for (int i = 0; i < 2; ++i) {
        views[i].pose = full_posef(v[i].pose);
        views[i].fov = (XrFovf){v[i].left, v[i].right, v[i].up, v[i].down};
        views[i].subImage.swapchain = g.panel.handle;
        views[i].subImage.imageRect = (XrRect2Di){{v[i].x, v[i].y}, {v[i].width, v[i].height}};
      }
      // The empty part of visionOS's picture has alpha 0 (measured), its colour taken as
      // premultiplied.
      if (behind) picture.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
      picture.space = locked ? g.view : g.local;
      picture.viewCount = 2;
      picture.views = views;
      if (opacity < 1) {
        fade.colorScale = (XrColor4f){opacity, opacity, opacity, opacity};
        picture.next = &fade;
      }
      layers[count++] = (const XrCompositionLayerBaseHeader*)&picture;
      // How far PICO has to turn this picture: as wide is the strip it leaves empty at the edge.
      const bool repeated = !g.panel_arrived_ns;
      g_pace.run = repeated ? g_pace.run + 1 : 0;
      if (!locked && u->tracked) {
        pace_turned(xroom_angle(drawn.turn, u->head.turn), u->head_speed);
        g_pace.repeats += repeated;
        if (g_pace.run > g_pace.longest) g_pace.longest = g_pace.run;
      }
      pace_shown(time);
    }
    const float k = XBOARD_SCALE;
    const int says = full_says();
    if (says >= 0 && u->words.released) {
      board = full_quad(&u->words, 0, says * WORDS_PIXELS_TALL, WORDS_PIXELS_WIDE, WORDS_PIXELS_TALL, local,
                        u->board.pose, XBOARD_WIDTH * k, XBOARD_HEIGHT * k);
      layers[count++] = (const XrCompositionLayerBaseHeader*)&board;
    }
    for (int b = 0; b < kXbtnCount && u->board.shown && g.button_picture.released; ++b) {
      if (!xbtn_offered(u->offers, b)) continue;
      float x, y;
      xbtn_place(b, XBOARD_HEIGHT, &x, &y);
      const XroomPose at = {u->board.pose.turn, xroom_point(u->board.pose, xray_v3(x * k, y * k, 0))};
      const float filled = b == kXbtnLeave ? g.leave.filled : 0;
      const int look = (b == kXbtnHome && u->recentre.asked) || (b == kXbtnLeave && g.leave.says) ? 2 : filled > 0 || g.buttons.lit[b];
      buttons[b] = full_quad(&g.button_picture, b * BUTTON_PIXELS_WIDE, look * BUTTON_PIXELS_TALL,
                             BUTTON_PIXELS_WIDE, BUTTON_PIXELS_TALL, local, at, XBTN_WIDTH * k, XBTN_HEIGHT * k);
      layers[count++] = (const XrCompositionLayerBaseHeader*)&buttons[b];
      // Held, it fills from the left: that much of the filled picture over the other.
      const int pixels = (int)(filled * BUTTON_PIXELS_WIDE);
      if (pixels < 1) continue;
      const float wide = XBTN_WIDTH * pixels / BUTTON_PIXELS_WIDE;
      const XroomPose left = {at.turn, xroom_point(u->board.pose, xray_v3((x - (XBTN_WIDTH - wide) / 2) * k, y * k, 0))};
      filling = full_quad(&g.button_picture, b * BUTTON_PIXELS_WIDE, 3 * BUTTON_PIXELS_TALL, pixels, BUTTON_PIXELS_TALL, local,
                          left, wide * k, XBTN_HEIGHT * k);
      layers[count++] = (const XrCompositionLayerBaseHeader*)&filling;
    }
    if (u->cursor_shown && g.cursor.released) {
      cursor = full_quad(&g.cursor, 0, 0, CURSOR_PIXELS, CURSOR_PIXELS, local, u->cursor, CURSOR_SIZE, CURSOR_SIZE);
      layers[count++] = (const XrCompositionLayerBaseHeader*)&cursor;
    }
    if (marker_layer(&marker)) layers[count++] = (const XrCompositionLayerBaseHeader*)&marker;
  }
  XrFrameEndInfo ei = {XR_TYPE_FRAME_END_INFO};
  ei.displayTime = time;
  ei.environmentBlendMode = blend;
  ei.layerCount = count;
  ei.layers = layers;
  frame_ends();
  const int64_t ending = mono_ns();
  const XrResult r = xrEndFrame(g.session, &ei);
  split_ended(ending);
  // The first focused frame can contain only the room or loading layer.
  // A fresh guest image may need submissions still held by the handoff.
  if (r == XR_SUCCESS && count && fs->shouldRender && g.focused) display_shown(env, true);
  if (XR_FAILED(r)) LOGW("xrEndFrame: %d (%u layers)", (int)r, count);
  xroom_passed(&u->room, time);
}

// The session ends: visionOS's head stays where it is.
static void full_end(JNIEnv* env) {
  struct Full* u = &g.full;
  motion_stop();
  full_let_go(env);
  record_end(env);
  if (!u->head_sent) return;
  const float f[13] = {u->head.at.x, u->head.at.y, u->head.at.z, u->head.turn.x, u->head.turn.y, u->head.turn.z, u->head.turn.w};
  call_java_head(env, 2, 0, f);
  LOGI("head poses: %llu sent, %llu not taken", (unsigned long long)u->heads, (unsigned long long)u->heads_refused);
}

static void full_teardown(void) {
  struct Full* u = &g.full;
  if (u->passthrough_layer && u->destroy_passthrough_layer) u->destroy_passthrough_layer(u->passthrough_layer);
  if (u->passthrough && u->destroy_passthrough) u->destroy_passthrough(u->passthrough);
  u->passthrough_layer = XR_NULL_HANDLE;
  u->passthrough = XR_NULL_HANDLE;
  drop_swapchain(&u->words);
  drop_swapchain(&u->black);
  free(u->words_pixels);
  u->words_pixels = NULL;
}
