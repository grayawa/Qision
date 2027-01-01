// SPDX-License-Identifier: GPL-3.0-or-later

// An OpenXR runtime, a Vulkan driver, a Java machine and a visionOS that are none, so that the whole
// host (app/xr/jni/xr_host.c) runs on a computer: app/xr/tests/host_test.c. Only what the host uses.
//
// The runtime has a physical room (its axes are the test's): the head, the eyes' ray and the hands are
// at places in it, and LOCAL lies in it somewhere and may jump. So a test can ask where in the real
// room a submitted eye or button stands. It holds the host to OpenXR's rules as well: images acquired,
// waited for and released in turn, unit quaternions, rectangles inside their swapchain, and nothing
// left behind. Time is the test's own: a frame takes 1/90 s and no waiting.
#pragma once
#include <ctype.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

// ---- before the host's file: Android's annotations, and the clock ----
#define __INTRODUCED_IN(x)
#ifndef __clang__
#define _Nonnull
#define _Nullable
#endif
#define pthread_setname_np(thread, name) ((void)0)
static int64_t fake_now = 1000000000000LL;  // CLOCK_MONOTONIC, ns
static int fake_clock(clockid_t clock, struct timespec* ts) {
  (void)clock;
  ts->tv_sec = fake_now / 1000000000LL, ts->tv_nsec = fake_now % 1000000000LL;
  return 0;
}
#define clock_gettime fake_clock
#define usleep(us) ((void)(fake_now += (int64_t)(us) * 1000))

#define XR_NO_MOTION_THREAD
#define XR_DIRECT_FAKE

#include "../jni/xr_host.c"

static int failures;
#define CHECK(cond)                                              \
  do {                                                           \
    if (!(cond)) {                                               \
      if (++failures <= 20) fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                            \
  } while (0)

// No value of the hands, the gaze or the head goes into any log: what the host says of them is counts, yes or no, and
// times. So a number with a point is a time, a rate or a share, and no number at all is a length or an angle. What the
// host's own constants say is let through.
static bool log_tells_a_value(const char* line) {
  static const char* const kOwn[] = {"runtime: ", "vulkan: ", "visionOS: a screen of ", "display: ", "refresh rates: ", "pacing: "};
  static const char* const kTimes[] = {" ms", " s ", " s,", " s;", " s:", " s)", "%", " %", " fps", " Hz", " records a second",
                                       " new samples a second", " samples a second", " new ones a second", " a second",
                                       " arrived", " copied", " of a step"};
  static const char* const kLengths[] = {"mm", "cm", "m", "degrees", "degree", "deg", "metres", "radians", "units"};
  for (size_t i = 0; i < sizeof kOwn / sizeof *kOwn; ++i)
    if (!strncmp(line, kOwn[i], strlen(kOwn[i]))) return false;
  for (const char* at = line; *at;) {
    const bool begins = isdigit((unsigned char)*at) && (at == line || (!isalnum((unsigned char)at[-1]) && at[-1] != '_'));
    if (!begins) {
      ++at;
      continue;
    }
    bool point = false;
    while (isdigit((unsigned char)*at) || (*at == '.' && isdigit((unsigned char)at[1]))) point |= *at++ == '.';
    const char* unit = at + (*at == ' ');
    const size_t word = strcspn(unit, " ,;:()/");
    for (size_t i = 0; i < sizeof kLengths / sizeof *kLengths; ++i)
      if (word == strlen(kLengths[i]) && !strncmp(unit, kLengths[i], word)) return true;
    bool time = !strcmp(at, " s");
    for (size_t i = 0; i < sizeof kTimes / sizeof *kTimes; ++i) time |= !strncmp(at, kTimes[i], strlen(kTimes[i]));
    if (point && !time) return true;
  }
  return false;
}

static char log_kept[64][400];  // the newest lines
static unsigned log_lines;
// Lines with these words, counted over the whole run: for a check that an older session's line must not answer.
enum { kLogCounted = 4 };
static const char* log_counted[kLogCounted];
static int log_counts[kLogCounted];
// Whether one of them has this in it.
static bool log_has(const char* what) {
  for (unsigned i = 0; i < 64; ++i)
    if (strstr(log_kept[i], what)) return true;
  return false;
}

int __android_log_print(int prio, const char* tag, const char* format, ...) {
  (void)prio, (void)tag;
  char line[2000];
  va_list a;
  va_start(a, format);
  vsnprintf(line, sizeof line, format, a);
  va_end(a);
  static pthread_mutex_t one = PTHREAD_MUTEX_INITIALIZER;
  pthread_mutex_lock(&one);
  snprintf(log_kept[log_lines++ % 64], sizeof *log_kept, "%s", line);
  for (int i = 0; i < kLogCounted; ++i) log_counts[i] += log_counted[i] && strstr(line, log_counted[i]);
  if (log_tells_a_value(line)) {
    if (++failures <= 20) fprintf(stderr, "a value in the log: %s\n", line);
  }
  pthread_mutex_unlock(&one);
  if (getenv("FAKE_LOG")) fprintf(stderr, "%9.3f %s\n", fake_now / 1e9 - 1000, line);
  return 0;
}

// ---- the physical room ----

#define FAKE_PERIOD 11111111LL
#define FAKE_XR_AHEAD 7000000000LL  // XrTime is not CLOCK_MONOTONIC

static XroomPose world_view(XroomPose p, XrayV3 to) {  // a pose at p.at whose -z goes to a point
  const XrayV3 d = xray_normalize(xray_sub(to, p.at));
  return (XroomPose){xroom_facing(atan2f(-d.x, -d.z), asinf(d.y)), p.at};
}

static struct {
  // What a test sets.
  XroomPose head;
  bool tracked;
  XrayV3 velocity;  // of the head, in the room
  XrayV3 turning;   // radians a second, the same
  bool eyes;        // tracked
  XrayV3 looks_at;  // from the head's middle
  bool hand[2], pinch[2];
  float tips[2];        // how far they are apart, in place of what `pinch` says (0: that)
  bool tells_strength;  // of the hands' pinches, as trigger
  XrayV3 hand_at[2];
  bool no_speeds;       // of the joints: not told
  // The wrist goes and turns by these, from hand_at at `hand_from`, and is held from 5 ms after it on.
  XrTime hand_from;
  XrayV3 hand_goes, hand_turns;
  bool wand[2];  // a controller in place of the hand
  XroomPose wand_pose[2];
  float trigger[2];
  bool menu;
  bool offers_passthrough, offers_fade, offers_blend, offers_levels;
  int offers_colours;  // XR_FB_color_space: 0 no, 1 with P3, 2 without
  // The runtime's own.
  XroomPose local, local_next;
  int64_t local_changes;  // XrTime (0: never)
  XrEventDataBuffer events[8];
  int event_count;
  int64_t frames;
  int objects;  // alive
  bool in_frame, passthrough_runs, passthrough_fails;
  int passthroughs;  // made in this session: from the first on PICO has the cameras' picture behind the app's
 
  bool levels_on;  // XR_EXT_performance_settings, enabled
  int asked, cpu_level, gpu_level;
  bool colours_on;
  int colour_space, colours_told;  // what the runtime was told last, and how often
  int presence;  // XR_EXT_user_presence: 0 not offered, 1 it works, 2 offered, and no instance with it
  bool presence_on;
  // Meta Quest 3's runtime: its name (xrGetInstanceProperties), its Touch Plus profile and its refresh rates.
  const char* runtime_name;  // NULL: none said
  bool offers_touch_plus, touch_plus_on;
  bool offers_rates;
  float rates[8];
  uint32_t rate_count;
  float rate_asked;
  int rate_requests;
  int64_t gaze_late;  // ns that its samples are older than usual
  int hand_reads, gaze_reads;  // of the joints with their velocities, and of the gaze with its sample's time
  bool joints_apart;  // each joint has its own place, and moves
  bool guessed;  // the head is where the runtime guesses it to be
  bool no_place;  // and only which way it looks
  int64_t tracking_takes;  // ns that pass while the actions are asked for
  int64_t end_by;      // after its beginning a frame has to end by then, or misses the next beat (0: a period)
  int missed;          // beats
  int64_t image_until;  // the compositor reads the panel's next image until then
  int image_late;      // so many looks at the next image find it still in use
  bool timeline;       // the GPU has timeline semaphores (the marker test's)
  bool device_timeline;  // and the device was made with them
} world;

static XroomPose world_local(int64_t time) {
  return world.local_changes && time >= world.local_changes ? world.local_next : world.local;
}

static int fake_profile_count;  // the bindings of the last instance

static void world_event(const void* e, size_t size) { memcpy(&world.events[world.event_count++], e, size); }

// The wearer recentres: LOCAL goes to `at` some time from now, and the runtime says so, or not how far.
static void world_recentre(XroomPose at, bool told) {
  world.local = world_local(INT64_MAX);
  world.local_next = at;
  XrEventDataReferenceSpaceChangePending e = {XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING};
  e.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
  e.changeTime = world.local_changes = fake_now + FAKE_XR_AHEAD + 4 * FAKE_PERIOD;
  e.poseValid = told;
  const XroomPose in = xroom_compose(xroom_invert(world.local), at);
  if (told) e.poseInPreviousSpace = (XrPosef){{in.turn.x, in.turn.y, in.turn.z, in.turn.w}, {in.at.x, in.at.y, in.at.z}};
  world_event(&e, sizeof e);
}

static void world_state(XrSessionState state) {
  XrEventDataSessionStateChanged e = {XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED};
  e.state = state;
  world_event(&e, sizeof e);
}

// ---- OpenXR ----

enum { kSpaceLocal = 1, kSpaceView, kSpaceAim0, kSpaceAim1, kSpaceGaze };
struct FakeSwapchain {
  bool alive, acquired, waited, released;
  uint32_t width, height, next;
  XrSwapchainUsageFlags usage;
  // What is in each image (a picture's number, 0: nothing), until when the GPU draws in it, and the image released last.
  struct {
    int picture;
    int64_t busy;
  } image[3];
  int last;
};
static struct FakeSwapchain fake_swapchains[2048];
static int fake_swapchain_count;
static struct XroomEye fake_eyes[2] = {{1.2f, 0.9f, 1.0f, 1.1f, {{0, 0, 0, 1}, {-0.032f, 0, 0}}},
                                       {0.9f, 1.2f, 1.0f, 1.1f, {{0, 0, 0, 1}, {0.032f, 0, 0}}}};
static void (*fake_step)(void);  // the test's, before each XR frame

// The frame submitted last, in the physical room.
static struct {
  bool room, black, picture, picture_locked, picture_blends, blend_mode;
  float opacity;
  XroomPose eye[2];
  XrFovf fov[2];
  XrRect2Di rect[2];
  int picture_number;  // which picture is in the image the picture's layer shows
  int quads;
  struct {
    uint32_t swapchain;
    XroomPose at;
    XrExtent2Df size;
    XrRect2Di rect;
  } quad[8];
} shown;

#define HANDLE(T, n) ((T)(uintptr_t)(n))
#define NUMBER(h) ((int)(uintptr_t)(h))
static bool unit(XrQuaternionf q) { return fabsf(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w - 1) < 1e-3f; }

// Time goes on, and what comes meanwhile comes at its time.
static int64_t (*fake_between)(int64_t until);  // the test's: does what is due by `until`, at its time, and says when (0: nothing)
static void fake_pass(int64_t until) {
  int64_t at;
  while (fake_between && (at = fake_between(until))) CHECK(at <= until);
  if (until > fake_now) fake_now = until;
}
static int64_t fake_frame_at;  // when xrWaitFrame returned last: the display's beat
// The runtime fails: every wait for a frame answers so, this many times (-1: for good). A host that asks on and on ends the test.
static XrResult fake_fails;
static int fake_fails_for, fake_failures;
static XrResult fake_failure(void) {
  if (++fake_failures > 100000) {
    CHECK(!"the host gives a lost runtime up");
    atomic_store(&g.stop, true);
  }
  return fake_fails;
}
XrResult xrWaitFrame(XrSession s, const XrFrameWaitInfo* i, XrFrameState* st) {
  (void)s, (void)i;
  if (fake_fails && fake_fails_for) {
    if (fake_fails_for > 0) --fake_fails_for;
    return fake_failure();
  }
  // The next beat; a frame that ended too late for it has missed it.
  int64_t next = (fake_frame_at ? fake_frame_at : fake_now) + FAKE_PERIOD;
  while (next - FAKE_PERIOD + (world.end_by ? world.end_by : FAKE_PERIOD) < fake_now) next += FAKE_PERIOD, ++world.missed;
  fake_pass(next);
  fake_frame_at = fake_now;
  ++world.frames;
  if (fake_step) fake_step();
  st->predictedDisplayTime = fake_now + FAKE_XR_AHEAD + 2 * FAKE_PERIOD;
  st->predictedDisplayPeriod = FAKE_PERIOD;
  st->shouldRender = XR_TRUE;
  return XR_SUCCESS;
}
XrResult xrBeginFrame(XrSession s, const XrFrameBeginInfo* i) {
  (void)s, (void)i;
  CHECK(!world.in_frame);
  world.in_frame = true;
  return XR_SUCCESS;
}

static void fake_rect(XrSwapchainSubImage im) {
  const struct FakeSwapchain* c = &fake_swapchains[NUMBER(im.swapchain)];
  CHECK(c->alive && c->released);
  CHECK(im.imageRect.offset.x >= 0 && im.imageRect.offset.y >= 0 && im.imageRect.extent.width > 0 &&
        im.imageRect.offset.x + im.imageRect.extent.width <= (int)c->width &&
        im.imageRect.offset.y + im.imageRect.extent.height <= (int)c->height);
}

XrResult xrEndFrame(XrSession s, const XrFrameEndInfo* e) {
  (void)s;
  CHECK(world.in_frame);
  world.in_frame = false;
  CHECK(e->displayTime == fake_frame_at + FAKE_XR_AHEAD + 2 * FAKE_PERIOD);
  memset(&shown, 0, sizeof shown);
  shown.blend_mode = e->environmentBlendMode == XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND;
  CHECK(!shown.blend_mode || world.offers_blend);
  CHECK(e->layerCount <= 16);
  for (uint32_t i = 0; i < e->layerCount; ++i) {
    const XrCompositionLayerBaseHeader* h = e->layers[i];
    if (h->type == XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB) {
      CHECK(i == 0 && world.passthrough_runs && ((const XrCompositionLayerPassthroughFB*)h)->layerHandle);
      shown.room = true;
      continue;
    }
    const XroomPose base = NUMBER(h->space) == kSpaceView ? world.head : world_local(e->displayTime);
    CHECK(NUMBER(h->space) == kSpaceView || NUMBER(h->space) == kSpaceLocal);
    if (h->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
      const XrCompositionLayerProjection* p = (const XrCompositionLayerProjection*)h;
      if (NUMBER(p->views[0].subImage.swapchain) == NUMBER(g.full.black.handle)) {
        // The black under everything: opaque, in both eyes, with the head, and wider than what the eyes see.
        CHECK(i == 0 && p->viewCount == 2 && !p->next && !p->layerFlags && NUMBER(h->space) == kSpaceView);
        const struct FakeSwapchain* c = &fake_swapchains[NUMBER(p->views[0].subImage.swapchain)];
        CHECK(c->width <= 32 && c->height <= 32);  // it costs nothing to keep
        for (int v = 0; v < 2; ++v) {
          CHECK(NUMBER(p->views[v].subImage.swapchain) == NUMBER(g.full.black.handle) && unit(p->views[v].pose.orientation));
          fake_rect(p->views[v].subImage);
          const float more = 15 * 0.01745329f, most = 80 * 0.01745329f;  // a turn of 300 degrees a second, for 50 ms
          CHECK(-p->views[v].fov.angleLeft >= atanf(fake_eyes[v].left) + more && -p->views[v].fov.angleLeft < most);
          CHECK(p->views[v].fov.angleRight >= atanf(fake_eyes[v].right) + more && p->views[v].fov.angleRight < most);
          CHECK(p->views[v].fov.angleUp >= atanf(fake_eyes[v].up) + more && p->views[v].fov.angleUp < most);
          CHECK(-p->views[v].fov.angleDown >= atanf(fake_eyes[v].down) + more && -p->views[v].fov.angleDown < most);
        }
        shown.black = true;
        continue;
      }
      CHECK(p->viewCount == 2 && !shown.picture);
      shown.picture = true;
      shown.picture_locked = NUMBER(h->space) == kSpaceView;
      shown.picture_blends = h->layerFlags & XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
      shown.opacity = 1;
      if (p->next) {
        const XrCompositionLayerColorScaleBiasKHR* c = p->next;
        CHECK(world.offers_fade && c->type == XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR);
        shown.opacity = c->colorScale.a;
      }
      for (int v = 0; v < 2; ++v) {
        CHECK(unit(p->views[v].pose.orientation));
        CHECK(p->views[v].fov.angleLeft < p->views[v].fov.angleRight && p->views[v].fov.angleDown < p->views[v].fov.angleUp);
        fake_rect(p->views[v].subImage);
        const struct FakeSwapchain* c = &fake_swapchains[NUMBER(p->views[v].subImage.swapchain)];
        shown.picture_number = c->image[c->last].picture;
        shown.eye[v] = xroom_compose(base, (XroomPose){xq(p->views[v].pose.orientation), xv(p->views[v].pose.position)});
        shown.fov[v] = p->views[v].fov;
        shown.rect[v] = p->views[v].subImage.imageRect;
      }
    } else {
      CHECK(h->type == XR_TYPE_COMPOSITION_LAYER_QUAD);
      const XrCompositionLayerQuad* q = (const XrCompositionLayerQuad*)h;
      CHECK(unit(q->pose.orientation) && q->size.width > 0 && q->size.height > 0);
      fake_rect(q->subImage);
      shown.quad[shown.quads].swapchain = (uint32_t)NUMBER(q->subImage.swapchain);
      shown.quad[shown.quads].at = xroom_compose(base, (XroomPose){xq(q->pose.orientation), xv(q->pose.position)});
      shown.quad[shown.quads].size = q->size;
      shown.quad[shown.quads++].rect = q->subImage.imageRect;
    }
  }
  // In every frame of every session: the room, or black where it would be, and never both. (The gaze check, a
  // developer's, has frames of its own with nothing but its points.)
  CHECK(g.gaze_check.on || shown.black == !(shown.room || shown.blend_mode));
  return XR_SUCCESS;
}

static XroomPose fake_space(XrSpace space, int64_t time, bool* there) {
  *there = world.tracked;
  switch (NUMBER(space)) {
    case kSpaceLocal: return *there = true, world_local(time);
    case kSpaceView: return world.head;
    case kSpaceGaze:
      *there = world.eyes;
      return world_view(world.head, world.looks_at);
    default: {
      const int h = NUMBER(space) - kSpaceAim0;
      *there = world.wand[h];
      return world.wand_pose[h];
    }
  }
}
XrResult xrLocateSpace(XrSpace space, XrSpace base, XrTime time, XrSpaceLocation* l) {
  bool a, b;
  const XroomPose p = xroom_compose(xroom_invert(fake_space(base, time, &b)), fake_space(space, time, &a));
  l->locationFlags = a && b ? 15 : 0;
  if (a && b && NUMBER(space) == kSpaceView && NUMBER(base) == kSpaceLocal)
    l->locationFlags = world.no_place ? 5 : world.guessed ? 3 : 15;
  // What is not valid is rubbish, as a runtime may leave it.
  l->pose = a && b ? (XrPosef){{p.turn.x, p.turn.y, p.turn.z, p.turn.w}, {p.at.x, p.at.y, p.at.z}}
                   : (XrPosef){{9, 9, 9, 9}, {NAN, NAN, NAN}};
  XrSpaceVelocity* v = l->next;
  if (v && v->type == XR_TYPE_EYE_GAZE_SAMPLE_TIME_EXT) {
    ++world.gaze_reads;
    // A new one every other frame, 12 ms old.
    ((XrEyeGazeSampleTimeEXT*)v)->time = fake_now + FAKE_XR_AHEAD - 12000000 - world.gaze_late - world.frames % 2 * FAKE_PERIOD;
  } else if (v) {
    const XrayV3 w = xray_rotate(xray_conj(world_local(time).turn), world.velocity);
    v->velocityFlags = a && b ? 3 : 0;
    v->linearVelocity = (XrVector3f){w.x, w.y, w.z};
    const XrayV3 t = xray_rotate(xray_conj(world_local(time).turn), world.turning);
    v->angularVelocity = (XrVector3f){t.x, t.y, t.z};
  }
  return XR_SUCCESS;
}
XrResult xrLocateViews(XrSession s, const XrViewLocateInfo* i, XrViewState* st, uint32_t cap, uint32_t* n, XrView* v) {
  (void)s, (void)i, (void)cap;
  st->viewStateFlags = world.tracked ? 15 : 0;
  *n = 2;
  for (int e = 0; e < 2; ++e) {
    const struct XroomEye* y = &fake_eyes[e];
    v[e].pose = (XrPosef){{y->pose.turn.x, y->pose.turn.y, y->pose.turn.z, y->pose.turn.w}, {y->pose.at.x, y->pose.at.y, y->pose.at.z}};
    v[e].fov = (XrFovf){-atanf(y->left), atanf(y->right), atanf(y->up), -atanf(y->down)};
  }
  return XR_SUCCESS;
}

static XrPosef fake_wrist(int h, XrTime time) {
  const float t = (float)fmin((time - world.hand_from) / 1e9, 0.005), angle = xray_length(world.hand_turns) * t;
  const XrayV3 axis = angle ? xray_scale(xray_normalize(world.hand_turns), sinf(angle / 2)) : xray_v3(0, 0, 0);
  const XroomPose is = {{axis.x, axis.y, axis.z, cosf(angle / 2)},
                        xray_add(xray_add(world.hand_at[h], xray_v3(0.001f, 0, 0)), xray_scale(world.hand_goes, t))};
  const XroomPose k = xroom_compose(xroom_invert(world_local(time)), is);
  return (XrPosef){{k.turn.x, k.turn.y, k.turn.z, k.turn.w}, {k.at.x, k.at.y, k.at.z}};
}

static XrResult fake_locate_hand(XrHandTrackerEXT t, const XrHandJointsLocateInfoEXT* i, XrHandJointLocationsEXT* l) {
  const int h = NUMBER(t) - 1;
  XrHandJointVelocitiesEXT* moves = l->next;
  if (moves) {
    CHECK(moves->type == XR_TYPE_HAND_JOINT_VELOCITIES_EXT && moves->jointCount == XR_HAND_JOINT_COUNT_EXT);
    ++world.hand_reads;
  }
  l->isActive = world.hand[h];
  if (!world.hand[h]) return XR_SUCCESS;
  const XrayV3 p = xroom_point(xroom_invert(world_local(i->time)), world.hand_at[h]);
  const float apart = world.tips[h] ? world.tips[h] / 2 : world.pinch[h] ? 0.004f : 0.03f;
  for (int j = 0; j < XR_HAND_JOINT_COUNT_EXT; ++j) {
    l->jointLocations[j].locationFlags = 15;
    l->jointLocations[j].pose = (XrPosef){{0, 0, 0, 1}, {p.x, p.y, p.z}};
  }
  if (moves && world.joints_apart) {
    // Each joint a millimetre further along the room's x, turned as the room is.
    const XrayQuat turn = xray_conj(world_local(i->time).turn);
    for (int j = 0; j < XR_HAND_JOINT_COUNT_EXT; ++j) {
      const XrayV3 q = xroom_point(xroom_invert(world_local(i->time)), xray_add(world.hand_at[h], xray_v3(0.001f * j, 0, 0)));
      l->jointLocations[j].pose = (XrPosef){{turn.x, turn.y, turn.z, turn.w}, {q.x, q.y, q.z}};
      l->jointLocations[j].radius = 0.01f;
      moves->jointVelocities[j].velocityFlags = 1;
      const XrayV3 w = xray_rotate(turn, xray_v3((float)j, 0, 0));
      moves->jointVelocities[j].linearVelocity = (XrVector3f){w.x, w.y, w.z};
      if (world.no_speeds) moves->jointVelocities[j].velocityFlags = 0;
    }
    l->jointLocations[XR_HAND_JOINT_WRIST_EXT].pose = fake_wrist(h, i->time);
    // One the runtime does not know, and one that is rubbish though it says it does.
    l->jointLocations[XR_HAND_JOINT_LITTLE_TIP_EXT].locationFlags = 0;
    l->jointLocations[XR_HAND_JOINT_LITTLE_TIP_EXT].pose = (XrPosef){{9, 9, 9, 9}, {NAN, NAN, NAN}};
    l->jointLocations[XR_HAND_JOINT_RING_TIP_EXT].pose = (XrPosef){{0, 0, 0, 0}, {NAN, 0, 0}};
    return XR_SUCCESS;
  }
  if (world.joints_apart) l->jointLocations[XR_HAND_JOINT_WRIST_EXT].pose = fake_wrist(h, i->time);
  l->jointLocations[XR_HAND_JOINT_THUMB_TIP_EXT].pose.position = (XrVector3f){p.x, p.y - apart, p.z};
  l->jointLocations[XR_HAND_JOINT_INDEX_TIP_EXT].pose.position = (XrVector3f){p.x, p.y + apart, p.z};
  return XR_SUCCESS;
}

XrResult xrPollEvent(XrInstance i, XrEventDataBuffer* e) {
  (void)i;
  if (fake_fails == XR_ERROR_INSTANCE_LOST) return fake_failure();
  if (!world.event_count) return XR_EVENT_UNAVAILABLE;
  *e = world.events[0];
  memmove(world.events, world.events + 1, sizeof world.events - sizeof *world.events);
  --world.event_count;
  return XR_SUCCESS;
}

#define MAKE(name, T, info)                                    \
  XrResult name(XrSession s, const info* i, T* out) {          \
    (void)s, (void)i;                                          \
    ++world.objects;                                           \
    *out = HANDLE(T, 1);                                       \
    return XR_SUCCESS;                                         \
  }
#define DROP(name, T)                                          \
  XrResult name(T h) {                                         \
    CHECK(h);                                                  \
    --world.objects;                                           \
    return XR_SUCCESS;                                         \
  }
XrResult xrCreateInstance(const XrInstanceCreateInfo* i, XrInstance* out) {
  world.levels_on = world.presence_on = world.colours_on = world.touch_plus_on = false;
  world.rate_asked = 0, world.rate_requests = 0;
  fake_profile_count = 0;
  for (uint32_t k = 0; k < i->enabledExtensionCount; ++k) {
    CHECK(strcmp(i->enabledExtensionNames[k], XR_FB_PASSTHROUGH_EXTENSION_NAME) || world.offers_passthrough);
    if (!strcmp(i->enabledExtensionNames[k], XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME)) world.levels_on = true;
    if (!strcmp(i->enabledExtensionNames[k], XR_EXT_USER_PRESENCE_EXTENSION_NAME)) world.presence_on = true;
    if (!strcmp(i->enabledExtensionNames[k], XR_FB_COLOR_SPACE_EXTENSION_NAME)) world.colours_on = true;
    if (!strcmp(i->enabledExtensionNames[k], "XR_META_touch_controller_plus")) world.touch_plus_on = true;
    if (!strcmp(i->enabledExtensionNames[k], XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME)) CHECK(world.offers_rates);
  }
  CHECK(!world.levels_on || world.offers_levels);
  CHECK(!world.colours_on || world.offers_colours);
  CHECK(!world.presence_on || world.presence);
  CHECK(!world.touch_plus_on || world.offers_touch_plus);
  if (world.presence_on && world.presence == 2) return world.presence_on = false, XR_ERROR_VALIDATION_FAILURE;
  ++world.objects;
  return *out = HANDLE(XrInstance, 1), XR_SUCCESS;
}
static bool fake_no_focus;  // the session begins behind something of the system's, and stays there
XrResult xrCreateSession(XrInstance n, const XrSessionCreateInfo* i, XrSession* out) {
  (void)n, (void)i;
  ++world.objects;
  world.colour_space = -1;  // what it finds appropriate
  world_state(XR_SESSION_STATE_READY);
  world_state(fake_no_focus ? XR_SESSION_STATE_VISIBLE : XR_SESSION_STATE_FOCUSED);
  return *out = HANDLE(XrSession, 1), XR_SUCCESS;
}
XrResult xrCreateReferenceSpace(XrSession s, const XrReferenceSpaceCreateInfo* i, XrSpace* out) {
  (void)s;
  ++world.objects;
  return *out = HANDLE(XrSpace, i->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_VIEW ? kSpaceView : kSpaceLocal), XR_SUCCESS;
}
static XrAction fake_gaze_action;
XrResult xrCreateActionSpace(XrSession s, const XrActionSpaceCreateInfo* i, XrSpace* out) {
  (void)s;
  ++world.objects;
  *out = HANDLE(XrSpace, i->action == fake_gaze_action ? kSpaceGaze : i->subactionPath == g.hands[1] ? kSpaceAim1 : kSpaceAim0);
  return XR_SUCCESS;
}
enum { kActionAim = 1, kActionSelect, kActionExit, kActionGaze };
XrResult xrCreateAction(XrActionSet s, const XrActionCreateInfo* i, XrAction* out) {
  (void)s;
  const char* names[] = {"", "aim", "select", "exit", "gaze"};
  for (int k = 1; k < 5; ++k)
    if (!strcmp(i->actionName, names[k])) *out = HANDLE(XrAction, k);
  if (!strcmp(i->actionName, "gaze")) fake_gaze_action = *out;
  return XR_SUCCESS;
}
XrResult xrCreateActionSet(XrInstance i, const XrActionSetCreateInfo* c, XrActionSet* out) {
  (void)i, (void)c;
  ++world.objects;
  return *out = HANDLE(XrActionSet, 1), XR_SUCCESS;
}
// The marker test (xr_marker.h): what was painted into its images, what waits for which value of its semaphore, and how
// far another thread has signalled it.
static struct {
  int paints, held, released_held;  // clears; batches submitted before their value was signalled; images released so
  uint64_t waits;                   // the value the batch submitted last waits for
  _Atomic uint64_t signalled;
  _Atomic int64_t submitted_us, soonest_us;  // by the real clock: the last such batch, and the shortest time to its signal
  uint32_t swapchain;               // the one painted into last
} fake_marker;
static int64_t fake_real_us(void) {
  struct timeval now;
  gettimeofday(&now, NULL);
  return now.tv_sec * 1000000LL + now.tv_usec;
}
XrResult xrCreateSwapchain(XrSession s, const XrSwapchainCreateInfo* i, XrSwapchain* out) {
  (void)s;
  ++world.objects;
  const int n = ++fake_swapchain_count;
  fake_swapchains[n] = (struct FakeSwapchain){.alive = true, .width = i->width, .height = i->height, .usage = i->usageFlags};
  return *out = HANDLE(XrSwapchain, n), XR_SUCCESS;
}
XrResult xrDestroySwapchain(XrSwapchain h) {
  CHECK(fake_swapchains[NUMBER(h)].alive);
  fake_swapchains[NUMBER(h)].alive = false;
  --world.objects;
  return XR_SUCCESS;
}
DROP(xrDestroyInstance, XrInstance)
DROP(xrDestroySession, XrSession)
DROP(xrDestroySpace, XrSpace)
DROP(xrDestroyActionSet, XrActionSet)
XrResult xrEnumerateSwapchainImages(XrSwapchain h, uint32_t cap, uint32_t* n, XrSwapchainImageBaseHeader* im) {
  *n = 3;
  for (uint32_t i = 0; i < cap; ++i) ((XrSwapchainImageVulkan2KHR*)im)[i].image = HANDLE(VkImage, NUMBER(h) * 10 + (int)i);  // fake_image
  return XR_SUCCESS;
}
XrResult xrAcquireSwapchainImage(XrSwapchain h, const XrSwapchainImageAcquireInfo* i, uint32_t* index) {
  (void)i;
  struct FakeSwapchain* c = &fake_swapchains[NUMBER(h)];
  CHECK(!c->acquired);
  c->acquired = true, c->waited = false;
  *index = c->next++ % 3;
  return XR_SUCCESS;
}
XrResult xrWaitSwapchainImage(XrSwapchain h, const XrSwapchainImageWaitInfo* i) {
  struct FakeSwapchain* c = &fake_swapchains[NUMBER(h)];
  CHECK(c->acquired && !c->waited);
  if (i->timeout == 0 && world.image_late > 0 && world.image_late--) return XR_TIMEOUT_EXPIRED;
  if (world.image_until > fake_now) {
    const bool enough = fake_now + i->timeout >= world.image_until;
    fake_pass(enough ? world.image_until : fake_now + i->timeout);
    if (!enough) return XR_TIMEOUT_EXPIRED;
  }
  c->waited = true;
  return XR_SUCCESS;
}
XrResult xrReleaseSwapchainImage(XrSwapchain h, const XrSwapchainImageReleaseInfo* i) {
  (void)i;
  struct FakeSwapchain* c = &fake_swapchains[NUMBER(h)];
  CHECK(c->acquired && c->waited);
  if ((uint32_t)NUMBER(h) == fake_marker.swapchain) fake_marker.released_held += fake_marker.waits > atomic_load(&fake_marker.signalled);
  c->acquired = false, c->released = true;
  c->last = (int)((c->next - 1) % 3);
  return XR_SUCCESS;
}
XrResult xrAttachSessionActionSets(XrSession s, const XrSessionActionSetsAttachInfo* i) { return (void)s, (void)i, XR_SUCCESS; }
static void world_worn(bool worn) {
  const XrEventDataUserPresenceChangedEXT e = {XR_TYPE_EVENT_DATA_USER_PRESENCE_CHANGED_EXT, NULL, HANDLE(XrSession, 1), worn};
  if (world.presence_on) world_event(&e, sizeof e);
}
XrResult xrBeginSession(XrSession s, const XrSessionBeginInfo* i) { return (void)s, (void)i, world_worn(true), XR_SUCCESS; }
XrResult xrEndSession(XrSession s) { return (void)s, XR_SUCCESS; }
XrResult xrSyncActions(XrSession s, const XrActionsSyncInfo* i) {
  if (world.tracking_takes) fake_pass(fake_now + world.tracking_takes);
  return (void)s, (void)i, XR_SUCCESS;
}
XrResult xrEnumerateEnvironmentBlendModes(XrInstance i, XrSystemId y, XrViewConfigurationType t, uint32_t cap, uint32_t* n,
                                          XrEnvironmentBlendMode* m) {
  (void)i, (void)y, (void)t, (void)cap;
  *n = world.offers_blend ? 2 : 1;
  m[0] = XR_ENVIRONMENT_BLEND_MODE_OPAQUE, m[1] = XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND;
  return XR_SUCCESS;
}
XrResult xrEnumerateInstanceExtensionProperties(const char* l, uint32_t cap, uint32_t* n, XrExtensionProperties* p) {
  (void)l;
  const char* names[] = {XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME,
                         XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME,
                         XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME,
                         XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME,
                         XR_EXT_HAND_TRACKING_EXTENSION_NAME,
                         world.offers_passthrough ? XR_FB_PASSTHROUGH_EXTENSION_NAME : "XR_X_none",
                         world.offers_colours ? XR_FB_COLOR_SPACE_EXTENSION_NAME : "XR_X_no_colours",
                         world.offers_levels ? XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME : "XR_X_no_levels",
                         world.offers_fade ? XR_KHR_COMPOSITION_LAYER_COLOR_SCALE_BIAS_EXTENSION_NAME : "XR_X_nor_this",
                         world.presence ? XR_EXT_USER_PRESENCE_EXTENSION_NAME : "XR_X_no_presence",
                         world.offers_touch_plus ? "XR_META_touch_controller_plus" : "XR_X_no_touch_plus",
                         world.offers_rates ? XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME : "XR_X_no_refresh"};
  *n = sizeof names / sizeof *names;
  for (uint32_t i = 0; i < cap; ++i) strcpy(p[i].extensionName, names[i]);
  return XR_SUCCESS;
}
XrResult xrEnumerateSwapchainFormats(XrSession s, uint32_t cap, uint32_t* n, int64_t* f) {
  (void)s;
  *n = 1;
  if (cap) f[0] = VK_FORMAT_R8G8B8A8_SRGB;
  return XR_SUCCESS;
}
XrResult xrEnumerateViewConfigurationViews(XrInstance i, XrSystemId y, XrViewConfigurationType t, uint32_t cap, uint32_t* n,
                                           XrViewConfigurationView* v) {
  (void)i, (void)y, (void)t;
  *n = 2;
  for (uint32_t k = 0; k < cap; ++k) v[k].recommendedImageRectWidth = 2080, v[k].recommendedImageRectHeight = 2176;
  return XR_SUCCESS;
}
XrResult xrGetActionStateBoolean(XrSession s, const XrActionStateGetInfo* i, XrActionStateBoolean* st) {
  (void)s, (void)i;
  st->isActive = world.wand[0], st->currentState = world.wand[0] && world.menu;
  return XR_SUCCESS;
}
XrResult xrGetActionStateFloat(XrSession s, const XrActionStateGetInfo* i, XrActionStateFloat* st) {
  (void)s;
  const int h = i->subactionPath == g.hands[1];
  st->isActive = world.wand[h] || (world.tells_strength && world.hand[h]), st->currentState = world.trigger[h];
  return XR_SUCCESS;
}
XrResult xrGetActionStatePose(XrSession s, const XrActionStateGetInfo* i, XrActionStatePose* st) {
  (void)s, (void)i;
  st->isActive = world.eyes;
  return XR_SUCCESS;
}
XrResult xrGetCurrentInteractionProfile(XrSession s, XrPath p, XrInteractionProfileState* st) {
  return (void)s, (void)p, (void)st, XR_SUCCESS;
}
XrResult xrGetInstanceProperties(XrInstance i, XrInstanceProperties* p) {
  snprintf(p->runtimeName, sizeof p->runtimeName, "%s", world.runtime_name ? world.runtime_name : "");
  return (void)i, XR_SUCCESS;
}
XrResult xrGetSystem(XrInstance i, const XrSystemGetInfo* n, XrSystemId* y) { return (void)i, (void)n, *y = 1, XR_SUCCESS; }
XrResult xrGetSystemProperties(XrInstance i, XrSystemId y, XrSystemProperties* p) {
  (void)i, (void)y;
  for (XrBaseOutStructure* o = p->next; o; o = o->next) {
    if (o->type == XR_TYPE_SYSTEM_EYE_GAZE_INTERACTION_PROPERTIES_EXT)
      ((XrSystemEyeGazeInteractionPropertiesEXT*)o)->supportsEyeGazeInteraction = XR_TRUE;
    if (o->type == XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT)
      ((XrSystemHandTrackingPropertiesEXT*)o)->supportsHandTracking = XR_TRUE;
    if (o->type == XR_TYPE_SYSTEM_PASSTHROUGH_PROPERTIES_FB) ((XrSystemPassthroughPropertiesFB*)o)->supportsPassthrough = XR_TRUE;
    if (o->type == XR_TYPE_SYSTEM_COLOR_SPACE_PROPERTIES_FB) {
      CHECK(world.colours_on);
      ((XrSystemColorSpacePropertiesFB*)o)->colorSpace = XR_COLOR_SPACE_P3_FB;
    }
  }
  return XR_SUCCESS;
}
XrResult xrPathToString(XrInstance i, XrPath p, uint32_t cap, uint32_t* n, char* b) {
  (void)i, (void)p;
  return snprintf(b, cap, "?"), *n = 2, XR_SUCCESS;
}
XrResult xrStringToPath(XrInstance i, const char* s, XrPath* p) {
  (void)i;
  XrPath h = 5381;
  while (*s) h = h * 33 + (unsigned char)*s++;
  return *p = h, XR_SUCCESS;
}
// The interaction profiles the host suggested bindings for, in order, and the refresh rate it asked for.
static XrPath fake_profiles[32];
static bool fake_profile_suggested(const char* name) {
  XrPath want = 0;
  xrStringToPath(XR_NULL_HANDLE, name, &want);
  for (int i = 0; i < fake_profile_count; ++i)
    if (fake_profiles[i] == want) return true;
  return false;
}
XrResult xrSuggestInteractionProfileBindings(XrInstance i, const XrInteractionProfileSuggestedBinding* b) {
  (void)i;
  if (fake_profile_count < (int)(sizeof fake_profiles / sizeof *fake_profiles))
    fake_profiles[fake_profile_count++] = b->interactionProfile;
  return XR_SUCCESS;
}

static XrResult fake_loader(const XrLoaderInitInfoBaseHeaderKHR* i) { return (void)i, XR_SUCCESS; }
static XrResult fake_requirements(XrInstance i, XrSystemId y, XrGraphicsRequirementsVulkan2KHR* r) {
  return (void)i, (void)y, (void)r, XR_SUCCESS;
}
static XrResult fake_vk_instance(XrInstance i, const XrVulkanInstanceCreateInfoKHR* c, VkInstance* v, VkResult* r) {
  return (void)i, (void)c, *v = HANDLE(VkInstance, 1), *r = VK_SUCCESS, XR_SUCCESS;
}
static XrResult fake_vk_gpu(XrInstance i, const XrVulkanGraphicsDeviceGetInfoKHR* c, VkPhysicalDevice* v) {
  return (void)i, (void)c, *v = HANDLE(VkPhysicalDevice, 1), XR_SUCCESS;
}
static XrResult fake_vk_device(XrInstance i, const XrVulkanDeviceCreateInfoKHR* c, VkDevice* v, VkResult* r) {
  world.device_timeline = false;
  bool named = false;
  for (uint32_t e = 0; e < c->vulkanCreateInfo->enabledExtensionCount; ++e)
    named |= !strcmp(c->vulkanCreateInfo->ppEnabledExtensionNames[e], VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME);
  for (const VkBaseInStructure* s = c->vulkanCreateInfo->pNext; s; s = s->pNext)
    if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES)
      world.device_timeline = ((const VkPhysicalDeviceTimelineSemaphoreFeatures*)s)->timelineSemaphore;
  CHECK(named == world.device_timeline && (world.timeline || !named));  // asked for whole, and only of a GPU that has it
  return (void)i, *v = HANDLE(VkDevice, 1), *r = VK_SUCCESS, XR_SUCCESS;
}
static XrResult fake_to_timespec(XrInstance i, XrTime t, struct timespec* ts) {
  (void)i;
  t -= FAKE_XR_AHEAD;
  ts->tv_sec = t / 1000000000LL, ts->tv_nsec = t % 1000000000LL;
  return XR_SUCCESS;
}
static XrResult fake_from_timespec(XrInstance i, const struct timespec* ts, XrTime* t) {
  (void)i;
  *t = ts->tv_sec * 1000000000LL + ts->tv_nsec + FAKE_XR_AHEAD;
  return XR_SUCCESS;
}
static XrResult fake_make_tracker(XrSession s, const XrHandTrackerCreateInfoEXT* i, XrHandTrackerEXT* out) {
  (void)s;
  ++world.objects;
  return *out = HANDLE(XrHandTrackerEXT, i->hand == XR_HAND_RIGHT_EXT ? 2 : 1), XR_SUCCESS;
}
static DROP(fake_drop_tracker, XrHandTrackerEXT)
static MAKE(fake_make_passthrough_only, XrPassthroughFB, XrPassthroughCreateInfoFB)
static XrResult fake_make_passthrough(XrSession s, const XrPassthroughCreateInfoFB* i, XrPassthroughFB* out) {
  if (world.passthrough_fails) return XR_ERROR_RUNTIME_FAILURE;
  ++world.passthroughs;
  world.passthrough_runs = i->flags & XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB;
  return fake_make_passthrough_only(s, i, out);
}
static DROP(fake_drop_passthrough, XrPassthroughFB)
static XrResult fake_start_passthrough(XrPassthroughFB p) { return (void)p, world.passthrough_runs = true, XR_SUCCESS; }
static XrResult fake_pause_passthrough(XrPassthroughFB p) { return (void)p, world.passthrough_runs = false, XR_SUCCESS; }
static MAKE(fake_make_passthrough_layer, XrPassthroughLayerFB, XrPassthroughLayerCreateInfoFB)
static DROP(fake_drop_passthrough_layer, XrPassthroughLayerFB)
static XrResult fake_resume_passthrough_layer(XrPassthroughLayerFB p) { return (void)p, XR_SUCCESS; }

static XrResult fake_set_level(XrSession s, XrPerfSettingsDomainEXT d, XrPerfSettingsLevelEXT level) {
  CHECK(s && world.levels_on);
  ++world.asked;
  *(d == XR_PERF_SETTINGS_DOMAIN_CPU_EXT ? &world.cpu_level : &world.gpu_level) = level;
  return XR_SUCCESS;
}
static XrResult fake_colour_spaces(XrSession s, uint32_t cap, uint32_t* n, XrColorSpaceFB* out) {
  static const XrColorSpaceFB kAll[] = {XR_COLOR_SPACE_REC709_FB, XR_COLOR_SPACE_REC2020_FB, XR_COLOR_SPACE_P3_FB};
  CHECK(s && world.colours_on);
  *n = world.offers_colours == 2 ? 2 : 3;
  for (uint32_t i = 0; i < *n && i < cap; ++i) out[i] = kAll[i];
  return cap && cap < *n ? XR_ERROR_SIZE_INSUFFICIENT : XR_SUCCESS;
}
static XrResult fake_set_colour_space(XrSession s, XrColorSpaceFB space) {
  CHECK(s && world.colours_on);
  CHECK(world.offers_colours == 1 || space != XR_COLOR_SPACE_P3_FB);
  ++world.colours_told;
  world.colour_space = (int)space;
  return XR_SUCCESS;
}
// XR_FB_display_refresh_rate: what the runtime offers, and the one rate the host asked for.
static XrResult fake_refresh_rates(XrSession s, uint32_t cap, uint32_t* n, float* rates) {
  CHECK(s && world.offers_rates);
  *n = world.rate_count;
  for (uint32_t i = 0; i < cap && i < world.rate_count; ++i) rates[i] = world.rates[i];
  return XR_SUCCESS;
}
static XrResult fake_request_rate(XrSession s, float rate) {
  CHECK(s && world.offers_rates);
  world.rate_asked = rate, ++world.rate_requests;
  return XR_SUCCESS;
}
// The runtime speaks of a domain.
static void world_level(XrPerfSettingsDomainEXT d, XrPerfSettingsSubDomainEXT of, XrPerfSettingsNotificationLevelEXT to) {
  const XrEventDataPerfSettingsEXT e = {XR_TYPE_EVENT_DATA_PERF_SETTINGS_EXT, NULL, d, of,
                                        XR_PERF_SETTINGS_NOTIF_LEVEL_NORMAL_EXT, to};
  world_event(&e, sizeof e);
}

XrResult xrGetInstanceProcAddr(XrInstance i, const char* name, PFN_xrVoidFunction* f) {
  (void)i;
  const struct {
    const char* name;
    void* f;
  } all[] = {{"xrInitializeLoaderKHR", (void*)fake_loader},
             {"xrGetVulkanGraphicsRequirements2KHR", (void*)fake_requirements},
             {"xrCreateVulkanInstanceKHR", (void*)fake_vk_instance},
             {"xrGetVulkanGraphicsDevice2KHR", (void*)fake_vk_gpu},
             {"xrCreateVulkanDeviceKHR", (void*)fake_vk_device},
             {"xrConvertTimeToTimespecTimeKHR", (void*)fake_to_timespec},
             {"xrConvertTimespecTimeToTimeKHR", (void*)fake_from_timespec},
             {"xrCreateHandTrackerEXT", (void*)fake_make_tracker},
             {"xrDestroyHandTrackerEXT", (void*)fake_drop_tracker},
             {"xrLocateHandJointsEXT", (void*)fake_locate_hand},
             {"xrCreatePassthroughFB", (void*)fake_make_passthrough},
             {"xrDestroyPassthroughFB", (void*)fake_drop_passthrough},
             {"xrPassthroughStartFB", (void*)fake_start_passthrough},
             {"xrPassthroughPauseFB", (void*)fake_pause_passthrough},
             {"xrCreatePassthroughLayerFB", (void*)fake_make_passthrough_layer},
             {"xrDestroyPassthroughLayerFB", (void*)fake_drop_passthrough_layer},
             {"xrPerfSettingsSetPerformanceLevelEXT", (void*)fake_set_level},
             {"xrPassthroughLayerResumeFB", (void*)fake_resume_passthrough_layer},
             {"xrEnumerateColorSpacesFB", (void*)fake_colour_spaces},
             {"xrSetColorSpaceFB", (void*)fake_set_colour_space},
             {"xrEnumerateDisplayRefreshRatesFB", (void*)fake_refresh_rates},
             {"xrRequestDisplayRefreshRateFB", (void*)fake_request_rate}};
  *f = NULL;
  for (size_t k = 0; k < sizeof all / sizeof *all; ++k)
    if (!strcmp(all[k].name, name)) *f = (PFN_xrVoidFunction)all[k].f;
  return *f ? XR_SUCCESS : XR_ERROR_FUNCTION_UNSUPPORTED;
}

// ---- Vulkan: everything is done at once ----

#define VK_MAKE(name, T, info)                                                              \
  VkResult name(VkDevice d, const info* i, const VkAllocationCallbacks* a, T* out) {        \
    return (void)d, (void)i, (void)a, *out = HANDLE(T, 1), VK_SUCCESS;                      \
  }
#define VK_DROP(name, T) \
  void name(VkDevice d, T h, const VkAllocationCallbacks* a) { (void)d, (void)h, (void)a; }
VK_MAKE(vkCreateBuffer, VkBuffer, VkBufferCreateInfo)
VK_MAKE(vkCreateFence, VkFence, VkFenceCreateInfo)
VK_MAKE(vkCreateCommandPool, VkCommandPool, VkCommandPoolCreateInfo)
// The GPU, as far as pictures go: which picture is in which image, and what waits for what. A fence is a file
// of /dev/null with a time beside it.
enum { kFakeFiles = 1024, kFakeHandles = 4096, kFakeImages = 100000 };
static int64_t fake_file_time[kFakeFiles];
static bool fake_file_ours[kFakeFiles];
static int64_t fake_semaphore_time[kFakeHandles];
static uintptr_t fake_bound[kFakeHandles];     // the buffer whose memory an image has
static int fake_handles;
static int fake_buffer_picture[8];             // what the host drew into its buffers
static struct {
  VkImage to;
  int picture;
} fake_copying;  // what the commands recorded last copy
static int fake_draws, fake_copies;  // pictures drawn, and copied
static int fake_fence(int64_t time) {
  const int fd = open("/dev/null", O_RDONLY);
  CHECK(fd >= 0 && fd < kFakeFiles);
  fake_file_time[fd] = time, fake_file_ours[fd] = true;
  return fd;
}
// The fences still open; none may be when a session is over.
static int fake_fences(void) {
  struct stat null, s;
  int n = 0;
  stat("/dev/null", &null);
  for (int fd = 0; fd < kFakeFiles; ++fd) {
    if (fake_file_ours[fd] && fstat(fd, &s) == 0 && s.st_rdev == null.st_rdev) ++n, close(fd);
    fake_file_ours[fd] = false;
  }
  return n;
}
static int64_t fence_time(int fence) { return fake_file_time[fence] <= fake_now ? fake_file_time[fence] : 0; }
static struct FakeSwapchain* fake_image(VkImage image, int* index) {
  *index = NUMBER(image) % 10;
  return &fake_swapchains[NUMBER(image) / 10];
}
VkResult vkCreateImage(VkDevice d, const VkImageCreateInfo* i, const VkAllocationCallbacks* a, VkImage* out) {
  return (void)d, (void)i, (void)a, *out = HANDLE(VkImage, kFakeImages + ++fake_handles % kFakeHandles), VK_SUCCESS;
}
VkResult vkCreateSemaphore(VkDevice d, const VkSemaphoreCreateInfo* i, const VkAllocationCallbacks* a, VkSemaphore* out) {
  (void)d, (void)i, (void)a;
  const int n = 1 + ++fake_handles % (kFakeHandles - 1);
  fake_semaphore_time[n] = 0;
  return *out = HANDLE(VkSemaphore, n), VK_SUCCESS;
}
VkResult vkAllocateMemory(VkDevice d, const VkMemoryAllocateInfo* i, const VkAllocationCallbacks* a, VkDeviceMemory* out) {
  (void)d, (void)a;
  *out = HANDLE(VkDeviceMemory, 1);
  for (const VkBaseInStructure* s = i->pNext; s; s = s->pNext)
    if (s->sType == VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID)
      *out = HANDLE(VkDeviceMemory, ((const VkImportAndroidHardwareBufferInfoANDROID*)s)->buffer);
  return VK_SUCCESS;
}
static VkResult fake_import(VkDevice d, const VkImportSemaphoreFdInfoKHR* i) {
  (void)d;
  CHECK(i->fd >= 0 && fake_file_ours[i->fd]);
  fake_semaphore_time[NUMBER(i->semaphore)] = fake_file_time[i->fd];
  close(i->fd);
  return VK_SUCCESS;
}
static VkResult fake_semaphore_file(VkDevice d, const VkSemaphoreGetFdInfoKHR* i, int* fd) {
  return (void)d, *fd = fake_fence(fake_semaphore_time[NUMBER(i->semaphore)]), VK_SUCCESS;
}
VK_DROP(vkDestroyBuffer, VkBuffer)
VK_DROP(vkDestroyImage, VkImage)
VK_DROP(vkDestroyFence, VkFence)
VK_DROP(vkDestroySemaphore, VkSemaphore)
VK_DROP(vkDestroyCommandPool, VkCommandPool)
VK_DROP(vkFreeMemory, VkDeviceMemory)
void vkDestroyDevice(VkDevice d, const VkAllocationCallbacks* a) { (void)d, (void)a; }
void vkDestroyInstance(VkInstance d, const VkAllocationCallbacks* a) { (void)d, (void)a; }
VkResult vkAllocateCommandBuffers(VkDevice d, const VkCommandBufferAllocateInfo* i, VkCommandBuffer* c) {
  return (void)d, (void)i, *c = HANDLE(VkCommandBuffer, 1), VK_SUCCESS;
}
VkResult vkBeginCommandBuffer(VkCommandBuffer c, const VkCommandBufferBeginInfo* i) {
  return (void)c, (void)i, fake_copying.to = VK_NULL_HANDLE, VK_SUCCESS;
}
VkResult vkEndCommandBuffer(VkCommandBuffer c) { return (void)c, VK_SUCCESS; }
VkResult vkResetCommandBuffer(VkCommandBuffer c, VkCommandBufferResetFlags f) { return (void)c, (void)f, VK_SUCCESS; }
VkResult vkBindBufferMemory(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize o) { return (void)d, (void)b, (void)m, (void)o, VK_SUCCESS; }
VkResult vkBindImageMemory(VkDevice d, VkImage b, VkDeviceMemory m, VkDeviceSize o) {
  (void)d, (void)o;
  if (NUMBER(b) >= kFakeImages) fake_bound[NUMBER(b) - kFakeImages] = (uintptr_t)m;
  return VK_SUCCESS;
}
void vkCmdCopyBufferToImage(VkCommandBuffer c, VkBuffer b, VkImage i, VkImageLayout l, uint32_t n, const VkBufferImageCopy* r) {
  (void)c, (void)b, (void)i, (void)l, (void)n, (void)r;
}
// Points of a picture: bytes that follow from its number and the place, spoilt in the runtime's images if the test says so.
static bool fake_spoils;
static bool fake_still;  // every picture has the same bytes: a scene at rest
static int fake_alpha = -1;  // what the pictures' alpha is everywhere (-1: as the other bytes)
static int fake_panel_looks, fake_looks;
static uint8_t fake_memory[1 << 24];
void vkCmdCopyImageToBuffer(VkCommandBuffer c, VkImage i, VkImageLayout l, VkBuffer b, uint32_t n, const VkBufferImageCopy* r) {
  (void)c, (void)b;
  CHECK(l == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  int k;
  const bool panel = NUMBER(i) < kFakeImages;
  if (panel) CHECK(fake_image(i, &k)->usage & XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT);
  // A panel's image: what these commands copy into it, else what is in it (the host drew that).
  const int picture = fake_still ? 0
                      : !panel ? fake_buffer_picture[fake_bound[NUMBER(i) - kFakeImages] & 7]
                      : fake_copying.to == i ? fake_copying.picture
                      : fake_image(i, &k)->image[k].picture;
  if (panel && fake_copying.to == i) ++fake_panel_looks;
  ++fake_looks;
  for (uint32_t p = 0; p < n; ++p)
    memset(fake_memory + r[p].bufferOffset, (picture * 7 + r[p].imageOffset.x + (panel && fake_spoils && p % 3 == 0)) & 255, 4);
  for (uint32_t p = 0; p < n && fake_alpha >= 0; ++p) fake_memory[r[p].bufferOffset + 3] = (uint8_t)fake_alpha;
}
void vkCmdCopyImage(VkCommandBuffer c, VkImage a, VkImageLayout l, VkImage b, VkImageLayout m, uint32_t n, const VkImageCopy* r) {
  (void)c, (void)l, (void)m, (void)n, (void)r;
  ++fake_copies, fake_copying.to = b;
  fake_copying.picture = fake_buffer_picture[fake_bound[NUMBER(a) - kFakeImages] & 7];
}
// Drawn instead of copied (xr_draw.h). A view, and what is made of it, has its image's number.
static bool fake_no_views;             // the driver makes no image whose format may change
static int fake_views, fake_targets;   // there now
static struct {
  uintptr_t to, from[4];
} fake_drawing;
VK_MAKE(vkCreateSampler, VkSampler, VkSamplerCreateInfo)
VK_MAKE(vkCreateDescriptorSetLayout, VkDescriptorSetLayout, VkDescriptorSetLayoutCreateInfo)
VK_MAKE(vkCreatePipelineLayout, VkPipelineLayout, VkPipelineLayoutCreateInfo)
VK_MAKE(vkCreateDescriptorPool, VkDescriptorPool, VkDescriptorPoolCreateInfo)
VK_MAKE(vkCreateRenderPass, VkRenderPass, VkRenderPassCreateInfo)
VK_MAKE(vkCreateShaderModule, VkShaderModule, VkShaderModuleCreateInfo)
VK_DROP(vkDestroySampler, VkSampler)
VK_DROP(vkDestroyDescriptorSetLayout, VkDescriptorSetLayout)
VK_DROP(vkDestroyPipelineLayout, VkPipelineLayout)
VK_DROP(vkDestroyDescriptorPool, VkDescriptorPool)
VK_DROP(vkDestroyRenderPass, VkRenderPass)
VK_DROP(vkDestroyShaderModule, VkShaderModule)
VK_DROP(vkDestroyPipeline, VkPipeline)
VkResult vkCreateGraphicsPipelines(VkDevice d, VkPipelineCache c, uint32_t n, const VkGraphicsPipelineCreateInfo* i,
                                   const VkAllocationCallbacks* a, VkPipeline* p) {
  return (void)d, (void)c, (void)n, (void)i, (void)a, *p = HANDLE(VkPipeline, 1), VK_SUCCESS;
}
VkResult vkAllocateDescriptorSets(VkDevice d, const VkDescriptorSetAllocateInfo* i, VkDescriptorSet* s) {
  (void)d;
  CHECK(i->descriptorSetCount <= 4);
  for (uint32_t k = 0; k < i->descriptorSetCount; ++k) s[k] = HANDLE(VkDescriptorSet, k + 1);
  return VK_SUCCESS;
}
VkResult vkCreateImageView(VkDevice d, const VkImageViewCreateInfo* i, const VkAllocationCallbacks* a, VkImageView* v) {
  (void)d, (void)a;
  CHECK(i->format == VK_FORMAT_R8G8B8A8_SRGB);
  return ++fake_views, *v = HANDLE(VkImageView, NUMBER(i->image)), VK_SUCCESS;
}
VkResult vkCreateFramebuffer(VkDevice d, const VkFramebufferCreateInfo* i, const VkAllocationCallbacks* a, VkFramebuffer* f) {
  (void)d, (void)a;
  return ++fake_targets, *f = HANDLE(VkFramebuffer, NUMBER(i->pAttachments[0])), VK_SUCCESS;
}
void vkDestroyImageView(VkDevice d, VkImageView v, const VkAllocationCallbacks* a) { (void)d, (void)a, fake_views -= v != VK_NULL_HANDLE; }
void vkDestroyFramebuffer(VkDevice d, VkFramebuffer f, const VkAllocationCallbacks* a) { (void)d, (void)a, fake_targets -= f != VK_NULL_HANDLE; }
void vkUpdateDescriptorSets(VkDevice d, uint32_t n, const VkWriteDescriptorSet* w, uint32_t m, const VkCopyDescriptorSet* c) {
  (void)d, (void)n, (void)m, (void)c;
  fake_drawing.from[NUMBER(w->dstSet) - 1] = NUMBER(w->pImageInfo->imageView);
}
void vkCmdBeginRenderPass(VkCommandBuffer c, const VkRenderPassBeginInfo* i, VkSubpassContents s) {
  (void)c, (void)s, fake_drawing.to = NUMBER(i->framebuffer);
}
void vkCmdBindPipeline(VkCommandBuffer c, VkPipelineBindPoint b, VkPipeline p) { (void)c, (void)b, (void)p; }
void vkCmdSetViewport(VkCommandBuffer c, uint32_t f, uint32_t n, const VkViewport* v) { (void)c, (void)f, (void)n, (void)v; }
void vkCmdSetScissor(VkCommandBuffer c, uint32_t f, uint32_t n, const VkRect2D* r) { (void)c, (void)f, (void)n, (void)r; }
void vkCmdBindDescriptorSets(VkCommandBuffer c, VkPipelineBindPoint b, VkPipelineLayout l, uint32_t f, uint32_t n,
                             const VkDescriptorSet* s, uint32_t m, const uint32_t* o) {
  (void)c, (void)b, (void)l, (void)f, (void)n, (void)m, (void)o;
  fake_copying.picture = fake_buffer_picture[fake_bound[fake_drawing.from[NUMBER(s[0]) - 1] - kFakeImages] & 7];
}
void vkCmdDraw(VkCommandBuffer c, uint32_t v, uint32_t n, uint32_t f, uint32_t i) {
  (void)c, (void)v, (void)n, (void)f, (void)i;
  ++fake_draws, fake_copying.to = HANDLE(VkImage, fake_drawing.to);
}
void vkCmdEndRenderPass(VkCommandBuffer c) { (void)c; }
VkResult vkGetPhysicalDeviceImageFormatProperties2(VkPhysicalDevice d, const VkPhysicalDeviceImageFormatInfo2* i,
                                                   VkImageFormatProperties2* p) {
  (void)d;
  if (fake_no_views && (i->flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT)) return VK_ERROR_FORMAT_NOT_SUPPORTED;
  ((VkExternalImageFormatProperties*)p->pNext)->externalMemoryProperties.externalMemoryFeatures =
      VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
  return VK_SUCCESS;
}
void vkCmdPipelineBarrier(VkCommandBuffer c, VkPipelineStageFlags a, VkPipelineStageFlags b, VkDependencyFlags f, uint32_t n,
                          const VkMemoryBarrier* m, uint32_t o, const VkBufferMemoryBarrier* p, uint32_t q,
                          const VkImageMemoryBarrier* r) {
  (void)c, (void)a, (void)b, (void)f, (void)n, (void)m, (void)o, (void)p, (void)q, (void)r;
}
VkResult vkDeviceWaitIdle(VkDevice d) { return (void)d, VK_SUCCESS; }
VkResult vkEnumerateDeviceExtensionProperties(VkPhysicalDevice d, const char* l, uint32_t* n, VkExtensionProperties* p) {
  (void)d, (void)l;
  *n = world.timeline ? 4 : 3;
  if (p && world.timeline) strcpy(p[3].extensionName, VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME);
  if (p) strcpy(p[0].extensionName, VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME);
  if (p) strcpy(p[1].extensionName, VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME);
  if (p) strcpy(p[2].extensionName, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);
  return VK_SUCCESS;
}
void vkGetBufferMemoryRequirements(VkDevice d, VkBuffer b, VkMemoryRequirements* r) {
  (void)d, (void)b;
  *r = (VkMemoryRequirements){1 << 24, 4, 1};
}
static VkResult fake_ahb(VkDevice d, const struct AHardwareBuffer* b, VkAndroidHardwareBufferPropertiesANDROID* p) {
  (void)d, (void)b;
  ((VkAndroidHardwareBufferFormatPropertiesANDROID*)p->pNext)->format = VK_FORMAT_R8G8B8A8_UNORM;
  p->allocationSize = 1, p->memoryTypeBits = 1;
  return VK_SUCCESS;
}
void vkGetPhysicalDeviceFeatures2(VkPhysicalDevice d, VkPhysicalDeviceFeatures2* f) {
  (void)d;
  for (VkBaseOutStructure* s = f->pNext; s; s = s->pNext)
    if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES)
      ((VkPhysicalDeviceTimelineSemaphoreFeatures*)s)->timelineSemaphore = world.timeline;
}
void vkCmdClearColorImage(VkCommandBuffer c, VkImage image, VkImageLayout l, const VkClearColorValue* v, uint32_t n,
                          const VkImageSubresourceRange* r) {
  (void)c, (void)l, (void)v, (void)n, (void)r;
  int k;
  const struct FakeSwapchain* s = fake_image(image, &k);
  CHECK(s->alive && s->acquired && s->waited && k == (int)((s->next - 1) % 3));  // only into the image that is held
  fake_marker.swapchain = (uint32_t)(NUMBER(image) / 10);
  ++fake_marker.paints;
}
static VkResult fake_signal(VkDevice d, const VkSemaphoreSignalInfo* i) {
  const int64_t after = fake_real_us() - atomic_load(&fake_marker.submitted_us), soonest = atomic_load(&fake_marker.soonest_us);
  if (!soonest || after < soonest) atomic_store(&fake_marker.soonest_us, after > 0 ? after : 1);
  return (void)d, atomic_store(&fake_marker.signalled, i->value), VK_SUCCESS;
}
void vkFreeCommandBuffers(VkDevice d, VkCommandPool p, uint32_t n, const VkCommandBuffer* c) { (void)d, (void)p, (void)n, (void)c; }
PFN_vkVoidFunction vkGetDeviceProcAddr(VkDevice d, const char* n) {
  (void)d;
  return !strcmp(n, "vkGetAndroidHardwareBufferPropertiesANDROID") ? (PFN_vkVoidFunction)fake_ahb
         : !strcmp(n, "vkSignalSemaphoreKHR")                      ? (PFN_vkVoidFunction)fake_signal
         : !strcmp(n, "vkImportSemaphoreFdKHR")                    ? (PFN_vkVoidFunction)fake_import
         : !strcmp(n, "vkGetSemaphoreFdKHR")                       ? (PFN_vkVoidFunction)fake_semaphore_file
                                                                   : NULL;
}
PFN_vkVoidFunction vkGetInstanceProcAddr(VkInstance d, const char* n) { return (void)d, (void)n, NULL; }
void vkGetDeviceQueue(VkDevice d, uint32_t f, uint32_t i, VkQueue* q) { (void)d, (void)f, (void)i, *q = HANDLE(VkQueue, 1); }
VkResult vkGetFenceStatus(VkDevice d, VkFence f) { return (void)d, (void)f, VK_SUCCESS; }
void vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice d, VkPhysicalDeviceMemoryProperties* p) {
  (void)d;
  p->memoryTypeCount = 1, p->memoryTypes[0].propertyFlags = 0xff;
}
void vkGetPhysicalDeviceProperties(VkPhysicalDevice d, VkPhysicalDeviceProperties* p) { (void)d, memset(p, 0, sizeof *p); }
void vkGetPhysicalDeviceProperties2(VkPhysicalDevice d, VkPhysicalDeviceProperties2* p) { (void)d, (void)p; }
void vkGetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice d, uint32_t* n, VkQueueFamilyProperties* p) {
  (void)d;
  *n = 1;
  if (p) p->queueFlags = VK_QUEUE_GRAPHICS_BIT;
}
VkResult vkMapMemory(VkDevice d, VkDeviceMemory m, VkDeviceSize o, VkDeviceSize s, VkMemoryMapFlags f, void** p) {
  return (void)d, (void)m, (void)o, (void)s, (void)f, *p = fake_memory, VK_SUCCESS;
}
void vkUnmapMemory(VkDevice d, VkDeviceMemory m) { (void)d, (void)m; }
VkResult vkQueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo* s, VkFence f) {
  (void)q, (void)f;
  int64_t after = fake_now;
  CHECK(n == 1);
  for (const VkBaseInStructure* x = s->pNext; x; x = x->pNext)
    if (x->sType == VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO) {
      const VkTimelineSemaphoreSubmitInfo* t = (const VkTimelineSemaphoreSubmitInfo*)x;
      CHECK(world.device_timeline && t->waitSemaphoreValueCount == 1 && s->waitSemaphoreCount == 1);
      fake_marker.waits = t->pWaitSemaphoreValues[0];
      fake_marker.held += fake_marker.waits > atomic_load(&fake_marker.signalled);
      atomic_store(&fake_marker.submitted_us, fake_real_us());
    }
  for (uint32_t i = 0; i < s->waitSemaphoreCount; ++i) {
    const int64_t t = fake_semaphore_time[NUMBER(s->pWaitSemaphores[i])];
    if (t > after) after = t;
  }
  if (fake_copying.to) {
    int k;
    struct FakeSwapchain* c = fake_image(fake_copying.to, &k);
    CHECK(c->alive && c->acquired && c->waited && k == (int)((c->next - 1) % 3));
    CHECK(c->image[k].busy <= after);  // nobody draws there any more
    c->image[k].picture = fake_copying.picture;
    fake_copying.to = VK_NULL_HANDLE;
    after += 2000000;
  }
  for (uint32_t i = 0; i < s->signalSemaphoreCount; ++i) fake_semaphore_time[NUMBER(s->pSignalSemaphores[i])] = after;
  return VK_SUCCESS;
}
VkResult vkResetFences(VkDevice d, uint32_t n, const VkFence* f) { return (void)d, (void)n, (void)f, VK_SUCCESS; }
VkResult vkWaitForFences(VkDevice d, uint32_t n, const VkFence* f, VkBool32 a, uint64_t t) {
  return (void)d, (void)n, (void)f, (void)a, (void)t, VK_SUCCESS;
}

// ---- the display link, and a visionOS behind it ----

static struct IdroidDisplaySink fake_sink;
static int fake_held;  // buffers the host has
static uint32_t fake_flags;       // of each frame
static uint32_t fake_link = 1;    // the link's generation
static int fake_number;           // of the picture the next frame has in it
static uint32_t fake_width = 2880, fake_height = 1440;
static uint32_t fake_sequence;
static void fake_set_sink(const struct IdroidDisplaySink* s) { fake_sink = s ? *s : (struct IdroidDisplaySink){0}; }
static void fake_release(uint32_t generation, uint32_t sequence, int fence, uint32_t flags) {
  (void)generation, (void)sequence, (void)flags;
  if (fence >= 0) close(fence);
  CHECK(--fake_held >= 0);
}
// The pictures' pace as the host said it (display_sink.h): gpu-host's end of the word.
static struct {
  int tells, ends;
  uint32_t period, lasts;
  bool slow;
  bool deaf;  // no gpu-host takes it
} fake_pace;
static bool fake_slow(uint32_t period_ms, uint32_t for_ms) {
  if (fake_pace.deaf) return false;
  fake_pace.slow = period_ms && for_ms;
  if (fake_pace.slow) ++fake_pace.tells, fake_pace.period = period_ms, fake_pace.lasts = for_ms;
  else ++fake_pace.ends;
  return true;
}
void AHardwareBuffer_acquire(AHardwareBuffer* b) { (void)b; }
void AHardwareBuffer_release(AHardwareBuffer* b) { (void)b; }
void AHardwareBuffer_describe(const AHardwareBuffer* b, AHardwareBuffer_Desc* d) {
  (void)b;
  *d = (AHardwareBuffer_Desc){.width = fake_width, .height = fake_height, .layers = 1, .format = 1};
}
static void fake_frame(const struct FrameView* view) {
  if (!fake_sink.frame) return;
  if (view && fake_sink.view) fake_sink.view(fake_sink.context, view);
  ++fake_held;
  fake_buffer_picture[fake_sequence % 8] = fake_number;
  fake_sink.frame(fake_sink.context, HANDLE(AHardwareBuffer*, 0x1000 + fake_sequence % 8), fake_width, fake_height, -1,
                  fake_link, fake_sequence, fake_flags);
  ++fake_sequence;
}

// ---- Java ----

static struct {
  int heads, homes, exits, eyes;
  int head_flags;  // of the last
  bool jumped;     // flag 1 has come
  int64_t head_time;
  float head[13], eye[kXroomEyesFloats];
  bool room_offered;
  int inputs, input_flags;
  int downs, ups;            // of the held Home key
  int64_t down_at, held_for;  // ns
  float input[kXvisFloats];
  bool deaf;  // the link takes nothing
  int checked;  // the gaze check's ends
  float off, off_places, off_noise;
  char told[4096];
  int crowns;     // turns of visionOS's crown
  float notches;  // and their sum
  int displays, away;
  int hangs;  // visionOS counted as hung
  bool old_pictures;
  bool picture;  // visionOS's picture shows, as Java was told, so many times
  int pictures;
  int records, lasts, heads_then, inputs_then;  // heads and inputs that had come before the last record
  uint32_t last_flags[8];
  IdtrRecord record;
} java;

typedef struct {
  jsize length;
  float f[32];
} FakeArray;
static FakeArray fake_arrays[4];
static int fake_array_count;
enum { kOnInput = 1, kOnHome, kOnExit, kOnHead, kOnEyes, kOnHomeKey, kOnGazeChecked, kOnTracking,
       kOnCrown, kOnDisplay, kOnHung, kOnPicture };

static jint fake_vm(JNIEnv* e, JavaVM** v);
static jobject fake_ref(JNIEnv* e, jobject o) { return (void)e, o; }
static void fake_unref(JNIEnv* e, jobject o) { (void)e, (void)o; }
static jmethodID fake_method(JNIEnv* e, jclass c, const char* name, const char* sig) {
  (void)e, (void)c, (void)sig;
  const char* names[] = {"", "onNaturalInput", "onHome", "onExit", "onHead", "onEyes", "onHomeKey", "onGazeChecked",
                         "onTracking", "onCrown", "onDisplay", "onHung", "onPicture"};
  for (int i = 1; i <= kOnPicture; ++i)
    if (!strcmp(name, names[i])) return HANDLE(jmethodID, i);
  CHECK(!"a method Java has");
  return NULL;
}
static void fake_call(JNIEnv* e, jclass c, jmethodID m, ...) {
  (void)e, (void)c;
  va_list a;
  va_start(a, m);
  switch (NUMBER(m)) {
    case kOnHome: ++java.homes; break;
    case kOnExit: ++java.exits; break;
    case kOnDisplay: if (va_arg(a, int)) ++java.displays; else ++java.away; break;
    case kOnPicture: java.picture = va_arg(a, int), ++java.pictures; break;
    case kOnHung: ++java.hangs, java.old_pictures = va_arg(a, int); break;
    case kOnCrown: ++java.crowns, java.notches += (float)va_arg(a, double); break;
    case kOnGazeChecked:
      ++java.checked;
      snprintf(java.told, sizeof java.told, "%s", (const char*)va_arg(a, jstring));
      java.off = (float)va_arg(a, double), java.off_places = (float)va_arg(a, double);
      java.off_noise = (float)va_arg(a, double);
      break;
    case kOnEyes:
      ++java.eyes;
      memcpy(java.eye, ((FakeArray*)va_arg(a, jfloatArray))->f, sizeof java.eye);
      va_arg(a, jint), va_arg(a, jint);
      java.room_offered = va_arg(a, int);
      break;
    default: CHECK(!"a void method");
  }
  va_end(a);
}
static jboolean fake_ask(JNIEnv* e, jclass c, jmethodID m, ...) {
  (void)e, (void)c;
  if (java.deaf) return JNI_FALSE;
  va_list a;
  va_start(a, m);
  if (NUMBER(m) == kOnTracking) {
    memcpy(&java.record, va_arg(a, jobject), sizeof java.record);
    const bool last = va_arg(a, int);
    CHECK(last == !!(java.record.flags & kIdtrLast));
    if (last && java.lasts < 8) java.last_flags[java.lasts] = java.record.flags;
    ++java.records, java.lasts += last;
    java.heads_then = java.heads, java.inputs_then = java.inputs;
    va_end(a);
    return JNI_TRUE;
  }
  const int flags = va_arg(a, jint);
  if (NUMBER(m) == kOnHead) {
    ++java.heads;
    java.head_flags = flags;
    java.jumped |= flags & 1;
    java.head_time = va_arg(a, jlong);
    memcpy(java.head, ((FakeArray*)va_arg(a, jfloatArray))->f, sizeof java.head);
  } else if (NUMBER(m) == kOnHomeKey) {
    CHECK(java.downs == java.ups + !flags);
    if (flags) ++java.downs, java.down_at = fake_now;
    else ++java.ups, java.held_for = fake_now - java.down_at;
  } else {
    CHECK(NUMBER(m) == kOnInput);
    ++java.inputs;
    java.input_flags = flags;
    memcpy(java.input, ((FakeArray*)va_arg(a, jfloatArray))->f, sizeof java.input);
  }
  va_end(a);
  return JNI_TRUE;
}
static jfloatArray fake_new_floats(JNIEnv* e, jsize n) {
  (void)e;
  FakeArray* a = &fake_arrays[fake_array_count++ % 4];
  a->length = n;
  return (jfloatArray)a;
}
static void fake_set_floats(JNIEnv* e, jfloatArray a, jsize from, jsize n, const jfloat* f) {
  (void)e;
  CHECK(from + n <= ((FakeArray*)a)->length);
  memcpy(((FakeArray*)a)->f + from, f, (size_t)n * sizeof *f);
}
static void fake_get_floats(JNIEnv* e, jfloatArray a, jsize from, jsize n, jfloat* f) {
  (void)e;
  memcpy(f, ((FakeArray*)a)->f + from, (size_t)n * sizeof *f);
}
static jobject fake_direct(JNIEnv* e, void* at, jlong n) { return (void)e, (void)n, (jobject)at; }
static jstring fake_string(JNIEnv* e, const char* s) { return (void)e, (jstring)s; }
static jsize fake_length(JNIEnv* e, jarray a) { return (void)e, ((FakeArray*)a)->length; }
static jboolean fake_no_exception(JNIEnv* e) { return (void)e, JNI_FALSE; }
static void fake_clear(JNIEnv* e) { (void)e; }
typedef struct {
  jlong size;
  void* at;
} FakeBuffer;
static jlong fake_capacity(JNIEnv* e, jobject b) { return (void)e, ((FakeBuffer*)b)->size; }
static void* fake_address(JNIEnv* e, jobject b) { return (void)e, ((FakeBuffer*)b)->at; }

static const struct JNINativeInterface fake_jni = {
    .GetJavaVM = fake_vm, .NewGlobalRef = fake_ref, .DeleteGlobalRef = fake_unref, .DeleteLocalRef = fake_unref,
    .GetStaticMethodID = fake_method, .CallStaticVoidMethod = fake_call, .CallStaticBooleanMethod = fake_ask,
    .NewFloatArray = fake_new_floats, .SetFloatArrayRegion = fake_set_floats, .GetFloatArrayRegion = fake_get_floats,
    .GetArrayLength = fake_length, .NewDirectByteBuffer = fake_direct, .NewStringUTF = fake_string, .ExceptionCheck = fake_no_exception, .ExceptionClear = fake_clear,
    .GetDirectBufferCapacity = fake_capacity, .GetDirectBufferAddress = fake_address};
static JNIEnv fake_env = &fake_jni;
static jint fake_attach(JavaVM* v, JNIEnv** e, void* a) { return (void)v, (void)a, *e = &fake_env, JNI_OK; }
static jint fake_detach(JavaVM* v) { return (void)v, JNI_OK; }
static const struct JNIInvokeInterface fake_invoke = {.AttachCurrentThread = fake_attach, .DetachCurrentThread = fake_detach};
static JavaVM fake_machine = &fake_invoke;
static jint fake_vm(JNIEnv* e, JavaVM** v) { return (void)e, *v = &fake_machine, JNI_OK; }
