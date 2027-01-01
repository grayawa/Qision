// SPDX-License-Identifier: GPL-3.0-or-later

// Pision's OpenXR host (XrHost.java): an OpenXR session in which visionOS is all around the wearer. It draws a
// picture for each eye, both in one image, and the session's main layer is a projection layer of it (xr_full.h). Beside
// it there are the start's picture and the words while visionOS does not show, buttons of the host's own (xr_buttons.h)
// and a small cursor where a controller's ray points. The gaze and the hands go to visionOS as they are (xr_vision.h).
//
// The frames are the display link's (app/jni/display.c, display_sink.h). gpu-host draws them right into the
// swapchain's images where these can be shared (xr_direct.h), and nothing is copied. Else, and in between, it draws
// into an AHardwareBuffer, and while this host runs the link gives the buffer here instead of to the SurfaceFlinger
// layer. That buffer is imported into Vulkan (VK_ANDROID_external_memory_android_hardware_buffer, once a buffer) and
// copied into the swapchain's image, by one draw (xr_draw.h), after the frame's acquire fence; once the copy is done
// the buffer goes back to the host. An XR frame with no new picture copies nothing: the layer shows the swapchain's
// image last released.
//
// "The panel" is that swapchain here, from the time when it was a flat one in space.
//
// One thread does everything OpenXR and Vulkan here (the queue is the runtime's too, and its
// calls must not overlap ours). The link's thread only hands frames over (sink_frame).
#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_VULKAN
#define XR_USE_TIMESPEC
#define VK_USE_PLATFORM_ANDROID_KHR

#include <android/hardware_buffer.h>
#include <android/log.h>
#include <dlfcn.h>
#include <errno.h>
#include <jni.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include "../../../kernel/display_link.h"
#include "../../jni/display_sink.h"
#include "xr_split.h"
#include "xr_sync.h"
#include "xr_wait.h"
#include "xr_slow.h"
#include "xr_ray.h"
#include "xr_vision.h"
#include "xr_buttons.h"
#include "xr_crown.h"
#include "xr_draw.h"
#include "xr_scene.h"
#include "xr_recentre.h"
#include "xr_hang.h"
#include "xr_gaze_check.h"
#include "xr_quest.h"

#define TAG "PisionXR"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, TAG, __VA_ARGS__)

#define CURSOR_SIZE 0.012f  // metres
#define CURSOR_PIXELS 32
// One button's picture, of those in XrButtons.java's: a column each, and a row for each of its looks (as it is, looked at,
// and Home's while a recentre waits for the head).
#define BUTTON_PIXELS_WIDE 500
#define BUTTON_PIXELS_TALL 200
#define BUTTON_LOOKS 4
// The start's picture or one of the words, of the five in XrWords.java's (kXsceneStarting and on), one below the other.
#define WORDS_PIXELS_WIDE 864
#define WORDS_PIXELS_TALL 400
#define WORDS_MINUTES 5  // below xr_scene.h's words, the first start's after one minute, two, and so on
#define WORDS_ROWS (kXsceneWords + WORDS_MINUTES)

static int64_t mono_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

// ---- frames from the display link ----

struct Frame {
  AHardwareBuffer* buffer;  // our reference (null: none)
  uint32_t width, height;
  int fence;
  uint32_t generation, sequence, flags;
  int64_t arrived_ns;
  struct FrameView view;  // from where it was drawn (kind none: not said)
  // Drawn into an image of the panel's own (xr_direct.h): no buffer, and nothing to give back.
  bool direct;
  uint32_t set, image;
  int under;  // a buffer's: the fence of a direct picture it overtook, in the image it goes into (-1: none)
};

static bool frame_there(const struct Frame* f) { return f->buffer || f->direct; }

static IdroidDisplaySetSink g_set_sink;
static IdroidDisplayRelease g_release;
static pthread_mutex_t g_frame_lock = PTHREAD_MUTEX_INITIALIZER;
static IdroidDisplayImages g_images;      // null: no host draws into the panel's images
static IdroidDisplayOffer g_offer_image;
static IdroidDisplaySlow g_slow_tell;  // null: the panel's library has no word for the pictures' pace
static struct Frame g_pending = {.fence = -1, .under = -1};  // the picture awaiting release (g_frame_lock)
static struct {
  bool made;  // the host may draw into an image of the panel's
  uint32_t set, index, width, height;
  uint32_t link, seen;  // the link's generation and the frame that came last over it
} g_offer;  // (g_frame_lock)
static uint64_t g_arrived, g_superseded, g_kept_direct;  // (g_frame_lock)

static void give_back(struct Frame* f, int fence) {
  if (!f->buffer) return;
  if (f->fence >= 0) close(f->fence);
  g_release(f->generation, f->sequence, fence, f->flags);
  AHardwareBuffer_release(f->buffer);
  f->buffer = NULL;
  f->fence = -1;
}

static struct FrameView g_next_view;  // of the frame that comes next (the link's thread)

static void sink_view(void* context, const struct FrameView* view) {
  (void)context;
  g_next_view = *view;
}

// The buffer would have to wait for the direct draw, then overwrite it in a full stereo copy.
// In a burst prefer the direct picture for the exact same live view. The contents can differ,
// so trade at most one update, only within 8 ms by arrival: less than a tick of visionOS's, at 60 or at 90 a second.
// A third frame wins even if the pose stays still. No waiting for another frame and no change to the pose.
static bool keep_direct(const struct Frame* pending, const struct Frame* next) {
  const unsigned live = kFrameViewTwoEyes | kFrameViewLive;
  return pending->direct && pending->generation == next->generation && pending->sequence + 1u == next->sequence &&
         pending->width == next->width && pending->height == next->height &&
         next->arrived_ns - pending->arrived_ns <= 8000000 && next->view.kind == kFrameViewRoom &&
         (next->view.flags & live) == live && !memcmp(&pending->view, &next->view, sizeof next->view);
}

// On the link's thread, its lock held. Return the unused buffer with its own producer fence.
static void sink_frame(void* context, AHardwareBuffer* buffer, uint32_t width, uint32_t height, int fence,
                       uint32_t generation, uint32_t sequence, uint32_t flags) {
  (void)context;
  AHardwareBuffer_acquire(buffer);
  pthread_mutex_lock(&g_frame_lock);
  struct Frame next = {buffer, width, height, fence, generation, sequence, flags, mono_ns(), g_next_view};
  struct Frame unused = g_pending;
  if (frame_there(&g_pending)) ++g_superseded;
  if (keep_direct(&g_pending, &next)) {
    unused = next;
    ++g_kept_direct;
  } else {
    next.under = unused.direct ? unused.fence : unused.under;
    g_pending = next;
  }
  g_next_view = (struct FrameView){0};
  g_offer.made = false;  // void, for the host as well: it sent this without having heard of the offer, or not taking it
  g_offer.link = generation, g_offer.seen = sequence;
  ++g_arrived;
  if (unused.buffer) {
    g_release(unused.generation, unused.sequence, unused.fence, unused.flags);
    AHardwareBuffer_release(unused.buffer);
  }
  pthread_mutex_unlock(&g_frame_lock);
}

// The same for a picture the host drew into the image it was offered. One for an offer that is void is not looked at.
static void sink_image(void* context, uint32_t set, uint32_t index, int fence, uint32_t generation, uint32_t sequence) {
  (void)context;
  pthread_mutex_lock(&g_frame_lock);
  const bool good = g_offer.made && g_offer.link == generation && g_offer.set == set && g_offer.index == index;
  g_offer.made = false;
  g_offer.link = generation, g_offer.seen = sequence;
  if (good) {
    struct Frame old = g_pending;
    g_pending = (struct Frame){.width = g_offer.width, .height = g_offer.height, .fence = fence, .generation = generation,
                               .sequence = sequence, .arrived_ns = mono_ns(), .view = g_next_view, .direct = true,
                               .set = set, .image = index, .under = -1};
    fence = old.direct ? old.fence : old.under;  // earlier work in the same image
    ++g_arrived;
    if (old.buffer) {
      ++g_superseded;
      g_release(old.generation, old.sequence, old.fence, old.flags);
      AHardwareBuffer_release(old.buffer);
    }
  }
  g_next_view = (struct FrameView){0};
  if (fence >= 0) close(fence);
  pthread_mutex_unlock(&g_frame_lock);
}

static bool take_frame(struct Frame* out) {
  pthread_mutex_lock(&g_frame_lock);
  *out = g_pending;
  g_pending = (struct Frame){.fence = -1, .under = -1};
  pthread_mutex_unlock(&g_frame_lock);
  return frame_there(out);
}

static bool frame_waits(void) {
  pthread_mutex_lock(&g_frame_lock);
  const bool there = frame_there(&g_pending);
  pthread_mutex_unlock(&g_frame_lock);
  return there;
}

static struct Xwait g_wait;        // until when a frame can still take a picture
static struct Xstays g_stays;      // how long the pictures stay
static struct Xsplit g_split;      // where the XR frame's own time goes
// The time since `since` went to `part` of the XR frame. Returns the time now.
static int64_t split(int part, int64_t since) {
  const int64_t now = mono_ns();
  xsplit_add(&g_split, part, now - since);
  return now;
}

// ---- pacing ----

enum { kPeriods = 1024 };
static struct {
  int64_t last_wait_ns;
  int64_t periods[kPeriods];  // between xrWaitFrame returns
  int count;
  int64_t latency[kPeriods];  // guest frame's arrival to the display time of the XR frame showing it
  int latencies;
  int turns;                 // XR frames with a picture that stands in the room
  int turned[3];             // of those: the head has hardly turned since it was drawn, a little, far (pace_turned)
  int speed[3];              // and the head was still, slow, quick
  int moving_far, moving_stale;  // moving and far, and of those no change of drawing pose for at least 100 ms
  int repeats, run, longest;  // of those: with the picture of the XR frame before; and in a row
  int pictures, posed;        // visionOS's pictures shown, and those drawn for another pose than the one before
  int64_t posed_ns, stood_ns;  // when the last of these came, and the longest time without one
  uint64_t copies, copy_ns_total, copy_ns_max;
  uint64_t direct;  // pictures shown that the host drew into the panel's image
  uint64_t image_waits;  // XR frames that left a picture for the next one: no image was free for it in time
  uint64_t fence_drops;  // frames dropped: the CPU-waited acquire fence was not done in time
  uint64_t xr_frames, late;  // late: a wait more than 1.5 periods after the one before
  int64_t predicted_period;
  int64_t gaps[kPeriods];  // between the arrivals of two pictures that were shown
  int gap_count;
  int64_t since_ns;
} g_pace;

static int cmp_i64(const void* a, const void* b) {
  int64_t x = *(const int64_t*)a, y = *(const int64_t*)b;
  return x < y ? -1 : x > y;
}

static double pct(int64_t* v, int n, double p) {
  if (n <= 0) return 0;
  qsort(v, (size_t)n, sizeof *v, cmp_i64);
  int i = (int)(p * (n - 1) + 0.5);
  return v[i] / 1e6;
}

static void direct_report(void);

// An XR frame shows a picture while the head has turned by `turn` since it was drawn (radians), and turns at `speed` (a
// second). The log gets how many frames were of which kind, and never an angle: no value of the head, the hands or the
// gaze goes into any log.
static void pace_turned(float turn, float speed) {
  const float degree = 0.01745329f;
  ++g_pace.turns;
  ++g_pace.turned[turn < 0.5f * degree ? 0 : turn < 2 * degree ? 1 : 2];
  ++g_pace.speed[speed < 10 * degree ? 0 : speed < 40 * degree ? 1 : 2];
  if (turn >= 2 * degree && speed >= 10 * degree) {
    ++g_pace.moving_far;
    if (g_pace.posed_ns && mono_ns() - g_pace.posed_ns >= 100000000) ++g_pace.moving_stale;
  }
}

// True once every five seconds, when it has spoken.
static bool pace_line(int64_t now) {
  if (!g_pace.since_ns) g_pace.since_ns = now;
  if (now - g_pace.since_ns < 5000000000LL) return false;
  const double secs = (now - g_pace.since_ns) / 1e9;
  uint64_t arrived, superseded, kept;
  pthread_mutex_lock(&g_frame_lock);
  arrived = g_arrived, superseded = g_superseded, kept = g_kept_direct;
  g_arrived = g_superseded = g_kept_direct = 0;
  pthread_mutex_unlock(&g_frame_lock);
  if (kept) LOGI("kept %llu direct pictures over buffers with the same drawing pose", (unsigned long long)kept);
  int n = g_pace.count < kPeriods ? g_pace.count : kPeriods;
  int m = g_pace.latencies < kPeriods ? g_pace.latencies : kPeriods;
  LOGI("pacing: %.1f s, xr %.1f fps (period %.2f ms), wait-to-wait p50 %.2f p95 %.2f p99 %.2f max %.2f ms, "
       "late %llu/%llu; guest %.1f fps arrived, %.1f copied, %llu superseded, %llu image waits, %llu fence drops; "
       "copy avg %.2f max %.2f ms; "
       "arrival-to-display p50 %.1f p95 %.1f ms",
       secs, g_pace.xr_frames / secs, g_pace.predicted_period / 1e6, pct(g_pace.periods, n, 0.5),
       pct(g_pace.periods, n, 0.95), pct(g_pace.periods, n, 0.99), pct(g_pace.periods, n, 1.0),
       (unsigned long long)g_pace.late, (unsigned long long)g_pace.xr_frames, arrived / secs, g_pace.copies / secs,
       (unsigned long long)superseded, (unsigned long long)g_pace.image_waits,
       (unsigned long long)g_pace.fence_drops, g_pace.copies ? g_pace.copy_ns_total / 1e6 / g_pace.copies : 0.0,
       g_pace.copy_ns_max / 1e6, pct(g_pace.latency, m, 0.5), pct(g_pace.latency, m, 0.95));
  char parts[640];
  if (xsplit_line(&g_split, parts, sizeof parts)) LOGI("%s", parts);
  if (g_pace.turns)
    LOGI("the head's turn since the frame on show was drawn: hardly any in %d XR frames, a little in %d, far in %d; the head "
         "still in %d, slow in %d, quick in %d; %d of %d XR frames repeated a picture, up to %d in a row",
         g_pace.turned[0], g_pace.turned[1], g_pace.turned[2], g_pace.speed[0], g_pace.speed[1], g_pace.speed[2],
         g_pace.repeats, g_pace.turns, g_pace.longest);
  if (g_pace.turns)
    LOGI("moving and far in %d XR frames, of them %d without a changed drawing pose for at least 100 ms",
         g_pace.moving_far, g_pace.moving_stale);
  // A visionOS that is busy hands over the same picture again, and that counts as a frame above.
  if (g_pace.pictures)
    LOGI("visionOS's pictures: %d, of them %d drawn for a new pose of the head; the longest time without one %.2f s",
         g_pace.pictures, g_pace.posed, g_pace.stood_ns / 1e9);
  const int gaps = g_pace.gap_count < kPeriods ? g_pace.gap_count : kPeriods;
  if (gaps)
    LOGI("the rhythm: the pictures shown came p50 %.1f ms p95 %.1f ms after the one before, and stayed for 1, 2, 3, 4 and more XR "
         "frames: %d, %d, %d, %d, %d; %d for longer or shorter than when they came explains",
         pct(g_pace.gaps, gaps, 0.5), pct(g_pace.gaps, gaps, 0.95), g_stays.stayed[0], g_stays.stayed[1], g_stays.stayed[2],
         g_stays.stayed[3], g_stays.stayed[4], g_stays.odd);
  memset(g_stays.stayed, 0, sizeof g_stays.stayed);
  g_stays.odd = g_pace.gap_count = 0;
  direct_report();
  g_pace.direct = 0;
  g_pace.pictures = g_pace.posed = 0;
  g_pace.stood_ns = 0;
  g_pace.moving_far = g_pace.moving_stale = 0;
  g_pace.count = g_pace.latencies = g_pace.turns = g_pace.repeats = g_pace.longest = 0;
  memset(g_pace.turned, 0, sizeof g_pace.turned);
  memset(g_pace.speed, 0, sizeof g_pace.speed);
  g_pace.copies = g_pace.copy_ns_total = g_pace.copy_ns_max = 0;
  g_pace.image_waits = g_pace.fence_drops = 0;
  g_pace.xr_frames = g_pace.late = 0;
  g_pace.since_ns = now;
  return true;
}

// ---- the session ----

enum { kHands = 2, kCopies = 3, kImported = 16 };
enum { kAlphaColumns = 32, kAlphaRows = 9 };  // the points of the picture sample_alpha reads

struct Imported {
  uint64_t id;  // AHardwareBuffer_getId (0: free)
  VkImage image;
  VkDeviceMemory memory;
  VkImageView view;  // the picture as g.draw reads it (null: it is copied)
  uint32_t width, height;
  bool rgba;      // four bytes a pixel, alpha last
  uint64_t used;  // for eviction
};

struct Copy {
  VkCommandBuffer commands;
  VkFence done;
  VkSemaphore acquire;  // the frame's acquire fence, imported
  VkSemaphore under;    // the fence of what was drawn into the panel's image before (xr_direct.h), imported
  VkSemaphore finished;  // signalled at its end, for its fence
  struct Frame frame;   // held until the copy is done
  int64_t submitted_ns;
  bool busy;
  bool samples_alpha;  // it writes g.alpha too
  bool samples_panel;  // and what the panel's image has at the same points, behind it
  bool direct;         // nothing is copied: the host drew into the panel's image
};

struct Swapchain {
  XrSwapchain handle;
  uint32_t width, height, count;
  XrSwapchainImageVulkan2KHR* images;
  // An image that has been drawn into (xr_draw.h), as a target; null before.
  struct Target {
    VkImageView view;
    VkFramebuffer frame;
  }* targets;
  bool readable;  // its images can be copied from
  bool released;  // an image has been released: the layer has something to show
  struct XsyncImage next;  // the image being written (the panel's: xr_sync.h)
};

// visionOS all around the wearer.
enum { kRoomNone = 0, kRoomLayer = 1, kRoomBlend = 2 };  // how the runtime can show the room
struct Full {
  // From the app's threads. The eyes are written before eyes_told says so, once a session.
  atomic_bool eyes_told;
  struct XroomEye eyes[2];  // what the visionOS that runs was started with
  atomic_bool ready, wants_room;
  atomic_bool starts_again;  // visionOS was restarted during the session
  atomic_bool host_gone;     // gpu-host was lost: visionOS makes its graphics anew
  int words_rows;            // of the picture of the words: kXsceneWords or WORDS_ROWS
  atomic_int start_minutes;  // how long a first start has taken so far (0: less than one, or it is no first start)
  atomic_llong making_at;    // when gpu-host last said that the driver makes pipelines (mono_ns; 0: never)

  struct Xroom room;
  struct Xscene scene;
  struct Xboard board;
  int offers;           // the buttons there are (kXbtnOffers...)
  struct Xcrown crown;  // Immersion, held
  struct XvisRays rays;
  bool tracked;      // the head, now
  bool head_looks;   // there are no eyes to follow: the head points
  XroomPose head;    // in the room, the last known
  float head_speed;  // of its turn, radians a second
  bool eyes_reported;
  struct XroomEye said[2];  // the eyes last reported
  XrTime eyes_at;           // and when the runtime was last asked for them
  bool two_eyes;     // a frame with both has come: the head's poses go out
  bool was_live;     // and one drawn for them has come back
  int flat_frames;   // in a row, without a word of from where each eye's picture was drawn
  bool head_sent, heard;  // ever, and the last one
  uint64_t heads, heads_refused;
  bool jump;         // LOCAL jumps at jump_at, and the runtime does not say how far
  XrTime jump_at;
  struct Xrecentre recentre;
  int old_room;      // FrameView's number of the axes before that jump (-1: none)
  struct FrameView view;  // of the picture on show
  bool came, cut;    // a frame since the last look, and one in another place
  bool lives;        // and one that says visionOS lives
  struct Xhang hang;
  bool making;       // the driver makes pipelines, as the log last said
  int wand;          // the controller that points (-1: the gaze does)
  bool wand_pressed[2];
  bool cursor_shown;
  XroomPose cursor;

  int passthrough_way;
  bool passthrough_on;
  XrPassthroughFB passthrough;
  XrPassthroughLayerFB passthrough_layer;
  PFN_xrCreatePassthroughFB create_passthrough;
  PFN_xrDestroyPassthroughFB destroy_passthrough;
  PFN_xrPassthroughStartFB start_passthrough;
  PFN_xrPassthroughPauseFB pause_passthrough;
  PFN_xrCreatePassthroughLayerFB create_passthrough_layer;
  PFN_xrDestroyPassthroughLayerFB destroy_passthrough_layer;
  PFN_xrPassthroughLayerResumeFB resume_passthrough_layer;
  bool has_passthrough;  // the extension, enabled
  uint8_t* words_pixels;
  struct Swapchain words;
  struct Swapchain black;  // a few black pixels: they cover the view while the room is not to be seen
};

static atomic_bool g_after_hang;  // visionOS starts because it hung, until it is there

#include "xr_perf.h"
#include "xr_colour.h"
static struct Xcolour g_colour;  // what the runtime was told of the pictures' colours

static struct {
  JavaVM* vm;
  jobject activity;
  jclass host;  // XrHost
  jmethodID on_natural_input, on_home, on_home_key, on_exit, on_head, on_eyes, on_gaze_checked, on_tracking,
      on_crown;
  jfloatArray natural_input;  // the call's floats
  jfloatArray head_floats;
  pthread_t thread;
  atomic_bool stop;
  bool running_thread;

  XrInstance instance;
  XrSystemId system;
  XrSession session;
  XrSessionState state;
  bool session_running, focused, display_shown;
  jmethodID on_display;
  jmethodID on_hung;
  jmethodID on_picture;
  XrSpace local, view;
  bool has_bd_controller, has_hand_interaction, has_refresh_rate, has_timespec;
  // Meta's runtime (Horizon OS on a Quest 3): its controllers and its refresh rates. A PICO leaves both false.
  bool runtime_meta, has_touch_plus;
  bool has_eye_gaze, has_hand_tracking;  // the extensions, enabled
  bool has_color_scale;
  struct Xperf perf;
  bool eye_supported, hands_supported;   // what the system says it can do
  PFN_xrConvertTimeToTimespecTimeKHR to_timespec;
  PFN_xrConvertTimespecTimeToTimeKHR from_timespec;

  VkInstance vk;
  VkPhysicalDevice gpu;
  VkDevice device;
  uint32_t family;
  VkQueue queue;
  VkCommandPool pool;
  bool semaphore_fd;
  uint32_t foreign;  // the queue family that names the producer's side
  PFN_vkGetAndroidHardwareBufferPropertiesANDROID ahb_properties;
  PFN_vkImportSemaphoreFdKHR import_semaphore;
  PFN_vkGetSemaphoreFdKHR semaphore_file;
  bool memory_fd;  // the extension by which the panel's images are opened a second time
  int (*buffer_id)(const AHardwareBuffer*, uint64_t*);

  struct Imported imported[kImported];
  uint64_t use_clock;
  struct Copy copies[kCopies];
  int next_copy;
  struct Xdraw draw;  // how a picture is copied, where the driver can
  int64_t format;  // the panel's swapchain format
  struct Swapchain panel, cursor;
  int64_t panel_arrived_ns;  // of the frame the panel's newest image holds, until it is shown
  uint32_t panel_generation;

  XrActionSet actions;
  XrAction aim, select, exit;
  XrPath hands[kHands];
  XrSpace aim_space[kHands];

  // Gaze and pinch: the eyes (or, without them, the head) point, a hand's thumb-index pinch is the finger, and
  // controllers point with their rays.
  bool eye_permission;  // the app holds PICO's eye-tracking permission
  XrAction gaze;
  XrSpace gaze_space;
  XrHandTrackerEXT trackers[kHands];
  PFN_xrCreateHandTrackerEXT create_tracker;
  PFN_xrDestroyHandTrackerEXT destroy_tracker;
  PFN_xrLocateHandJointsEXT locate_joints;
  bool hand_profile[kHands];  // the hand's current interaction profile is a hand's, not a controller's
  struct XrayOneEuro gaze_filter;
  struct XrayPinch pinch[kHands];
  XrayV3 knuckle[kHands];  // the index finger's, for the log's "moved"
  bool knuckle_seen[kHands];
  bool strength_says;  // the runtime has said "touching" of a hand (xray_pinch_tips)
  struct XrayWearer wearer;  // whether someone wears the headset
  int who;                   // what the log said of that last
  int64_t input_since_ns;
  uint64_t eye_frames, head_frames, pinches;
  // A tap from adb (XrActivity's test extra) at this point before the wearer: a look and then a pinch, as long as
  // somebody's, for visionOS judges them itself.
  atomic_int test_frames;  // frames left (0: none)
  float test_u, test_v;
  // The nine points of the check of the eye tracking (xr_gaze_check.h).
  atomic_bool gaze_check_asked;
  struct XgazeCheck gaze_check;

  // visionOS (xr_vision.h).
  struct XvisInput input;
  bool heard;  // the link took the last state
  uint64_t states, refused;
  bool views_logged;
  // The host's own controls there (xr_buttons.h).
  struct XbtnState buttons;
  struct XbtnHold home_hold;
  struct XbtnLeave leave;
  struct XmenuState menu;
  uint8_t* button_pixels;  // XrButtons.java's, for the session
  struct Swapchain button_picture;
  // What the picture's alpha is, for the day the room shows behind it (sample_alpha).
  VkBuffer alpha;
  VkDeviceMemory alpha_memory;
  const uint8_t* alpha_pixels;
  int64_t alpha_ns;
  bool alpha_busy;
  char alpha_map[(kAlphaColumns + 1) * kAlphaRows];
  bool panel_right;  // the panel's image had the guest's bytes: it is not looked at again (report_panel)
  int panel_wrong;   // else at how many points not, as logged

  struct Full full;  // xr_full.h's
  // What visionOS's arkitd is given beside it (xr_record.h).
  atomic_bool tracking_offered;  // ikernel runs with the service, for the next session
  atomic_int tracking_wanted;    // the kinds it asks for (0: none)
  bool has_presence;             // XR_EXT_user_presence, enabled
} g;

// visionOS's input, as PanelLink sends it. False where the link did not take it.
static bool call_java_natural_input(JNIEnv* env, int flags, const float* f) {
  if (!env || !g.host || !g.on_natural_input || !g.natural_input) return false;
  (*env)->SetFloatArrayRegion(env, g.natural_input, 0, kXvisFloats, f);
  const bool taken = (*env)->CallStaticBooleanMethod(env, g.host, g.on_natural_input, (jint)flags, g.natural_input);
  if ((*env)->ExceptionCheck(env)) {
    (*env)->ExceptionClear(env);
    return false;
  }
  return taken;
}

// visionOS's head pose, as PanelLink sends it. False where the link did not take it.
static bool call_java_head(JNIEnv* env, int flags, int64_t time_ns, const float f[13]) {
  if (!env || !g.host || !g.on_head || !g.head_floats) return false;
  (*env)->SetFloatArrayRegion(env, g.head_floats, 0, 13, f);
  const bool taken = (*env)->CallStaticBooleanMethod(env, g.host, g.on_head, (jint)flags, (jlong)time_ns, g.head_floats);
  if ((*env)->ExceptionCheck(env)) {
    (*env)->ExceptionClear(env);
    return false;
  }
  return taken;
}

// What this headset's eyes are, for visionOS's next start.
static void call_java_eyes(JNIEnv* env, const float* f, uint32_t width, uint32_t height, bool room) {
  if (!env || !g.host || !g.on_eyes) return;
  jfloatArray a = (*env)->NewFloatArray(env, kXroomEyesFloats);
  if (a) {
    (*env)->SetFloatArrayRegion(env, a, 0, kXroomEyesFloats, f);
    (*env)->CallStaticVoidMethod(env, g.host, g.on_eyes, a, (jint)width, (jint)height, (jboolean)room);
    (*env)->DeleteLocalRef(env, a);
  }
  if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
}

// visionOS hangs (kXhang...): Java ends it and starts it again.
static void call_java_hung(JNIEnv* env, int how) {
  if (env && g.host && g.on_hung) (*env)->CallStaticVoidMethod(env, g.host, g.on_hung, (jboolean)(how == kXhangOldPictures));
  if (env && (*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
}

// visionOS's picture shows, or does not any more.
static void call_java_picture(JNIEnv* env, bool shows) {
  if (env && g.host && g.on_picture) (*env)->CallStaticVoidMethod(env, g.host, g.on_picture, (jboolean)shows);
  if (env && (*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
}

static void call_java_home(JNIEnv* env) {
  if (env && g.host && g.on_home) (*env)->CallStaticVoidMethod(env, g.host, g.on_home);
  if (env && (*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
}

// visionOS's Digital Crown turns, up for more.
static void call_java_crown(JNIEnv* env, float notches) {
  if (env && g.host && g.on_crown) (*env)->CallStaticVoidMethod(env, g.host, g.on_crown, (jfloat)notches);
  if (env && (*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
}

// Home held down, or let go. False where the link did not take it.
static bool call_java_home_key(JNIEnv* env, bool down) {
  if (!env || !g.host || !g.on_home_key) return false;
  const bool taken = (*env)->CallStaticBooleanMethod(env, g.host, g.on_home_key, (jboolean)down);
  if ((*env)->ExceptionCheck(env)) return (*env)->ExceptionClear(env), false;
  return taken;
}

// The check of the eye tracking is over: its result as text, and in degrees the constant offset, what
// depends on the direction and the noise (-1: no gaze came).
static void call_java_gaze_checked(JNIEnv* env, const char* text, float shift, float places, float noise) {
  jstring told = env && g.host && g.on_gaze_checked ? (*env)->NewStringUTF(env, text) : NULL;
  if (told) {
    (*env)->CallStaticVoidMethod(env, g.host, g.on_gaze_checked, told, (jfloat)shift, (jfloat)places, (jfloat)noise);
    (*env)->DeleteLocalRef(env, told);
  }
  if (env && (*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
}

static void display_shown(JNIEnv* env, bool shown) {
  if (g.display_shown == shown) return;
  g.display_shown = shown;
  if (env && g.host && g.on_display) (*env)->CallStaticVoidMethod(env, g.host, g.on_display, (jboolean)shown);
  if (env && (*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
}

// visionOS's pace by the session's focus (xr_slow.h). The XR thread's.
static struct Xslow g_slow;
static bool g_slow_paced;  // gpu-host has the word: the picture on show stays (xr_scene.h)
static atomic_int g_front;  // kXfront*: what a page of our own said last (XrHost.front), from Android's main thread

static void call_java_exit(JNIEnv* env, bool failed) {
  if (env && g.host && g.on_exit) (*env)->CallStaticVoidMethod(env, g.host, g.on_exit, (jboolean)failed);
  if (env && (*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
}

#define XR_OK(call)                                              \
  do {                                                           \
    XrResult r_ = (call);                                        \
    if (XR_FAILED(r_)) {                                         \
      LOGW("%s failed: %d (line %d)", #call, (int)r_, __LINE__); \
      return false;                                              \
    }                                                            \
  } while (0)

#define VK_OK(call)                                              \
  do {                                                           \
    VkResult r_ = (call);                                        \
    if (r_ != VK_SUCCESS) {                                      \
      LOGW("%s failed: %d (line %d)", #call, (int)r_, __LINE__); \
      return false;                                              \
    }                                                            \
  } while (0)

static void pace_report(int64_t now) {
  if (pace_line(now)) xperf_report(&g.perf);
}

static bool has_extension(const XrExtensionProperties* list, uint32_t n, const char* name) {
  for (uint32_t i = 0; i < n; ++i)
    if (!strcmp(list[i].extensionName, name)) return true;
  return false;
}

static XrPath path(const char* s) {
  XrPath p = XR_NULL_PATH;
  xrStringToPath(g.instance, s, &p);
  return p;
}

static bool create_instance(JNIEnv* env) {
  PFN_xrInitializeLoaderKHR init = NULL;
  XR_OK(xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR", (PFN_xrVoidFunction*)&init));
  XrLoaderInitInfoAndroidKHR loader = {XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR};
  loader.applicationVM = g.vm;
  loader.applicationContext = g.activity;
  XR_OK(init((const XrLoaderInitInfoBaseHeaderKHR*)&loader));
  (void)env;

  uint32_t n = 0;
  XR_OK(xrEnumerateInstanceExtensionProperties(NULL, 0, &n, NULL));
  XrExtensionProperties* props = calloc(n, sizeof *props);
  for (uint32_t i = 0; i < n; ++i) props[i].type = XR_TYPE_EXTENSION_PROPERTIES;
  xrEnumerateInstanceExtensionProperties(NULL, n, &n, props);
  // In lines the log does not cut (it does at about 1000 characters).
  char names[800] = "", passthrough[400] = "";
  for (uint32_t i = 0; i < n; ++i) {
    const char* name = props[i].extensionName;
    if (strlen(names) + strlen(name) + 2 > sizeof names) {
      LOGI("runtime extensions (%u): %s", n, names);
      names[0] = 0;
    }
    strcat(strcat(names, name), " ");
    if (strstr(name, "passthrough") && strlen(passthrough) + strlen(name) + 16 < sizeof passthrough)
      snprintf(passthrough + strlen(passthrough), sizeof passthrough - strlen(passthrough), " %s (version %u)", name,
               props[i].extensionVersion);
  }
  LOGI("runtime extensions (%u): %s", n, names);
  LOGI("passthrough offered to this app: XR_FB_passthrough %s, XR_PICO_passthrough %s; all of that name:%s",
       has_extension(props, n, "XR_FB_passthrough") ? "yes" : "no",
       has_extension(props, n, "XR_PICO_passthrough") ? "yes" : "no", passthrough[0] ? passthrough : " none");
  const char* want[32];
  uint32_t count = 0;
  want[count++] = XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME;
  if (!has_extension(props, n, XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME)) {
    LOGW("the runtime has no %s", XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME);
    free(props);
    return false;
  }
  want[count++] = XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME;
  if ((g.has_bd_controller = has_extension(props, n, "XR_BD_controller_interaction")))
    want[count++] = "XR_BD_controller_interaction";
  if ((g.has_hand_interaction = has_extension(props, n, XR_EXT_HAND_INTERACTION_EXTENSION_NAME)))
    want[count++] = XR_EXT_HAND_INTERACTION_EXTENSION_NAME;
  if ((g.has_refresh_rate = has_extension(props, n, XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME)))
    want[count++] = XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME;
  g_colour = (struct Xcolour){.on = has_extension(props, n, XR_FB_COLOR_SPACE_EXTENSION_NAME)};
  if (g_colour.on) want[count++] = XR_FB_COLOR_SPACE_EXTENSION_NAME;
  if ((g.has_timespec = has_extension(props, n, XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME)))
    want[count++] = XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME;
  g.full.has_passthrough = has_extension(props, n, XR_FB_PASSTHROUGH_EXTENSION_NAME);
  if (g.full.has_passthrough) want[count++] = XR_FB_PASSTHROUGH_EXTENSION_NAME;
  g.has_color_scale = has_extension(props, n, XR_KHR_COMPOSITION_LAYER_COLOR_SCALE_BIAS_EXTENSION_NAME);
  if (g.has_color_scale) want[count++] = XR_KHR_COMPOSITION_LAYER_COLOR_SCALE_BIAS_EXTENSION_NAME;
  g.perf = (struct Xperf){0};
  if ((g.perf.on = has_extension(props, n, XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME)))
    want[count++] = XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME;
  else LOGW("performance: the runtime has no " XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME);
  if ((g.has_eye_gaze = has_extension(props, n, XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME)))
    want[count++] = XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME;
  if ((g.has_hand_tracking = has_extension(props, n, XR_EXT_HAND_TRACKING_EXTENSION_NAME)))
    want[count++] = XR_EXT_HAND_TRACKING_EXTENSION_NAME;
  // Meta's own Touch Plus profile (Quest 3's controllers): enabled where offered, so that look-and-click works with
  // a controller beside the hands. PICO's runtime does not offer it and nothing changes there.
  if ((g.has_touch_plus = has_extension(props, n, "XR_META_touch_controller_plus")))
    want[count++] = "XR_META_touch_controller_plus";
  g.has_presence = has_extension(props, n, XR_EXT_USER_PRESENCE_EXTENSION_NAME);
  if (g.has_presence) want[count++] = XR_EXT_USER_PRESENCE_EXTENSION_NAME;  // the last of our own
  free(props);

  XrInstanceCreateInfoAndroidKHR android = {XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
  android.applicationVM = g.vm;
  android.applicationActivity = g.activity;
  XrInstanceCreateInfo info = {XR_TYPE_INSTANCE_CREATE_INFO};
  info.next = &android;
  strcpy(info.applicationInfo.applicationName, "Pision");
  info.applicationInfo.applicationVersion = 1;
  strcpy(info.applicationInfo.engineName, "Pision");
  info.applicationInfo.apiVersion = XR_API_VERSION_1_0;
  info.enabledExtensionCount = count;
  info.enabledExtensionNames = want;
  if (g.has_presence && XR_FAILED(xrCreateInstance(&info, &g.instance))) {
    LOGW("no instance with " XR_EXT_USER_PRESENCE_EXTENSION_NAME ": without it");
    g.instance = XR_NULL_HANDLE;
    g.has_presence = false;
    --info.enabledExtensionCount;
  }
  if (!g.instance) XR_OK(xrCreateInstance(&info, &g.instance));
  XrInstanceProperties ip = {XR_TYPE_INSTANCE_PROPERTIES};
  xrGetInstanceProperties(g.instance, &ip);
  LOGI("runtime: %s %u.%u.%u", ip.runtimeName, XR_VERSION_MAJOR(ip.runtimeVersion),
       XR_VERSION_MINOR(ip.runtimeVersion), XR_VERSION_PATCH(ip.runtimeVersion));
  g.runtime_meta = xq_runtime_meta(ip.runtimeName);
  if (g.has_timespec) {
    xrGetInstanceProcAddr(g.instance, "xrConvertTimeToTimespecTimeKHR", (PFN_xrVoidFunction*)&g.to_timespec);
    xrGetInstanceProcAddr(g.instance, "xrConvertTimespecTimeToTimeKHR", (PFN_xrVoidFunction*)&g.from_timespec);
  }

  XrSystemGetInfo sys = {XR_TYPE_SYSTEM_GET_INFO};
  sys.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
  XR_OK(xrGetSystem(g.instance, &sys, &g.system));
  XrSystemHandTrackingPropertiesEXT hands = {XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT};
  XrSystemEyeGazeInteractionPropertiesEXT eyes = {XR_TYPE_SYSTEM_EYE_GAZE_INTERACTION_PROPERTIES_EXT};
  XrSystemProperties sp = {XR_TYPE_SYSTEM_PROPERTIES};
  if (g.has_hand_tracking) {
    hands.next = sp.next;
    sp.next = &hands;
  }
  if (g.has_eye_gaze) {
    eyes.next = sp.next;
    sp.next = &eyes;
  }
  XrSystemPassthroughPropertiesFB room = {XR_TYPE_SYSTEM_PASSTHROUGH_PROPERTIES_FB};
  if (g.full.has_passthrough) {
    room.next = sp.next;
    sp.next = &room;
  }
  XrSystemColorSpacePropertiesFB colours = {XR_TYPE_SYSTEM_COLOR_SPACE_PROPERTIES_FB};
  if (g_colour.on) {
    colours.next = sp.next;
    sp.next = &colours;
  }
  xrGetSystemProperties(g.instance, g.system, &sp);
  LOGI("colours: the headset's own are %s", g_colour.on ? xcol_name((int)colours.colorSpace) : "not told");
  g.full.has_passthrough = g.full.has_passthrough && room.supportsPassthrough;
  g.eye_supported = g.has_eye_gaze && eyes.supportsEyeGazeInteraction;
  g.hands_supported = g.has_hand_tracking && hands.supportsHandTracking;
  LOGI("system: %s, max layers %u; eye gaze %s (permission %s), hand tracking %s", sp.systemName,
       sp.graphicsProperties.maxLayerCount, g.eye_supported ? "yes" : g.has_eye_gaze ? "not supported" : "no extension",
       g.eye_permission ? "yes" : "no",
       g.hands_supported ? "yes" : g.has_hand_tracking ? "not supported" : "no extension");
  return true;
}

static bool has_device_extension(VkExtensionProperties* list, uint32_t n, const char* name) {
  for (uint32_t i = 0; i < n; ++i)
    if (!strcmp(list[i].extensionName, name)) return true;
  return false;
}

// The marker test's (xr_marker.h), which needs a device feature of its own.
static void marker_device(VkExtensionProperties* exts, uint32_t ne, const char** want, uint32_t* count, VkDeviceCreateInfo* di);
static void marker_made(void);

static bool create_vulkan(void) {
  PFN_xrGetVulkanGraphicsRequirements2KHR requirements = NULL;
  PFN_xrCreateVulkanInstanceKHR create_instance_fn = NULL;
  PFN_xrGetVulkanGraphicsDevice2KHR get_device = NULL;
  PFN_xrCreateVulkanDeviceKHR create_device = NULL;
  XR_OK(xrGetInstanceProcAddr(g.instance, "xrGetVulkanGraphicsRequirements2KHR", (PFN_xrVoidFunction*)&requirements));
  XR_OK(xrGetInstanceProcAddr(g.instance, "xrCreateVulkanInstanceKHR", (PFN_xrVoidFunction*)&create_instance_fn));
  XR_OK(xrGetInstanceProcAddr(g.instance, "xrGetVulkanGraphicsDevice2KHR", (PFN_xrVoidFunction*)&get_device));
  XR_OK(xrGetInstanceProcAddr(g.instance, "xrCreateVulkanDeviceKHR", (PFN_xrVoidFunction*)&create_device));
  XrGraphicsRequirementsVulkan2KHR req = {XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR};
  XR_OK(requirements(g.instance, g.system, &req));

  VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.pApplicationName = "Pision";
  app.apiVersion = VK_API_VERSION_1_1;
  VkInstanceCreateInfo vi = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  vi.pApplicationInfo = &app;
  XrVulkanInstanceCreateInfoKHR xi = {XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
  xi.systemId = g.system;
  xi.pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
  xi.vulkanCreateInfo = &vi;
  VkResult vr = VK_SUCCESS;
  XR_OK(create_instance_fn(g.instance, &xi, &g.vk, &vr));
  VK_OK(vr);

  XrVulkanGraphicsDeviceGetInfoKHR gi = {XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR};
  gi.systemId = g.system;
  gi.vulkanInstance = g.vk;
  XR_OK(get_device(g.instance, &gi, &g.gpu));

  uint32_t nf = 0;
  vkGetPhysicalDeviceQueueFamilyProperties(g.gpu, &nf, NULL);
  VkQueueFamilyProperties* families = calloc(nf, sizeof *families);
  vkGetPhysicalDeviceQueueFamilyProperties(g.gpu, &nf, families);
  g.family = UINT32_MAX;
  for (uint32_t i = 0; i < nf && g.family == UINT32_MAX; ++i)
    if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) g.family = i;
  free(families);
  if (g.family == UINT32_MAX) return false;

  uint32_t ne = 0;
  vkEnumerateDeviceExtensionProperties(g.gpu, NULL, &ne, NULL);
  VkExtensionProperties* exts = calloc(ne, sizeof *exts);
  vkEnumerateDeviceExtensionProperties(g.gpu, NULL, &ne, exts);
  const char* want[10];
  uint32_t count = 0;
  if (!has_device_extension(exts, ne, VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME)) {
    LOGW("the GPU cannot import AHardwareBuffers");
    free(exts);
    return false;
  }
  want[count++] = VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME;
  // The AHardwareBuffer extension's own requirements, core in 1.1 but named for older drivers.
  if (has_device_extension(exts, ne, VK_KHR_SAMPLER_YCBCR_CONVERSION_EXTENSION_NAME))
    want[count++] = VK_KHR_SAMPLER_YCBCR_CONVERSION_EXTENSION_NAME;
  if (has_device_extension(exts, ne, VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME))
    want[count++] = VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME;
  if (has_device_extension(exts, ne, VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME))
    want[count++] = VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME;
  g.foreign = VK_QUEUE_FAMILY_EXTERNAL;
  if (has_device_extension(exts, ne, VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME)) {
    want[count++] = VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME;
    g.foreign = VK_QUEUE_FAMILY_FOREIGN_EXT;
  }
  if ((g.semaphore_fd = has_device_extension(exts, ne, VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME))) {
    if (has_device_extension(exts, ne, VK_KHR_EXTERNAL_SEMAPHORE_EXTENSION_NAME))
      want[count++] = VK_KHR_EXTERNAL_SEMAPHORE_EXTENSION_NAME;
    want[count++] = VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME;
  }
  if ((g.memory_fd = has_device_extension(exts, ne, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME)))
    want[count++] = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;

  const float priority = 1;
  VkDeviceQueueCreateInfo qi = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qi.queueFamilyIndex = g.family;
  qi.queueCount = 1;
  qi.pQueuePriorities = &priority;
  VkDeviceCreateInfo di = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  di.queueCreateInfoCount = 1;
  di.pQueueCreateInfos = &qi;
  di.ppEnabledExtensionNames = want;
  marker_device(exts, ne, want, &count, &di);
  di.enabledExtensionCount = count;
  free(exts);
  XrVulkanDeviceCreateInfoKHR xd = {XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR};
  xd.systemId = g.system;
  xd.pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
  xd.vulkanPhysicalDevice = g.gpu;
  xd.vulkanCreateInfo = &di;
  XR_OK(create_device(g.instance, &xd, &g.device, &vr));
  VK_OK(vr);
  vkGetDeviceQueue(g.device, g.family, 0, &g.queue);
  marker_made();
  g.ahb_properties = (PFN_vkGetAndroidHardwareBufferPropertiesANDROID)vkGetDeviceProcAddr(
      g.device, "vkGetAndroidHardwareBufferPropertiesANDROID");
  if (g.semaphore_fd) {
    g.import_semaphore = (PFN_vkImportSemaphoreFdKHR)vkGetDeviceProcAddr(g.device, "vkImportSemaphoreFdKHR");
    g.semaphore_file = (PFN_vkGetSemaphoreFdKHR)vkGetDeviceProcAddr(g.device, "vkGetSemaphoreFdKHR");
  }
  if (!g.ahb_properties) return false;

  VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  pi.queueFamilyIndex = g.family;
  VK_OK(vkCreateCommandPool(g.device, &pi, NULL, &g.pool));
  for (int i = 0; i < kCopies; ++i) {
    struct Copy* c = &g.copies[i];
    VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = g.pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    VK_OK(vkAllocateCommandBuffers(g.device, &ai, &c->commands));
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VK_OK(vkCreateFence(g.device, &fi, NULL, &c->done));
    VkSemaphoreCreateInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VK_OK(vkCreateSemaphore(g.device, &si, NULL, &c->acquire));
    VK_OK(vkCreateSemaphore(g.device, &si, NULL, &c->under));
    VkExportSemaphoreCreateInfo xs = {VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
    xs.handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
    if (g.semaphore_file) si.pNext = &xs;
    VK_OK(vkCreateSemaphore(g.device, &si, NULL, &c->finished));
    c->frame.fence = -1;
  }
  g.buffer_id = (int (*)(const AHardwareBuffer*, uint64_t*))dlsym(RTLD_DEFAULT, "AHardwareBuffer_getId");
  VkPhysicalDeviceProperties dp;
  vkGetPhysicalDeviceProperties(g.gpu, &dp);
  LOGI("vulkan: %s, api %u.%u, family %u, sync-fd import %s", dp.deviceName, VK_VERSION_MAJOR(dp.apiVersion),
       VK_VERSION_MINOR(dp.apiVersion), g.family, g.import_semaphore ? "yes" : "no");
  return true;
}

static bool create_actions(void) {
  XrActionSetCreateInfo si = {XR_TYPE_ACTION_SET_CREATE_INFO};
  strcpy(si.actionSetName, "panel");
  strcpy(si.localizedActionSetName, "Panel");
  XR_OK(xrCreateActionSet(g.instance, &si, &g.actions));
  g.hands[0] = path("/user/hand/left");
  g.hands[1] = path("/user/hand/right");
  XrActionCreateInfo ai = {XR_TYPE_ACTION_CREATE_INFO};
  ai.countSubactionPaths = kHands;
  ai.subactionPaths = g.hands;
  ai.actionType = XR_ACTION_TYPE_POSE_INPUT;
  strcpy(ai.actionName, "aim");
  strcpy(ai.localizedActionName, "Aim");
  XR_OK(xrCreateAction(g.actions, &ai, &g.aim));
  ai.actionType = XR_ACTION_TYPE_FLOAT_INPUT;
  strcpy(ai.actionName, "select");
  strcpy(ai.localizedActionName, "Touch");
  XR_OK(xrCreateAction(g.actions, &ai, &g.select));
  ai.actionType = XR_ACTION_TYPE_BOOLEAN_INPUT;
  ai.countSubactionPaths = 0;
  ai.subactionPaths = NULL;
  strcpy(ai.actionName, "exit");
  strcpy(ai.localizedActionName, "Back to the 2D panel");
  XR_OK(xrCreateAction(g.actions, &ai, &g.exit));

  if (g.eye_supported) {
    ai.actionType = XR_ACTION_TYPE_POSE_INPUT;
    strcpy(ai.actionName, "gaze");
    strcpy(ai.localizedActionName, "Gaze");
    XR_OK(xrCreateAction(g.actions, &ai, &g.gaze));
    XrActionSuggestedBinding b = {g.gaze, path("/user/eyes_ext/input/gaze_ext/pose")};
    XrInteractionProfileSuggestedBinding sb = {XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    sb.interactionProfile = path("/interaction_profiles/ext/eye_gaze_interaction");
    sb.countSuggestedBindings = 1;
    sb.suggestedBindings = &b;
    LOGI("bindings for eye gaze: %d", (int)xrSuggestInteractionProfileBindings(g.instance, &sb));
  }

  struct Profile {
    const char* name;
    bool present;
    const char* select;
    bool menu;
  } profiles[] = {
      {"/interaction_profiles/khr/simple_controller", true, "select/click", true},
      {"/interaction_profiles/bytedance/pico4_controller", g.has_bd_controller, "trigger/value", true},
      // Meta Quest 3's Touch Plus, by its own profile where the runtime offers it, and by the Oculus Touch profile
      // every Meta runtime still accepts. The menu button on the left controller stays "exit" to the 2D panel.
      {"/interaction_profiles/meta/touch_controller_plus", g.has_touch_plus, "trigger/value", true},
      {"/interaction_profiles/oculus/touch_controller", g.runtime_meta, "trigger/value", true},
      {"/interaction_profiles/ext/hand_interaction_ext", g.has_hand_interaction, "pinch_ext/value", false},
  };
  for (size_t p = 0; p < sizeof profiles / sizeof *profiles; ++p) {
    if (!profiles[p].present) continue;
    XrActionSuggestedBinding b[5];
    uint32_t n = 0;
    char s[128];
    const char* side[kHands] = {"left", "right"};
    for (int h = 0; h < kHands; ++h) {
      snprintf(s, sizeof s, "/user/hand/%s/input/aim/pose", side[h]);
      b[n++] = (XrActionSuggestedBinding){g.aim, path(s)};
      snprintf(s, sizeof s, "/user/hand/%s/input/%s", side[h], profiles[p].select);
      b[n++] = (XrActionSuggestedBinding){g.select, path(s)};
    }
    if (profiles[p].menu) b[n++] = (XrActionSuggestedBinding){g.exit, path("/user/hand/left/input/menu/click")};
    XrInteractionProfileSuggestedBinding sb = {XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    sb.interactionProfile = path(profiles[p].name);
    sb.countSuggestedBindings = n;
    sb.suggestedBindings = b;
    XrResult r = xrSuggestInteractionProfileBindings(g.instance, &sb);
    LOGI("bindings for %s: %d", profiles[p].name, (int)r);
  }
  for (int h = 0; h < kHands; ++h) {
    XrActionSpaceCreateInfo asi = {XR_TYPE_ACTION_SPACE_CREATE_INFO};
    asi.action = g.aim;
    asi.subactionPath = g.hands[h];
    asi.poseInActionSpace.orientation.w = 1;
    XR_OK(xrCreateActionSpace(g.session, &asi, &g.aim_space[h]));
  }
  if (g.gaze) {
    XrActionSpaceCreateInfo asi = {XR_TYPE_ACTION_SPACE_CREATE_INFO};
    asi.action = g.gaze;
    asi.poseInActionSpace.orientation.w = 1;
    XR_OK(xrCreateActionSpace(g.session, &asi, &g.gaze_space));
  }
  if (g.hands_supported) {
    xrGetInstanceProcAddr(g.instance, "xrCreateHandTrackerEXT", (PFN_xrVoidFunction*)&g.create_tracker);
    xrGetInstanceProcAddr(g.instance, "xrDestroyHandTrackerEXT", (PFN_xrVoidFunction*)&g.destroy_tracker);
    xrGetInstanceProcAddr(g.instance, "xrLocateHandJointsEXT", (PFN_xrVoidFunction*)&g.locate_joints);
    for (int h = 0; h < kHands && g.create_tracker && g.locate_joints; ++h) {
      XrHandTrackerCreateInfoEXT ti = {XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT};
      ti.hand = h ? XR_HAND_RIGHT_EXT : XR_HAND_LEFT_EXT;
      ti.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
      XrResult r = g.create_tracker(g.session, &ti, &g.trackers[h]);
      if (XR_FAILED(r)) LOGW("no %s hand tracker: %d", h ? "right" : "left", (int)r);
    }
  }
  xray_one_euro_init(&g.gaze_filter, XRAY_GAZE_MIN_CUTOFF, XRAY_GAZE_BETA, XRAY_GAZE_D_CUTOFF);
  XrSessionActionSetsAttachInfo at = {XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
  at.countActionSets = 1;
  at.actionSets = &g.actions;
  XR_OK(xrAttachSessionActionSets(g.session, &at));
  xbtn_init(&g.buttons);
  g.leave = (struct XbtnLeave){0};
  return true;
}

static bool create_session(void) {
  XrGraphicsBindingVulkan2KHR binding = {XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR};
  binding.instance = g.vk;
  binding.physicalDevice = g.gpu;
  binding.device = g.device;
  binding.queueFamilyIndex = g.family;
  binding.queueIndex = 0;
  XrSessionCreateInfo si = {XR_TYPE_SESSION_CREATE_INFO};
  si.next = &binding;
  si.systemId = g.system;
  XR_OK(xrCreateSession(g.instance, &si, &g.session));
  XrReferenceSpaceCreateInfo ri = {XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
  ri.poseInReferenceSpace.orientation.w = 1;
  ri.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
  XR_OK(xrCreateReferenceSpace(g.session, &ri, &g.local));
  ri.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
  XR_OK(xrCreateReferenceSpace(g.session, &ri, &g.view));

  uint32_t n = 0;
  xrEnumerateSwapchainFormats(g.session, 0, &n, NULL);
  int64_t* formats = calloc(n ? n : 1, sizeof *formats);
  xrEnumerateSwapchainFormats(g.session, n, &n, formats);
  // The guest's pixels are sRGB-encoded RGBA (gpu-host's image reader): copied as they are into
  // an sRGB image they mean what they meant. A UNORM image would show them too light.
  g.format = 0;
  for (uint32_t i = 0; i < n && !g.format; ++i)
    if (formats[i] == VK_FORMAT_R8G8B8A8_SRGB) g.format = formats[i];
  for (uint32_t i = 0; i < n && !g.format; ++i)
    if (formats[i] == VK_FORMAT_R8G8B8A8_UNORM) g.format = formats[i];
  free(formats);
  if (!g.format) {
    LOGW("the runtime offers no RGBA8 swapchain");
    return false;
  }
  LOGI("panel swapchain format %lld", (long long)g.format);
  if (!xdraw_open(&g.draw, g.device, (VkFormat)g.format)) LOGW("pictures are not drawn into the panel but copied");

  if (g.has_refresh_rate) {
    PFN_xrEnumerateDisplayRefreshRatesFB rates = NULL;
    PFN_xrRequestDisplayRefreshRateFB request = NULL;
    xrGetInstanceProcAddr(g.instance, "xrEnumerateDisplayRefreshRatesFB", (PFN_xrVoidFunction*)&rates);
    xrGetInstanceProcAddr(g.instance, "xrRequestDisplayRefreshRateFB", (PFN_xrVoidFunction*)&request);
    uint32_t nr = 0;
    float list[16];
    if (rates && rates(g.session, 16, &nr, list) == XR_SUCCESS && nr) {
      // The highest rate offered; on Meta's Quest 3 at most 90 Hz (xr_quest.h). PICO is left as it was.
      const float best = xq_refresh_rate(list, nr, g.runtime_meta);
      XrResult r = request ? request(g.session, best) : XR_ERROR_FUNCTION_UNSUPPORTED;
      char offered[128] = "";
      for (uint32_t i = 0; i < nr; ++i)
        snprintf(offered + strlen(offered), sizeof offered - strlen(offered), " %.0f", list[i]);
      LOGI("refresh rates: %u offered (%s Hz), asked for %.0f Hz: %d", nr, offered, best, (int)r);
    }
  }
  return create_actions();
}

static bool make_swapchain(struct Swapchain* s, uint32_t width, uint32_t height, int64_t format,
                           XrSwapchainUsageFlags more) {
  XrSwapchainCreateInfo ci = {XR_TYPE_SWAPCHAIN_CREATE_INFO};
  ci.usageFlags = XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT | XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | more;
  ci.format = format;
  ci.sampleCount = 1;
  ci.width = width;
  ci.height = height;
  ci.faceCount = 1;
  ci.arraySize = 1;
  ci.mipCount = 1;
  XR_OK(xrCreateSwapchain(g.session, &ci, &s->handle));
  XR_OK(xrEnumerateSwapchainImages(s->handle, 0, &s->count, NULL));
  s->images = calloc(s->count, sizeof *s->images);
  s->targets = calloc(s->count, sizeof *s->targets);
  for (uint32_t i = 0; i < s->count; ++i) s->images[i].type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR;
  XR_OK(xrEnumerateSwapchainImages(s->handle, s->count, &s->count, (XrSwapchainImageBaseHeader*)s->images));
  s->width = width;
  s->height = height;
  s->readable = more & XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT;
  s->released = false;
  LOGI("swapchain %ux%u, %u images", width, height, s->count);
  return true;
}

static void drop_swapchain(struct Swapchain* s) {
  for (uint32_t i = 0; s->targets && i < s->count; ++i) {
    vkDestroyFramebuffer(g.device, s->targets[i].frame, NULL);
    vkDestroyImageView(g.device, s->targets[i].view, NULL);
  }
  free(s->targets);
  if (s->handle) xrDestroySwapchain(s->handle);
  free(s->images);
  memset(s, 0, sizeof *s);
}

static void barrier(VkCommandBuffer cb, VkImage image, VkImageLayout from, VkImageLayout to, uint32_t src_family,
                    uint32_t dst_family, VkAccessFlags src_access, VkAccessFlags dst_access, VkPipelineStageFlags src,
                    VkPipelineStageFlags dst) {
  VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  b.srcAccessMask = src_access;
  b.dstAccessMask = dst_access;
  b.oldLayout = from;
  b.newLayout = to;
  b.srcQueueFamilyIndex = src_family;
  b.dstQueueFamilyIndex = dst_family;
  b.image = image;
  b.subresourceRange = (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vkCmdPipelineBarrier(cb, src, dst, 0, 0, NULL, 0, NULL, 1, &b);
}

static uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags want) {
  VkPhysicalDeviceMemoryProperties mp;
  vkGetPhysicalDeviceMemoryProperties(g.gpu, &mp);
  for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
    if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
  return UINT32_MAX;
}

// A picture that never changes (premultiplied RGBA), uploaded once.
static bool make_picture(struct Swapchain* s, uint32_t width, uint32_t height, const uint8_t* pixels) {
  if (!make_swapchain(s, width, height, g.format, 0)) return false;
  VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bi.size = (VkDeviceSize)width * height * 4;
  bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  VkBuffer staging;
  VK_OK(vkCreateBuffer(g.device, &bi, NULL, &staging));
  VkMemoryRequirements mr;
  vkGetBufferMemoryRequirements(g.device, staging, &mr);
  VkMemoryAllocateInfo mi = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  mi.allocationSize = mr.size;
  mi.memoryTypeIndex =
      memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  VkDeviceMemory memory;
  VK_OK(vkAllocateMemory(g.device, &mi, NULL, &memory));
  vkBindBufferMemory(g.device, staging, memory, 0);
  void* px;
  VK_OK(vkMapMemory(g.device, memory, 0, bi.size, 0, &px));
  memcpy(px, pixels, bi.size);
  vkUnmapMemory(g.device, memory);
  uint32_t index;
  XrSwapchainImageAcquireInfo acq = {XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
  XR_OK(xrAcquireSwapchainImage(s->handle, &acq, &index));
  XrSwapchainImageWaitInfo wi = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
  wi.timeout = XR_INFINITE_DURATION;
  XR_OK(xrWaitSwapchainImage(s->handle, &wi));
  struct Copy* c = &g.copies[0];
  VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(c->commands, &cbi);
  VkImage image = s->images[index].image;
  barrier(c->commands, image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
          VK_QUEUE_FAMILY_IGNORED, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
          VK_PIPELINE_STAGE_TRANSFER_BIT);
  VkBufferImageCopy region = {0};
  region.imageSubresource = (VkImageSubresourceLayers){VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageExtent = (VkExtent3D){width, height, 1};
  vkCmdCopyBufferToImage(c->commands, staging, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
  barrier(c->commands, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
          VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, VK_ACCESS_TRANSFER_WRITE_BIT, 0,
          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
  vkEndCommandBuffer(c->commands);
  VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &c->commands;
  VK_OK(vkQueueSubmit(g.queue, 1, &submit, c->done));
  vkWaitForFences(g.device, 1, &c->done, VK_TRUE, UINT64_MAX);
  vkResetFences(g.device, 1, &c->done);
  XrSwapchainImageReleaseInfo rel = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
  XR_OK(xrReleaseSwapchainImage(s->handle, &rel));
  s->released = true;
  vkDestroyBuffer(g.device, staging, NULL);
  vkFreeMemory(g.device, memory, NULL);
  return true;
}

// The cursor of a controller's ray: a white disc with a dark rim.
static bool make_cursor(void) {
  uint8_t px[CURSOR_PIXELS * CURSOR_PIXELS * 4];
  const float r = CURSOR_PIXELS / 2.0f;
  for (int y = 0; y < CURSOR_PIXELS; ++y)
    for (int x = 0; x < CURSOR_PIXELS; ++x) {
      const float d = hypotf(x + 0.5f - r, y + 0.5f - r);
      const float a = d < r - 4 ? 1 : d < r - 2 ? 0.25f : d < r - 1 ? 0.6f : 0;
      const float c = d < r - 4 ? 1 : 0.1f;
      uint8_t* p = px + 4 * (y * CURSOR_PIXELS + x);
      p[0] = p[1] = p[2] = (uint8_t)(255 * c * a);
      p[3] = (uint8_t)(255 * a);
    }
  return make_picture(&g.cursor, CURSOR_PIXELS, CURSOR_PIXELS, px);
}

// The display thread may only look up the slot by id. The XR thread
// publishes and clears ids under g_frame_lock and owns all Vulkan calls.
static _Atomic uint32_t retired_imports;

static uint64_t import_id(AHardwareBuffer* buffer) {
  uint64_t id = 0;
  if (!g.buffer_id || g.buffer_id(buffer, &id) != 0 || !id) id = (uint64_t)(uintptr_t)buffer;
  return id;
}

static void sink_retire(void* context, AHardwareBuffer* buffer) {
  (void)context;
  const uint64_t id = import_id(buffer);
  pthread_mutex_lock(&g_frame_lock);
  for (int i = 0; i < kImported; ++i)
    if (g.imported[i].id == id) atomic_fetch_or(&retired_imports, 1u << i);
  pthread_mutex_unlock(&g_frame_lock);
}

// gpu-host is gone; the next one starts by itself.
static void sink_gone(void* context) {
  (void)context;
  atomic_store(&g.full.host_gone, true);
}

// The driver is making pipelines, and a picture may have to wait for them.
static void sink_making(void* context, uint32_t ms) {
  (void)context, (void)ms;
  atomic_store(&g.full.making_at, mono_ns());
}

static void forget_imported(struct Imported* im) {
  if (im->view) vkDestroyImageView(g.device, im->view, NULL);
  if (im->image) vkDestroyImage(g.device, im->image, NULL);
  if (im->memory) vkFreeMemory(g.device, im->memory, NULL);
  pthread_mutex_lock(&g_frame_lock);
  atomic_fetch_and(&retired_imports, ~(1u << (im - g.imported)));
  memset(im, 0, sizeof *im);
  pthread_mutex_unlock(&g_frame_lock);
}

// IXRT can only follow give_back, hence the last copy fence. Consume
// retirements after taking the next frame and before importing it, even
// when it is another delivery of the same buffer.
static void reap_imports(void) {
  uint32_t mask = atomic_load(&retired_imports);
  for (int i = 0; mask; ++i, mask >>= 1)
    if (mask & 1) forget_imported(&g.imported[i]);
}

// Whether a buffer's image can be made such that g.draw can read it. The buffer's format is the UNORM one, and
// reading it through the sRGB one needs an image whose format may change.
static bool can_be_drawn(const VkImageCreateInfo* ii) {
  if (!xdraw_takes(&g.draw, ii->format)) return false;
  VkPhysicalDeviceExternalImageFormatInfo ext = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO};
  ext.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
  VkPhysicalDeviceImageFormatInfo2 info = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};
  info.pNext = &ext;
  info.format = ii->format;
  info.type = ii->imageType;
  info.tiling = ii->tiling;
  info.usage = ii->usage;
  info.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
  VkExternalImageFormatProperties file = {VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
  VkImageFormatProperties2 can = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
  can.pNext = &file;
  return vkGetPhysicalDeviceImageFormatProperties2(g.gpu, &info, &can) == VK_SUCCESS &&
         (file.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT);
}

// The buffer's Vulkan image, imported the first time it comes (null: it cannot be).
static struct Imported* import(AHardwareBuffer* buffer) {
  reap_imports();
  const uint64_t id = import_id(buffer);
  struct Imported* slot = NULL;
  for (int i = 0; i < kImported; ++i)
    if (g.imported[i].id == id) {
      g.imported[i].used = ++g.use_clock;
      return &g.imported[i];
    }
  for (int i = 0; i < kImported; ++i)
    if (!slot || g.imported[i].used < slot->used) slot = &g.imported[i];
  forget_imported(slot);  // the least recently used (never one in flight: copies hold three at most)

  AHardwareBuffer_Desc desc;
  AHardwareBuffer_describe(buffer, &desc);
  VkAndroidHardwareBufferFormatPropertiesANDROID fp = {
      VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID};
  VkAndroidHardwareBufferPropertiesANDROID props = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
  props.pNext = &fp;
  if (g.ahb_properties(g.device, buffer, &props) != VK_SUCCESS || fp.format == VK_FORMAT_UNDEFINED) {
    LOGW("buffer %llx: no Vulkan format (AHB format %u)", (unsigned long long)id, desc.format);
    return NULL;
  }
  VkExternalMemoryImageCreateInfo ext = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
  ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
  VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ii.pNext = &ext;
  ii.imageType = VK_IMAGE_TYPE_2D;
  ii.format = fp.format;
  ii.extent = (VkExtent3D){desc.width, desc.height, 1};
  ii.mipLevels = 1;
  ii.arrayLayers = 1;
  ii.samples = VK_SAMPLE_COUNT_1_BIT;
  ii.tiling = VK_IMAGE_TILING_OPTIMAL;
  ii.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  ii.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  const bool drawn = can_be_drawn(&ii);
  if (drawn) ii.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
  VkImage image;
  if (vkCreateImage(g.device, &ii, NULL, &image) != VK_SUCCESS) {
    LOGW("buffer %llx: no image", (unsigned long long)id);
    return NULL;
  }
  VkImportAndroidHardwareBufferInfoANDROID imp = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID};
  imp.buffer = buffer;
  VkMemoryDedicatedAllocateInfo dedicated = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
  dedicated.pNext = &imp;
  dedicated.image = image;
  VkMemoryAllocateInfo mi = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  mi.pNext = &dedicated;
  mi.allocationSize = props.allocationSize;
  mi.memoryTypeIndex = memory_type(props.memoryTypeBits, 0);
  VkDeviceMemory memory;
  if (vkAllocateMemory(g.device, &mi, NULL, &memory) != VK_SUCCESS) {
    vkDestroyImage(g.device, image, NULL);
    LOGW("buffer %llx: cannot import its memory", (unsigned long long)id);
    return NULL;
  }
  vkBindImageMemory(g.device, image, memory, 0);
  const bool rgba = fp.format == VK_FORMAT_R8G8B8A8_UNORM || fp.format == VK_FORMAT_R8G8B8A8_SRGB;
  const VkImageView view = drawn ? xdraw_view(&g.draw, image) : VK_NULL_HANDLE;
  pthread_mutex_lock(&g_frame_lock);
  *slot = (struct Imported){id, image, memory, view, desc.width, desc.height, rgba, ++g.use_clock};
  pthread_mutex_unlock(&g_frame_lock);
  LOGI("imported buffer %llx: %ux%u, Vulkan format %d, to be %s", (unsigned long long)id, desc.width, desc.height,
       (int)fp.format, view ? "drawn" : "copied");
  return slot;
}

// The guest picture's alpha, as the guest drew it, at a grid of points every few seconds: whether
// the empty part of visionOS's picture is transparent decides whether the room can show behind it.
// The screen itself is drawn without blending, so nothing of this is seen.
static bool make_alpha_buffer(void) {
  VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bi.size = 2 * kAlphaColumns * kAlphaRows * 4;  // of the guest's picture, then of the panel's
  bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  VK_OK(vkCreateBuffer(g.device, &bi, NULL, &g.alpha));
  VkMemoryRequirements mr;
  vkGetBufferMemoryRequirements(g.device, g.alpha, &mr);
  VkMemoryAllocateInfo mi = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  mi.allocationSize = mr.size;
  mi.memoryTypeIndex =
      memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  VK_OK(vkAllocateMemory(g.device, &mi, NULL, &g.alpha_memory));
  VK_OK(vkBindBufferMemory(g.device, g.alpha, g.alpha_memory, 0));
  VK_OK(vkMapMemory(g.device, g.alpha_memory, 0, VK_WHOLE_SIZE, 0, (void**)&g.alpha_pixels));
  return true;
}

// Whether a picture can be sampled now, which it then is: sample_alpha has to follow.
static bool alpha_now(bool rgba) {
  if (!g.alpha_pixels || g.alpha_busy || !rgba) return false;
  g.alpha_ns = mono_ns();
  return g.alpha_busy = true;
}
// The same every five seconds.
static bool alpha_due(bool rgba) { return (!g.alpha_ns || mono_ns() - g.alpha_ns >= 5000000000LL) && alpha_now(rgba); }
static void direct_looked(bool direct);  // xr_direct.h
static void marker_at(const char* what);  // xr_marker.h

// Into a copy's commands, the image in TRANSFER_SRC_OPTIMAL: the guest's, or the panel's after the copy.
static void sample_points(VkCommandBuffer cb, VkImage image, uint32_t width, uint32_t height, bool panel) {
  VkBufferImageCopy at[kAlphaColumns * kAlphaRows];
  for (uint32_t i = 0; i < kAlphaColumns * kAlphaRows; ++i) {
    at[i] = (VkBufferImageCopy){0};
    at[i].bufferOffset = (i + (panel ? kAlphaColumns * kAlphaRows : 0)) * 4;
    at[i].imageSubresource = (VkImageSubresourceLayers){VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    at[i].imageOffset = (VkOffset3D){(int32_t)((2 * (i % kAlphaColumns) + 1) * width / (2 * kAlphaColumns)),
                                     (int32_t)((2 * (i / kAlphaColumns) + 1) * height / (2 * kAlphaRows)), 0};
    at[i].imageExtent = (VkExtent3D){1, 1, 1};
  }
  vkCmdCopyImageToBuffer(cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g.alpha, kAlphaColumns * kAlphaRows, at);
  VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
}

static void sample_alpha(VkCommandBuffer cb, VkImage image, uint32_t width, uint32_t height) {
  sample_points(cb, image, width, height, false);
}

// Whether the panel's image has the guest's bytes: nothing else tells, for a shot of the panel is taken before the
// copy, and Android does not capture what the runtime shows. Once it was right with a picture of more than one
// colour, it is not looked at any more in this session.
static void report_panel(void) {
  const int points = kAlphaColumns * kAlphaRows;
  const uint8_t *guest = g.alpha_pixels, *panel = guest + 4 * points;
  int differ = 0, most = 0, varied = 0;
  for (int i = 0; i < points; ++i) {
    differ += memcmp(guest + 4 * i, panel + 4 * i, 4) != 0;
    varied += memcmp(guest + 4 * i, guest, 4) != 0;
    for (int k = 0; k < 4; ++k) {
      const int by = abs(guest[4 * i + k] - panel[4 * i + k]);
      if (by > most) most = by;
    }
  }
  if (differ && differ != g.panel_wrong)
    LOGW("the panel's image is not the guest's picture: %d of %d points differ, by up to %d of 255", differ, points, most);
  g.panel_wrong = differ;
  if (differ || !varied) return;
  g.panel_right = true;
  LOGI("the panel's image has the guest's bytes at all %d points looked at, %d of them unlike the first", points, varied);
}

// The sample has arrived: logged where it differs from the last one logged. A letter a point,
// '.' for 0, '#' for 255, else the first hexadecimal digit.
static void report_alpha(void) {
  g.alpha_busy = false;
  char map[sizeof g.alpha_map];
  int clear = 0, opaque = 0, least = 255, most = 0;
  char* p = map;
  for (int y = 0; y < kAlphaRows; ++y) {
    for (int x = 0; x < kAlphaColumns; ++x) {
      const int a = g.alpha_pixels[4 * (y * kAlphaColumns + x) + 3];
      clear += a == 0, opaque += a == 255;
      if (a < least) least = a;
      if (a > most) most = a;
      *p++ = a == 0 ? '.' : a == 255 ? '#' : "0123456789abcdef"[a >> 4];
    }
    *p++ = y + 1 < kAlphaRows ? '\n' : 0;
  }
  if (!strcmp(map, g.alpha_map)) return;
  memcpy(g.alpha_map, map, sizeof map);
  const uint8_t* c = g.alpha_pixels;  // the top left point: nothing is there on the Home View
  LOGI("guest alpha: %d..%d, %d of %d points are 0, %d are 255; top left rgba %d %d %d %d\n%s", least, most, clear,
       kAlphaColumns * kAlphaRows, opaque, c[0], c[1], c[2], c[3], map);
}

// A copy whose GPU work is done gives its frame back to the host.
static void reap_copies(bool wait) {
  for (int i = 0; i < kCopies; ++i) {
    struct Copy* c = &g.copies[i];
    if (!c->busy) continue;
    if (wait) vkWaitForFences(g.device, 1, &c->done, VK_TRUE, 100000000ULL);
    if (vkGetFenceStatus(g.device, c->done) != VK_SUCCESS) continue;
    const uint64_t took = (uint64_t)(mono_ns() - c->submitted_ns);
    if (!c->direct) g_pace.copy_ns_total += took;
    if (!c->direct && took > g_pace.copy_ns_max) g_pace.copy_ns_max = took;
    if (c->samples_alpha) {
      report_alpha(), direct_looked(c->direct);
    }
    if (c->samples_panel) report_panel();
    c->samples_alpha = c->samples_panel = c->direct = false;
    vkResetFences(g.device, 1, &c->done);
    give_back(&c->frame, -1);
    c->busy = false;
  }
}

// Before images a copy may still use go (a new host's buffers, a resized panel's swapchain):
// every copy in flight is waited for to the end, not for a time, so that nothing is destroyed
// under the GPU. A lost device signals nothing more: its frames go back all the same.
static void finish_copies(void) {
  for (int i = 0; i < kCopies; ++i) {
    struct Copy* c = &g.copies[i];
    if (!c->busy) continue;
    const VkResult r = vkWaitForFences(g.device, 1, &c->done, VK_TRUE, UINT64_MAX);
    if (r != VK_SUCCESS) LOGW("copy %d not finished: %d", i, (int)r);
  }
  reap_copies(false);
  for (int i = 0; i < kCopies; ++i) {
    struct Copy* c = &g.copies[i];
    if (!c->busy) continue;
    vkResetFences(g.device, 1, &c->done);
    give_back(&c->frame, -1);
    c->busy = false;
  }
}

// A frame not copied goes back with its acquire fence: the host may only reuse the buffer once
// its own drawing is done.
static void drop_frame(struct Frame* f) {
  const int fence = f->fence;
  f->fence = -1;
  give_back(f, fence);
}

static int panel_acquire(void* context, uint32_t* index) {
  XrSwapchainImageAcquireInfo acq = {XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
  const XrResult r = xrAcquireSwapchainImage(*(XrSwapchain*)context, &acq, index);
  if (XR_FAILED(r)) LOGW("panel image not acquired: %d", (int)r);
  return XR_FAILED(r) ? -1 : 0;
}

static int64_t g_image_until;  // panel_wait's
static int panel_wait(void* context) {
  XrSwapchainImageWaitInfo wi = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
  const int64_t left = g_image_until - mono_ns();
  wi.timeout = left > 0 ? left : 0;
  const XrResult r = xrWaitSwapchainImage(*(XrSwapchain*)context, &wi);
  if (r == XR_TIMEOUT_EXPIRED) return 0;
  if (XR_FAILED(r)) LOGW("panel image wait failed: %d", (int)r);
  return XR_FAILED(r) ? -1 : 1;
}

static bool full_takes(const struct Frame* f);
static void full_shows(const struct FrameView* view);

// A frame's fence: waited for by the GPU, in what is submitted next with `semaphore`, where it can be imported (then
// *fence is kFenceTaken), else here. False: not done in time, and *fence stays.
enum { kFenceTaken = -2 };
static bool wait_on_gpu(VkSemaphore semaphore, int* fence) {
  if (*fence < 0) return true;
  if (g.import_semaphore) {
    VkImportSemaphoreFdInfoKHR si = {VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR};
    si.semaphore = semaphore;
    si.flags = VK_SEMAPHORE_IMPORT_TEMPORARY_BIT;
    si.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
    si.fd = *fence;
    if (g.import_semaphore(g.device, &si) == VK_SUCCESS) {
      *fence = kFenceTaken;  // the driver's now
      return true;
    }
  }
  // On the CPU: nothing of ours may start before gpu-host has finished drawing.
  if (xsync_fence_wait(*fence, 100) != 1) {
    ++g_pace.fence_drops;
    return false;
  }
  close(*fence);
  *fence = -1;
  return true;
}

// The panel's image goes to the compositor with frame `f`'s picture in it, and from now on is what it shows: so the
// place it was drawn from goes with it, here and nowhere else.
static bool release_panel(const struct Frame* f) {
  XrSwapchainImageReleaseInfo rel = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
  const XrResult released = xrReleaseSwapchainImage(g.panel.handle, &rel);
  xsync_released(&g.panel.next);
  if (XR_FAILED(released)) {
    LOGW("panel image not released: %d", (int)released);
    return false;
  }
  g.panel.released = true;
  g.panel_arrived_ns = f->arrived_ns;
  full_shows(&f->view);
  return true;
}

#include "xr_direct.h"
#include "xr_marker.h"

static void direct_report(void) {
  if (g_direct.set)
    LOGI("pictures drawn into the panel's images: %llu, copied: %llu; %d offers, %d looks found no image free",
         (unsigned long long)g_pace.direct, (unsigned long long)g_pace.copies, g_direct.offers, g_direct.waits);
  g_direct.offers = g_direct.waits = 0;
  late_report();
}

// The panel's image as a target for g.draw (null: it cannot be one).
static VkFramebuffer panel_target(uint32_t index) {
  struct Target* t = &g.panel.targets[index];
  if (!t->view) t->view = xdraw_view(&g.draw, g.panel.images[index].image);
  if (t->view && !t->frame) t->frame = xdraw_target(&g.draw, t->view, g.panel.width, g.panel.height);
  return t->frame;
}

// Copies a guest frame into the panel's next swapchain image.
static void copy_frame(struct Frame f) {
  if (f.under >= 0) direct_under(f.under);
  if (!full_takes(&f)) {
    drop_frame(&f);
    return;
  }
  if (f.generation != g.panel_generation) {
    // A new host: its buffers are new ones, so the old ones' images go.
    finish_copies();
    for (int i = 0; i < kImported; ++i) forget_imported(&g.imported[i]);
    // The last host may still be drawing into an image it was offered: this one gets others.
    if (g_direct.set) drop_panel();
    g.panel_generation = f.generation;
  }
  if (g.panel.handle && (g.panel.width != f.width || g.panel.height != f.height)) {
    finish_copies();
    drop_panel();
  }
  if (!g.panel.handle && !make_panel(&f)) {
    drop_frame(&f);
    return;
  }
  struct Imported* im = import(f.buffer);
  if (!im) {
    drop_frame(&f);
    return;
  }
  struct Copy* c = &g.copies[g.next_copy];
  if (c->busy) {
    const int64_t since = mono_ns();
    reap_copies(true);
    split(kXsplitSlot, since);
  }
  if (c->busy) {  // the GPU is that far behind: drop this frame
    drop_frame(&f);
    return;
  }

  // The image to copy into, which can_show has waited for as a rule: not where the swapchain is new. One the
  // compositor still reads stays acquired, and is waited for again with the next frame; this one is dropped.
  uint32_t index;
  const int64_t image_since = mono_ns();
  g_image_until = image_since + 100000000;
  const int image = xsync_next_image(&g.panel.next, panel_acquire, panel_wait, &g.panel.handle, &index);
  split(kXsplitImage, image_since);
  if (image <= 0) {
    if (image == 0) ++g_pace.image_waits;
    drop_frame(&f);
    return;
  }

  // The copy waits for the host's drawing of the frame, and for what it drew into the image before. A frame whose
  // drawing is not done in time is dropped, and the image stays ready for the next.
  if (!wait_on_gpu(c->under, &g_direct.under) || !wait_on_gpu(c->acquire, &f.fence)) {
    drop_frame(&f);
    return;
  }
  VkSemaphore waits[2];
  uint32_t waited = 0;
  if (f.fence == kFenceTaken) waits[waited++] = c->acquire;
  if (g_direct.under == kFenceTaken) waits[waited++] = c->under;
  f.fence = g_direct.under = -1;
  g.next_copy = (g.next_copy + 1) % kCopies;

  VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkResetCommandBuffer(c->commands, 0);
  vkBeginCommandBuffer(c->commands, &cbi);
  VkImage dst = g.panel.images[index].image;
  const VkExtent2D area = {im->width < g.panel.width ? im->width : g.panel.width,
                           im->height < g.panel.height ? im->height : g.panel.height};
  // Drawn as a rule: the driver may need much memory of its own to copy between the buffer's format and the panel's.
  const VkFramebuffer target = im->view ? panel_target(index) : VK_NULL_HANDLE;
  const VkImageLayout source = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, home = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  const VkImageLayout read = target ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : source;
  const VkImageLayout written = target ? home : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  const VkAccessFlags reads = target ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_TRANSFER_READ_BIT;
  const VkAccessFlags writes = target ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT : VK_ACCESS_TRANSFER_WRITE_BIT;
  const VkPipelineStageFlags reading = target ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT;
  const VkPipelineStageFlags writing =
      target ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT;
  // The guest's image, from the host's queue (foreign) to ours, its contents kept. Both changes of layout come after
  // what the submission waits for.
  barrier(c->commands, im->image, VK_IMAGE_LAYOUT_GENERAL, read, g.foreign, g.family, 0, reads, reading, reading);
  barrier(c->commands, dst, VK_IMAGE_LAYOUT_UNDEFINED, written, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, 0,
          writes, writing, writing);
  if (target) {
    xdraw_picture(&g.draw, c->commands, (int)(c - g.copies), im->view, target, area);
  } else {
    VkImageCopy region = {0};
    region.srcSubresource = (VkImageSubresourceLayers){VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.dstSubresource = region.srcSubresource;
    region.extent = (VkExtent3D){area.width, area.height, 1};
    vkCmdCopyImage(c->commands, im->image, read, dst, written, 1, &region);
  }
  const bool samples_alpha = sample_due(im->rgba, kLookWantsCopy);
  if (samples_alpha && read != source)
    barrier(c->commands, im->image, read, source, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, 0,
            VK_ACCESS_TRANSFER_READ_BIT, reading, VK_PIPELINE_STAGE_TRANSFER_BIT);
  if (samples_alpha) sample_alpha(c->commands, im->image, im->width, im->height);
  // OpenXR takes a released colour image in COLOR_ATTACHMENT_OPTIMAL; the guest's goes back.
  const bool samples_panel = samples_alpha && !g.panel_right && g.panel.readable && im->width == g.panel.width &&
                             im->height == g.panel.height;
  if (samples_panel) {
    barrier(c->commands, dst, written, source, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, writes,
            VK_ACCESS_TRANSFER_READ_BIT, writing, VK_PIPELINE_STAGE_TRANSFER_BIT);
    sample_points(c->commands, dst, g.panel.width, g.panel.height, true);
    barrier(c->commands, dst, source, home, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, 0, 0,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
  } else if (written != home)
    barrier(c->commands, dst, written, home, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, writes, 0, writing,
            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
  barrier(c->commands, im->image, samples_alpha ? source : read, VK_IMAGE_LAYOUT_GENERAL, g.family, g.foreign, 0, 0,
          samples_alpha ? VK_PIPELINE_STAGE_TRANSFER_BIT : reading, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
  vkEndCommandBuffer(c->commands);
  const VkPipelineStageFlags stage[2] = {reading | writing, reading | writing};
  VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submit.waitSemaphoreCount = waited;
  submit.pWaitSemaphores = waits;
  submit.pWaitDstStageMask = stage;
  submit.signalSemaphoreCount = g.semaphore_file ? 1 : 0;
  submit.pSignalSemaphores = &c->finished;
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &c->commands;
  c->submitted_ns = mono_ns();
  VkResult r = vkQueueSubmit(g.queue, 1, &submit, c->done);
  if (r != VK_SUCCESS) {  // the image stays held, with no picture in it: the one on show stays
    LOGW("copy not submitted: %d", (int)r);
    if (samples_alpha) g.alpha_busy = false;
    give_back(&f, -1);
    return;
  }
  c->frame = f;
  c->busy = true;
  c->samples_alpha = samples_alpha;
  c->samples_panel = samples_panel;
  ++g_pace.copies;
  const int finished = fence_of(c->finished);
  if (release_panel(&f)) late_released(finished, false);
  else if (finished >= 0) close(finished);
}

// Whether the picture that waits can be shown now: there is a slot for its work, and for a copy an image to go into, by
// `until` at the latest. Until then the one on show stays, and the picture waits, or a newer one in its place: an XR
// frame held up for an image comes too late itself, and the wearer sees the head's old place and a stutter for it.
// anew: also one that needs a new swapchain, however long that takes.
static bool can_show(int64_t until, bool anew) {
  pthread_mutex_lock(&g_frame_lock);
  const struct Frame f = g_pending;
  pthread_mutex_unlock(&g_frame_lock);
  if (!frame_there(&f)) return false;
  if (!g.panel.handle || f.generation != g.panel_generation || f.width != g.panel.width || f.height != g.panel.height) return anew;
  const struct Copy* c = &g.copies[g.next_copy];
  if (c->busy) {
    const int64_t since = mono_ns(), left = until - since;
    if (left > 0) {
      vkWaitForFences(g.device, 1, &c->done, VK_TRUE, (uint64_t)left);
      split(kXsplitSlot, since);
    }
    reap_copies(false);
    if (c->busy) return false;
  }
  if (f.direct) return true;
  uint32_t index;
  g_image_until = until;
  const int64_t since = mono_ns();
  const int image = xsync_next_image(&g.panel.next, panel_acquire, panel_wait, &g.panel.handle, &index);
  split(kXsplitImage, since);
  return image != 0;
}

static int64_t g_take_ns;  // what taking a picture took in this XR frame, waiting for its image not counted

// The newest picture to the compositor, whichever way it came; then the image for the one after it to the host.
// True: there was one, and it was taken.
static bool next_picture(int64_t until, bool anew) {
  struct Frame f;
  const bool can = can_show(until, anew);
  marker_at("can_show: the wait for a place for the picture, and for the panel's image if it is copied");
  const int64_t began = mono_ns(), waited = xsplit_waited(&g_split);
  const bool taken = can && take_frame(&f);
  if (taken) {
    if (f.direct) show_direct(&f);
    else copy_frame(f);
    g_take_ns = mono_ns() - began;
    xsplit_add(&g_split, kXsplitTake, g_take_ns - (xsplit_waited(&g_split) - waited));
  }
  marker_at(!taken ? "take_frame" : f.direct ? "show_direct: the batch, its fence and the release of the panel's image"
                                              : "copy_frame: the copy's batch, its fence and the release of the panel's image");
  offer_image();
  return taken;
}

// The XR frame's second look for a picture, after everything that visionOS hears of (the head, the hands) has been sent,
// and before the layers are put together: for a picture whose image was not free at the first, or that has come since. It
// waits for the image no longer than this frame can afford (xr_wait.h), and for a picture not at all.
static bool g_first_took;       // the first look had one
static int64_t g_layers_began;  // when the second look was over
static void first_picture(void) {
  g_take_ns = 0;
  g_first_took = next_picture(0, true);
}
static void second_picture(void) {
  if (!g_first_took) {
    const int64_t latest = xwait_latest(&g_wait);
    if (frame_waits() && !next_picture(latest, false)) ++g_pace.image_waits;
  }
  g_layers_began = mono_ns();
}

// Right before xrEndFrame.
static void frame_ends(void) {
  const int64_t now = mono_ns();
  if (g_layers_began) xwait_worked(&g_wait, now - g_layers_began + g_take_ns);
  g_layers_began = 0;
  marker_at("putting the layers together");
  late_look(now, false);
  marker_at("late_look");
}

// xrEndFrame, called at `since`, has returned: the XR frame is over.
static void split_ended(int64_t since) {
  const int64_t now = split(kXsplitEnd, since);
  marker_at("xrEndFrame");
  xmarker_ended(&g_marker.rule, now - since);
  xsplit_end(&g_split, now, g_pace.predicted_period);
}

static int64_t xr_to_mono(XrTime t) {
  if (!g.to_timespec) return 0;
  struct timespec ts;
  if (g.to_timespec(g.instance, t, &ts) != XR_SUCCESS) return 0;
  return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

// The XR frame that is shown at `time` is the first with the picture on show.
static void pace_shown(XrTime time) {
  if (!g.panel_arrived_ns) return;
  const int64_t at = xr_to_mono(time), gap = g.panel_arrived_ns - g_stays.arrived;
  if (at > g.panel_arrived_ns) g_pace.latency[g_pace.latencies++ % kPeriods] = at - g.panel_arrived_ns;
  if (g_stays.arrived && gap >= 0) g_pace.gaps[g_pace.gap_count++ % kPeriods] = gap;
  xstays_shown(&g_stays, g.panel_arrived_ns, time, g_pace.predicted_period);
  g.panel_arrived_ns = 0;
}

// Sends visionOS a state (flags -1: none).
static void send_natural_input(JNIEnv* env, int flags, const float* f) {
  static int last;
  if (flags < 0) return;
  g.heard = call_java_natural_input(env, flags, f);
  g.heard ? ++g.states : ++g.refused;
  const int pinches = kXvisRightPinch | kXvisLeftPinch;
  if ((flags ^ last) & pinches)
    LOGI("visionOS: pinch %s%s%s%s", flags & kXvisLeftPinch ? "left" : "", flags & kXvisRightPinch ? "right" : "",
         flags & pinches ? "" : "open", g.heard ? "" : " (not taken)");
  // Short or long, still or moved, by the bounds visionOS has for a tap (docs/vision/tracking.md): never where the
  // hand was or how far it went. Cut off: focus lost, a recentre, or the hand is out of sight.
  static struct { int64_t since; XrayV3 at; bool knuckle, moved; } pressed[2];
  for (int h = 0; h < 2; ++h) {
    const int bit = h ? kXvisRightPinch : kXvisLeftPinch;
    const float* p = f + (h ? 6 : 13);
    if (flags & bit) {
      if (!(last & bit)) pressed[h].knuckle = g.full.wand < 0 && g.knuckle_seen[h];
      const XrayV3 at = pressed[h].knuckle ? g.knuckle[h] : xray_v3(p[0], p[1], p[2]);
      if (!(last & bit)) pressed[h].since = mono_ns(), pressed[h].at = at, pressed[h].moved = false;
      if (xray_length(xray_sub(at, pressed[h].at)) >= XVIS_STILL) pressed[h].moved = true;
    } else if (last & bit) {
      const bool cut = flags & kXvisEnded || !(flags & (h ? kXvisRight : kXvisLeft)) || (g.full.wand < 0 && g.pinch[h].called_off);
      const double held = (mono_ns() - pressed[h].since) / 1e9;
      LOGI("visionOS: pinch %s after %.2f s: %s, %s (%s hand)", cut ? "cut off" : "ended", held,
           held < XVIS_SHORT ? "short" : "long", pressed[h].moved ? "moved" : "still", h ? "right" : "left");
      const struct XrayPinch* tips = &g.pinch[h];
      if (g.full.wand < 0 && g.strength_says)
        LOGI("visionOS: the runtime's own pinches meanwhile: %d, closed for %.2f s%s", tips->times, tips->seconds,
             tips->called_off ? ": a hand at rest" : tips->spent ? ": it said that the fingers opened" : "");
      else if (g.full.wand < 0)
        LOGI("visionOS: the runtime has not said yet how far the fingers are closed");
    }
  }
  last = flags;
}

// Ends whatever visionOS was told (a recentre, focus lost, leaving).
static void end_touch(JNIEnv* env) {
  float f[kXvisFloats];
  send_natural_input(env, xvis_end(&g.input, f), f);
  xbtn_cancel(&g.buttons);
  xmenu_cancel(&g.menu);
}

// The Home button of the host's own.
static void press_home(JNIEnv* env, const char* by) {
  LOGI("Home, by %s", by);
  if (!xrecentre_home(&g.full.recentre, mono_ns() / 1e9)) LOGI("not now: it is held for a recentre");
  else call_java_home(env);
}

static XrayV3 xv(XrVector3f v) { return xray_v3(v.x, v.y, v.z); }
static XrayQuat xq(XrQuaternionf q) { return (XrayQuat){q.x, q.y, q.z, q.w}; }

static bool located(const XrSpaceLocation* loc) {
  const XrSpaceLocationFlags need = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
  return (loc->locationFlags & need) == need;
}

// The eyes' ray (LOCAL) where the runtime gives one: permission granted, the eyes tracked.
static bool eyes_ray(XrTime time, XrayV3* origin, XrayV3* dir) {
  if (g.gaze) {
    XrActionStateGetInfo gi = {XR_TYPE_ACTION_STATE_GET_INFO};
    gi.action = g.gaze;
    XrActionStatePose st = {XR_TYPE_ACTION_STATE_POSE};
    XrSpaceLocation loc = {XR_TYPE_SPACE_LOCATION};
    if (xrGetActionStatePose(g.session, &gi, &st) == XR_SUCCESS && st.isActive &&
        XR_SUCCEEDED(xrLocateSpace(g.gaze_space, g.local, time, &loc)) && located(&loc)) {
      *origin = xv(loc.pose.position);
      *dir = xray_rotate(xq(loc.pose.orientation), xray_v3(0, 0, -1));
      return true;
    }
  }
  return false;
}

// Whether someone wears the headset: `eye`, the eyes are seen now.
static int who_wears(JNIEnv* env, double now, bool eye) {
  const int who = xray_wearer(&g.wearer, now, eye, xvis_pinching(&g.input));
  if (who != g.who) {
    LOGI("input: %s", who == kXrayWorn ? "someone wears the headset" : who == kXrayNoEyes
         ? "no eyes before the headset: no gaze and no pinch counts" : "nobody wears the headset: none");
    if (who != kXrayWorn) end_touch(env);
    g.who = who;
  }
  return who;
}

// A hand's pinch, from its tracked fingertips and the hand interaction profile's pinch strength (below 0: not
// known), or without hand tracking from the strength alone; and where the pinch is, for a drag. Returns +1 when it
// closes, -1 when it opens, 0 otherwise; false in *tracked where the hand is not a tracked hand.
static int track_pinch(int h, XrTime time, float strength, XrSpaceLocation* aim, XrayV3* at, bool* tracked) {
  *tracked = false;
  if (g.trackers[h]) {
    XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT];
    XrHandJointLocationsEXT locations = {XR_TYPE_HAND_JOINT_LOCATIONS_EXT};
    locations.jointCount = XR_HAND_JOINT_COUNT_EXT;
    locations.jointLocations = joints;
    XrHandJointsLocateInfoEXT li = {XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT};
    li.baseSpace = g.local;
    li.time = time;
    if (XR_SUCCEEDED(g.locate_joints(g.trackers[h], &li, &locations)) && locations.isActive) {
      const XrHandJointLocationEXT* thumb = &joints[XR_HAND_JOINT_THUMB_TIP_EXT];
      const XrHandJointLocationEXT* index = &joints[XR_HAND_JOINT_INDEX_TIP_EXT];
      if ((thumb->locationFlags & index->locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) {
        const XrayV3 t = xv(thumb->pose.position), i = xv(index->pose.position);
        *at = xray_scale(xray_add(t, i), 0.5f);
        *tracked = true;
        // visionOS measures a hand's way here, where closing the fingers moves next to nothing.
        const XrHandJointLocationEXT* knuckle = &joints[XR_HAND_JOINT_INDEX_PROXIMAL_EXT];
        g.knuckle_seen[h] = knuckle->locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT;
        if (g.knuckle_seen[h]) g.knuckle[h] = xv(knuckle->pose.position);
        return xray_pinch_tips(&g.pinch[h], &g.strength_says, time / 1e9, xray_length(xray_sub(t, i)),
                               g.hand_profile[h] ? strength : -1);
      }
    }
  }
  if (g.hand_profile[h] && located(aim)) {
    *at = xv(aim->pose.position);
    *tracked = true;
    return xray_pinch_value(&g.pinch[h].down, strength);
  }
  // Lost for a moment, visionOS still holds the pinch (xvis_hands), and fingers half open go on with it.
  if (g.input.pinching[h]) return 0;
  if (g.pinch[h].down) {  // the hand was lost while pinching
    g.pinch[h].down = false;
    return -1;
  }
  return 0;
}

static void input_report(int64_t now) {
  if (!g.input_since_ns) g.input_since_ns = now;
  if (now - g.input_since_ns < 5000000000LL) return;
  const uint64_t frames = g.eye_frames + g.head_frames;
  if (frames)
    LOGI("input: gaze from the eyes %.0f%% of frames, from the head %.0f%%; %llu pinches", 100.0 * g.eye_frames / frames,
         100.0 * g.head_frames / frames, (unsigned long long)g.pinches);
  if (g.states || g.refused)
    LOGI("visionOS: %llu states sent, %llu not taken", (unsigned long long)g.states, (unsigned long long)g.refused);
  g.states = g.refused = 0;
  g.eye_frames = g.head_frames = g.pinches = 0;
  g.input_since_ns = now;
}

// The runtime's input for this frame, and the controller's menu button. False where there is none
// for the picture.
static bool sync_input(JNIEnv* env) {
  if (!g.focused) {
    end_touch(env);
    return false;
  }
  XrActiveActionSet active = {g.actions, XR_NULL_PATH};
  XrActionsSyncInfo sync = {XR_TYPE_ACTIONS_SYNC_INFO};
  sync.countActiveActionSets = 1;
  sync.activeActionSets = &active;
  if (XR_FAILED(xrSyncActions(g.session, &sync))) return false;

  XrActionStateGetInfo gi = {XR_TYPE_ACTION_STATE_GET_INFO};
  gi.action = g.exit;
  XrActionStateBoolean ex = {XR_TYPE_ACTION_STATE_BOOLEAN};
  const bool menu = xrGetActionStateBoolean(g.session, &gi, &ex) == XR_SUCCESS && ex.isActive;
  if (!menu) xmenu_cancel(&g.menu);  // a controller that goes away presses nothing
  if (xmenu_step(&g.menu, menu && ex.currentState)) press_home(env, "the menu button");
  return true;
}

#include "xr_record.h"
#include "xr_motion.h"
#include "xr_full.h"

static void gaze_check_again(void) {
  if (!g.gaze_check.on) return;
  g.gaze_check.on = false;
  atomic_store(&g.gaze_check_asked, true);
  LOGI("gaze check: interrupted, from the beginning again");
}

// visionOS's pace by the session's focus (xr_slow.h): gpu-host is told, and the log has one line for each change.
static void slow_look(void) {
  const struct XslowLook look = {
      .running = g.session_running,
      .visible = g.state == XR_SESSION_STATE_VISIBLE || g.state == XR_SESSION_STATE_FOCUSED,
      .focused = g.focused,
      .state = (int)g.state,
      .front = atomic_load(&g_front),
  };
  const struct XslowStep step = xslow_step(&g_slow, &look, mono_ns());
  if (step.tell == kXslowTell) g_slow_paced = g_slow_tell && g_slow_tell((uint32_t)step.period_ms, XSLOW_FOR_MS);
  if (step.tell == kXslowEnd) {
    g_slow_paced = false;
    if (g_slow_tell) g_slow_tell(0, 0);
  }
  static const char* const why[] = {
      [kXpaceFull] = "",
      [kXpaceFront] = "the front has changed",
      [kXpaceOurs] = "a page of ours has come or gone",
      [kXpaceBetween] = "the front has not changed for a while",
      [kXpaceUnseen] = "the session is not shown",
      [kXpaceStopped] = "the session has stopped",
  };
  if (step.change == kXslowLost)
    LOGI("visionOS is paced slowly, a picture in %d ms: the session has lost the focus%s", step.period_ms,
         g_slow_paced ? "" : " (gpu-host did not take the word)");
  else if (step.change == kXslowPace)
    LOGI("visionOS is paced at a picture in %d ms: %s, %.2f s without the focus", step.period_ms, why[step.pace],
         step.without);
  else if (step.change == kXslowBack)
    LOGI("visionOS has its full pace again: the focus is back, %.2f s without it", step.without);
  else if (step.change == kXslowOver)
    LOGI("visionOS has its full pace again: the session has stopped, %.2f s without the focus", step.without);
}

// The loop ends while visionOS is slow: nobody says the word again, so it is said once for the time that is left.
static void slow_leave(void) {
  const uint32_t left = xslow_leave(&g_slow, mono_ns());
  g_slow_paced = false;
  if (!left) return;
  if (g_slow_tell) g_slow_tell(XSLOW_PERIOD_MS, left);
  LOGI("visionOS stays slow for %.1f s more: the session was left without the focus", left / 1e3);
}

static void handle_events(JNIEnv* env, bool* exit) {
  XrEventDataBuffer e = {XR_TYPE_EVENT_DATA_BUFFER};
  XrResult polled;
  while ((polled = xrPollEvent(g.instance, &e)) == XR_SUCCESS) {
    switch (e.type) {
      case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED: {
        const XrEventDataSessionStateChanged* s = (const XrEventDataSessionStateChanged*)&e;
        g.state = s->state;
        LOGI("session state %d", (int)s->state);
        if (s->state == XR_SESSION_STATE_READY) {
          XrSessionBeginInfo bi = {XR_TYPE_SESSION_BEGIN_INFO};
          bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
          g.session_running = XR_SUCCEEDED(xrBeginSession(g.session, &bi));
          if (g.session_running) xperf_ask(&g.perf, g.instance, g.session);
          xscene_anew(&g.full.scene, mono_ns() / 1e9);
        } else if (s->state == XR_SESSION_STATE_STOPPING) {
          xrEndSession(g.session);
          g.session_running = false;
          full_let_go(env);  // no frame comes that would
          record_end(env);
          record_.worn_known = false;
          g.wearer = (struct XrayWearer){0}, g.who = kXrayWorn;
        } else if (s->state == XR_SESSION_STATE_EXITING || s->state == XR_SESSION_STATE_LOSS_PENDING) {
          *exit = true;
        }
        g.focused = s->state == XR_SESSION_STATE_FOCUSED;
        slow_look();  // at each state, not at the last of several: a session can lose the focus and stop in one look
        if (!g.focused) display_shown(env, false);
        if (!g.focused) end_touch(env);
        break;
      }
      case XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING: {
        const XrEventDataReferenceSpaceChangePending* r = (const XrEventDataReferenceSpaceChangePending*)&e;
        // A recentre: LOCAL's origin moves to the person.
        LOGI("reference space %d changes (recentre), pose valid %d", (int)r->referenceSpaceType,
             (int)r->poseValid);
        if (r->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_LOCAL) gaze_check_again();  // its points stood in the old one
        full_recentre(r);  // what stands in the room stays there
        break;
      }
      case XR_TYPE_EVENT_DATA_USER_PRESENCE_CHANGED_EXT:
        record_worn(((const XrEventDataUserPresenceChangedEXT*)&e)->isUserPresent);
        xray_wearer_told(&g.wearer, record_.worn);
        LOGI("the runtime says: %s", record_.worn ? "worn" : "not worn");
        if (!g.session_running) record_last(env, true);  // no frame would say it
        break;
      case XR_TYPE_EVENT_DATA_PERF_SETTINGS_EXT:
        xperf_event(&g.perf, g.instance, g.session, (const XrEventDataPerfSettingsEXT*)&e);
        break;
      case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING:
        *exit = true;
        break;
      case XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED: {
        for (int h = 0; h < kHands; ++h) {
          XrInteractionProfileState ps = {XR_TYPE_INTERACTION_PROFILE_STATE};
          if (xrGetCurrentInteractionProfile(g.session, g.hands[h], &ps) == XR_SUCCESS) {
            char name[XR_MAX_PATH_LENGTH] = "";
            uint32_t n = 0;
            if (ps.interactionProfile) xrPathToString(g.instance, ps.interactionProfile, sizeof name, &n, name);
            LOGI("%s hand: %s", h ? "right" : "left", name[0] ? name : "(none)");
            g.hand_profile[h] = strstr(name, "hand_interaction") != NULL;
          }
        }
        break;
      }
      default:
        break;
    }
    e = (XrEventDataBuffer){XR_TYPE_EVENT_DATA_BUFFER};
  }
  if (polled == XR_ERROR_INSTANCE_LOST) {  // also while no session runs, and so no frame would find it out
    LOGW("the runtime is lost (xrPollEvent: %d): the session ends", (int)polled);
    *exit = true;
  }
}

// What the next steps towards a picture for each eye need to know, once a session. The eyes are looked at
// again now and then: the headset may be another wearer's, or its lenses may have been moved.
static void report_views(JNIEnv* env, XrTime time) {
  if (g.views_logged && time - g.full.eyes_at < kEyesAgain) return;
  g.full.eyes_at = time;
  XrView views[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
  XrViewLocateInfo li = {XR_TYPE_VIEW_LOCATE_INFO};
  li.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
  li.displayTime = time;
  li.space = g.view;
  XrViewState vs = {XR_TYPE_VIEW_STATE};
  uint32_t n = 0;
  if (XR_FAILED(xrLocateViews(g.session, &li, &vs, 2, &n, views)) || n != 2 ||
      !(vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT))
    return;  // not tracked yet
  XrViewConfigurationView sizes[2] = {{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
  xrEnumerateViewConfigurationViews(g.instance, g.system, li.viewConfigurationType, 2, &n, sizes);
  full_report_eyes(env, views, &sizes[0]);
  if (g.views_logged) return;
  g.views_logged = true;
  // Without the field of view, as in full_eyes: with the eyes' places it is the wearer's own.
  for (int i = 0; i < 2; ++i) {
    LOGI("%s eye: recommended %ux%u, at most %ux%u, %u samples", i ? "right" : "left", sizes[i].recommendedImageRectWidth,
         sizes[i].recommendedImageRectHeight, sizes[i].maxImageRectWidth, sizes[i].maxImageRectHeight,
         sizes[i].recommendedSwapchainSampleCount);
  }
  XrEnvironmentBlendMode modes[8];
  n = 0;
  xrEnumerateEnvironmentBlendModes(g.instance, g.system, li.viewConfigurationType, 8, &n, modes);
  char offered[64] = "";
  for (uint32_t i = 0; i < n && i < 8; ++i)
    snprintf(offered + strlen(offered), sizeof offered - strlen(offered), " %d", (int)modes[i]);
  float rate = 0;
  PFN_xrGetDisplayRefreshRateFB get_rate = NULL;
  if (g.has_refresh_rate)
    xrGetInstanceProcAddr(g.instance, "xrGetDisplayRefreshRateFB", (PFN_xrVoidFunction*)&get_rate);
  if (get_rate) get_rate(g.session, &rate);
  LOGI("display: %.1f Hz (0: not told); blend modes (1 opaque, 2 additive, 3 alpha):%s", rate, offered);
}

// ---- the check of the eye tracking ----

static void gaze_check_report(JNIEnv* env) {
  const struct XgazeCheck* c = &g.gaze_check;
  char text[kGazeText], line[256];
  xgaze_text(c, text, sizeof text);
  for (const char* at = text; *at;) {
    const size_t n = strcspn(at, "\n");
    snprintf(line, sizeof line, "%.*s", (int)n, at);
    LOGI("gaze check: %s", line);
    at += n + (at[n] == '\n');
  }
  call_java_gaze_checked(env, text, c->done ? c->shift : -1, c->done ? c->places : -1, c->done ? c->noise : -1);
}

// While the check runs its points are all there is to see, and visionOS hears of the head alone. One that
// is interrupted (PICO's menu, a recentre) begins anew when it can.
// False where there is none: the frame is the usual one.
static bool gaze_check_frame(JNIEnv* env, const XrFrameState* fs) {
  struct XgazeCheck* c = &g.gaze_check;
  const XrTime time = fs->predictedDisplayTime;
  if (!c->on && !atomic_load(&g.gaze_check_asked)) return false;
  XrSpaceLocation loc = {XR_TYPE_SPACE_LOCATION};
  const bool seen = XR_SUCCEEDED(xrLocateSpace(g.view, g.local, time, &loc)) && located(&loc);
  if (!c->on) {
    if (!g.focused || !seen) return false;  // it begins once someone wears the headset
    atomic_store(&g.gaze_check_asked, false);
    end_touch(env);
    g.gaze_filter.primed = false;
    xgaze_begin(c, time / 1e9, (XroomPose){xroom_unit(xq(loc.pose.orientation)), xv(loc.pose.position)});
    LOGI("gaze check: %d points, %d times", (int)kGazePoints, (int)kGazeRounds);
  }
  int point = -1;
  if (!g.focused || !sync_input(env)) {
    gaze_check_again();
  } else {
    XrayV3 from = {0, 0, 0}, raw = {0, 0, -1};
    const bool eye = seen && eyes_ray(time, &from, &raw);
    const XrayV3 filtered = eye ? xray_one_euro(&g.gaze_filter, raw, time / 1e9) : raw;
    const XroomPose head = {xroom_unit(xq(loc.pose.orientation)), xv(loc.pose.position)};
    point = xgaze_step(c, time / 1e9, head, eye, from, raw, filtered);
    if (point < 0) gaze_check_report(env);
  }
  if (point < 0) {
    c->on = false;
    g.gaze_filter.primed = false;
    g.full.rays.count = 0;
    return false;
  }
  full_track_head(env, time);
  record_frame(env, fs, true);
  XrCompositionLayerQuad dot = {XR_TYPE_COMPOSITION_LAYER_QUAD};
  dot.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
  dot.space = g.local;
  dot.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
  dot.subImage.swapchain = g.cursor.handle;
  dot.subImage.imageRect = (XrRect2Di){{0, 0}, {CURSOR_PIXELS, CURSOR_PIXELS}};
  const XrayV3 at = xgaze_place(c, point);
  float yaw, up;
  xroom_look((XrayQuat)xroom_unit(xq(loc.pose.orientation)), &yaw, &up);
  dot.pose = full_posef((XroomPose){xroom_facing(yaw, 0), at});
  dot.size = (XrExtent2Df){CURSOR_SIZE, CURSOR_SIZE};
  const XrCompositionLayerBaseHeader* layers[1] = {(const XrCompositionLayerBaseHeader*)&dot};
  XrFrameEndInfo ei = {XR_TYPE_FRAME_END_INFO};
  ei.displayTime = time;
  ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
  ei.layerCount = fs->shouldRender && g.cursor.released ? 1 : 0;
  ei.layers = layers;
  const int64_t ending = mono_ns();
  const XrResult r = xrEndFrame(g.session, &ei);
  split_ended(ending);
  if (XR_FAILED(r)) LOGW("xrEndFrame: %d (gaze check)", (int)r);
  xroom_passed(&g.full.room, time);
  return true;
}

// The runtime can go without a word: its process died, or it lost the session. Then every call fails at once, and no event
// says so. The session ends when a call says it is lost, and also when nothing but failures has come for kLostNs.
enum { kLostPauseUs = 50000 };
static const int64_t kLostNs = 5000000000LL;
static struct {
  int64_t since;  // the first failure with no good frame after it (0: none)
  bool over;
} g_lost;

static void frame_failed(const char* what, XrResult r) {
  const int64_t now = mono_ns();
  const bool lost = r == XR_ERROR_SESSION_LOST || r == XR_ERROR_INSTANCE_LOST;
  if (!g_lost.since) {
    g_lost.since = now;
    LOGW("%s failed: %d", what, (int)r);
  }
  if (lost || now - g_lost.since >= kLostNs) {
    g_lost.over = true;
    LOGW("the runtime is lost (%s: %d): the session ends", what, (int)r);
    return;
  }
  usleep(kLostPauseUs);
}

static void render_frame(JNIEnv* env) {
  XrFrameWaitInfo wi = {XR_TYPE_FRAME_WAIT_INFO};
  XrFrameState fs = {XR_TYPE_FRAME_STATE};
  const XrResult waited = xrWaitFrame(g.session, &wi, &fs);
  if (XR_FAILED(waited)) {
    frame_failed("xrWaitFrame", waited);
    return;
  }
  const int64_t now = mono_ns();
  marker_at("xrWaitFrame");
  xsplit_begin(&g_split, now);
  if (g_pace.last_wait_ns) {
    const int64_t d = now - g_pace.last_wait_ns;
    g_pace.periods[g_pace.count++ % kPeriods] = d;
    if (fs.predictedDisplayPeriod && d > fs.predictedDisplayPeriod * 3 / 2) ++g_pace.late;
  }
  g_pace.last_wait_ns = now;
  xcol_tell(&g_colour, g.instance, g.session);
  xwait_begin(&g_wait, now, fs.predictedDisplayPeriod);
  g_pace.predicted_period = fs.predictedDisplayPeriod;
  ++g_pace.xr_frames;
  XrFrameBeginInfo bi = {XR_TYPE_FRAME_BEGIN_INFO};
  const int64_t beginning = mono_ns();
  const XrResult begun = xrBeginFrame(g.session, &bi);
  const int64_t viewing = split(kXsplitBegin, beginning);
  marker_at("xrBeginFrame");
  if (XR_FAILED(begun)) {
    frame_failed("xrBeginFrame", begun);
    return;
  }
  g_lost.since = 0;

  report_views(env, fs.predictedDisplayTime);
  split(kXsplitTrack, viewing);
  marker_at("report_views");
  reap_copies(false);
  reap_imports();
  marker_at("reap_copies: a look at the fences of the pictures' batches");
  marker_frame(now, fs.shouldRender && g.focused);
  if (fs.shouldRender) first_picture();
  if (gaze_check_frame(env, &fs)) {
    pace_report(now);
    return;
  }
  full_frame(env, &fs);
  pace_report(now);
}

static void teardown(void) {
  if (g_set_sink) g_set_sink(NULL);
  struct Frame f;
  if (take_frame(&f)) {
    if (f.under >= 0) direct_settle(f.under), close(f.under);
    if (f.direct && f.fence >= 0) direct_settle(f.fence), close(f.fence);
    // Waiting for our device below says nothing about gpu-host's last write.
    if (f.buffer) {
      struct pollfd producer = {.fd = f.fence, .events = POLLIN};
      if (f.fence >= 0 && poll(&producer, 1, 0) == 0)
        LOGI("leaving with an unfinished producer frame, returning its fence");
      drop_frame(&f);
    }
  }
  if (g_late.fence >= 0) close(g_late.fence);
  g_late = (struct Late){.fence = -1};
  g_stays = (struct Xstays){0};
  g_wait = (struct Xwait){0};
  if (g.device) {
    marker_drop();
    vkDeviceWaitIdle(g.device);
    reap_copies(true);
    for (int i = 0; i < kCopies; ++i) {
      if (g.copies[i].busy) give_back(&g.copies[i].frame, -1);
      if (g.copies[i].done) vkDestroyFence(g.device, g.copies[i].done, NULL);
      if (g.copies[i].acquire) vkDestroySemaphore(g.device, g.copies[i].acquire, NULL);
      if (g.copies[i].under) vkDestroySemaphore(g.device, g.copies[i].under, NULL);
      if (g.copies[i].finished) vkDestroySemaphore(g.device, g.copies[i].finished, NULL);
    }
    for (int i = 0; i < kImported; ++i) forget_imported(&g.imported[i]);
    xdraw_close(&g.draw);
    if (g.alpha) vkDestroyBuffer(g.device, g.alpha, NULL);
    if (g.alpha_memory) vkFreeMemory(g.device, g.alpha_memory, NULL);
  }
  g.alpha = VK_NULL_HANDLE;
  g.alpha_memory = VK_NULL_HANDLE;
  g.alpha_pixels = NULL;
  g.alpha_ns = 0;
  g.alpha_busy = g.views_logged = g.heard = false;
  g.alpha_map[0] = 0;
  g.panel_right = false;
  g.panel_wrong = 0;
  g.input = (struct XvisInput){0};
  full_teardown();
  drop_panel();
  g_direct.failed = g_direct.right = false;
  g_direct.wrong = g_direct.moved = 0;
  drop_swapchain(&g.cursor);
  drop_swapchain(&g.button_picture);
  free(g.button_pixels);
  g.button_pixels = NULL;
  g.menu = (struct XmenuState){0};
  g.gaze_check.on = false;
  atomic_store(&g.gaze_check_asked, false);
  for (int h = 0; h < kHands; ++h)
    if (g.trackers[h] && g.destroy_tracker) g.destroy_tracker(g.trackers[h]);
  memset(g.trackers, 0, sizeof g.trackers);
  if (g.gaze_space) xrDestroySpace(g.gaze_space);
  g.gaze_space = XR_NULL_HANDLE;
  g.gaze = XR_NULL_HANDLE;
  memset(g.pinch, 0, sizeof g.pinch);
  g.strength_says = false;
  memset(g.hand_profile, 0, sizeof g.hand_profile);
  g.wearer = (struct XrayWearer){0}, g.who = kXrayWorn;
  for (int h = 0; h < kHands; ++h)
    if (g.aim_space[h]) xrDestroySpace(g.aim_space[h]);
  if (g.actions) xrDestroyActionSet(g.actions);
  if (g.local) xrDestroySpace(g.local);
  if (g.view) xrDestroySpace(g.view);
  if (g.session) xrDestroySession(g.session);
  if (g.pool) vkDestroyCommandPool(g.device, g.pool, NULL);
  if (g.device) vkDestroyDevice(g.device, NULL);
  if (g.vk) vkDestroyInstance(g.vk, NULL);
  if (g.instance) xrDestroyInstance(g.instance);
  g.session = XR_NULL_HANDLE;
  g.instance = XR_NULL_HANDLE;
  g.device = VK_NULL_HANDLE;
  g.vk = VK_NULL_HANDLE;
  g.pool = VK_NULL_HANDLE;
  g.actions = XR_NULL_HANDLE;
  g.local = g.view = XR_NULL_HANDLE;
  memset(g.aim_space, 0, sizeof g.aim_space);
  memset(g.copies, 0, sizeof g.copies);
  memset(g.imported, 0, sizeof g.imported);
  memset(&g_pace, 0, sizeof g_pace);
}

static void* xr_main(void* arg) {
  (void)arg;
  JNIEnv* env = NULL;
  (*g.vm)->AttachCurrentThread(g.vm, &env, NULL);
  g.natural_input = (*env)->NewFloatArray(env, kXvisFloats);  // freed as the thread detaches
  g.head_floats = (*env)->NewFloatArray(env, 13);
  record_.buffer = (*env)->NewDirectByteBuffer(env, &record_.record, sizeof record_.record);
  pthread_setname_np(pthread_self(), "pision-xr");
  bool ok = create_instance(env) && create_vulkan() && create_session() && make_cursor();
  if (ok) {
    if (!g.button_pixels ||
        !make_picture(&g.button_picture, kXbtnCount * BUTTON_PIXELS_WIDE, BUTTON_LOOKS * BUTTON_PIXELS_TALL, g.button_pixels))
      LOGW("no buttons: the controller's menu button is still Home");
    if (!make_alpha_buffer()) LOGW("the picture's alpha will not be sampled");
    full_begin();
    struct IdroidDisplaySink sink = {sink_frame, NULL, sink_view, sink_image, sink_retire, sink_gone, sink_making};
    g_set_sink(&sink);
    LOGI("visionOS is in space");
  } else {
    LOGW("OpenXR did not start");
  }
  bool exit = !ok;
  while (!atomic_load(&g.stop) && !exit) {
    handle_events(env, &exit);
    slow_look();
    if (exit) break;
    if (!g.session_running) {
      usleep(50000);
      continue;
    }
    render_frame(env);
    exit = g_lost.over;
  }
  end_touch(env);
  slow_leave();
  full_end(env);
  teardown();
  LOGI("left space");
  g.natural_input = g.head_floats = NULL;
  record_.buffer = NULL;
  if (!atomic_load(&g.stop)) call_java_exit(env, !ok);
  (*g.vm)->DetachCurrentThread(g.vm);
  return NULL;
}

JNIEXPORT void JNICALL Java_dev_pision_app_XrHost_nativeStop(JNIEnv* env, jclass cls) {
  (void)cls;
  if (!g.running_thread) return;
  atomic_store(&g.stop, true);
  pthread_join(g.thread, NULL);
  g.running_thread = false;
  if (g.activity) (*env)->DeleteGlobalRef(env, g.activity);
  g.activity = NULL;
}

JNIEXPORT jboolean JNICALL Java_dev_pision_app_XrHost_nativeStart(JNIEnv* env, jclass cls, jobject activity,
                                                                     jboolean eye_permission, jobject buttons,
                                                                     jobject words, jboolean room) {
  // An activity that Android has not ended yet has its session still: that one ends here, for a session belongs to one
  // activity. It may have been stopped before the runtime could end it, so nothing of its state is this one's.
  if (g.running_thread) {
    LOGI("a session still runs: it ends before the next one starts");
    Java_dev_pision_app_XrHost_nativeStop(env, cls);
  }
  g.session_running = g.focused = false;
  g.state = XR_SESSION_STATE_UNKNOWN;
  g_lost = (__typeof__(g_lost)){0};
  g.eye_permission = eye_permission;
  memset(&g.full, 0, sizeof g.full);
  g.display_shown = false;
  g_slow = (struct Xslow){0}, g_slow_paced = false;
  atomic_store(&g.full.wants_room, room);
  if (!g_set_sink || !g_release) {
    // The display link's library, loaded beside this one (XrHost.load).
    void* panel = dlopen("libidroidpanel.so", RTLD_NOW | RTLD_NOLOAD);
    if (!panel) panel = dlopen("libidroidpanel.so", RTLD_NOW);
    if (panel) {
      g_set_sink = (IdroidDisplaySetSink)dlsym(panel, IDROID_DISPLAY_SET_SINK);
      g_release = (IdroidDisplayRelease)dlsym(panel, IDROID_DISPLAY_RELEASE);
      g_images = (IdroidDisplayImages)dlsym(panel, IDROID_DISPLAY_IMAGES);
      g_offer_image = (IdroidDisplayOffer)dlsym(panel, IDROID_DISPLAY_OFFER);
      g_slow_tell = (IdroidDisplaySlow)dlsym(panel, IDROID_DISPLAY_SLOW);
    }
    if (!g_set_sink || !g_release) {
      LOGW("no display link to take frames from");
      return JNI_FALSE;
    }
  }
  (*env)->GetJavaVM(env, &g.vm);
  g.activity = (*env)->NewGlobalRef(env, activity);
  if (!g.host) g.host = (jclass)(*env)->NewGlobalRef(env, cls);
  g.on_natural_input = (*env)->GetStaticMethodID(env, cls, "onNaturalInput", "(I[F)Z");
  g.on_home = (*env)->GetStaticMethodID(env, cls, "onHome", "()V");
  g.on_crown = (*env)->GetStaticMethodID(env, cls, "onCrown", "(F)V");
  g.on_home_key = (*env)->GetStaticMethodID(env, cls, "onHomeKey", "(Z)Z");
  g.on_exit = (*env)->GetStaticMethodID(env, cls, "onExit", "(Z)V");
  g.on_display = (*env)->GetStaticMethodID(env, cls, "onDisplay", "(Z)V");
  g.on_hung = (*env)->GetStaticMethodID(env, cls, "onHung", "(Z)V");
  g.on_picture = (*env)->GetStaticMethodID(env, cls, "onPicture", "(Z)V");
  g.on_gaze_checked = (*env)->GetStaticMethodID(env, cls, "onGazeChecked", "(Ljava/lang/String;FFF)V");
  g.on_head = (*env)->GetStaticMethodID(env, cls, "onHead", "(IJ[F)Z");
  g.on_eyes = (*env)->GetStaticMethodID(env, cls, "onEyes", "([FIIZ)V");
  g.on_tracking = (*env)->GetStaticMethodID(env, cls, "onTracking", "(Ljava/nio/ByteBuffer;Z)Z");
  g_pending.fence = -1;
  const jlong size = 4LL * (kXbtnCount * BUTTON_PIXELS_WIDE) * (BUTTON_LOOKS * BUTTON_PIXELS_TALL);
  if (buttons && (*env)->GetDirectBufferCapacity(env, buttons) == size && (g.button_pixels = malloc((size_t)size)))
    memcpy(g.button_pixels, (*env)->GetDirectBufferAddress(env, buttons), (size_t)size);
  // The first start's rows come with a first start only.
  const jlong words_size = words ? (*env)->GetDirectBufferCapacity(env, words) : 0, words_row = 4LL * WORDS_PIXELS_WIDE * WORDS_PIXELS_TALL;
  g.full.words_rows = (int)(words_size / words_row);
  if ((words_size == kXsceneWords * words_row || words_size == WORDS_ROWS * words_row) &&
      (g.full.words_pixels = malloc((size_t)words_size)))
    memcpy(g.full.words_pixels, (*env)->GetDirectBufferAddress(env, words), (size_t)words_size);
  atomic_store(&g.stop, false);
  if (pthread_create(&g.thread, NULL, xr_main, NULL) != 0) {
    (*env)->DeleteGlobalRef(env, g.activity);
    g.activity = NULL;
    free(g.button_pixels);
    g.button_pixels = NULL;
    free(g.full.words_pixels);
    g.full.words_pixels = NULL;
    return JNI_FALSE;
  }
  g.running_thread = true;
  return JNI_TRUE;
}

JNIEXPORT void JNICALL Java_dev_pision_app_XrHost_nativeTestTap(JNIEnv* env, jclass cls, jfloat u, jfloat v) {
  (void)env;
  (void)cls;
  g.test_u = u, g.test_v = v;
  atomic_store(&g.test_frames, kTestLook + kTestPinch);
  LOGI("test tap asked");
}

JNIEXPORT void JNICALL Java_dev_pision_app_XrHost_nativeCheckGaze(JNIEnv* env, jclass cls) {
  (void)env;
  (void)cls;
  atomic_store(&g.gaze_check_asked, true);
}

// What the visionOS that runs was started with (kXroomEyesFloats).
JNIEXPORT void JNICALL Java_dev_pision_app_XrHost_nativeEyes(JNIEnv* env, jclass cls, jfloatArray eyes) {
  (void)cls;
  if (!g.running_thread || atomic_load(&g.full.eyes_told)) return;
  float f[kXroomEyesFloats];
  if (!eyes || (*env)->GetArrayLength(env, eyes) != kXroomEyesFloats) return;
  (*env)->GetFloatArrayRegion(env, eyes, 0, kXroomEyesFloats, f);
  if (!xroom_eyes_read(f, g.full.eyes)) return LOGW("the eyes visionOS was started with are not usable"), (void)0;
  atomic_store(&g.full.eyes_told, true);
}

// Whether ikernel has the service arkitd reads PICO's tracking from (xr_record.h). Before start.
JNIEXPORT void JNICALL Java_dev_pision_app_XrHost_nativeOfferTracking(JNIEnv* env, jclass cls, jboolean on) {
  (void)env;
  (void)cls;
  atomic_store(&g.tracking_offered, on);
  if (!on) atomic_store(&g.tracking_wanted, 0);
}

// The kinds ikernel asks for from now on ('IXTW'); 0: none.
JNIEXPORT void JNICALL Java_dev_pision_app_XrHost_nativeWantTracking(JNIEnv* env, jclass cls, jint kinds) {
  (void)env;
  (void)cls;
  atomic_store(&g.tracking_wanted, atomic_load(&g.tracking_offered) ? kinds : 0);
}

// A page of our own says what it knows of the front (xr_slow.h, kXfront*). At any time, from any thread: the session's
// thread reads it at its next turn.
JNIEXPORT void JNICALL Java_dev_pision_app_XrHost_nativeFront(JNIEnv* env, jclass cls, jint front) {
  (void)env;
  (void)cls;
  static const char* const says[] = {
      [kXfrontNone] = "none is known to be in front",
      [kXfrontPage] = "it is in front",
      [kXfrontChild] = "it has opened another page or the file picker",
      [kXfrontClosed] = "it has closed",
  };
  if (front < kXfrontNone || front > kXfrontClosed) front = kXfrontNone;
  if (atomic_exchange(&g_front, front) != front) LOGI("our own page: %s", says[front]);
}

// A developer's test (xr_marker.h). Before start: whether the device is made so that the test can run.
JNIEXPORT void JNICALL Java_dev_pision_app_XrHost_nativeMarkerAble(JNIEnv* env, jclass cls, jboolean able) {
  (void)env;
  (void)cls;
  atomic_store(&g_marker_able, able);
}

// The test for so many seconds, from the next XR frame on. At any time.
JNIEXPORT void JNICALL Java_dev_pision_app_XrHost_nativeMarkerTest(JNIEnv* env, jclass cls, jint seconds) {
  (void)env;
  (void)cls;
  atomic_store(&g_marker_asked, seconds > 0 ? seconds : 0);
}

// visionOS's first start has taken so many whole minutes: the words say so (0: they do not).
JNIEXPORT void JNICALL Java_dev_pision_app_XrHost_nativeStartMinutes(JNIEnv* env, jclass cls, jint minutes) {
  (void)env;
  (void)cls;
  atomic_store(&g.full.start_minutes, minutes < 0 ? 0 : minutes > WORDS_MINUTES ? WORDS_MINUTES : minutes);
}

// Its Home View is up, or no longer.
JNIEXPORT void JNICALL Java_dev_pision_app_XrHost_nativeReady(JNIEnv* env, jclass cls, jboolean ready) {
  (void)env;
  (void)cls;
  if (!ready && atomic_load(&g.full.ready)) atomic_store(&g.full.starts_again, true);
  if (ready) atomic_store(&g_after_hang, false);
  atomic_store(&g.full.ready, ready);
}

// It hung, and is about to be started again: the start picture says so.
JNIEXPORT void JNICALL Java_dev_pision_app_XrHost_nativeStartsAgain(JNIEnv* env, jclass cls) {
  (void)env;
  (void)cls;
  atomic_store(&g_after_hang, true);
}
