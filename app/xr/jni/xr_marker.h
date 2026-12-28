// SPDX-License-Identifier: GPL-3.0-or-later

// A developer's test, not a feature: does anybody wait for a picture that is released before the GPU
// is done with it?
//
// visionOS's pictures are released to the runtime while their GPU work is still queued (xr_direct.h,
// "how late the pictures' GPU work is"): what is on this side's queue at that moment waits for
// gpu-host's drawing, or is the copy itself. If neither the runtime nor its compositor waits for
// that work, the compositor can show an image that is not finished.
//
// The test makes that visible without visionOS. A quad of its own before the eyes gets a picture
// every kXmarkerEveryMs. Each is two batches on the app's queue: the first paints the image in the
// marker colour and runs at once; the second paints it in the finished colour, and may only begin
// kXmarkerHeldMs after the image was released (it waits for a timeline semaphore that a thread
// signals then). So for that long the image is released and holds the marker colour.
//
// - If xrReleaseSwapchainImage or xrEndFrame takes about that long, or the XR frames are held up for
//   it, the runtime waits in the app's thread: measured here, and said in the log.
//   Which stretch of the XR thread's frame it was is named too: the thread says where it is at some
//   twenty places of a frame (xmarker_at), and the longest time between two of them is kept.
// - If none of them does, either the compositor waits by itself (the quad is never the marker
//   colour) or nobody waits (the quad is the marker colour for a part of every half second). Only
//   eyes, or a picture of what the compositor shows, can tell these two apart.
//
// The device needs timeline semaphores for it, which the app does not ask for otherwise: the file
// xr-marker in the app's files makes it ask at the next start, and --ei marker_test SECONDS begins
// the test in the running app (XrActivity). Nothing of the head, hands or eyes is read or logged.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

enum { kXmarkerEveryMs = 500, kXmarkerHeldMs = 150, kXmarkerMostS = 60, kXmarkerPixels = 64 };

// Who waited for a picture, as far as this side can see.
enum { kXmarkerRelease, kXmarkerEnd, kXmarkerFrames, kXmarkerNobody, kXmarkerVerdicts };

struct Xmarker {
  int64_t until, next;  // when the test ends (0: it does not run), and when the next picture is due
  int64_t last_wait;    // when xrWaitFrame returned last
  int64_t at;           // when the XR thread last said where it is (xmarker_at)
  bool pending;         // a picture is released and its second batch not seen finished
  // Of the picture that is pending:
  int64_t released, release_took;  // when its image went to the runtime, and how long that call took
  int64_t end_took, gap;           // the longest xrEndFrame, and the longest from one XR frame to the next
  int frames;                      // XR frames that ended meanwhile
  int64_t stretch;                 // the longest time between two places of the XR thread, and what it did in it
  const char* stretch_in;
  // Of the test:
  int pictures, verdicts[kXmarkerVerdicts];
};

static inline void xmarker_begin(struct Xmarker* m, int64_t now, int seconds) {
  *m = (struct Xmarker){0};
  if (seconds > kXmarkerMostS) seconds = kXmarkerMostS;
  if (seconds <= 0) return;
  m->until = now + seconds * 1000000000LL;
  m->next = now;
}

static inline bool xmarker_runs(const struct Xmarker* m) { return m->until != 0; }

// Whether a picture is to be made now: never while the one before is unfinished, so that at most one
// second batch is on the queue.
static inline bool xmarker_due(const struct Xmarker* m, int64_t now) {
  return m->until && !m->pending && now >= m->next && now < m->until;
}

// Whether the test is over: its time has passed and nothing of it is on the queue.
static inline bool xmarker_over(const struct Xmarker* m, int64_t now) { return m->until && !m->pending && now >= m->until; }

// A picture's image went to the runtime at `at`, with its second batch still held; the call took `took`.
static inline void xmarker_released(struct Xmarker* m, int64_t at, int64_t took) {
  m->pending = true;
  m->released = at;
  m->release_took = took;
  m->end_took = m->gap = m->stretch = 0;
  m->stretch_in = NULL;
  m->frames = 0;
  m->next = at + kXmarkerEveryMs * 1000000LL;
}

// xrWaitFrame has returned.
static inline void xmarker_waited(struct Xmarker* m, int64_t now) {
  if (m->pending && m->last_wait && now - m->last_wait > m->gap) m->gap = now - m->last_wait;
  m->last_wait = now;
}

// The XR thread has done `what` by `now`: the time since it last said so went into it. For the pending picture the
// longest such stretch is kept, which names what held the thread. `what` has to stay (a literal).
static inline void xmarker_at(struct Xmarker* m, const char* what, int64_t now) {
  if (!m->until) return;
  const int64_t took = m->at ? now - m->at : 0;
  m->at = now;
  if (m->pending && took > m->stretch) m->stretch = took, m->stretch_in = what;
}

// xrEndFrame has returned after `took`.
static inline void xmarker_ended(struct Xmarker* m, int64_t took) {
  if (!m->pending) return;
  ++m->frames;
  if (took > m->end_took) m->end_took = took;
}

// The pending picture's second batch is finished. Who waited for it: a call that took half the time
// the batch was held, or more, did.
static inline int xmarker_finished(struct Xmarker* m) {
  const int64_t half = kXmarkerHeldMs * 1000000LL / 2;
  const int verdict = m->release_took >= half ? kXmarkerRelease
                      : m->end_took >= half   ? kXmarkerEnd
                      : m->gap >= half        ? kXmarkerFrames
                                              : kXmarkerNobody;
  m->pending = false;
  ++m->pictures;
  ++m->verdicts[verdict];
  return verdict;
}

static inline const char* xmarker_says(int verdict) {
  static const char* const says[kXmarkerVerdicts] = {"xrReleaseSwapchainImage waited for it", "xrEndFrame waited for it",
                                                     "the XR frames were held up for it", "the app's thread waited for nothing"};
  return verdict >= 0 && verdict < kXmarkerVerdicts ? says[verdict] : "?";
}

// One picture's line, seen finished at `now`.
static inline int xmarker_picture_line(const struct Xmarker* m, int verdict, int64_t now, char* line, size_t size) {
  const int n = snprintf(line, size,
                         "marker test: picture %d was seen finished %.0f ms after its release; xrReleaseSwapchainImage took %.2f ms, "
                         "the longest xrEndFrame meanwhile %.2f ms, %d XR frames ended meanwhile, the longest from one to the next "
                         "%.1f ms: %s",
                         m->pictures, (now - m->released) / 1e6, m->release_took / 1e6, m->end_took / 1e6, m->frames, m->gap / 1e6,
                         xmarker_says(verdict));
  if (n < 0 || (size_t)n >= size || !m->stretch_in) return n;
  return n + snprintf(line + n, size - n, "; the XR thread's longest stretch meanwhile: %.1f ms in %s", m->stretch / 1e6,
                      m->stretch_in);
}

// The test's last line.
static inline int xmarker_line(const struct Xmarker* m, char* line, size_t size) {
  const int* v = m->verdicts;
  const int n = snprintf(line, size,
                         "marker test over: %d pictures, each released %d ms before the GPU could finish it; "
                         "xrReleaseSwapchainImage waited for %d, xrEndFrame for %d, the XR frames were held up for %d, and "
                         "for %d the app's thread waited for nothing",
                         m->pictures, kXmarkerHeldMs, v[kXmarkerRelease], v[kXmarkerEnd], v[kXmarkerFrames], v[kXmarkerNobody]);
  if (n < 0 || (size_t)n >= size || !v[kXmarkerNobody]) return n;
  return n + snprintf(line + n, size - n,
                      ": whether the compositor waited for those by itself, or showed the marker colour, only eyes or a "
                      "picture of what it shows can say");
}

#ifndef XR_MARKER_PURE
// ---- the test in the app (xr_host.c) ----

#include <pthread.h>
#include <time.h>

static _Atomic bool g_marker_able;  // asked before the start: the device is to have timeline semaphores
static _Atomic int g_marker_asked;  // so many seconds of the test are asked for; taken by the XR thread

static struct {
  struct Xmarker rule;
  bool can;                // the device has timeline semaphores
  VkPhysicalDeviceTimelineSemaphoreFeatures feature;  // what the device was made with
  PFN_vkSignalSemaphore signal;
  struct Swapchain chain;  // the quad's
  VkSemaphore timeline;    // picture n's second batch waits for the value n
  uint64_t value;
  VkCommandBuffer first, second;
  VkFence done;            // the second batch's
  pthread_t thread;
  bool threaded;           // the thread that signals the pending picture's value is to be joined
} g_marker;

// The XR thread has done `what` (xmarker_at). Nothing but a look at a flag while no test runs.
static void marker_at(const char* what) {
  if (xmarker_runs(&g_marker.rule)) xmarker_at(&g_marker.rule, what, mono_ns());
}

// Before the device is made: timeline semaphores for it, where the test may be asked for and the GPU has them.
static void marker_device(VkExtensionProperties* exts, uint32_t ne, const char** want, uint32_t* count, VkDeviceCreateInfo* di) {
  g_marker.can = false;
  if (!atomic_load(&g_marker_able)) return;
  VkPhysicalDeviceTimelineSemaphoreFeatures has = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
  VkPhysicalDeviceFeatures2 features = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &has};
  if (has_device_extension(exts, ne, VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME)) vkGetPhysicalDeviceFeatures2(g.gpu, &features);
  if (!has.timelineSemaphore) {
    LOGW("marker test: the GPU has no timeline semaphores, so there is no test");
    return;
  }
  want[(*count)++] = VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME;
  g_marker.feature = (VkPhysicalDeviceTimelineSemaphoreFeatures){VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
  g_marker.feature.timelineSemaphore = VK_TRUE;
  g_marker.feature.pNext = (void*)di->pNext;
  di->pNext = &g_marker.feature;
  g_marker.can = true;
  LOGI("marker test: this device is made with timeline semaphores, for the test only");
}

// The device is made.
static void marker_made(void) {
  if (!g_marker.can) return;
  g_marker.signal = (PFN_vkSignalSemaphore)vkGetDeviceProcAddr(g.device, "vkSignalSemaphoreKHR");
  if (!g_marker.signal) g_marker.can = false;
}

// The thread that lets a picture's second batch begin: never the XR thread itself, which a runtime that
// waits for the batch would hold until then.
static void* marker_signals(void* value) {
  const struct timespec held = {0, kXmarkerHeldMs * 1000000L};
  nanosleep(&held, NULL);
  VkSemaphoreSignalInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
  si.semaphore = g_marker.timeline;
  si.value = (uint64_t)(uintptr_t)value;
  g_marker.signal(g.device, &si);
  return NULL;
}

// Nothing of the test is on the queue any more: its thread has signalled, and the second batch is waited for.
static void marker_settle(void) {
  if (g_marker.threaded) pthread_join(g_marker.thread, NULL);
  g_marker.threaded = false;
  if (g_marker.rule.pending && g_marker.done) vkWaitForFences(g.device, 1, &g_marker.done, VK_TRUE, 2000000000ull);
  g_marker.rule.pending = false;
}

// The test's own things go; the session or the device may go after it.
static void marker_drop(void) {
  marker_settle();
  if (g_marker.done) vkDestroyFence(g.device, g_marker.done, NULL);
  if (g_marker.timeline) vkDestroySemaphore(g.device, g_marker.timeline, NULL);
  if (g_marker.first) vkFreeCommandBuffers(g.device, g.pool, 1, &g_marker.first);
  if (g_marker.second) vkFreeCommandBuffers(g.device, g.pool, 1, &g_marker.second);
  if (g_marker.chain.handle) drop_swapchain(&g_marker.chain);
  g_marker.done = VK_NULL_HANDLE, g_marker.timeline = VK_NULL_HANDLE;
  g_marker.first = g_marker.second = VK_NULL_HANDLE;
  g_marker.value = 0;
  g_marker.rule = (struct Xmarker){0};
}

static bool marker_make(void) {
  VkSemaphoreTypeCreateInfo type = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
  type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
  VkSemaphoreCreateInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type};
  VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ai.commandPool = g.pool;
  ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  ai.commandBufferCount = 1;
  // The panel's kind of swapchain, so that the runtime treats its images as it treats the panel's.
  return make_swapchain(&g_marker.chain, kXmarkerPixels, kXmarkerPixels, g.format, 0) &&
         vkCreateSemaphore(g.device, &si, NULL, &g_marker.timeline) == VK_SUCCESS &&
         vkCreateFence(g.device, &fi, NULL, &g_marker.done) == VK_SUCCESS &&
         vkAllocateCommandBuffers(g.device, &ai, &g_marker.first) == VK_SUCCESS &&
         vkAllocateCommandBuffers(g.device, &ai, &g_marker.second) == VK_SUCCESS;
}

// Paints the whole image in one colour, from the layout `from`, and leaves it as the runtime takes it.
static void marker_paint(VkCommandBuffer cb, VkImage image, VkImageLayout from, float red, float green, float blue) {
  const VkImageLayout painted = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, home = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  const VkClearColorValue colour = {{red, green, blue, 1}};
  const VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkResetCommandBuffer(cb, 0);
  vkBeginCommandBuffer(cb, &cbi);
  barrier(cb, image, from, painted, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
          VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
  vkCmdClearColorImage(cb, image, painted, &colour, 1, &all);
  barrier(cb, image, painted, home, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, VK_ACCESS_TRANSFER_WRITE_BIT, 0,
          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
  vkEndCommandBuffer(cb);
}

// One picture: the marker colour at once, the finished colour kXmarkerHeldMs after the release.
static void marker_picture(void) {
  uint32_t index;
  g_image_until = mono_ns() + 20000000;
  if (xsync_next_image(&g_marker.chain.next, panel_acquire, panel_wait, &g_marker.chain.handle, &index) != 1) return;
  const VkImage image = g_marker.chain.images[index].image;
  const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
  const uint64_t value = g_marker.value + 1;
  marker_paint(g_marker.first, image, VK_IMAGE_LAYOUT_UNDEFINED, 1, 0, 1);
  marker_paint(g_marker.second, image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0, 0.6f, 0);
  VkSubmitInfo first = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
  first.commandBufferCount = 1;
  first.pCommandBuffers = &g_marker.first;
  VkTimelineSemaphoreSubmitInfo waits = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
  waits.waitSemaphoreValueCount = 1;
  waits.pWaitSemaphoreValues = &value;
  VkSubmitInfo second = {VK_STRUCTURE_TYPE_SUBMIT_INFO, &waits};
  second.waitSemaphoreCount = 1;
  second.pWaitSemaphores = &g_marker.timeline;
  second.pWaitDstStageMask = &stage;
  second.commandBufferCount = 1;
  second.pCommandBuffers = &g_marker.second;
  vkResetFences(g.device, 1, &g_marker.done);
  // Nothing is submitted unless the thread that lets the second batch begin runs: a batch that nobody lets go would
  // hold the queue for good.
  if (pthread_create(&g_marker.thread, NULL, marker_signals, (void*)(uintptr_t)value)) return;
  g_marker.threaded = true;
  g_marker.value = value;
  const VkResult a = vkQueueSubmit(g.queue, 1, &first, VK_NULL_HANDLE);
  const VkResult b = a == VK_SUCCESS ? vkQueueSubmit(g.queue, 1, &second, g_marker.done) : a;
  const int64_t releasing = mono_ns();
  XrSwapchainImageReleaseInfo rel = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
  const XrResult released = xrReleaseSwapchainImage(g_marker.chain.handle, &rel);
  const int64_t now = mono_ns();
  xsync_released(&g_marker.chain.next);
  if (b != VK_SUCCESS || XR_FAILED(released)) {
    LOGW("marker test: a picture was not made (%d, %d): the test ends", (int)b, (int)released);
    g_marker.rule.pending = b == VK_SUCCESS;  // then its second batch is waited for
    marker_drop();
    return;
  }
  g_marker.chain.released = true;
  xmarker_released(&g_marker.rule, now, now - releasing);
}

// Every XR frame, when xrWaitFrame has returned at `waited` and the frame has begun. renders: the runtime shows it.
static void marker_frame(int64_t waited, bool renders) {
  struct Xmarker* m = &g_marker.rule;
  char line[640];
  const int asked = atomic_exchange(&g_marker_asked, 0);
  if (asked > 0 && !xmarker_runs(m)) {
    if (!g_marker.can) {
      LOGW("marker test: this device was made without timeline semaphores: the file xr-marker has to be there at the start");
    } else if (!marker_make()) {
      LOGW("marker test: its swapchain or its semaphore was not made");
      marker_drop();
    } else {
      xmarker_begin(m, waited, asked);
      LOGI("marker test: for %d s a quad before the eyes gets a picture every %d ms, magenta at once and green in a second "
           "batch that the GPU may only begin %d ms after the image was released",
           asked > kXmarkerMostS ? kXmarkerMostS : asked, kXmarkerEveryMs, kXmarkerHeldMs);
    }
  }
  if (!xmarker_runs(m)) return;
  xmarker_waited(m, waited);
  if (m->pending && vkGetFenceStatus(g.device, g_marker.done) == VK_SUCCESS) {
    const int verdict = xmarker_finished(m);
    xmarker_picture_line(m, verdict, mono_ns(), line, sizeof line);
    LOGI("%s", line);
    marker_settle();
  }
  if (renders && xmarker_due(m, waited)) marker_picture();
  marker_at("marker_frame (the test's own work)");
  if (xmarker_runs(m) && xmarker_over(m, waited)) {
    xmarker_line(m, line, sizeof line);
    LOGI("%s", line);
    marker_drop();
  }
}

// The test's quad for this frame's layers, before the eyes and over all else; false: there is none.
static bool marker_layer(XrCompositionLayerQuad* quad) {
  if (!xmarker_runs(&g_marker.rule) || !g_marker.chain.released) return false;
  *quad = (XrCompositionLayerQuad){XR_TYPE_COMPOSITION_LAYER_QUAD};
  quad->space = g.view;
  quad->eyeVisibility = XR_EYE_VISIBILITY_BOTH;
  quad->subImage.swapchain = g_marker.chain.handle;
  quad->subImage.imageRect = (XrRect2Di){{0, 0}, {kXmarkerPixels, kXmarkerPixels}};
  quad->pose = (XrPosef){{0, 0, 0, 1}, {0, 0, -1}};
  quad->size = (XrExtent2Df){1.2f, 1.2f};
  return true;
}
#endif
