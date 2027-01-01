// SPDX-License-Identifier: GPL-3.0-or-later

// Runs the OpenXR host's full VR mode (app/xr/jni/xr_host.c, xr_full.h) on a computer, against a
// runtime and a visionOS that are none (fake_runtime.h): scripts/build-xr.sh. FAKE_LOG=1 prints the
// host's own log.
#include "fake_runtime.h"

#include "../../../gpu/host/direct_offer.h"

#define RAD 0.01745329f
static bool close_to(XrayV3 a, XrayV3 b, float by) { return xray_length(xray_sub(a, b)) <= by; }
static bool same_pose(XroomPose a, XroomPose b) { return close_to(a.at, b.at, 2e-3f) && xroom_angle(a.turn, b.turn) < 4e-3f; }

// ---- a visionOS: draws for the head's pose it was sent some XR frames ago ----

static struct {
  bool draws;       // frames come
  bool flat;        // no picture for each eye
  bool locked;      // head-locked, as in its first seconds
  bool busy;        // it hands over its last picture again
  int every, delay;  // XR frames between its pictures, and from the pose to the picture
  // The poses sent (in the host's room), and where the head really was then.
  struct {
    float f[7];
    XroomPose really;
    bool live;
    uint16_t room;
  } past[16];
  int64_t at;
  uint16_t room;
  bool seen_live, seen_jump;
  XroomPose really;  // where the head was for the last picture sent
  bool sent_live;
} guest;

static void drawing_host(const struct FrameView* view);
static bool draws_itself;  // drawing_host's pictures, not fake_frame's
static void host_drops(void);

// With `after` set its pictures come so long after the XR frame's beginning, and not with it.
static struct {
  int64_t after, at;  // ns; 0: none is on its way
  bool said;
  struct FrameView view;
} later;
static void guest_sends(const struct FrameView* view) {
  if (!later.after) {
    fake_frame(view);
    return;
  }
  CHECK(!later.at);
  later.at = fake_now + later.after;
  if ((later.said = view != NULL)) later.view = *view;
}

static void guest_step(void) {
  if (java.heads && !guest.seen_live) ++guest.room, guest.seen_live = true;
  if (java.jumped && !guest.seen_jump) ++guest.room, guest.seen_jump = true;
  const int slot = guest.at % 16;
  memcpy(guest.past[slot].f, java.head, sizeof guest.past[slot].f);
  guest.past[slot].really = world.head;  // (moved by the test after this)
  guest.past[slot].live = java.heads > 0;
  guest.past[slot].room = guest.room;
  if (guest.draws && guest.at >= 16 && guest.at % guest.every == 0) {
    static struct FrameView v;  // the last one, handed over again by a busy visionOS
    if (!guest.busy) {
      const int from = (int)((guest.at - guest.delay) % 16);
      v = (struct FrameView){.kind = guest.locked ? kFrameViewHeadLocked : kFrameViewRoom, .flags = kFrameViewTwoEyes,
                             .room = guest.past[from].room, .orientation = {0, 0, 0, 1}};
      if (guest.past[from].live) {
        v.flags |= kFrameViewLive;
        memcpy(v.position, guest.past[from].f, sizeof v.position);
        memcpy(v.orientation, guest.past[from].f + 3, sizeof v.orientation);
      }
      guest.really = guest.past[from].really;
      guest.sent_live = guest.past[from].live;
    }
    if (draws_itself) drawing_host(&v);
    else guest_sends(guest.flat ? NULL : &v);
  } else if (draws_itself) {
    drawing_host(NULL);
  }
  ++guest.at;
}

// ---- a session ----

static void (*scenario)(void);
static int tick;  // XR frames so far
static uint8_t button_pixels[4 * kXbtnCount * BUTTON_PIXELS_WIDE * BUTTON_LOOKS * BUTTON_PIXELS_TALL];
static uint8_t words_pixels[4 * WORDS_PIXELS_WIDE * WORDS_PIXELS_TALL * WORDS_ROWS];
static bool wants_room;
static bool quiet;
static void (*meanwhile)(void);  // on the caller's thread, while the session runs

static void stop(void) { atomic_store(&g.stop, true); }

static void each_frame(void) {
  // Java's side: once the eyes are known visionOS is started with them.
  if (java.eyes == 1 && !atomic_load(&g.full.eyes_told)) {
    FakeArray a = {kXroomEyesFloats, {0}};
    memcpy(a.f, java.eye, sizeof java.eye);
    Java_dev_pision_app_XrHost_nativeEyes(&fake_env, NULL, (jfloatArray)&a);
  }
  guest_step();
  ++tick;
  scenario();
  if (tick > 90 * 300) {
    CHECK(!"the scenario ends");
    stop();
  }
}

static void session(const char* name, void (*f)(void)) {
  const int before = failures;
  memset(&java, 0, sizeof java);
  memset(&guest, 0, sizeof guest);
  memset(&shown, 0, sizeof shown);
  later.at = 0;
  guest.draws = true, guest.every = 5, guest.delay = 5;  // a picture in 55 ms, as measured
  guest.room = 7;
  tick = 0;
  scenario = f;
  fake_step = each_frame;
  world.event_count = 0;
  world.local_changes = 0;
  world.head = (XroomPose){xroom_facing(30 * RAD, -5 * RAD), {2, 1.6f, -1}};
  world.local = (XroomPose){xroom_facing(20 * RAD, 0), {1.9f, 1.55f, -1.1f}};
  world.tracked = true;
  world.passthrough_runs = false, world.passthroughs = 0;
  world.eyes = false;
  world.menu = false;
  world.velocity = xray_v3(0, 0, 0);
  for (int h = 0; h < 2; ++h) world.hand[h] = world.pinch[h] = world.wand[h] = false, world.trigger[h] = 0;
  g_set_sink = fake_set_sink;
  g_release = fake_release;
  g_slow_tell = fake_slow;
  fake_pace = (__typeof__(fake_pace)){.deaf = fake_pace.deaf};
  FakeBuffer buttons = {sizeof button_pixels, button_pixels}, words = {sizeof words_pixels, words_pixels};
  CHECK(Java_dev_pision_app_XrHost_nativeStart(&fake_env, HANDLE(jclass, 1), HANDLE(jobject, 1), JNI_TRUE, (jobject)&buttons,
                                                 (jobject)&words, wants_room));
  if (meanwhile) meanwhile();
  pthread_join(g.thread, NULL);
  g.running_thread = false;
  CHECK(!fake_views && !fake_targets && !g.draw.device);
  // The key held for a recentre never stays down, and never was a short press.
  CHECK(java.downs == java.ups && (!java.ups || java.held_for > 1100000000LL));
  // Nothing is left behind, and every buffer went back.
  CHECK(world.objects == 0);
  CHECK(fake_held == 0);
  host_drops();
  CHECK(fake_fences() == 0);
  CHECK(!world.in_frame);
  world.objects = fake_held = 0;
  if (!quiet || failures != before) printf("  %s: %s\n", name, failures == before ? "ok" : "FAILED");
}

// Pision is left and its icon tapped at once: Android opens the new page before it has ended the old one.
static atomic_bool again;
static int frames_again;
static void opened_again(void) {
  if (atomic_load(&again) && ++frames_again == 50) stop();
}
static void open_again(void) {
  FakeBuffer buttons = {sizeof button_pixels, button_pixels}, words = {sizeof words_pixels, words_pixels};
  CHECK(Java_dev_pision_app_XrHost_nativeStart(&fake_env, HANDLE(jclass, 1), HANDLE(jobject, 2), JNI_TRUE,
                                               (jobject)&buttons, (jobject)&words, wants_room));
  CHECK(g.activity == HANDLE(jobject, 2));
  atomic_store(&again, true);
}

// The runtime is gone without a word, or fails for a while.
static XrResult loses;
static int loses_for;
static void lost(void) {
  if (tick == 100) fake_fails = loses, fake_fails_for = loses_for;
  if (tick == 200) stop();
}
static void loses_runtime(const char* name, XrResult how, int times) {
  loses = how, loses_for = times, fake_failures = 0;
  session(name, lost);
  fake_fails = XR_SUCCESS;
}
static void lost_at_rest(void) {
  if (tick == 100) world_state(XR_SESSION_STATE_STOPPING), fake_fails = XR_ERROR_INSTANCE_LOST;
}

static void ready(void) { Java_dev_pision_app_XrHost_nativeReady(&fake_env, NULL, JNI_TRUE); }

static bool is_button(int k, int b) {
  return shown.quad[k].swapchain == (uint32_t)NUMBER(g.button_picture.handle) && shown.quad[k].rect.offset.x == b * BUTTON_PIXELS_WIDE;
}
static bool button_at(int b, XrayV3* at) {
  for (int k = 0; k < shown.quads; ++k)
    if (is_button(k, b)) return *at = shown.quad[k].at.at, true;
  return false;
}
static int words(void);
// The words, and below them the one button that needs no visionOS.
static bool only_leave(void) {
  XrayV3 at;
  return words() >= 0 && shown.quads == 2 && button_at(kXbtnLeave, &at);
}
static int words(void) {
  for (int k = 0; k < shown.quads; ++k)
    if (shown.quad[k].swapchain == (uint32_t)NUMBER(g.full.words.handle)) return shown.quad[k].rect.offset.y / WORDS_PIXELS_TALL;
  return -1;
}

// ---- scenarios ----

// The picture stands where the head was when it was drawn: through a turn, a walk, two recentres and
// XR frames with no new picture. The guest's last picture was sent this tick, before the host
// submitted `shown`, so the check is against the tick before.
static XroomPose expected;
static bool expects;
static double worst;
static int64_t picture_frames;

static void check_picture(void) {
  if (!shown.picture || shown.picture_locked || !expects) return;
  ++picture_frames;
  for (int e = 0; e < 2; ++e) {
    const XroomPose eye = xroom_compose(expected, fake_eyes[e].pose);
    CHECK(same_pose(shown.eye[e], eye));
    const double off = xray_length(xray_sub(shown.eye[e].at, eye.at));
    if (off > worst) worst = off;
    CHECK(fabsf(tanf(-shown.fov[e].angleLeft) - fake_eyes[e].left) < 1e-4f);
    CHECK(shown.rect[e].offset.x == e * 1440 && shown.rect[e].extent.width == 1440 && shown.rect[e].extent.height == 1440);
  }
}

// To be called first in a scenario: `shown` is of the tick before, for the pictures sent until then.
static void follow(void) {
  static XroomPose pending;
  static bool pending_live;
  if (tick == 1) expects = false, pending_live = false;
  if (pending_live) expected = pending, expects = true;
  check_picture();
  if (guest.sent_live) pending = guest.really, pending_live = true;
}

static void turning(void) {
  follow();
  const float t = tick / 90.0f;
  CHECK(java.heads == 0 || tick > 16);
  if (tick < 90) {
    // visionOS starts: the host's words, in black with the room switched off, and none of its picture.
    if (tick > 2) CHECK(!shown.room && !shown.picture && words() == kXsceneStarting && only_leave());
    return;
  }
  if (tick == 90) ready();
  if (tick == 91 + 45) CHECK(shown.picture && !shown.picture_locked && shown.opacity == 1 && !shown.room && shown.quads == 0);
  if (tick > 140) {
    world.head.turn = xroom_facing(30 * RAD + 1.2f * sinf(t * 1.5f), -5 * RAD + 0.2f * sinf(t));
    world.head.at = xray_v3(2 + 0.4f * sinf(t), 1.6f + 0.05f * sinf(3 * t), -1 + 0.3f * cosf(t));
    world.velocity = xray_v3(0.4f, 0, 0);
    CHECK(shown.picture && shown.opacity == 1);  // such gaps are none to fade for
    // The pose is for when the frame is seen, in CLOCK_MONOTONIC.
    CHECK(java.head_time == fake_now - FAKE_PERIOD + 2 * FAKE_PERIOD);
    CHECK(java.head_flags == 0);
  }
  // Recentres, with the head somewhere else each time. No picture moves by them, on its way or not.
  if (tick == 300 || tick == 600)
    world_recentre((XroomPose){xroom_facing(tick == 300 ? -1.0f : 2.2f, 0), xray_v3(tick * 0.002f, 1.5f, 0.3f)}, true);
  if (tick == 900) {
    // The room's axes are those LOCAL had at the start, still.
    const XroomPose first = {xroom_facing(20 * RAD, 0), {1.9f, 1.55f, -1.1f}};
    const XroomPose sent = {{java.head[3], java.head[4], java.head[5], java.head[6]}, {java.head[0], java.head[1], java.head[2]}};
    CHECK(xroom_angle(xroom_compose(first, sent).turn, guest.past[(guest.at - 1) % 16].really.turn) < 0.05f);
    const XrayV3 v = xray_rotate(first.turn, xray_v3(java.head[7], java.head[8], java.head[9]));
    CHECK(close_to(v, xray_v3(0.4f, 0, 0), 1e-3f));
    stop();
  }
}

// A Meta Quest 3's runtime: its name makes the host choose Meta's bindings and refresh rate, and nothing of PICO's.
static void meta_quest(void) {
  if (tick == 1) {
    CHECK(g.runtime_meta && g.has_touch_plus && !g.has_bd_controller);
    CHECK(world.touch_plus_on);
    CHECK(fake_profile_suggested("/interaction_profiles/meta/touch_controller_plus"));
    CHECK(fake_profile_suggested("/interaction_profiles/oculus/touch_controller"));
    CHECK(!fake_profile_suggested("/interaction_profiles/bytedance/pico4_controller"));
    CHECK(world.rate_requests == 1 && world.rate_asked > 89.9f && world.rate_asked < 90.1f);
  }
  if (tick == 20) stop();
}

// What the log says of the strip a turn leaves empty: how far the head is from the pose of the picture on
// show, and how often a picture is shown again. 60 degrees a second, a picture every five XR frames.
static void measured(void) {
  if (tick == 20) ready();
  if (tick > 100) {
    world.head.turn = xroom_facing((tick - 100) * (60 / 90.0f) * RAD, 0);
    world.turning = xray_v3(0, 60 * RAD, 0);
  }
  if (tick == 150) {
    g_pace.turns = g_pace.repeats = g_pace.longest = 0;
    g_pace.moving_far = g_pace.moving_stale = 0;
    memset(g_pace.turned, 0, sizeof g_pace.turned), memset(g_pace.speed, 0, sizeof g_pace.speed);
  }
  if (tick == 150) g_pace.pictures = g_pace.posed = 0, g_pace.stood_ns = 0;
  if (tick == 200) {
    CHECK(g_pace.turns == 50 && g_pace.repeats == 40 && g_pace.longest == 4);
    // Quick, and more than 3 degrees from the picture's pose: the guest's five frames, and those of its way here.
    CHECK(g_pace.speed[2] == 50 && g_pace.turned[2] == 50 && !g_pace.turned[0] && !g_pace.turned[1]);
    CHECK(g_pace.moving_far == 50 && !g_pace.moving_stale);
    CHECK(g_pace.pictures == 10 && g_pace.posed == 10 && g_pace.stood_ns == 0);
    guest.busy = true;
  }
  // A visionOS that is busy goes on handing over the picture it has: as many frames, and no new pose.
  if (tick == 215) {
    CHECK(g_pace.moving_far == 65 && g_pace.moving_stale >= 5 && g_pace.moving_stale <= 10);
    CHECK(g_pace.pictures == 13 && g_pace.posed == 10 && g_pace.stood_ns >= 14 * FAKE_PERIOD);
    stop();
  }
}

// A burst of swaps all drawn from the same pose. The room can change coordinates
// and a picture can arrive without a certain match. Neither moves the old eyes.
static void old_picture(void) {
  static XroomPose eyes[2];
  if (tick == 20) ready();
  if (tick == 140) {
    CHECK(shown.picture && !shown.picture_locked);
    memcpy(eyes, shown.eye, sizeof eyes);
    guest.busy = true;
    guest.every = 1;
  }
  if (tick > 140 && tick <= 620) {
    world.head.turn = xroom_facing((30 + 20 * sinf(tick / 41.0f)) * RAD, -5 * RAD);
    if (tick == 315) world_recentre((XroomPose){xroom_facing(-0.9f, 0), {0.5f, 0, 0}}, true);
    guest.flat = tick == 380;  // no view for the next image
    CHECK(shown.picture && !shown.picture_locked);
    for (int i = 0; i < 2; ++i) CHECK(same_pose(shown.eye[i], eyes[i]));
  }
  if (tick == 620) {
    guest.busy = false;
    stop();
  }
}

// visionOS hangs: its picture is gone in half a second, and the room is there, or black with the room switched off, with
// the words and Leave.
static int hang_at, gone_after;
static void hang(void) {
  if (tick == 20) ready();
  if (tick == 200) {
    CHECK(shown.picture);
    guest.draws = false;
    hang_at = tick, gone_after = 0;
  }
  if (tick <= 200) return;
  // The wearer turns meanwhile; the poses still go out.
  if (tick < 300) world.head.turn = xroom_facing(30 * RAD + (tick - 200) * 0.01f, 0);
  if (!shown.picture && !gone_after) gone_after = tick - hang_at;
  if (tick > 200 + 47) CHECK(!shown.picture && shown.room == wants_room);
  if (tick == 200 + 90 * 3) CHECK(words() == kXsceneSilent && only_leave());
  world.eyes = world.hand[1] = tick > 300;
  world.looks_at = xray_v3(1.4f, 1.7f, -3);
  world.hand_at[1] = xray_v3(2, 1.2f, -1.3f);
  // visionOS is told of no hand while the wearer does not see what it would do.
  if (tick > 302) CHECK(!(java.input_flags & (kXvisLeft | kXvisRight)));
  world.pinch[1] = tick >= 400 && tick < 410;
  if (tick == 420) {
    CHECK(java.exits == 0 && java.homes == 0);
    CHECK(!(java.input_flags & kXvisRightPinch));  // visionOS heard nothing of it
    stop();
  }
}

// Whoever sees no visionOS gets out, as it starts and as it hangs: a look at Leave and a held pinch of either hand, or a
// held controller's trigger. A pinch elsewhere is nothing, nor is one that was closed as the button came, one that comes right
// after it, or a short one: that makes the button say how, and a held one fills it.
static bool leave_starts, leave_wand;
static int leave_hand;
static void leaves(void) {
  static XrayV3 at;
  const int h = leave_hand, from = leave_starts ? 0 : 300;
  if (tick == 1 && !leave_starts) ready();
  if (tick == 200 && !leave_starts) guest.draws = false;
  if (tick == 199 && !leave_starts) CHECK(shown.picture && !button_at(kXbtnLeave, &at));
  const int t = tick - from;
  if (t < 100) {  // held on from before
    if (!leave_wand && !leave_starts && tick > 180) world.hand[h] = true, world.hand_at[h] = xray_v3(2, 1.2f, -1.3f), world.pinch[h] = true;
    return;
  }
  if (t == 100) CHECK(only_leave() && button_at(kXbtnLeave, &at) && !java.exits);
  world.eyes = !leave_wand;
  world.looks_at = t < 200 ? xray_v3(at.x, at.y + 1, at.z) : at;
  const bool closed = (t >= 150 && t < 160) || (t >= 220 && t < 230) || (t >= 300 && t < 310) || t >= 700;
  if (leave_wand) {
    world.wand[h] = true;
    world.wand_pose[h] = world_view((XroomPose){{0, 0, 0, 1}, {2.2f, 1.3f, -1.2f}}, world.looks_at);
    world.trigger[h] = closed ? 1 : 0;
  } else {
    world.hand[h] = true, world.hand_at[h] = xray_v3(2, 1.2f, -1.3f), world.pinch[h] = closed;
  }
  int look = -1, filled = 0;
  for (int k = 0; k < shown.quads; ++k)
    if (is_button(k, kXbtnLeave)) {
      const int row = shown.quad[k].rect.offset.y / BUTTON_PIXELS_TALL;
      if (row == 3) filled = shown.quad[k].rect.extent.width;
      else look = row;
    }
  if (t == 295) CHECK(look == (leave_starts ? 2 : 1) && !filled);  // as it starts the button is there for longer, and hears the second one
  if (t == 330) CHECK(!java.exits && look == 2 && !filled && log_has("was not held for long enough"));
  if (t == 699) CHECK(!java.exits && look == 1 && !filled);  // it has stopped saying so
  if (t == 700 + 68) CHECK(!java.exits && look == 1 && filled > 200 && filled < 300);  // half of it
  if (t == 700 + 150) {
    CHECK(java.exits == 1 && !java.homes && !(java.input_flags & (kXvisLeftPinch | kXvisRightPinch)));
    stop();
  }
}

// The wearer walks three metres while an environment covers the room, or with the room switched off: the picture stays as it
// is, and so do the room or the black behind it. The boundary is PICO's to show.
static void walk_off(void) {
  static XrayV3 began;
  static int looks;
  if (tick == 1) fake_alpha = 255;
  if (tick == 20) ready();
  if (tick == 100) began = world.head.at, looks = fake_looks;
  if (tick >= 100 && tick < 370) world.head.at.x = began.x + (tick - 100) / 90.0f;
  if (tick > 100) CHECK(shown.picture && shown.opacity == 1 && shown.room == wants_room && words() == -1);
  if (tick > 100 && !wants_room) CHECK(!world.passthroughs);
  if (tick == 460) {
    CHECK(fake_looks - looks <= 3);  // at the picture's points: every five seconds, no more for a walk
    fake_alpha = -1;
    stop();
  }
}

// The room is switched off, and the wearer walks off while visionOS starts and while it hangs: black stays black. Where the
// headset does not know where the head is, that alone brings the room, until it does again.
static void start_in_black(void) {
  static XrayV3 began;
  if (tick == 1) began = world.head.at;
  const bool hangs = tick >= 1000;
  const int t = hangs ? tick - 1000 : tick;
  if (tick > 1 && tick < 90) CHECK(!shown.room && !world.passthrough_runs && !shown.picture && words() == kXsceneStarting);
  if (tick == 900) ready();
  if (tick == 899) CHECK(!java.pictures);
  if (tick == 990) CHECK(shown.picture && shown.opacity == 1 && !shown.room && java.picture && java.pictures == 1);
  if (tick == 1000) guest.draws = false;
  if (tick == 1185) CHECK(!java.picture && java.pictures == 2);
  if (t >= 100 && t < 235) world.head.at.x = began.x + (t - 100) / 90.0f;
  if (t > 50 && t < 600) CHECK(!shown.room && !world.passthrough_runs && !shown.picture);
  const int says = hangs ? kXsceneSilent : kXsceneStarting;
  if (tick < 640 || tick > 650) CHECK(world.passthroughs == (tick > 650));  // one, when it is needed for the first time
  if (t > 270 && t < 400) CHECK(words() == says && only_leave());
  if (t >= 600 && t < 700) world.tracked = false;
  if (t > 602 && t < 640) CHECK(!shown.room);
  if (t > 650 && t < 700) CHECK(shown.room && world.passthrough_runs && !shown.picture);
  if (t == 700) world.tracked = true;
  if (t > 704 && t < 800) CHECK(!shown.room && !shown.picture && words() == says);
  if (tick == 1800) stop();
}

// The passthrough is not to be had as it is needed: the runtime's blend mode shows the room, for this wearer too.
static void room_by_blending(void) {
  if (tick > 1 && tick < 140) CHECK(!shown.room && !shown.blend_mode && !shown.picture);
  if (tick == 100) world.tracked = false;
  if (tick > 200) CHECK(!shown.room && shown.blend_mode == world.offers_blend);
  if (tick == 300) stop();
}

// The same with the tracking gone as well and the link deaf: the controller's menu button is Home still.
static void menu(void) {
  if (tick == 20) ready();
  world.wand[0] = true;
  if (tick == 100) world.tracked = false, guest.draws = false, java.deaf = true;
  if (tick == 100 + 47) CHECK(!shown.picture && shown.room);
  if (tick == 100 + 270) CHECK(words() == kXsceneLost);
  world.menu = tick >= 400 && tick < 410;
  if (tick == 409) CHECK(java.homes == 0);
  if (tick >= 430) world.menu = true;  // a long press is none until it is let go
  if (tick == 520) {
    CHECK(java.homes == 1 && java.exits == 0);
    stop();
  }
}

// Eyes and hands in the room, before and after a recentre.
static void input(void) {
  if (tick == 20) ready();
  if (tick < 100) return;
  const XroomPose first = {xroom_facing(20 * RAD, 0), {1.9f, 1.55f, -1.1f}};
  world.eyes = world.hand[1] = true;
  world.looks_at = tick < 200 ? xray_v3(1.4f, 1.7f, -3) : xray_v3(2.4f, 1.5f, -3);
  world.hand_at[1] = xray_v3(2.1f + (tick > 230 ? (tick - 230) * 0.002f : 0), 1.2f, -1.4f);
  if (tick == 150) world_recentre((XroomPose){xroom_facing(2, 0), {0, 1.5f, 0}}, true);
  // The pinch closes a frame after the eyes went on: it is meant for where they were.
  world.pinch[1] = tick >= 201 && tick < 280;
  if (tick == 199 || tick == 270 || tick == 330) {
    CHECK(java.input_flags == (kXvisRoom | kXvisWearers | kXvisRight | (tick == 270 ? kXvisRightPinch : 0)));
    const float* f = java.input;
    const XrayV3 along = xray_rotate(first.turn, xray_v3(f[3], f[4], f[5]));
    const XrayV3 to = xray_normalize(xray_sub(tick < 300 ? xray_v3(1.4f, 1.7f, -3) : xray_v3(2.4f, 1.5f, -3), world.head.at));
    CHECK(close_to(along, to, 0.01f));
    CHECK(close_to(xroom_point(first, xray_v3(f[0], f[1], f[2])), world.head.at, 1e-3f));
    const XrayV3 hand = xroom_point(first, xray_v3(f[6], f[7], f[8]));
    // A drag goes further than the hand (XVIS_REACH).
    CHECK(tick == 270 ? hand.x > world.hand_at[1].x + 0.05f : close_to(hand, world.hand_at[1], 5e-3f));
  }
  if (tick == 331) world.eyes = false;
  world.hand[1] = tick < 332;
  if (tick == 340) {
    stop();
  }
}

// ---- the tracking for arkitd (xr_record.h) ----

static void want(int kinds) { Java_dev_pision_app_XrHost_nativeWantTracking(&fake_env, NULL, kinds); }
static XroomPose of_record(IdtrPose p) {
  return (XroomPose){{p.orientation[0], p.orientation[1], p.orientation[2], p.orientation[3]},
                     {p.position[0], p.position[1], p.position[2]}};
}
static bool all_zero(const void* p, size_t n) {
  for (size_t i = 0; i < n; ++i)
    if (((const uint8_t*)p)[i]) return false;
  return true;
}
static bool no_hands(void) { return all_zero(java.record.hands, sizeof java.record.hands); }
static bool no_gaze(void) { return all_zero(&java.record.gaze, sizeof java.record.gaze); }

static const XroomPose* record_axes;  // the host's room in the physical one
static void hands_hold(const IdtrRecord* r) {
  for (int h = 0; h < 2; ++h) {
    const IdtrHand* a = &r->hands[h];
    // The turning is not the runtime's: the host works it out, but for the moment the room jumps.
    CHECK((a->flags & 3) == (kIdtrHandTracked | kIdtrWristVelocity));
    CHECK((a->flags & kIdtrWristAngularVelocity || (tick > 328 && tick < 336)));
    CHECK(xray_length(xray_v3(a->angular_velocity[0], a->angular_velocity[1], a->angular_velocity[2])) < 1e-2f);
    for (int j = 0; j < kIdtrJoints; ++j) {
      const IdtrJoint* k = &a->joints[j];
      if (j == XR_HAND_JOINT_LITTLE_TIP_EXT || j == XR_HAND_JOINT_RING_TIP_EXT) {
        CHECK(all_zero(k, sizeof *k));
        continue;
      }
      const XroomPose is = {{0, 0, 0, 1}, xray_add(world.hand_at[h], xray_v3(0.001f * j, 0, 0))};
      CHECK(k->flags == 15 && k->radius == 0.01f && same_pose(xroom_compose(*record_axes, of_record(k->pose)), is));
      CHECK(fabsf(xray_length(xray_sub(xroom_compose(*record_axes, of_record(k->pose)).at, is.at))) < 2e-4f);
    }
    const XrayV3 v = xray_rotate(record_axes->turn, xray_v3(a->velocity[0], a->velocity[1], a->velocity[2]));
    CHECK(close_to(v, xray_v3(XR_HAND_JOINT_WRIST_EXT, 0, 0), 1e-3f));
  }
}

// Each kind only while it is asked for, the axes those of the head's pose, and what is not known zero.
static void tracking(void) {
  static XroomPose axes;
  static uint32_t room;
  static int then, reads;
  static uint32_t number;
  const IdtrRecord* r = &java.record;
  const bool worn = world.presence == 1;
  if (tick == 1) {
    axes = (XroomPose){xroom_facing(20 * RAD, 0), {1.9f, 1.55f, -1.1f}}, record_axes = &axes;
    world.hand_reads = world.gaze_reads = 0;
    world.joints_apart = true;
    want(0);  // as ikernel does with a new connection
  }
  if (tick == 20) ready();
  world.eyes = true;
  world.looks_at = xray_v3(1.4f, 1.7f, -3);
  world.hand[0] = world.hand[1] = tick < 260 || tick >= 300;
  world.hand_at[0] = xray_v3(1.8f, 1.2f, -1.4f), world.hand_at[1] = xray_v3(2.1f, 1.2f, -1.4f);
  world.pinch[1] = (tick >= 201 && tick < 300) || (tick >= 310 && tick < 320);
  world.velocity = xray_v3(0.1f, 0, 0), world.turning = xray_v3(0, 0.2f, 0);
  if (java.records && !(r->flags & kIdtrLast)) {
    CHECK(r->magic == kIdtrMagic && r->version == 1 && r->size == sizeof *r && r->number > 0);
    CHECK(r->time_ns == (uint64_t)(fake_now + 1 * FAKE_PERIOD) || !atomic_load(&g.tracking_wanted));
    CHECK(r->flags == (worn ? kIdtrWornKnown | kIdtrWorn : 0) || tick > 440);
    CHECK(java.heads_then == java.heads || !atomic_load(&g.tracking_wanted));    // after the head's pose
    CHECK(java.inputs_then == java.inputs || !atomic_load(&g.tracking_wanted));  // and the input
  }
  if (tick == 100) {
    CHECK(!java.records && !world.hand_reads && !world.gaze_reads && java.inputs > 0);
    want(kIdtrHead);
  }
  if (tick == 110) {
    CHECK(java.records == 10 && r->kinds == kIdtrHead && r->state == kIdtrStateNormal);
    CHECK(r->head_flags == 63 && same_pose(xroom_compose(axes, of_record(r->head)), world.head));
    CHECK(close_to(xray_rotate(axes.turn, xray_v3(r->velocity[0], r->velocity[1], r->velocity[2])), world.velocity, 1e-4f));
    CHECK(close_to(xray_rotate(axes.turn, xray_v3(r->angular_velocity[0], r->angular_velocity[1], r->angular_velocity[2])),
                   world.turning, 1e-4f));
    CHECK(fabsf(r->display_rate - 90) < 0.01f && no_hands() && no_gaze() && !world.hand_reads && !world.gaze_reads);
    want(kIdtrHead | kIdtrHands);
  }
  if (tick == 130) {
    CHECK(java.records == 30 && r->kinds == 3 && no_gaze() && !world.gaze_reads && world.hand_reads == 40);
    hands_hold(r);
    CHECK(r->hands[0].found == 1 && r->hands[1].found == 1 && !r->hands[1].pinches);
    CHECK(!(r->hands[1].flags & (kIdtrPinching | kIdtrPinchCutOff | kIdtrStrengthKnown)));
    want(kIdtrHead | kIdtrGaze);
  }
  // Its samples are fresh, then old: counted beside each other for the log.
  if (tick == 150) {
    CHECK(record_.with_gaze == 20 && !record_.old_gaze && !record_.untold_gaze);
    world.gaze_late = 150000000;
  }
  if (tick == 160) {
    CHECK(record_.with_gaze == 30 && record_.old_gaze == 10 && !record_.untold_gaze);
    world.gaze_late = 0;
  }
  if (tick == 150) {
    CHECK(r->kinds == 5 && no_hands() && world.hand_reads == 40 && world.gaze_reads == 20 && r->gaze.flags == 15);
    const XrayV3 along = xray_rotate(axes.turn, xray_v3(r->gaze.direction[0], r->gaze.direction[1], r->gaze.direction[2]));
    CHECK(close_to(along, xray_normalize(xray_sub(world.looks_at, world.head.at)), 1e-3f));
    CHECK(close_to(xroom_point(axes, xray_v3(r->gaze.origin[0], r->gaze.origin[1], r->gaze.origin[2])), world.head.at, 1e-3f));
    CHECK(r->gaze.sample_ns < r->made_ns && r->gaze.sample_ns > r->made_ns - 40000000);
    want(kIdtrHead | kIdtrHands | kIdtrGaze);
  }
  // A runtime that tells no velocities, and holds the hand from shortly after the moment on.
  if (tick == 180) {
    world.no_speeds = true;
    world.hand_goes = xray_v3(0.3f, -0.4f, 0.1f), world.hand_turns = xray_v3(1, 2, -3);
  }
  if (tick >= 180 && tick < 190) world.hand_from = (XrTime)r->time_ns + FAKE_XR_AHEAD + FAKE_PERIOD;
  if (tick == 190) {
    for (int h = 0; h < 2; ++h) {
      const IdtrHand* a = &r->hands[h];
      CHECK((a->flags & 7) == (kIdtrHandTracked | kIdtrWristVelocity | kIdtrWristAngularVelocity));
      CHECK(close_to(xray_rotate(axes.turn, xray_v3(a->velocity[0], a->velocity[1], a->velocity[2])), world.hand_goes, 2e-3f));
      CHECK(close_to(xray_rotate(axes.turn, xray_v3(a->angular_velocity[0], a->angular_velocity[1], a->angular_velocity[2])),
                     world.hand_turns, 2e-2f));
    }
    world.no_speeds = false, world.hand_goes = world.hand_turns = xray_v3(0, 0, 0);
  }
  // ikernel is told that the natural input is the same eyes and fingers.
  if (tick > 101 && tick < 330 && java.input_flags >= 0) CHECK(java.input_flags & kXvisWearers);
  if (tick == 170) CHECK(r->kinds == 7 && !no_hands() && !no_gaze() && r->hands[0].found == 2);
  // The pinch is the one the natural input tells.
  if (tick > 170 && tick < 330) CHECK(!!(r->hands[1].flags & kIdtrPinching) == !!(java.input_flags & kXvisRightPinch));
  if (tick == 250) CHECK(r->hands[1].pinches == 1 && r->hands[1].flags & kIdtrPinching && !r->hands[0].pinches);
  if (tick == 262) CHECK(!(r->hands[1].flags & kIdtrHandTracked) && all_zero(r->hands[1].joints, sizeof r->hands[1].joints));
  if (tick == 295) CHECK(r->hands[1].flags == kIdtrPinchCutOff && r->hands[1].pinches == 1);
  if (tick == 305) CHECK(r->hands[1].found == 3 && r->hands[1].flags & kIdtrPinchCutOff);
  if (tick == 315) CHECK(r->hands[1].pinches == 2 && !(r->hands[1].flags & kIdtrPinchCutOff));
  if (tick == 325) CHECK(!(r->hands[1].flags & (kIdtrPinching | kIdtrPinchCutOff)) && r->hands[1].pinches == 2);
  // A recentre the runtime tells of changes nothing; one it does not explain is another room.
  if (tick == 330) room = r->room, world_recentre((XroomPose){xroom_facing(2, 0), {0, 1.5f, 0}}, true);
  if (tick > 330 && tick < 360) {
    CHECK(r->room == room && same_pose(xroom_compose(axes, of_record(r->head)), world.head));
    if (r->hands[0].flags) hands_hold(r);
  }
  if (tick == 360) world.tracked = false, world_recentre((XroomPose){xroom_facing(1, 0), {0.3f, 1.5f, 0}}, false);
  if (tick == 380) {  // the head's pose cannot go out, so neither can what lies in the new room
    CHECK(r->state == kIdtrStateLost && !r->head_flags && r->room == room && no_hands() && no_gaze());
    CHECK(all_zero(&r->head, sizeof r->head));
    world.tracked = true;
  }
  if (tick == 390) CHECK(java.jumped && r->room == room + 1 && r->state == kIdtrStateNormal && !no_hands());
  if (tick == 390) world.guessed = true;
  if (tick == 395) CHECK(r->state == kIdtrStateLimited && r->head_flags == (63 & ~12));
  if (tick == 395) world.no_place = true;
  if (tick == 400) {
    CHECK(r->state == kIdtrStateLimited && !(r->head_flags & kIdtrPositionValid) && all_zero(r->head.position, 12));
    world.no_place = world.guessed = false;
    number = r->number;
  }
  if (tick == 410) {
    CHECK(r->number == number + 10);
    want(0);
  }
  if (tick == 411) then = java.records, reads = world.hand_reads + world.gaze_reads;
  if (tick == 430) {
    CHECK(java.records == then && world.hand_reads + world.gaze_reads == reads && !java.lasts);
    want(7);
  }
  if (tick == 440) world_worn(false);
  if (tick == 443) CHECK(r->flags == (worn ? kIdtrWornKnown : 0) && !java.lasts);
  // Taken off, and the session stops: the last record says so. What the runtime says then goes out in one of its own. And
  // on again.
  if (tick == 450) {
    world_state(XR_SESSION_STATE_STOPPING), world_worn(true), world_worn(false);
    world_state(XR_SESSION_STATE_READY), world_state(XR_SESSION_STATE_FOCUSED);
  }
  if (tick == 460) {
    const uint32_t off = kIdtrLast | (worn ? kIdtrWornKnown : 0), on = kIdtrLast | kIdtrWornKnown | kIdtrWorn;
    CHECK(java.lasts == (worn ? 3 : 1) && java.last_flags[0] == off);
    if (worn) CHECK(java.last_flags[1] == on && java.last_flags[2] == off);
    CHECK(r->flags == (on & ~kIdtrLast) * worn && r->state == kIdtrStateNormal);
    world.turning = xray_v3(0, 0, 0);
    world.joints_apart = false;
    stop();
  }
}

// The head between the frames (xr_motion.h): always in the room it says, whenever it is looked for.
static void motion(void) {
  static XroomPose axes;
  static uint32_t room;
  static int quiet;
  const struct MotionSample* m = &motion_.sample;
  if (tick == 1) axes = world.local, want(0), quiet = 0;
  if (tick == 10) CHECK(!motion_look());  // nobody asks, and nothing is shown
  if (tick == 15) want(kIdtrHead | kIdtrNow);
  if (tick == 18) CHECK(!motion_look());  // visionOS draws nothing for the head yet
  if (tick == 20) ready();
  world.head.turn = xroom_facing(0.5f * sinf(tick * 0.05f), 0);
  world.velocity = xray_v3(0.1f, 0, 0), world.turning = xray_v3(0, 0.2f, 0);
  const bool looked = motion_look();
  if ((tick > 40 && tick < 100) || (tick >= 140 && tick < 200)) CHECK(looked);
  if (looked) {
    CHECK(m->magic == 0x4e485849 && m->time_ns == (uint64_t)fake_now && m->flags == 63);
  }
  // The runtime tells the first jump: the room stays where it is, before it, at it and after it.
  if (tick == 60) room = m->room, world_recentre((XroomPose){xroom_facing(2, 0), {0, 1.5f, 0}}, true);
  if (tick > 40 && tick < 100) CHECK(same_pose(xroom_compose(axes, of_record(m->head)), world.head) && (tick < 60 || m->room == room));
  // The second one it does not explain. No place in the new room under the old number, and none the other way round.
  if (tick == 100) world_recentre((XroomPose){xroom_facing(1, 0), {0.3f, 1.5f, 0}}, false);
  if (tick >= 100 && tick < 140) {
    quiet += !looked;
    if (looked) CHECK((m->room == room) == same_pose(xroom_compose(axes, of_record(m->head)), world.head));
    if (looked) CHECK(m->room == room || m->room == room + 1);
  }
  if (tick == 140) CHECK(m->room == room + 1 && quiet < 8);
  if (tick == 200) world.tracked = false;
  if (tick == 205) CHECK(!looked || !(m->flags & (kIdtrPositionTracked | kIdtrOrientationTracked)));
  if (tick == 210) world.tracked = true, want(kIdtrHead);
  if (tick == 212) CHECK(!looked);
  if (tick == 213) want(kIdtrHead | kIdtrNow);
  if (tick == 220) CHECK(looked);
  if (tick == 230) {
    world.velocity = world.turning = xray_v3(0, 0, 0);
    stop();
  }
}

// Asked, but ikernel has no such service: nothing.
static void not_offered(void) {
  if (tick == 20) ready();
  if (tick == 1) world.hand_reads = 0;
  if (tick == 50) want(7);
  world.hand[0] = world.eyes = true;
  if (tick == 150) {
    CHECK(java.heads > 0 && !java.records && !world.hand_reads);
    stop();
  }
}

// A drag with the settings' reach: the hand's way, times the factor for its distance from the head, and
// neither a hand that is not seen for a moment nor fingers half open as it is back end it.
static void reach(void) {
  static float held;
  if (tick == 20) ready();
  if (tick < 100) return;
  const XroomPose first = {xroom_facing(20 * RAD, 0), {1.9f, 1.55f, -1.1f}};
  const bool lost = tick >= 260 && tick < 270;
  world.eyes = true;
  world.looks_at = xray_v3(1.4f, 1.7f, -3);
  world.hand[1] = !lost;
  world.hand_at[1] = xray_v3(2.1f + (tick > 230 ? fminf(tick - 230, 20) * 0.005f : 0), 1.2f, -1.4f);
  world.pinch[1] = tick >= 201 && tick < 300;
  const XrayV3 at = xroom_point(first, xray_v3(java.input[6], java.input[7], java.input[8]));
  if (tick == 259) {
    held = at.x - 2.1f;
    CHECK(held > 0.25f && held < 0.1f * XVIS_CONTENT / XVIS_HAND_NEAR);
  }
  if (tick >= 259 && tick < 295) CHECK(java.input_flags == (kXvisRoom | kXvisWearers | kXvisRight | kXvisRightPinch));
  if (tick >= 259 && tick < 275) CHECK(fabsf(at.x - 2.1f - held) < 0.03f);
  if (tick == 310) {
    CHECK(java.input_flags == (kXvisRoom | kXvisWearers | kXvisRight) && close_to(at, world.hand_at[1], 5e-3f));
    stop();
  }
}

// Taps by fingers that do not spread, and a hand at rest with its tips together, beside a runtime that says how far the
// fingers are closed: every tap is one, and the rest is called off and holds nothing.
static void resting(void) {
  const IdtrRecord* r = &java.record;
  static int taps, held;
  if (tick == 1) taps = held = 0;
  if (tick == 20) ready();
  world.eyes = world.hand[0] = world.hand[1] = world.tells_strength = true;
  world.looks_at = xray_v3(1.4f, 1.7f, -3);
  world.hand_at[0] = xray_v3(1.8f, 1.2f, -1.4f), world.hand_at[1] = xray_v3(2.1f, 1.2f, -1.4f);
  g.hand_profile[0] = g.hand_profile[1] = true;
  if (tick == 100) want(kIdtrHead | kIdtrHands);
  const int in = tick - 200, at = in >= 0 && in < 90 ? in % 30 : 29;
  world.tips[1] = at < 12 ? 0.008f : 0.025f;
  world.trigger[1] = at >= 3 && at < 15 ? 1 : 0.2f;  // three frames late
  world.tips[0] = tick < 320 ? 0.06f : 0.012f, world.trigger[0] = 0;
  const int right = java.input_flags >= 0 && java.input_flags & kXvisRightPinch, left = java.input_flags >= 0 && java.input_flags & kXvisLeftPinch;
  static int before;
  if (tick > 200 && right && !before) ++taps;
  before = right;
  if (tick > 320 && left) ++held;
  if (tick == 310) CHECK(taps == 3 && r->hands[1].pinches == 3 && !(r->hands[1].flags & (kIdtrPinching | kIdtrPinchCutOff)));
  if (tick == 325) CHECK(r->hands[0].flags & kIdtrPinching);
  if (tick == 340) CHECK(!(r->hands[0].flags & kIdtrPinching) && r->hands[0].flags & kIdtrPinchCutOff);
  if (tick == 500) {
    CHECK(held >= 8 && held <= 12 && taps == 3 && r->hands[0].pinches == 1);
    memset(world.tips, 0, sizeof world.tips), world.tells_strength = false, world.trigger[0] = world.trigger[1] = 0;
    stop();
  }
}

// A controller points from its first pull, and visionOS gets it as a look and a pinch.
static void controller(void) {
  if (tick == 20) ready();
  if (tick < 100) return;
  world.wand[1] = true;
  world.wand_pose[1] = world_view((XroomPose){{0, 0, 0, 1}, {2.2f, 1.3f, -1.2f}}, xray_v3(1.5f, 1.5f, -3));
  world.trigger[1] = tick >= 150 && tick < 180 ? 1 : 0;
  if (tick == 149) CHECK(shown.quads == 0 && !(java.input_flags & kXvisRight));
  if (tick == 170 || tick == 200) {
    const XroomPose first = {xroom_facing(20 * RAD, 0), {1.9f, 1.55f, -1.1f}};
    CHECK(java.input_flags == (kXvisRoom | kXvisRight | (tick == 170 ? kXvisRightPinch : 0)));
    CHECK(close_to(xroom_point(first, xray_v3(java.input[0], java.input[1], java.input[2])), world.wand_pose[1].at, 1e-3f));
    CHECK(shown.quads == 1);  // the mark on its ray
  }
  if (tick == 210) stop();
}

// The buttons below while visionOS shows: Home, by looking down.
static void look_down(void) {
  if (tick == 20) ready();
  if (tick < 100) return;
  XrayV3 at;
  CHECK(!button_at(kXbtnHome, &at) || tick > 100);
  world.head.turn = xroom_facing(30 * RAD, -45 * RAD);
  if (tick < 110) return;
  CHECK(shown.picture && button_at(kXbtnHome, &at));
  const XrayV3 d = xray_normalize(xray_sub(at, world.head.at));
  CHECK(asinf(d.y) < -60 * RAD);
  world.eyes = world.hand[0] = true;
  world.hand_at[0] = xray_v3(1.8f, 1.2f, -1.4f);
  world.looks_at = at;
  world.pinch[0] = tick >= 150 && tick < 160;
  if (tick == 170) {
    CHECK(java.homes == 1 && java.exits == 0 && !(java.input_flags & kXvisLeftPinch));
    stop();
  }
}

// Home View, held: visionOS recentres once the head is up again, and that pinch is no Home. The field says so meanwhile.
// With `stays` the head stays down, and nothing comes of it.
static bool stays;
static int home_look(void) {
  for (int k = 0; k < shown.quads; ++k)
    if (is_button(k, kXbtnHome)) return shown.quad[k].rect.offset.y / BUTTON_PIXELS_TALL;
  return -1;
}
static void home_held(void) {
  if (tick == 20) ready();
  if (tick < 100) return;
  static XrayV3 at;
  const bool raised = !stays && tick >= 300;
  world.head.turn = xroom_facing(30 * RAD, raised ? 0 : -45 * RAD);
  if (tick < 110) return;
  if (tick == 110) CHECK(button_at(kXbtnHome, &at));
  world.eyes = world.hand[0] = true;
  world.hand_at[0] = xray_v3(1.8f, 1.2f, -1.4f);
  world.looks_at = at;
  world.pinch[0] = tick >= 150 && tick < 250;
  if (tick > 112 && tick < 200) CHECK(home_look() == 1);
  if (tick > 210 && tick < 300) CHECK(home_look() == 2);
  CHECK(java.homes == 0 && !(java.input_flags & kXvisLeftPinch));
  if (tick < 300) CHECK(java.downs == 0);
  if (!stays && tick == 335) CHECK(java.downs == 1 && java.ups == 0);
  if (!stays && tick == 460) CHECK(java.downs == 1 && java.ups == 1);
  if (tick == 1300) {
    CHECK(java.downs == !stays && java.ups == !stays && java.exits == 0);
    if (stays) CHECK(home_look() == 1);
    stop();
  }
}

// visionOS's crown: the field beside Home, held, and the hand moved while the eyes go up
// to the dial. visionOS hears the eyes meanwhile and no pinch, also none after a call-off.
static bool with_wand;
static void crown(void) {
  if (tick == 20) ready();
  if (tick < 100) return;
  static XrayV3 field, dial, from;
  static float before;
  const XrayV3 right = xray_rotate(xroom_facing(30 * RAD, 0), xray_v3(1, 0, 0));
  if (tick < 200) world.head.turn = xroom_facing(30 * RAD, -45 * RAD);
  if (tick < 110) return;
  if (tick == 110) {
    CHECK(button_at(kXbtnImmersion, &field));
    from = xray_v3(1.9f, 1.2f, -1.4f);
    dial = xray_add(world.head.at, xray_rotate(xroom_facing(30 * RAD, 10 * RAD), xray_v3(0, 0, -2)));
  }
  // At 200 the head comes up; from 220 to 310 the hand goes 20 cm to the right, then rests.
  if (tick == 200) world.head.turn = xroom_facing(30 * RAD, 5 * RAD);
  const float way = tick < 220 ? 0 : tick < 310 ? (tick - 220) / 90.0f * 0.2f : 0.2f;
  const XrayV3 hand = xray_add(from, xray_scale(right, way));
  const bool closed = tick >= 150 && tick < 420;
  world.eyes = true;
  world.looks_at = tick < 200 ? field : dial;
  if (with_wand) {
    world.wand[1] = true;
    world.wand_pose[1] = world_view((XroomPose){{0, 0, 0, 1}, hand}, field);
    world.trigger[1] = tick >= 130 && closed ? 1 : 0;
  } else {
    world.hand[1] = tick < 330 || tick >= 350;  // out of sight for a moment
    world.hand_at[1] = hand;
    world.pinch[1] = closed;
  }
  if (tick == 149) CHECK(java.crowns == 0);
  if (tick > 152 && tick < 190) CHECK(java.crowns > 0 && fabsf(java.notches) < 0.06f);  // the dial opens, and is not moved
  if (tick >= 150) CHECK(!(java.input_flags & (kXvisRightPinch | kXvisLeftPinch)));
  if (tick == 219) before = java.notches;
  if (tick == 320) {
    CHECK(fabsf(java.notches - before - (XCROWN_FIRST + 0.2f / XCROWN_UNIT) / XCROWN_NOTCH) < 0.3f);
    before = java.notches;
    XrayV3 at;
    CHECK(!button_at(kXbtnImmersion, &at));  // out of view, and held all the same
    const XroomPose first = {xroom_facing(20 * RAD, 0), {1.9f, 1.55f, -1.1f}};
    const XrayV3 looks = xray_normalize(xray_sub(dial, world.head.at));
    CHECK(java.input_flags & kXvisRight && !(java.input_flags & kXvisEnded));
    CHECK(close_to(xray_rotate(first.turn, xray_v3(java.input[3], java.input[4], java.input[5])), looks, 0.03f));
  }
  if (tick == 419) CHECK(fabsf(java.notches - before) < 0.06f);
  if (tick == 425) before = (float)java.crowns;
  if (tick == 480) {
    CHECK(java.crowns == (int)before && java.homes == 0 && java.exits == 0);
    stop();
  }
}

// A recentre in the middle moves no hand in the room, so it is no turn. A visionOS that hangs calls it off:
// no turn after it, and the pinch that is still closed is nothing, also once visionOS is back.
static void crown_off(void) {
  if (tick == 20) ready();
  if (tick < 100) return;
  static XrayV3 field;
  static int turns;
  world.head.turn = xroom_facing(30 * RAD, -45 * RAD);
  if (tick < 110) return;
  if (tick == 110) CHECK(button_at(kXbtnImmersion, &field));
  world.eyes = world.hand[1] = true;
  world.looks_at = field;
  world.hand_at[1] = xray_v3(1.9f, 1.2f, -1.4f);
  world.pinch[1] = tick >= 150 && tick < 520;
  if (tick >= 150) CHECK(!(java.input_flags & (kXvisRightPinch | kXvisLeftPinch)));
  if (tick == 200) world_recentre((XroomPose){xroom_facing(35 * RAD, 0), {2.1f, 1.55f, -1.0f}}, true);
  if (tick == 299) CHECK(java.crowns > 8 && fabsf(java.notches) < 0.06f);
  guest.draws = tick < 300 || tick >= 400;
  XrayV3 at;
  if (tick == 390) CHECK(!shown.picture && !button_at(kXbtnHome, &at) && !button_at(kXbtnImmersion, &at));
  if (tick == 390) turns = java.crowns;
  if (tick == 500) CHECK(shown.picture && button_at(kXbtnImmersion, &at));
  if (tick == 560) {
    CHECK(java.crowns == turns && java.homes == 0 && java.exits == 0);
    stop();
  }
}

// A jump the runtime does not tell: the picture goes at once and comes back in the new axes, and
// nothing drawn in the old ones is seen.
static void untold(void) {
  if (tick == 20) ready();
  if (tick == 200) {
    // A small one: a big one the host would notice by the head being far from where the pictures are.
    world_recentre((XroomPose){xroom_facing(35 * RAD, 0), {2.1f, 1.55f, -1.0f}}, false);
  }
  if (tick < 200) return;
  if (tick < 203) CHECK(shown.picture);
  if (shown.picture && !shown.picture_locked && tick >= 203)
    for (int e = 0; e < 2; ++e) CHECK(same_pose(shown.eye[e], xroom_compose(world.head, fake_eyes[e].pose)));
  if (tick == 260) {
    CHECK(java.jumped && java.head_flags == 0 && shown.picture && shown.opacity == 1);
    CHECK(java.downs == 1);  // visionOS is asked for its own as the picture is back
    stop();
  }
}

// Frames drawn for a head far away are no sign of life.
static void deaf(void) {
  if (tick == 20) ready();
  if (tick == 200) java.deaf = true;  // visionOS draws on, but for the last pose that got through
  if (tick > 200 && tick < 300) world.head.turn = xroom_facing(30 * RAD + (tick - 200) * 0.02f, 0);
  if (tick == 199) CHECK(shown.picture);
  if (tick == 440) {  // it went when the head was 46 degrees away; the words come 1.5 s later
    CHECK(!shown.picture && shown.room == wants_room && words() == kXsceneSilent);
    stop();
  }
}

// visionOS's first seconds go with the head, and the change to the room is a new beginning.
static void locked(void) {
  guest.locked = tick < 200;
  if (tick == 20) ready();
  if (tick == 199) CHECK(shown.picture && shown.picture_locked && shown.opacity == 1);
  if (tick == 199) CHECK(same_pose(shown.eye[1], xroom_compose(world.head, fake_eyes[1].pose)));
  if (tick >= 200 && tick < 210) CHECK(!shown.picture || shown.picture_locked || shown.opacity < 1);  // it fades in anew at once
  if (tick == 210) CHECK(shown.picture && !shown.picture_locked && shown.opacity < 1);
  if (tick == 260) {
    CHECK(shown.opacity == 1);
    stop();
  }
}

// A visionOS that does not draw a picture for each eye: a fault, which the log says. Nothing of it shows, and no head goes to it.
static void drawn_flat(void) {
  guest.flat = true;
  if (tick == 20) ready();
  if (tick == 20 + 90 * 3) CHECK(!shown.picture && words() == kXsceneStarting);
  if (tick == 20 + 520) {  // 100 frames
    CHECK(log_has("nothing can show them") && !shown.picture && !shown.room && java.heads == 0);
    stop();
  }
}

// visionOS restarts itself: the words say that it starts, and its head gets no pose before it draws
// for one.
static void restarts(void) {
  static int heads;
  if (tick == 20) ready();
  if (tick == 200) {
    CHECK(shown.picture);
    guest.draws = false;
    Java_dev_pision_app_XrHost_nativeReady(&fake_env, NULL, JNI_FALSE);
  }
  if (tick == 202) {
    heads = java.heads;
    CHECK(!shown.picture && !shown.room && words() == kXsceneStarting);
  }
  if (tick == 500) {
    CHECK(java.heads == heads && words() == kXsceneStarting && only_leave());
    guest.draws = guest.locked = true;
    ++guest.room;
    ready();
  }
  if (tick == 560) CHECK(java.heads > heads && shown.picture && shown.picture_locked && shown.opacity == 1);
  if (tick == 600) guest.locked = false;
  if (tick == 660) {
    CHECK(shown.picture && !shown.picture_locked && shown.opacity == 1);
    stop();
  }
}

// PICO's recentre: visionOS is asked for its own, once, and the head goes on as it was.
static void recentre(void) {
  static XroomPose last;
  if (tick == 20) ready();
  const XroomPose sent = {{java.head[3], java.head[4], java.head[5], java.head[6]}, {java.head[0], java.head[1], java.head[2]}};
  if (tick > 40) CHECK(same_pose(sent, last));
  last = sent;
  if (tick == 100) CHECK(shown.picture && java.downs == 0);
  if (tick == 200) world_recentre((XroomPose){xroom_facing(2, 0), {0, 1.5f, 0}}, true);
  if (tick > 100) CHECK(shown.picture && shown.opacity == 1);
  if (tick == 202) CHECK(java.downs == 0);
  if (tick == 210) CHECK(java.downs == 1 && java.ups == 0);
  // Home on the controller meanwhile would be a second press of the same key.
  world.wand[0] = true;
  world.menu = tick >= 230 && tick < 240;
  if (tick == 300) CHECK(java.ups == 0 && java.homes == 0);
  if (tick == 330) CHECK(java.downs == 1 && java.ups == 1);
  if (tick == 500) {
    CHECK(java.downs == 1 && java.homes == 0);
    stop();
  }
}

// The session ends while the key is down (session() checks that it was let go, and not early).
static void recentre_and_leave(void) {
  if (tick == 20) ready();
  if (tick == 100) world_recentre((XroomPose){xroom_facing(2, 0), {0, 1.5f, 0}}, true);
  if (tick == 110) CHECK(java.downs == 1 && java.ups == 0);
  if (tick == 110) stop();
}
static void recentre_and_doff(void) {
  if (tick == 20) ready();
  if (tick == 100) world_recentre((XroomPose){xroom_facing(2, 0), {0, 1.5f, 0}}, true);
  if (tick == 110) world_state(XR_SESSION_STATE_STOPPING), world_state(XR_SESSION_STATE_EXITING);
}
// Taken off and put on again: the key is up before the session rests, however long that is.
static void recentre_and_don(void) {
  if (tick == 20) ready();
  if (tick == 100) world_recentre((XroomPose){xroom_facing(2, 0), {0, 1.5f, 0}}, true);
  if (tick == 110) {
    CHECK(java.downs == 1 && java.ups == 0);
    world_state(XR_SESSION_STATE_STOPPING), world_state(XR_SESSION_STATE_READY), world_state(XR_SESSION_STATE_FOCUSED);
  }
  if (tick == 112) CHECK(java.ups == 1);
  if (tick == 400) {
    CHECK(java.downs == 1);
    stop();
  }
}
// The display was off, and PICO recentres as it comes on: the picture shows as visionOS has moved its windows, not before.
static void wake(void) {
  static int up;
  if (tick == 20) up = 0, ready();
  if (tick == 100) CHECK(shown.picture && java.downs == 0);
  if (tick == 100) world_state(XR_SESSION_STATE_STOPPING);
  if (tick == 100) world_recentre(world.local, false);
  if (tick == 100) world_state(XR_SESSION_STATE_READY), world_state(XR_SESSION_STATE_FOCUSED);
  XrayV3 at;
  if (tick > 103 && tick < 300) {
    if (java.ups && !up) up = tick;
    if (!up) CHECK(!shown.picture);
    if (up && tick > up + 2) CHECK(shown.picture);
    CHECK(words() == -1 && (!java.downs || !button_at(kXbtnHome, &at)));  // and nothing comes up for that second
  }
  if (tick == 125) CHECK(java.downs == 1 && !java.ups && !shown.picture);
  if (tick == 300) CHECK(java.downs == 1 && java.ups == 1 && shown.picture && shown.opacity == 1);
  if (tick == 300) stop();
}

// It hung while Pision was away: at the return its last pictures come, then none, or the same one again and again. After
// 30 s with a head that moves Java is told, once, and the start picture has its own words until visionOS is there. With
// a head that keeps still it is told only where no picture comes and the runtime says "worn"; else the log says why not.
// Taken off, or with a visionOS that lives, nobody is told.
static bool hang_busy, hang_still, hang_off, hang_lives;
static void hangs_at_return(void) {
  const int back = 300, told = back + 90 * 31;
  static int held;  // the log's lines of a restart held back, before this session
  if (tick == 20) ready(), log_counted[3] = "is not started again for it", held = log_counts[3];
  if (tick == 200) world_state(XR_SESSION_STATE_VISIBLE);
  if (tick == 290 && !hang_lives) hang_busy ? (guest.busy = true) : (guest.draws = false);
  if (tick == back) world_state(XR_SESSION_STATE_FOCUSED);
  if (tick == back + 10 && hang_off) world_worn(false);
  if (tick > 200 && !hang_still) world.head.turn = xroom_facing(30 * RAD + 0.2f * sinf(tick * 0.01f), 0);
  if (tick == back + 90 * 29) CHECK(!java.hangs);
  if (tick < told) return;
  if (tick == told) CHECK(java.hangs == !((hang_still && (hang_busy || world.presence != 1)) || hang_off || hang_lives) && java.old_pictures == (java.hangs && hang_busy));
  if (!java.hangs) {
    if (tick < told + 90 * 60) return;
    CHECK(log_counts[3] - held == !hang_lives);  // why not: once
    stop();
    return;
  }
  // Java's side: it is ended, starts, and is there.
  if (tick == told) Java_dev_pision_app_XrHost_nativeStartsAgain(&fake_env, NULL);
  if (tick == told + 10) guest.draws = false, Java_dev_pision_app_XrHost_nativeReady(&fake_env, NULL, JNI_FALSE);
  if (tick > told + 12 && tick < told + 900) CHECK(!shown.picture && !shown.room && words() == kXsceneAgain);
  if (tick == told + 900) guest.busy = false, guest.draws = true, ready();
  if (tick == told + 1000) CHECK(shown.picture && words() == kXsceneWordsNone && java.hangs == 1);
  if (tick == told + 1010) Java_dev_pision_app_XrHost_nativeReady(&fake_env, NULL, JNI_FALSE);
  if (tick < told + 1100) return;
  CHECK(words() == kXsceneStarting);  // a later start has the usual ones
  stop();
}

// It hangs in the middle of its use, long after its start. The headset is taken off for a moment, and is worn, not and
// worn within a second as it is put on again: Java is told after 10 s of being worn in all. gpu-host lost instead: after
// 30, for visionOS makes its graphics anew.
static bool hang_host, hang_making;
static void hangs_in_use(void) {
  const int from = 90 * 70, off = from + 90 * 6, on = off + 90 * 25;
  if (tick == 20) ready();
  world.head.turn = xroom_facing(30 * RAD + 0.2f * sinf(tick * 0.01f), 0);
  if (tick == from) guest.draws = false;
  if (hang_making) {  // no picture for 40 s, and gpu-host says why: Java is told only 10 s after it says so no more
    const int made = from + 90 * 40;
    if (tick >= from && tick < made && tick % 90 == 0) fake_sink.making(fake_sink.context, 1000);
    if (tick == made + 90 * 9) CHECK(!java.hangs);
    if (tick < made + 90 * 14) return;
    CHECK(java.hangs == 1 && !java.old_pictures && log_has("makes pipelines"));
    stop();
    return;
  }
  if (hang_host) {
    if (tick == from) fake_sink.gone(fake_sink.context);
    if (tick == from + 90 * 29) CHECK(!java.hangs);
    if (tick < from + 90 * 31) return;
    CHECK(java.hangs == 1 && !java.old_pictures);
    stop();
    return;
  }
  if (tick == off) world_worn(false);
  if (tick == off + 90) world_state(XR_SESSION_STATE_VISIBLE);
  if (tick == on) world_state(XR_SESSION_STATE_FOCUSED);
  if (tick >= on && tick < on + 80 && (tick - on) % 20 == 0) world_worn((tick - on) % 40 == 0);
  if (tick == on + 80) world_worn(true);
  if (tick == on + 90 * 3) CHECK(!java.hangs);
  if (tick < on + 90 * 6) return;
  CHECK(java.hangs == 1 && !java.old_pictures);
  stop();
}

// visionOS hangs as the wearer recentres: it is asked when it goes on, for its timer would run on.
static void recentre_in_a_hang(void) {
  if (tick == 20) ready();
  if (tick == 130) guest.draws = false;
  if (tick == 200) world_recentre((XroomPose){xroom_facing(2, 0), {0, 1.5f, 0}}, true);
  if (tick == 400) CHECK(!shown.picture && java.downs == 0);
  if (tick == 400) guest.draws = true;
  if (tick == 460) CHECK(shown.picture && java.downs == 1);
  if (tick == 700) {
    CHECK(java.downs == 1 && java.ups == 1);
    stop();
  }
}

// How the room is shown, by what the runtime offers and the wearer wants.
static void room_kinds(void) {
  const bool layer = world.offers_passthrough, mode = !layer && world.offers_blend;
  const bool layers = layer && wants_room, blends = mode && wants_room;
  // While waiting too, and from the first frame on.
  if (tick > 1 && tick < 20) CHECK(shown.room == layers && shown.blend_mode == blends && world.passthrough_runs == layers);
  CHECK(world.passthroughs == layers);  // none is made for a wearer who has switched the room off
  if (tick == 20) CHECK(java.room_offered == (layer || mode));
  if (tick == 20) ready();
  if (tick == 100) {
    CHECK(shown.picture && shown.opacity == 1);
    CHECK(shown.room == layers && shown.blend_mode == blends);
    CHECK(shown.picture_blends == (layers || blends));
    CHECK(world.passthrough_runs == layers);
    guest.draws = false;
  }
  if (tick == 160) {
    CHECK(!shown.picture && shown.room == layers && shown.blend_mode == blends);
    stop();
  }
}

// The settings' check of the eye tracking, by a wearer whose gaze is a degree to the right of what they look
// at: the points alone show, visionOS hears of no hand, and afterwards everything is as before.
static void gaze_check(void) {
  world.eyes = world.hand[1] = world.pinch[1] = tick > 100;
  world.hand_at[1] = xray_v3(2, 1.2f, -1.3f);
  if (tick == 1) world.looks_at = xray_v3(1.4f, 1.7f, -3), ready();
  if (tick == 200) Java_dev_pision_app_XrHost_nativeCheckGaze(&fake_env, NULL);
  static int from, before, after;
  if (tick == 200) from = after = 0, before = java.heads;
  if (tick == 150) want(7);  // (where it is offered)
  if (tick == 199 && java.records) CHECK(!no_hands() && !no_gaze());
  if (g.gaze_check.on) {
    if (!from) from = tick;
    const XroomPose local = world.local;
    const XrayV3 at = xroom_point(local, xgaze_place(&g.gaze_check, xgaze_point(g.gaze_check.look))), d = xray_sub(at, world.head.at);
    world.looks_at = xray_add(world.head.at, xray_rotate(xroom_facing(-1 * RAD, 0), d));
    if (tick > from + 2) CHECK(!shown.picture && shown.quads == 1 && !(java.input_flags & (kXvisRightPinch | kXvisLeftPinch)));
    // arkitd hears of the head alone.
    if (tick > from + 2 && java.records) CHECK(java.record.state == kIdtrStateNormal && no_hands() && no_gaze());
  }
  if (java.checked) {
    if (java.checked == 1 && tick - from < 90 * 39) after = after ? after : tick;
    if (tick == after + 60) {
      CHECK(java.checked == 1 && java.off > 0.8f && java.off < 1.05f && java.off_places < 0.1f && java.off_noise < 0.1f);
      CHECK(shown.picture && java.heads > before + 90 * 37);
      CHECK(!strncmp(java.told, "constant offset: ", 17) && strstr(java.told, "a real one") && strstr(java.told, "18 of 18 looks"));
      stop();
    }
  }
}

// PICO's own events for spaces that are not used here do not disturb the check; its menu and a recentre do, and then it
// begins anew. (On the PICO they ended the check, and no result ever came.)
static void check_interrupted(void) {
  world.eyes = true;
  world.looks_at = xray_v3(1.4f, 1.7f, -3);
  if (tick == 1) ready();
  if (tick == 40) Java_dev_pision_app_XrHost_nativeCheckGaze(&fake_env, NULL);
  static int looks;
  static double since;
  if (tick == 60) {
    XrEventDataReferenceSpaceChangePending e = {XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING};
    e.session = HANDLE(XrSession, 1), e.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
    CHECK(g.gaze_check.on && !java.checked);
    since = g.gaze_check.since;
    world_event(&e, sizeof e);
  }
  if (tick == 65) CHECK(g.gaze_check.on && g.gaze_check.since == since);
  if (tick == 1000) looks = g.gaze_check.look, world_state(XR_SESSION_STATE_VISIBLE);
  if (tick == 1010) CHECK(looks > 2 && !g.gaze_check.on && !shown.quads && !java.checked);
  if (tick == 1100) world_state(XR_SESSION_STATE_FOCUSED);
  if (tick == 1110) CHECK(g.gaze_check.on && !g.gaze_check.look);
  if (tick == 2000) world_recentre((XroomPose){xroom_facing(1, 0), {0, 1.5f, 0}}, true);
  if (tick == 2010) CHECK(g.gaze_check.on && !g.gaze_check.look);
  if (tick > 2010 && !g.gaze_check.on) {
    CHECK(java.checked == 1 && java.off >= 0 && tick > 2000 + 90 * 36);
    stop();
  }
}

// The headset comes off, with a hand that pinches before it: visionOS hears of no gaze and no pinch from half
// a second on, also of none that began meanwhile and is still held as it is put on again. With `told` the
// runtime says so itself; then the controller counts for nothing either, and else it does.
static void doff(void) {
  const bool told = world.presence == 1;
  if (tick == 20) ready();
  world.eyes = tick < 200 || tick >= 400;
  world.looks_at = xray_v3(1.4f, 1.7f, -3);
  world.hand[1] = true, world.hand_at[1] = xray_v3(2, 1.2f, -1.3f);
  world.pinch[1] = (tick >= 260 && tick < 270) || (tick >= 390 && tick < 420) || (tick >= 440 && tick < 450);
  if (tick == 210) world_worn(false);
  if (tick == 398) world_worn(true);
  if (tick == 199) CHECK(java.input_flags & kXvisRight);
  if (tick > 200 + 47 && tick < 400) CHECK(!(java.input_flags & (kXvisRight | kXvisRightPinch)) && java.homes == 0);
  world.wand[0] = tick >= 300 && tick < 380, world.trigger[0] = tick >= 320 && tick < 330;
  world.wand_pose[0] = world_view((XroomPose){{0, 0, 0, 1}, {1.8f, 1.3f, -1.2f}}, xray_v3(1.5f, 1.5f, -3));
  if (tick == 328) CHECK(!!(java.input_flags & kXvisLeftPinch) == !told);
  if (tick > 402 && tick < 440) CHECK(!(java.input_flags & kXvisRightPinch));
  if (tick == 410) CHECK(g.who == kXrayWorn);
  if (tick == 446) CHECK(java.input_flags & kXvisRightPinch);
  if (tick == 460) stop();
}

// The runtime says "taken off" while eyes are still seen, or what it takes for them, with the session in focus: visionOS
// gets no gaze, no hand and no pinch, neither as input nor in the tracking's records, and the head as before.
static void doff_with_eyes(void) {
  if (tick == 20) ready();
  if (tick == 30) want(kIdtrHead | kIdtrHands | kIdtrGaze);
  world.eyes = true;
  world.looks_at = xray_v3(1.4f, 1.7f, -3);
  world.hand[1] = true, world.hand_at[1] = xray_v3(2, 1.2f, -1.3f);
  world.pinch[1] = (tick >= 195 && tick < 215) || (tick >= 260 && tick < 330) || (tick >= 340 && tick < 350);
  if (tick == 210) world_worn(false);
  if (tick == 300) world_worn(true);
  const IdtrRecord* r = &java.record;
  if (tick == 205) CHECK(java.input_flags & kXvisRightPinch && r->hands[1].flags & kIdtrPinching && r->gaze.flags);
  if (tick > 211 && tick < 300) {
    CHECK(!(java.input_flags & (kXvisRight | kXvisRightPinch)) && no_hands() && no_gaze());
    CHECK(r->head_flags & kIdtrPositionValid && r->flags == kIdtrWornKnown && g.focused);
  }
  // What closed meanwhile and is still held as it is put on again is no pinch; the next one is.
  if (tick > 302 && tick < 335) CHECK(!(java.input_flags & kXvisRightPinch) && !(r->hands[1].flags & kIdtrPinching));
  if (tick == 335) CHECK(java.input_flags & kXvisRight && r->hands[1].flags & kIdtrHandTracked && r->gaze.flags);
  if (tick == 346) CHECK(java.input_flags & kXvisRightPinch && r->hands[1].flags & kIdtrPinching);
  if (tick == 360) stop();
}

// Eyes that are never there (no eye tracking, or not allowed): the head points, for arkitd as for the events. Then the
// test tap: a look, then a pinch as long as somebody's, said to be a test's and not the wearer's.
static void head_looks(void) {
  static int looked, pinched;
  if (tick == 20) ready();
  if (tick == 30) want(kIdtrHead | kIdtrHands | kIdtrGaze), looked = pinched = 0;
  world.head.turn = xroom_facing(20 * RAD, -10 * RAD);
  world.hand[1] = tick < 150, world.hand_at[1] = xray_v3(1.8f, 1.2f, -1.3f);
  const IdtrRecord* r = &java.record;
  if (tick == 100) {
    const XrayV3 along = xray_rotate((XrayQuat){r->head.orientation[0], r->head.orientation[1], r->head.orientation[2],
                                                r->head.orientation[3]}, xray_v3(0, 0, -1));
    CHECK(r->gaze.flags == 15 && close_to(xray_v3(r->gaze.direction[0], r->gaze.direction[1], r->gaze.direction[2]), along, 1e-3f));
    CHECK(close_to(xray_v3(r->gaze.origin[0], r->gaze.origin[1], r->gaze.origin[2]),
                   xray_v3(r->head.position[0], r->head.position[1], r->head.position[2]), 1e-3f));
    CHECK(close_to(xray_v3(java.input[3], java.input[4], java.input[5]), along, 2e-2f) && java.input_flags & kXvisWearers);
  }
  if (tick == 200) Java_dev_pision_app_XrHost_nativeTestTap(&fake_env, NULL, 0.5f, 0.5f);
  if (tick > 200 && java.input_flags >= 0 && !(java.input_flags & kXvisWearers)) {
    if (java.input_flags & kXvisRightPinch) ++pinched;
    else if (!pinched) ++looked;
  }
  if (tick == 300) {
    CHECK(looked >= kTestLook - 1 && looked <= kTestLook + 1 && pinched >= kTestPinch - 1 && pinched <= kTestPinch + 1);
    stop();
  }
}

// "High": asked for at the start, not given up for late frames, but for heat, once; nor asked for
// again while visionOS shows, also when the runtime has cooled down.
static void high(void) {
  if (tick == 20) ready();
  if (tick == 30) CHECK(world.asked == 2 && world.cpu_level == 50 && world.gpu_level == 50);
  if (tick == 40) world_level(XR_PERF_SETTINGS_DOMAIN_GPU_EXT, XR_PERF_SETTINGS_SUB_DOMAIN_RENDERING_EXT, 75);
  if (tick == 50) CHECK(world.asked == 2 && world.gpu_level == 50);
  if (tick == 60) {
    world_level(XR_PERF_SETTINGS_DOMAIN_GPU_EXT, XR_PERF_SETTINGS_SUB_DOMAIN_THERMAL_EXT, 25);
    world_level(XR_PERF_SETTINGS_DOMAIN_CPU_EXT, XR_PERF_SETTINGS_SUB_DOMAIN_THERMAL_EXT, 75);
  }
  if (tick == 70) CHECK(world.asked == 4 && world.cpu_level == 25 && world.gpu_level == 25);
  if (tick == 80) world_level(XR_PERF_SETTINGS_DOMAIN_GPU_EXT, XR_PERF_SETTINGS_SUB_DOMAIN_THERMAL_EXT, 0);
  if (tick == 100) {
    CHECK(world.asked == 4);
    stop();
  }
}

// visionOS's pictures are P3, and the runtime is told so, once.
static void colours(void) {
  if (tick == 20) ready();
  if (tick == 60) {
    CHECK(world.colours_on && world.colours_told == 1 && world.colour_space == XR_COLOR_SPACE_P3_FB);
    CHECK(log_has("colours: told the runtime that the picture is P3: 0"));
    stop();
  }
}

// The runtime has no P3, or not the extension: nothing is said.
static void no_colours(void) {
  if (tick == 20) ready();
  if (tick == 60) {
    CHECK(!world.colours_told && world.colour_space == -1);
    stop();
  }
}

// "Automatic", or a runtime without the levels: nothing is asked for.
static void no_level(void) {
  if (tick == 20) ready();
  if (tick == 60) {
    CHECK(!world.levels_on && !world.asked);
    stop();
  }
}

static void put(const char* root, const char* path, const char* text) {
  char s[400];
  snprintf(s, sizeof s, "mkdir -p '%s%.*s'", root, (int)(strrchr(path, '/') - path), path);
  CHECK(!system(s));
  snprintf(s, sizeof s, "%s%s", root, path);
  FILE* f = fopen(s, "w");
  if (f) fputs(text, f), fclose(f);
}

static void clocks(void) {
  char root[] = "/tmp/xr-clocks-XXXXXX", line[320], little[12], remove[64];
  CHECK(mkdtemp(root));
  CHECK(!xperf_clocks(root, line, sizeof line) && !strcmp(line, strerror(ENOENT)));
  put(root, "/sys/devices/system/cpu/cpufreq/policy0/scaling_cur_freq", "1804800\n");
  put(root, "/sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq", "2035200\n");
  put(root, "/sys/devices/system/cpu/cpufreq/policy6/scaling_cur_freq", "940800\n");
  CHECK(xperf_clocks(root, line, sizeof line) && strstr(line, " cpu0 1804 of 2035 MHz, cpu6 940 MHz, gpu: "));
  put(root, "/sys/class/kgsl/kgsl-3d0/gpuclk", "680000000\n");
  put(root, "/sys/class/kgsl/kgsl-3d0/max_gpuclk", "900000000\n");
  CHECK(xperf_clocks(root, line, sizeof line) && strstr(line, "MHz, gpu 680 of 900 MHz"));
  CHECK(xperf_clocks(root, little, sizeof little) && strlen(little) == sizeof little - 1);
  snprintf(remove, sizeof remove, "rm -r '%s'", root);
  CHECK(!system(remove));
}

// The lenses are moved, or another wearer puts the headset on: reported once more for the next start, while
// the frames go on for the eyes visionOS was started with. A hair's breadth is nobody else.
static struct XroomEye worn_eyes[2];
static void other_eyes(void) {
  if (tick == 1) memcpy(worn_eyes, fake_eyes, sizeof worn_eyes);
  if (tick == 90) ready();
  if (tick == 200) fake_eyes[0].pose.at.x -= 0.0001f;
  if (tick == 1100) {
    CHECK(java.eyes == 1);
    fake_eyes[0].pose.at.x -= 0.001f, fake_eyes[1].up += 0.05f;
  }
  if (tick == 2100) {
    CHECK(shown.picture && !shown.picture_locked);
    CHECK(java.eyes == 2 && java.eye[4] == fake_eyes[0].pose.at.x && fabsf(java.eye[13] - fake_eyes[1].up) < 1e-5f);
    CHECK(close_to(g.full.eyes[0].pose.at, worn_eyes[0].pose.at, 1e-6f) && fabsf(g.full.eyes[1].up - worn_eyes[1].up) < 1e-5f);
    CHECK(fabsf(tanf(shown.fov[1].angleUp) - worn_eyes[1].up) < 1e-4f);
    CHECK(close_to(xray_sub(shown.eye[1].at, shown.eye[0].at), xray_rotate(world.head.turn, xray_sub(worn_eyes[1].pose.at, worn_eyes[0].pose.at)), 1e-4f));
  }
  if (tick == 2110) memcpy(fake_eyes, worn_eyes, sizeof worn_eyes), stop();
}

// ---- pictures the host draws into the panel's own images (xr_direct.h) ----

// A gpu-host by its own rules (gpu/host/direct_offer.h), with a link that takes its time both ways and a
// GPU that is not done when a picture is sent. Every picture has a number, and what was where for it is
// kept by the number, so that what the compositor shows can be held against where it is shown.
enum { kLink = 64, kPictures = 4096 };
static struct {
  struct DirectOffer offer;
  uint32_t set, count, told;  // the app's images, and how often it said so
  int swapchain;              // whose they are
  struct {
    int64_t due;
    uint32_t set, count, index, seen;
    int swapchain;
    bool offers;
  } up[kLink];
  struct {
    int64_t due;
    int number;
    uint32_t sequence, set, index;
    int fence;
    bool direct;
  } down[kLink];
  uint32_t up_first, up_end, down_first, down_end;
  int drawing, image;   // the picture's number (0: none), and the image taken for it (-1: a buffer)
  int64_t drawn_at;     // it is sent then
  int number;           // of the last picture
  bool refuses;         // takes no image
  bool lags;            // the link holds pictures back, then gives several at once
  int direct, copied, voided;
  uint32_t dice;
} host;
static struct {
  struct FrameView view;
  XroomPose really;
  bool live;
  int64_t began;
} pictures[kPictures];

static uint32_t roll(uint32_t n) {
  host.dice = host.dice * 1664525u + 1013904223u;
  return (host.dice >> 8) % n;
}

static bool host_images(uint32_t link, uint32_t set, uint32_t count, uint32_t width, uint32_t height, const int* files,
                        const uint8_t uuids[32]) {
  (void)uuids;
  if (link != fake_link) return false;
  if (count) CHECK(count == 3 && width == fake_width && height == fake_height && files[0] != files[1] && files[1] != files[2]);
  ++host.told;
  const uint32_t at = host.up_end++ % kLink;
  host.up[at].due = fake_now + roll(12) * 1000000;
  host.up[at].offers = false, host.up[at].set = set, host.up[at].count = count, host.up[at].swapchain = NUMBER(g.panel.handle);
  return true;
}
static bool host_offer(uint32_t link, uint32_t set, uint32_t index, uint32_t seen) {
  if (link != fake_link) return false;
  const uint32_t at = host.up_end++ % kLink;
  host.up[at].due = fake_now + roll(12) * 1000000;
  host.up[at].offers = true, host.up[at].set = set, host.up[at].index = index, host.up[at].seen = seen;
  return true;
}
// The app's files, as make_with_files of xr_direct.h finds them.
static const char* no_files;
static bool make_with_files(uint32_t width, uint32_t height, int files[kDisplayMostImages], const char** why) {
  if (!make_swapchain(&g.panel, width, height, g.format, XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT)) return false;
  *why = no_files;
  for (int i = 0; i < 3 && !*why; ++i) files[i] = fake_fence(0);
  return true;
}

// The window takes an image for a picture, where there is one.
static void host_starts(const struct FrameView* view, XroomPose really, bool live) {
  host.drawing = ++host.number;
  CHECK(host.number < kPictures);
  pictures[host.number].view = *view;
  pictures[host.number].really = really;
  pictures[host.number].live = live;
  pictures[host.number].began = fake_now;
  host.image = host.refuses ? -1 : direct_offer_take(&host.offer, host.set, fake_now);
  host.drawn_at = fake_now + roll(14) * 1000000;
}

static void drawing_host(const struct FrameView* view) {
  while (host.up_first != host.up_end && host.up[host.up_first % kLink].due <= fake_now) {
    const uint32_t at = host.up_first++ % kLink;
    if (!host.up[at].offers) {
      host.set = host.up[at].count ? host.up[at].set : 0, host.count = host.up[at].count, host.swapchain = host.up[at].swapchain;
      host.offer.free = false;
      if (host.offer.drawn) host.offer.drawn = kDirectDrawnInVain;
    } else if (host.up[at].set == host.set) {
      CHECK(host.up[at].index < host.count);
      if (!direct_offer_made(&host.offer, host.set, host.up[at].index, host.up[at].seen))
        ++host.voided;
    }
  }
  if (host.drawing && host.drawn_at <= fake_now) {
    const uint32_t at = host.down_end++ % kLink;
    const bool direct = host.image >= 0 && host.offer.drawn == kDirectDrawn;
    host.down[at].number = host.drawing;
    host.down[at].direct = direct;
    host.down[at].fence = -1;
    host.down[at].due = fake_now + (host.lags && roll(3) ? 25 : roll(6)) * 1000000;
    if (host.image >= 0 && !direct) {
      host.offer.drawn = kDirectNotDrawn, --host.down_end;  // drawn in vain: its app is gone
    } else {
      if (direct) {
        struct FakeSwapchain* c = &fake_swapchains[host.swapchain];
        const int k = host.image;
        // The app holds that image, so the compositor does not read it.
        CHECK(c->alive && c->acquired && c->waited && k == (int)((c->next - 1) % 3) && !(c->released && c->last == k));
        const int64_t from = c->image[k].busy > fake_now ? c->image[k].busy : fake_now;
        c->image[k].busy = from + roll(25) * 1000000;
        c->image[k].picture = host.drawing;
        host.down[at].fence = fake_fence(c->image[k].busy);
        host.down[at].set = host.set, host.down[at].index = (uint32_t)k;
        ++host.direct;
      } else {
        ++host.copied;
      }
      host.down[at].sequence = ++fake_sequence;
      direct_offer_sent(&host.offer, fake_sequence, direct);
    }
    host.drawing = 0;
  }
  if (view && !host.drawing) host_starts(view, guest.really, guest.sent_live);
  while (fake_sink.frame && host.down_first != host.down_end && host.down[host.down_first % kLink].due <= fake_now) {
    const uint32_t at = host.down_first++ % kLink;
    fake_sink.view(fake_sink.context, &pictures[host.down[at].number].view);
    if (host.down[at].direct) {
      fake_sink.image(fake_sink.context, host.down[at].set, host.down[at].index, host.down[at].fence, fake_link, host.down[at].sequence);
    } else {
      ++fake_held;
      fake_buffer_picture[host.down[at].sequence % 8] = host.down[at].number;
      fake_sink.frame(fake_sink.context, HANDLE(AHardwareBuffer*, 0x1000 + host.down[at].sequence % 8), fake_width, fake_height,
                      fake_fence(fake_now + roll(8) * 1000000), fake_link, host.down[at].sequence, fake_flags);
    }
  }
}

static int newest_shown;

// The image the compositor is given is shown from where its own picture was drawn, in every XR frame.
static void held_together(void) {
  if (!shown.picture) return;
  const int n = shown.picture_number;
  CHECK(n > 0 && n <= host.number);
  CHECK(n >= newest_shown);  // and no picture comes after a newer one
  newest_shown = n;
  CHECK(!memcmp(&g.full.view, &pictures[n].view, sizeof g.full.view));
  if (!pictures[n].live || shown.picture_locked) return;
  for (int e = 0; e < 2; ++e) CHECK(same_pose(shown.eye[e], xroom_compose(pictures[n].really, fake_eyes[e].pose)));
}

// What is on its way to the app is lost with the link.
static void host_drops(void) {
  for (; host.down_first != host.down_end; ++host.down_first)
    if (host.down[host.down_first % kLink].fence >= 0) close(host.down[host.down_first % kLink].fence);
}

static void host_begins(void) {
  host_drops();
  const uint32_t dice = host.dice;
  memset(&host, 0, sizeof host);
  host.dice = dice;
  newest_shown = 0;
  fake_flags = kDisplayTakesImages;
}

static int direct_ticks;
static uint64_t shown_direct, shown_copied;

// Every picture on time and late, by a link that keeps the order and nothing else.
static void into_images(void) {
  if (tick == 1) host_begins(), shown_direct = shown_copied = 0;
  if (tick == 20) ready();
  guest.every = 1 + tick / 100 % 4;  // from every XR frame, where most have to be copied, to every fourth
  host.lags = tick % 300 > 200;
  world.image_late = roll(6) == 0 ? 1 : 0;
  held_together();
  shown_direct += g_pace.direct > 0, shown_copied += g_pace.copies > 0;
  world.head.turn = xroom_facing(30 * RAD + 1.2f * sinf(tick / 60.0f), 0.1f * sinf(tick / 40.0f));
  world.head.at = xray_v3(2 + 0.4f * sinf(tick / 90.0f), 1.6f, -1);
  if (tick == direct_ticks) {
    CHECK(host.told == 1 && host.direct > direct_ticks / 12 && host.copied > 20 && host.voided > 5);
    if (getenv("FAKE_LOG")) printf("  told %d direct %d copied %d voided %d\n", host.told, host.direct, host.copied, host.voided);
    stop();
  }
}

// What the host draws into the panel's images is held against a picture that is copied for it (xr_direct.h,
// direct_looked): three looks, five seconds apart.
static struct {
  bool right;
  int wrong, moved;
} look;
static void looked_at(void) {
  if (tick == 1) host_begins();
  if (tick == 20) ready();
  guest.every = 4;
  held_together();
  if (tick == 1450) {
    CHECK(host.told == 1 && host.direct > 150);
    look.right = g_direct.right, look.wrong = g_direct.wrong, look.moved = g_direct.moved;
    if (getenv("FAKE_LOG")) printf("  direct %d copied %d voided %d\n", host.direct, host.copied, host.voided);
    stop();
  }
}

// The images change: another host behind the link, another size, then a host that takes none.
static void other_images(void) {
  if (tick == 1) host_begins();
  if (tick == 20) ready();
  guest.every = 3;
  held_together();
  world.head.turn = xroom_facing(30 * RAD + 1.2f * sinf(tick / 60.0f), 0);
  if (tick == 200) {
    CHECK(host.told == 1 && host.direct > 20);
    // The link ends with an image offered or being drawn into.
    const int shown_now = newest_shown;
    const int number = host.number;
    host_begins();
    host.number = number, newest_shown = shown_now;
    ++fake_link;
  }
  if (tick == 400) {
    CHECK(host.told == 1 && host.direct > 20);  // the new host was told
    host.refuses = true;
  }
  if (tick == 600) {
    CHECK(host.copied > 60 && shown.picture && host.number - newest_shown < 4);
    host.refuses = false;
    host.direct = 0;
  }
  if (tick == 700) {
    CHECK(host.direct > 10);
    stop();
  }
}

// An app that does not find the memory of its images goes on with copies.
static void no_images(void) {
  if (tick == 1) host_begins();
  if (tick == 20) ready();
  guest.every = 1;
  held_together();
  if (tick == 200) {
    CHECK(!host.told && !host.direct && host.copied > 100 && shown.picture);
    stop();
  }
}

// Both ways a picture is overtaken, one at a time: what is on show after each XR frame.
static void send_picture(int number, bool direct, uint32_t set, uint32_t index, int64_t busy) {
  ++fake_sequence;
  pictures[number].view = pictures[1].view;
  pictures[number].view.position[0] = 0.0001f * number;
  fake_sink.view(fake_sink.context, &pictures[number].view);
  if (direct) {
    struct FakeSwapchain* c = &fake_swapchains[NUMBER(g.panel.handle)];
    c->image[index].picture = number, c->image[index].busy = busy;
    fake_sink.image(fake_sink.context, set, index, fake_fence(busy), fake_link, fake_sequence);
  } else {
    ++fake_held;
    fake_buffer_picture[fake_sequence % 8] = number;
    fake_sink.frame(fake_sink.context, HANDLE(AHardwareBuffer*, 0x1000 + fake_sequence % 8), fake_width, fake_height, -1, fake_link,
                    fake_sequence, fake_flags);
  }
}
static bool on_show(int number) {
  return shown.picture && shown.picture_number == number && !memcmp(&g.full.view, &pictures[number].view, sizeof g.full.view);
}
static int pair_fence;
static void return_pair(uint32_t generation, uint32_t sequence, int fence, uint32_t flags) {
  CHECK(sequence == fake_sequence && generation == fake_link && flags == fake_flags);
  CHECK(fence == pair_fence && fcntl(fence, F_GETFD) >= 0 && !fence_time(fence));
  pair_fence = -1;
  fake_release(generation, sequence, fence, flags);
}

static void overtakes(void) {
  static uint32_t set, index;
  if (tick == 1) {
    host_begins();
    host.refuses = true;  // it draws copied pictures until here, then this scenario sends its own
  }
  if (tick == 20) ready();
  if (tick == 130) guest.draws = false;
  if (tick < 140) return;
  CHECK(g_offer.made || tick > 140);
  if (tick == 140) {
    host.number = 1000;
    set = g_offer.set, index = g_offer.index;
    pictures[1].view = g.full.view;
    // 1. A direct picture, and nothing new after it.
    send_picture(1001, true, set, index, fake_now + 20000000);
  }
  if (tick >= 141 && tick < 145) CHECK(on_show(1001));
  if (tick == 145) {
    // 2. Overtaken by a copied one, its drawing not done: only the copied one is ever shown (and vkQueueSubmit
    // checks that the copy waits for the drawing).
    set = g_offer.set, index = g_offer.index;
    CHECK(g_offer.made);
    const int64_t superseded = (int64_t)g_superseded;
    send_picture(1002, true, set, index, fake_now + 30000000);
    send_picture(1003, false, 0, 0, 0);
    CHECK((int64_t)g_superseded == superseded + 1);
  }
  if (tick >= 146 && tick < 150) CHECK(on_show(1003));
  if (tick == 150) {
    // 3. A copied one overtaken by a direct one. By the rules above the host sends none then, for the copied one voids the
    // offer; were it to happen, the direct one is shown and the buffer goes back.
    set = g_offer.set, index = g_offer.index;
    const int had = fake_held;
    send_picture(1004, false, 0, 0, 0);
    CHECK(!g_offer.made);
    g_offer.made = true;
    send_picture(1005, true, set, index, fake_now + 5000000);
    CHECK(fake_held == had);
  }
  if (tick >= 151 && tick < 155) CHECK(on_show(1005));
  if (tick == 155) {
    // 4. The same with the offer void: the direct one was not drawn for anyone, and is not looked at.
    set = g_offer.set, index = g_offer.index;
    send_picture(1006, false, 0, 0, 0);
    fake_sink.image(fake_sink.context, set, index, fake_fence(fake_now), fake_link, ++fake_sequence);
  }
  if (tick >= 156 && tick < 160) CHECK(on_show(1006));
  if (tick == 160) {
    // 5. A direct picture that is not to be shown: drawn before a jump of the room. What was on show stays, with its own
    // place, and the next picture goes into the same image.
    set = g_offer.set, index = g_offer.index;
    g.full.old_room = pictures[1].view.room;
    send_picture(1007, true, set, index, fake_now + 30000000);
  }
  if (tick == 161) {
    CHECK(on_show(1006) && g_offer.made && g_offer.index == index);
    g.full.old_room = -1;
    send_picture(1008, false, 0, 0, 0);
  }
  if (tick >= 162 && tick < 165) CHECK(on_show(1008));
  if (tick == 165) {
    // A third arrival must win, even for the same pose. Its copy still waits for the original draw.
    send_picture(1009, true, g_offer.set, g_offer.index, fake_now + 30000000);
    const int under = g_pending.fence;
    const int held = fake_held;
    const uint64_t kept = g_kept_direct;
    pair_fence = fake_fence(fake_now + 12000000);
    g_release = return_pair;
    ++fake_held;
    ++fake_sequence;
    fake_sink.view(fake_sink.context, &pictures[1009].view);
    fake_sink.frame(fake_sink.context, HANDLE(AHardwareBuffer*, 0x1000), fake_width, fake_height, pair_fence,
                    fake_link, fake_sequence, fake_flags);
    g_release = fake_release;
    CHECK(fake_held == held && pair_fence == -1 && g_offer.seen == fake_sequence);
    CHECK(g_kept_direct == kept + 1 && g_pending.direct);
    CHECK(g_pending.fence == under);
    send_picture(1009, false, 0, 0, 0);
    CHECK(g_pending.buffer && g_pending.under == under);
  }
  if (tick == 170) {
    CHECK(on_show(1009));
    send_picture(1010, true, g_offer.set, g_offer.index, fake_now + 3000000);
    g_pending.arrived_ns -= 8000001;
    send_picture(1010, false, 0, 0, 0);
    CHECK(g_pending.buffer);
  }
  if (tick == 175) {
    CHECK(on_show(1010));
    stop();
  }
}

// The first swap of each pair is already in the panel image. The second reaches the
// link before XR takes it. The pose changes between pairs, never within a pair.
static void repeated_pairs(void) {
  static int number, copies, direct, posed;
  if (tick == 1) host_begins(), host.refuses = true;
  if (tick == 20) ready();
  if (tick == 130) guest.draws = false;
  if (tick < 140) return;
  if (tick == 140) {
    pictures[1].view = g.full.view;
    CHECK((g.full.view.flags & kFrameViewLive) && g.full.view.kind == kFrameViewRoom);
    number = 1000;
    copies = (int)g_pace.copies, direct = (int)g_pace.direct, posed = g_pace.posed;
  } else {
    CHECK(on_show(number));
  }
  if (tick == 410) {
    CHECK((int)g_pace.copies == copies && (int)g_pace.direct == direct + 90 && g_pace.posed == posed + 90);
    printf("  90 pairs, %d copies, %d direct, %d pose changes\n",
           (int)g_pace.copies - copies, (int)g_pace.direct - direct, g_pace.posed - posed);
    stop();
    return;
  }
  if ((tick - 140) % 3) return;
  CHECK(g_offer.made);
  send_picture(++number, true, g_offer.set, g_offer.index, fake_now + 2000000);
  g_pending.arrived_ns -= 4000000;
  send_picture(number, false, 0, 0, 0);
  if (tick == 140) {
    struct Frame incoming = g_pending;
    ++incoming.sequence;
    incoming.direct = false;
    incoming.arrived_ns += 8000000;
    CHECK(keep_direct(&g_pending, &incoming));
    ++incoming.generation;
    CHECK(!keep_direct(&g_pending, &incoming));
    --incoming.generation;
    ++incoming.width;
    CHECK(!keep_direct(&g_pending, &incoming));
    --incoming.width;
    ++incoming.view.room;
    CHECK(!keep_direct(&g_pending, &incoming));
    struct Frame first = g_pending;
    incoming.view = first.view;
    incoming.view.flags = first.view.flags = kFrameViewTwoEyes;
    CHECK(!keep_direct(&first, &incoming));
    incoming.view.flags = first.view.flags = kFrameViewTwoEyes | kFrameViewLive;
    incoming.view.kind = first.view.kind = kFrameViewHeadLocked;
    CHECK(!keep_direct(&first, &incoming));
  }
}

// How late the GPU is with a picture at xrEndFrame.
static void lateness(void) {
  if (tick == 1) host_begins(), host.refuses = true;
  if (tick == 20) ready();
  if (tick == 130) guest.draws = false;
  if (tick == 140) {
    memset(g_late.way, 0, sizeof g_late.way);
    pictures[1].view = g.full.view;
    send_picture(1001, true, g_offer.set, g_offer.index, fake_now + 3000000);  // unfinished at the frame's end, by 3 ms
  }
  if (tick == 145) {
    CHECK(g_late.way[1].pictures == 1 && g_late.way[1].unfinished == 1 && g_late.way[1].longest_ns == 3000000);
    send_picture(1002, true, g_offer.set, g_offer.index, fake_now - 4000000);  // done before
  }
  if (tick == 150) {
    CHECK(g_late.way[1].pictures == 2 && g_late.way[1].unfinished == 1);
    send_picture(1003, false, 0, 0, 0);
  }
  if (tick == 155) {
    CHECK(g_late.way[0].pictures == 1 && g_late.way[0].unfinished == 1 && g_late.way[0].longest_ns == 2000000);
    stop();
  }
}

// ---- pictures at any time of the XR frame ----

static struct {
  bool on, direct;    // direct: into the image offered, where there is one
  int64_t gap, next;  // ns between them
  int number;
  int64_t came[kPictures];
} stream;
static bool host_beats;  // drawing_host goes on between the frames' beginnings too
static int64_t host_beat;

// What comes between two moments, in its order (fake_pass).
static int64_t between(int64_t until) {
  if (later.at && later.at <= until) {
    const int64_t at = later.at;
    if (at > fake_now) fake_now = at;
    later.at = 0;
    fake_frame(later.said ? &later.view : NULL);
    return at;
  }
  if (stream.on && stream.next <= until) {
    const int64_t at = stream.next;
    if (at > fake_now) fake_now = at;
    stream.next += stream.gap;
    stream.came[++stream.number] = at;
    pictures[stream.number].live = false;  // held_together looks at its place, and not at where a head was
    CHECK(stream.number + 1 < kPictures);
    if (stream.direct && g_offer.made) send_picture(stream.number, true, g_offer.set, g_offer.index, fake_now + 2000000);
    else send_picture(stream.number, false, 0, 0, 0);
    return at;
  }
  if (host_beats && host_beat + 500000 <= until) {
    host_beat = host_beat + 500000 > fake_now ? host_beat + 500000 : fake_now;
    fake_now = host_beat;
    drawing_host(NULL);
    return host_beat;
  }
  return 0;
}

static int64_t age;     // from a picture's coming to its being shown, summed over the XR frames
static int age_frames, streamed;  // and how many there were, and are to be
static int most_repeats, repeats;
static int was_missed;
static void (*each_streamed)(void);
static void streams(void) {
  if (tick == 1) host_begins(), host.refuses = true;
  if (tick == 20) ready();
  if (tick == 130) guest.draws = false;
  if (tick < 160) return;
  if (tick == 160) {
    pictures[1].view = g.full.view;
    stream.on = true, stream.number = 10, stream.next = fake_now + 3000000;
    age = age_frames = most_repeats = repeats = newest_shown = 0;
    host.number = kPictures;
    was_missed = world.missed;
  }
  static int before;
  if (tick > 170) {
    held_together();
    CHECK(shown.picture);
    const int n = shown.picture_number;
    repeats = n == before ? repeats + 1 : 0;
    if (repeats > most_repeats) most_repeats = repeats;
    age += fake_frame_at - FAKE_PERIOD - stream.came[n], ++age_frames;  // its own beginning; to the display it is as far each time
  }
  before = shown.picture_number;
  if (each_streamed) each_streamed();
  if (tick >= streamed) stop();
}
static double stream_for(const char* name, int ticks, double gap_ms, bool direct, void (*each)(void)) {
  stream.gap = (int64_t)(gap_ms * 1e6), stream.direct = direct;
  streamed = ticks, each_streamed = each;
  session(name, streams);
  stream.on = false;
  world.end_by = world.image_until = 0;
  return age_frames ? age / 1e6 / age_frames : 0;
}

// Every twentieth time the compositor reads the image that comes next for 30 ms.
static uint64_t left_waiting;
static void held_image(void) {
  if (tick % 20 == 0) world.image_until = fake_now + 30000000;
  if (g_pace.image_waits > left_waiting) left_waiting = g_pace.image_waits;
}
static void paces(void) {
  char line[160];
  for (int direct = 0; direct < 2; ++direct) {
    const char* const way = direct ? "drawn into the images" : "copied";
    // 60 pictures a second on 90 Hz: each stays for one frame or two.
    snprintf(line, sizeof line, "60 pictures a second, %s", way);
    const double old = stream_for(line, 1500, 16.6, direct, NULL);
    CHECK(most_repeats == 1 && world.missed == was_missed);
    CHECK(log_has("the rhythm: the pictures shown came p50 16.6 ms p95 16.6 ms") && log_has(", 0, 0, 0; 0 for longer or shorter"));
    // Where the XR frame's time went (xr_split.h): this clock moves only while the host waits.
    CHECK(log_has("the XR frame, from xrWaitFrame to xrEndFrame: p50 0.00 ms, p95 0.00 ms, max 0.00 ms, 0 of "));
    printf("  (%s: a picture in the XR frame is %.1f ms old)\n", way, old);
    stream_for("30 pictures a second", 800, 33.4, direct, NULL);
    CHECK(most_repeats == 3 || most_repeats == 2);
    stream_for("45 pictures a second", 800, 22.2, direct, NULL);  // visionOS's half rate at 90: two frames each
    CHECK(most_repeats == 1 && world.missed == was_missed);
    stream_for("90 pictures a second", 800, 11.0, direct, NULL);
    CHECK(world.missed == was_missed);
  }
  // The compositor keeps an image for long: the picture waits for it, and no XR frame does.
  left_waiting = 0;
  stream_for("an image that is not free", 1500, 16.6, false, held_image);
  if (getenv("FAKE_LOG")) printf("  %d missed, %d in a row, %d waited\n", world.missed - was_missed, most_repeats, (int)left_waiting);
  CHECK(world.missed == was_missed && most_repeats <= 5 && left_waiting > 2);
}

// The link can deliver a final buffer just before the sink is detached. Its producer
// is still drawing when we leave, on a different device from the XR copies.
static int pending_fence;
static uint32_t pending_sequence;
static void check_release(uint32_t generation, uint32_t sequence, int fence, uint32_t flags) {
  if (sequence == pending_sequence) {
    CHECK(fence == pending_fence && fcntl(fence, F_GETFD) >= 0 && !fence_time(fence));
    pending_fence = -1;
  }
  fake_release(generation, sequence, fence, flags);
}

static void last_frame(const struct IdroidDisplaySink* sink) {
  CHECK(!sink);
  pending_sequence = ++fake_sequence;
  pending_fence = fake_fence(fake_now + 100000000);
  ++fake_held;
  g_release = check_release;
  fake_sink.frame(fake_sink.context, HANDLE(AHardwareBuffer*, 0x1000), fake_width, fake_height,
                  pending_fence, fake_link, pending_sequence, fake_flags);
  fake_set_sink(sink);
}

static void leave_with_frame(void) {
  g_set_sink = last_frame;
  stop();
}

static void shell_focus(void) {
  if (tick == 100) world_state(XR_SESSION_STATE_VISIBLE);
  if (tick == 120) {
    CHECK(java.displays == 1 && java.away == 1);
    world_state(XR_SESSION_STATE_FOCUSED);
  }
  if (tick == 140) {
    CHECK(java.displays == 2 && java.away == 1);
    stop();
  }
}

// PICO's menu or an alert takes the focus (xr_slow.h; docs/vision/gpu.md, "A slow pace without the focus"):
// gpu-host is told to pace visionOS in the frame that hears of it, and again every quarter of a second. visionOS's
// picture, one every half second at first, stays whole where it stands in the room while the head turns before it, and
// is never the room or the words in its place. After 2.5 s the pace is half the full one; a page of our own that opens
// the file picker, comes back from it or closes begins 2.5 s at ten pictures a second, and one that something else
// covers 2.5 s at two. With the focus the full pace is back in that frame, and the picture goes on. A session that
// never has the focus is never slow. Without a gpu-host that takes the word nothing is kept: the picture goes after
// its half second, as ever.
static int focus_lost_for;  // XR frames
static bool focus_never, focus_stops;
static void our_page(int front) { Java_dev_pision_app_XrHost_nativeFront(NULL, NULL, front); }
static void without_focus(void) {
  const int lost = 300, back = lost + focus_lost_for, spell = XSLOW_SPELL_NS / 11111111 + 8;  // XR frames, and some
  if (tick == 1) our_page(kXfrontNone);
  if (tick == 20) ready();
  // gpu-host's part: a picture in the period it was told, in XR frames.
  guest.every = fake_pace.slow && fake_pace.period * 90 / 1000 > 5 ? (int)(fake_pace.period * 90 / 1000) : 5;
  if (focus_never) {
    if (tick == 90 * 20) {
      CHECK(!fake_pace.tells && !fake_pace.ends && shown.picture && !log_has("is paced slowly"));
      stop();
    }
    return;
  }
  if (tick <= lost) CHECK(!fake_pace.tells && !fake_pace.ends);
  if (tick == lost) {
    CHECK(shown.picture && shown.opacity == 1);
    world_state(XR_SESSION_STATE_VISIBLE);
    // The wearer leaves through PICO's menu, and all of it is heard of in one look: the thread ends here.
    if (focus_stops) world_state(XR_SESSION_STATE_STOPPING), world_state(XR_SESSION_STATE_EXITING);
  }
  if (tick > lost) world.head.turn = xroom_facing(30 * RAD + 0.3f * sinf((tick - lost) * 0.02f), -5 * RAD);
  if (tick == lost + 2) {
    CHECK(fake_pace.deaf || (fake_pace.slow && fake_pace.tells == 1 && fake_pace.period == XSLOW_PERIOD_MS && fake_pace.lasts == XSLOW_FOR_MS));
    CHECK(log_has("visionOS is paced slowly, a picture in 500 ms: the session has lost the focus"));
    CHECK(log_has("(gpu-host did not take the word)") == fake_pace.deaf);
  }
  if (fake_pace.deaf) {
    // Nothing paces visionOS; here it gives nothing more. Its picture is gone after the half second.
    if (tick == lost + 10) guest.draws = false;
    if (tick == lost + 10 + 60) {
      CHECK(!shown.picture);
      stop();
    }
    return;
  }
  if (tick > lost && tick <= back) CHECK(shown.picture && !shown.picture_locked && shown.opacity == 1 && words() == -1);
  if (focus_lost_for > 1700) {
    // Two a second for 2.5 s, whoever has the front; then half the pace.
    if (tick == lost + spell - 16) CHECK(fake_pace.period == XSLOW_PERIOD_MS && !log_has("visionOS is paced at"));
    if (tick == lost + spell) {
      CHECK(fake_pace.period == XSLOW_HALF_MS && fake_pace.lasts == XSLOW_FOR_MS);
      CHECK(log_has("visionOS is paced at a picture in 33 ms: the front has not changed for a while, 2.5"));
    }
    // "Pision Apps" was in front all the while. It opens the file picker, and is back from it 1.1 s later: ten
    // pictures a second from the picker's coming until 2.5 s after its going, as one spell.
    if (tick == lost + 600) our_page(kXfrontPage), our_page(kXfrontChild);
    if (tick == lost + 603) {
      CHECK(fake_pace.period == XSLOW_OURS_MS);
      CHECK(log_has("our own page: it has opened another page or the file picker"));
      CHECK(log_has("visionOS is paced at a picture in 100 ms: a page of ours has come or gone, "));
    }
    if (tick == lost + 700) our_page(kXfrontPage), our_page(kXfrontPage);
    if (tick > lost + 603 && tick < lost + 700 + spell - 16) CHECK(fake_pace.period == XSLOW_OURS_MS);
    if (tick >= lost + 700 + spell && tick < lost + 1200) CHECK(fake_pace.period == XSLOW_HALF_MS);
    // Something that is not ours covers the page: two a second for 2.5 s, as at the loss of the focus.
    if (tick == lost + 1200) our_page(kXfrontNone);
    if (tick == lost + 1203) {
      CHECK(fake_pace.period == XSLOW_PERIOD_MS);
      CHECK(log_has("visionOS is paced at a picture in 500 ms: the front has changed, "));
    }
    if (tick > lost + 1203 && tick < lost + 1200 + spell - 16) CHECK(fake_pace.period == XSLOW_PERIOD_MS);
    if (tick >= lost + 1200 + spell && tick < back - 4) CHECK(fake_pace.period == XSLOW_HALF_MS);
    // The page closes itself, and the focus is back four frames later.
    if (tick == back - 4) our_page(kXfrontClosed);
    if (tick == back - 1) CHECK(fake_pace.period == XSLOW_OURS_MS && log_has("our own page: it has closed"));
  }
  if (tick == back) {
    // Said again every quarter of a second, each word holding for a second, and at once where the pace is another.
    CHECK(fake_pace.tells >= focus_lost_for / 25 && fake_pace.tells <= focus_lost_for / 20 + 8 && !fake_pace.ends);
    world_state(XR_SESSION_STATE_FOCUSED);
  }
  if (tick == back + 2) {
    CHECK(!fake_pace.slow && fake_pace.ends == 1);
    CHECK(log_has("visionOS has its full pace again: the focus is back, "));
  }
  if (tick > back && tick <= back + 300) CHECK(shown.picture && shown.opacity == 1);
  if (tick == back + 300) {
    CHECK(fake_pace.ends == 1 && !fake_pace.slow && fake_pace.tells <= focus_lost_for / 20 + 8);
    our_page(kXfrontNone);
    stop();
  }
}

// The marker test (xr_marker.h): a quad of its own, each picture released while its second batch is held, and all of
// it gone when the time is over. The fake GPU finishes a batch at once, so every picture is "waited for by nobody".
static uint32_t marker_quads(void) {
  uint32_t n = 0;
  for (int i = 0; i < shown.quads; ++i)
    n += shown.quad[i].rect.extent.width == kXmarkerPixels && shown.quad[i].swapchain == fake_marker.swapchain;
  return n;
}
static void marker(void) {
  static int swapchains;
  if (tick == 1) memset(&fake_marker, 0, sizeof fake_marker);
  if (tick == 20) ready();
  if (tick == 100) {
    swapchains = fake_swapchain_count;
    CHECK(world.device_timeline && !marker_quads());
    Java_dev_pision_app_XrHost_nativeMarkerTest(&fake_env, NULL, 2);
  }
  if (tick == 110) CHECK(fake_swapchain_count == swapchains + 1 && fake_marker.paints == 2 && marker_quads() == 1);
  if (tick == 140) world_state(XR_SESSION_STATE_VISIBLE);  // no picture without the focus
  if (tick == 200) world_state(XR_SESSION_STATE_FOCUSED);
  if (tick == 400) {
    // Pictures at 0 s, at 1.1 s as the focus is back (the one due at 0.5 s), and at 1.6 s; the test ends at 2 s.
    CHECK(log_has("marker test over: 3 pictures") && log_has("for 3 the app's thread waited for nothing"));
    CHECK(log_has("the app's thread waited for nothing; the XR thread's longest stretch meanwhile: "));  // and where it was
    CHECK(fake_marker.paints == 6 && fake_marker.held == 3 && fake_marker.released_held == 3);
    CHECK(atomic_load(&fake_marker.signalled) == 3 && !marker_quads() && !fake_swapchains[swapchains + 1].alive);
    // By the real clock: no second batch was let go sooner than it is said to be held.
    CHECK(atomic_load(&fake_marker.soonest_us) >= (kXmarkerHeldMs - 10) * 1000);
    stop();
  }
}
// Without the file at the start the device is as ever, and the test says why it does not run.
static void marker_unable(void) {
  static int swapchains;
  if (tick == 20) ready();
  if (tick == 100) {
    swapchains = fake_swapchain_count;
    CHECK(!world.device_timeline);
    Java_dev_pision_app_XrHost_nativeMarkerTest(&fake_env, NULL, 2);
  }
  if (tick == 130) {
    CHECK(fake_swapchain_count == swapchains && log_has("made without timeline semaphores"));
    stop();
  }
}
static void retire_imports(void) {
  // No pending frame. The display thread may mark an import, but Vulkan
  // destruction belongs to the XR thread, including before same-id reuse.
  guest.draws = false;
  if (tick != 5) return;
  AHardwareBuffer* a = HANDLE(AHardwareBuffer*, 0x1000);
  AHardwareBuffer* b = HANDLE(AHardwareBuffer*, 0x1001);
  struct Imported* first = import(a);
  struct Imported* second = import(b);
  CHECK(first && second && first != second);
  fake_sink.retire(fake_sink.context, a);
  fake_sink.retire(fake_sink.context, a);
  CHECK(first->image && second->image);
  reap_imports();
  CHECK(!first->image && second->image);
  fake_sink.retire(fake_sink.context, b);
  CHECK(import(b) && !atomic_load(&retired_imports));
  stop();
}

int main(void) {
  clocks();
  fake_between = between;
  world.offers_passthrough = world.offers_fade = true;
  session("Leave with a frame still being drawn", leave_with_frame);
  CHECK(pending_fence == -1);
  session("retire the old pool's Vulkan imports", retire_imports);
  session("a turn, a walk, two recentres", turning);
  CHECK(java.displays == 1);
  CHECK(picture_frames > 700);
  printf("  (%lld frames, an eye at most %.2f mm from where it was drawn)\n", (long long)picture_frames, worst * 1000);
  CHECK(fake_draws > 100 && !fake_copies);
  // The runtime's image is looked at until it was right once.
  CHECK(fake_panel_looks == 1 && log_has("the panel's image has the guest's bytes at all 288 points"));
  const int drawn = fake_draws;
  fake_no_views = true;
  session("a driver that has to copy the pictures", turning);
  CHECK(fake_draws == drawn && fake_copies > 100 && fake_panel_looks == 2);
  fake_no_views = false;
  fake_spoils = true;
  session("the runtime's image gets other bytes", turning);
  CHECK(fake_panel_looks > 3 && log_has("the panel's image is not the guest's picture: 96 of 288 points differ, by up to 1 of 255"));
  fake_spoils = false;
  session("shell takes focus and gives it back", shell_focus);
  focus_lost_for = 90 * 20;
  session("without the focus for 20 s: paced slowly, and the picture stays in the room", without_focus);
  focus_lost_for = 18;
  session("without the focus for a fifth of a second", without_focus);
  focus_never = fake_no_focus = true;
  session("a session that never has the focus is never slow", without_focus);
  focus_never = fake_no_focus = false, focus_stops = true;
  session("the session is left as it loses the focus: slow for five seconds more", without_focus);
  // Slow by the first of the three states, although the look ends with a session that does not run; and as nobody
  // says the word again, it is said once more for the five seconds.
  CHECK(fake_pace.slow && fake_pace.tells == 2 && fake_pace.lasts == XSLOW_AFTER_STOP_NS / 1000000 && !fake_pace.ends);
  CHECK(log_has("visionOS is paced slowly, a picture in 500 ms") && log_has("visionOS stays slow for 5.0 s more"));
  focus_stops = false, focus_lost_for = 90 * 5, fake_pace.deaf = true;
  session("without the focus, and no gpu-host takes the word", without_focus);
  fake_pace.deaf = false;
  session("the marker test, not prepared", marker_unable);
  world.timeline = true;
  session("the marker test, a device as ever", marker_unable);
  Java_dev_pision_app_XrHost_nativeMarkerAble(&fake_env, NULL, JNI_TRUE);
  session("the marker test", marker);
  world.timeline = false;
  session("the marker test, a GPU without timeline semaphores", marker_unable);
  CHECK(log_has("the GPU has no timeline semaphores"));
  Java_dev_pision_app_XrHost_nativeMarkerAble(&fake_env, NULL, JNI_FALSE);
  session("how far the picture is behind", measured);
  session("480 XR frames at one drawing pose", old_picture);
  world.turning = xray_v3(0, 0, 0);
  session("visionOS hangs", hang);
  CHECK(gone_after > 30 && gone_after <= 46);
  printf("  (its picture was gone after %.2f s)\n", gone_after / 90.0);
  session("it hung while Pision was away: no picture", hangs_at_return);
  hang_busy = true;
  session("it hung while Pision was away: old pictures", hangs_at_return);
  hang_still = true;
  session("a still picture before a still head", hangs_at_return);
  hang_busy = false;
  session("no picture before a still head, and the runtime does not say who wears it", hangs_at_return);
  world.presence = 1;
  session("no picture before a still head, worn as the runtime says", hangs_at_return);
  hang_busy = true, world.presence = 0;
  hang_still = false, hang_off = true, world.presence = 1;
  session("a still picture, and nobody wears the headset", hangs_at_return);
  hang_busy = hang_off = false, hang_lives = true, world.presence = 0;
  session("back at a visionOS that lives", hangs_at_return);
  hang_lives = false, world.presence = 1;
  session("it hangs in use, with the headset off for a moment", hangs_in_use);
  world.presence = 0, hang_host = true;
  session("gpu-host is lost in use", hangs_in_use);
  hang_host = false, hang_making = true;
  session("the driver makes pipelines for 40 s", hangs_in_use);
  hang_making = false;
  for (int k = 0; k < 6; ++k) {
    leave_starts = k & 1, leave_wand = k >= 4, leave_hand = k / 2 & 1;
    session(leave_starts ? "leaving while visionOS starts" : "leaving a visionOS that hangs", leaves);
  }
  session("tracking and link gone: the menu button", menu);
  // The check of the log is one: it finds the values in lines of an older kind.
  CHECK(log_tells_a_value("visionOS: pinch right at 0.123, -0.045"));
  CHECK(log_tells_a_value("visionOS: the right hand went 12, 3, -4 mm in 0.31 s, from 0.10, -0.20, -0.30"));
  CHECK(log_tells_a_value("pinch touch 0 at 0.500, 0.250 (left hand)") && log_tells_a_value("the crown is let go, 40 units in all"));
  CHECK(!log_tells_a_value("the crown is let go: the hand moved it, for more, along an arc"));
  CHECK(log_tells_a_value("the head at up to 60 degrees/s") && log_tells_a_value("gaze check: point 20 right 0 up: off 1.25 right"));
  CHECK(!log_tells_a_value("visionOS: pinch ended after 0.31 s: short, moved (right hand)") && !log_tells_a_value("the longest time without one 0.06 s"));
  session("eyes and hands", input);
  CHECK(log_has("visionOS: pinch right") && log_has("visionOS: pinch ended after 0.88 s: long, moved (right hand)"));
  session("a drag's reach", reach);
  CHECK(log_has("visionOS: the runtime has not said yet how far the fingers are closed"));
  Java_dev_pision_app_XrHost_nativeOfferTracking(&fake_env, NULL, JNI_TRUE);
  session("taps in a row, and a hand at rest", resting);
  Java_dev_pision_app_XrHost_nativeOfferTracking(&fake_env, NULL, JNI_FALSE);
  CHECK(log_has("visionOS: the runtime's own pinches meanwhile: 1, closed for 0.1") && log_has("visionOS: pinch cut off after 0.1"));
  CHECK(log_has("visionOS: the runtime's own pinches meanwhile: 0, closed for 0.00 s: a hand at rest"));
  for (world.presence = 0; world.presence < 3; ++world.presence) {
    Java_dev_pision_app_XrHost_nativeOfferTracking(&fake_env, NULL, JNI_TRUE);
    session(world.presence == 0 ? "tracking for arkitd" : world.presence == 1 ? "tracking for arkitd, and whether it is worn"
                                                        : "tracking for arkitd, no instance with the wearer", tracking);
    const bool told = world.presence == 1;
    CHECK(java.lasts == (told ? 4 : 2) && java.record.flags == (kIdtrLast | (told ? kIdtrWornKnown | kIdtrWorn : 0)) && java.record.state == kIdtrStateLost && java.record.kinds == kIdtrHead);
    CHECK(no_hands() && no_gaze() && !java.record.head_flags && all_zero(&record_.record, sizeof record_.record));
    CHECK(world.presence_on == (world.presence == 1));
  }
  world.presence = 1;
  session("the head between the frames", motion);
  session("no eyes to follow, and a test's tap", head_looks);
  session("the gaze check, and tracking is asked for", gaze_check);
  Java_dev_pision_app_XrHost_nativeOfferTracking(&fake_env, NULL, JNI_FALSE);
  session("tracking nobody offers", not_offered);
  CHECK(world.presence_on);
  for (world.presence = 0; world.presence < 2; ++world.presence)
    session(world.presence ? "taken off, and the runtime says so" : "taken off, by the eyes alone", doff);
  session("the gaze check, interrupted", check_interrupted);
  world.presence = 0;
  session("the gaze check", gaze_check);
  CHECK(java.checked == 1);
  session("a controller", controller);
  session("Home by looking down", look_down);
  session("Home View held, and the head comes up", home_held);
  stays = true;
  session("Home View held, and the head stays down", home_held);
  stays = false;
  session("visionOS's crown by hand", crown);
  with_wand = true;
  session("visionOS's crown by a controller", crown);
  session("a crown called off", crown_off);
  session("a jump nobody tells", untold);
  session("poses that do not get through", deaf);
  session("head-locked, then the room", locked);
  session("visionOS restarts", restarts);
  session("a recentre", recentre);
  session("a recentre, and leaving at once", recentre_and_leave);
  CHECK(java.ups == 1);
  session("a recentre, and the session stops", recentre_and_doff);
  CHECK(java.ups == 1);
  session("a recentre, the headset off and on again", recentre_and_don);
  session("a recentre while visionOS hangs", recentre_in_a_hang);
  session("the display comes on again", wake);
  session("a visionOS that draws one flat picture", drawn_flat);
  session("the eyes change", other_eyes);
  session("colours: no such extension", no_colours);
  CHECK(!world.colours_on);
  world.offers_colours = 1;
  session("colours: P3", colours);
  world.colours_told = 0;
  world.offers_colours = 2;
  session("colours: a runtime without P3", no_colours);
  CHECK(world.colours_on && log_has("the runtime does not take that"));
  world.offers_colours = 0;
  world.offers_levels = true;
  session("performance: high, then heat", high);
  world.offers_levels = false, world.asked = 0;
  session("performance: high, no such extension", no_level);
  for (int k = 0; k < 6; ++k) {
    world.offers_passthrough = k < 2, world.offers_blend = k >= 2 && k < 4;
    wants_room = k & 1;
    world.offers_fade = k != 1;
    session(k < 2 ? "the room, a layer" : k < 4 ? "the room, a blend mode" : "no room", room_kinds);
  }
  world.offers_passthrough = world.offers_fade = true, world.offers_blend = false, wants_room = false;
  wants_room = true;
  session("the wearer walks off in an environment", walk_off);
  wants_room = false;
  session("the wearer walks off, with the room switched off", walk_off);
  session("the start and a hang, with the room switched off", start_in_black);
  world.passthrough_fails = world.offers_blend = true;
  session("the room is needed, and there is no passthrough", room_by_blending);
  world.offers_blend = false;
  session("the room is needed, and there is no way to show it", room_by_blending);
  world.passthrough_fails = false;
  wants_room = true;
  session("visionOS hangs, with the room behind it", hang);
  wants_room = false;
  g_images = host_images, g_offer_image = host_offer, draws_itself = true;
  int all_direct = 0, all_copied = 0, all_voided = 0;
  for (int k = 0; k < 40; ++k) {
    host.dice = 77 * (uint32_t)k + 5;
    direct_ticks = 1200;
    if (k == 0) {
      session("pictures drawn into the panel's images", into_images);
    } else {
      const int before = failures;
      quiet = true;
      session("the same, by other dice", into_images);
      quiet = false;
      if (failures != before) printf("  (dice %d)\n", k);
    }
    all_direct += host.direct, all_copied += host.copied, all_voided += host.voided;
  }
  printf("  (40 runs: %d pictures drawn into the images, %d copied, %d offers void)\n", all_direct, all_copied, all_voided);
  // A scene at rest: the first look says that the host's drawing is right, and there is no second one.
  log_counted[0] = "as the host draws into it has the bytes of the next picture, which was copied, at all 288 points";
  log_counted[1] = "as the host draws into it is not the guest's picture: 96 of 288 points differ from the next picture, which "
                   "was copied, by up to 1 of 255";
  log_counted[2] = "is not known: the picture changed";
  fake_still = true;
  session("a look at what the host draws into the images", looked_at);
  CHECK(log_counts[0] == 1 && log_counts[1] == 0 && look.right && !look.wrong && !look.moved);
  // The same scene, and other bytes in the runtime's images: said once, and looked at again every five seconds.
  fake_spoils = true;
  session("a look at images the host draws other bytes into", looked_at);
  CHECK(log_counts[0] == 1 && log_counts[1] == 1 && !look.right && look.wrong == 96 && !look.moved);
  fake_spoils = fake_still = false;
  // A scene that moves: every picture has other bytes, so nothing can be said, and nothing is. One look every five
  // seconds, and so one picture copied for it.
  session("a look at a scene that moves", looked_at);
  CHECK(log_counts[0] == 1 && log_counts[1] == 1 && log_counts[2] == 0);
  CHECK(!look.right && !look.wrong && look.moved >= 2 && look.moved <= 3);
  session("another host behind the link, and one that takes no images", other_images);
  no_files = "no memory of its own";
  session("images whose memory is not found", no_images);
  no_files = NULL;
  session("a picture overtakes another", overtakes);
  session("consecutive swaps for one drawing pose", repeated_pairs);
  session("how late the GPU is", lateness);
  paces();
  // The same dice again, the host at work between the frames' beginnings.
  host_beats = true, quiet = true;
  all_direct = all_copied = 0;
  for (int k = 0; k < 40; ++k) {
    host.dice = 77 * (uint32_t)k + 5;
    session("pictures drawn into the panel's images, at any time", into_images);
    all_direct += host.direct, all_copied += host.copied;
  }
  host_beats = quiet = false;
  printf("  (40 runs at any time: %d pictures drawn into the images, %d copied)\n", all_direct, all_copied);
  g_images = NULL, g_offer_image = NULL, draws_itself = false, fake_flags = 0;
  // Every picture comes 2 ms after the XR frame's beginning, while the tracking is asked for: the second look finds it, and
  // it is shown in that frame, wherever it belongs.
  later.after = 2000000, world.tracking_takes = 3000000;
  session("a turn, a walk, two recentres, all pictures late", turning);
  session("a jump nobody tells, all pictures late", untold);
  session("head-locked, then the room, all pictures late", locked);
  session("visionOS restarts, all pictures late", restarts);
  session("a recentre, all pictures late", recentre);
  session("visionOS hangs, all pictures late", hang);
  later.after = world.tracking_takes = 0;
  log_counted[0] = "visionOS is in space", log_counts[0] = 0;
  meanwhile = open_again;
  session("opened again while the session before still runs", opened_again);
  meanwhile = NULL;
  CHECK(log_counts[0] == 2 && frames_again == 50);  // the second has a session of its own
  loses_runtime("the runtime loses the session without a word", XR_ERROR_SESSION_LOST, -1);
  CHECK(java.exits == 1 && tick == 100 && fake_failures == 1);
  loses_runtime("the runtime's process is gone", XR_ERROR_INSTANCE_LOST, -1);
  CHECK(java.exits == 1 && tick == 100 && fake_failures <= 1);
  loses_runtime("the runtime only fails from now on", XR_ERROR_RUNTIME_FAILURE, -1);
  CHECK(java.exits == 1 && tick == 100 && fake_failures == 101);  // five seconds of asking 20 times a second
  loses_runtime("the runtime fails for two seconds", XR_ERROR_RUNTIME_FAILURE, 40);
  CHECK(!java.exits && tick == 200 && fake_failures == 40);
  fake_failures = 0;
  session("the runtime's process goes while no session runs", lost_at_rest);
  CHECK(java.exits == 1 && tick == 100);
  fake_fails = XR_SUCCESS;
  world.presence = 1;
  Java_dev_pision_app_XrHost_nativeOfferTracking(&fake_env, NULL, JNI_TRUE);
  session("taken off by the runtime's word, and eyes are seen all the same", doff_with_eyes);
  // A Meta Quest 3's runtime: name "Oculus OpenXR Runtime", Touch Plus offered, and 72/80/90/120 Hz.
  world.runtime_name = "Oculus OpenXR Runtime";
  world.offers_touch_plus = true;
  world.offers_rates = true;
  world.rate_count = 4;
  world.rates[0] = 72, world.rates[1] = 80, world.rates[2] = 90, world.rates[3] = 120;
  session("a Meta Quest 3's runtime: Touch Plus bindings and 90 Hz", meta_quest);
  world.runtime_name = NULL;
  world.offers_touch_plus = world.offers_rates = false;
  world.rate_count = 0;
  if (failures) return fprintf(stderr, "host_test: %d failed\n", failures), 1;
  puts("host_test: ok");
  return 0;
}
