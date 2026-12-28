// SPDX-License-Identifier: GPL-3.0-or-later

// visionOS's pictures drawn into the panel's own images, with no copy here (kernel/display_link.h,
// "The app's own images"): the part of xr_host.c that finds the images' memory, offers the image that
// is to be shown next, and shows what was drawn into it.
//
// What is shown and from where it was drawn must always belong together: the compositor shows the
// image released last and is given the pose in g.full.view. So:
//
// - A picture is released and its pose set in one step (show_direct, copy_frame), and neither
//   without the other. A frame in which nothing new came changes neither.
// - The image that is offered is the one this side holds. A frame that comes as a buffer voids the
//   offer (sink_frame) and is copied into that same image, after the GPU is done with what may have
//   been drawn there: an overtaken picture is never released, so it is never shown.
// - A direct picture that overtakes one not yet copied replaces it, as a newer buffer does.
//
// The host may take the direct way only after the images were tried with pixels (xr_direct_vk.h).
// Anything unclear leaves the copy, with one line in the log.
#pragma once
#include <dirent.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#ifndef XR_DIRECT_FAKE
#include <linux/sync_file.h>

#include "xr_direct_vk.h"
#endif

// ---- how late the pictures' GPU work is ----

// At xrEndFrame the newest picture may still be being drawn (or copied): the compositor then waits
// for it or shows it late. Counted for the two ways apart.
struct Late {
  int fence;         // of the picture released last (-1: none, or done with)
  bool direct, fresh;  // drawn here directly; and not yet at an xrEndFrame
  int64_t end_ns;    // when that was, where it was not finished then
  struct LateWay {
    int pictures, unfinished;
    int64_t age_ns, longest_ns;  // the sum of the finished ones' ages; and how late the latest was
  } way[2];
};
static struct Late g_late = {.fence = -1};

#ifndef XR_DIRECT_FAKE
// When the fence signalled (CLOCK_MONOTONIC); 0: not yet.
static int64_t fence_time(int fence) {
  if (xsync_fence_wait(fence, 0) != 1) return 0;
  struct sync_fence_info each[8] = {0};
  struct sync_file_info all = {0};
  all.num_fences = 8;
  all.sync_fence_info = (uint64_t)(uintptr_t)each;
  int64_t last = 0;
  if (ioctl(fence, SYNC_IOC_FILE_INFO, &all) == 0)
    for (uint32_t i = 0; i < all.num_fences && i < 8; ++i)
      if ((int64_t)each[i].timestamp_ns > last) last = (int64_t)each[i].timestamp_ns;
  return last ? last : mono_ns();
}
#else
static int64_t fence_time(int fence);  // the test's
#endif

static void late_look(int64_t now, bool over) {
  struct LateWay* w = &g_late.way[g_late.direct];
  if (g_late.fence < 0) return;
  const int64_t done = fence_time(g_late.fence);
  if (g_late.fresh) {
    g_late.fresh = false;
    ++w->pictures;
    if (done) w->age_ns += now > done ? now - done : 0;
    else ++w->unfinished, g_late.end_ns = now;
  } else if (done || over) {
    const int64_t late = (done ? done : now) - g_late.end_ns;
    if (late > w->longest_ns) w->longest_ns = late;
  }
  if (done || over) {
    close(g_late.fence);
    g_late.fence = -1;
  }
}

// A picture was released; `fence` signals when it is finished, and is this file's now.
static void late_released(int fence, bool direct) {
  if (g_late.fence >= 0 && !g_late.fresh) late_look(mono_ns(), true);
  if (g_late.fence >= 0) close(g_late.fence);  // replaced before any frame showed it
  g_late.fence = fence;
  g_late.direct = direct;
  g_late.fresh = true;
}

static void late_report(void) {
  static const char* const name[2] = {"copied", "direct"};
  for (int d = 0; d < 2; ++d) {
    struct LateWay* w = &g_late.way[d];
    if (w->pictures)
      LOGI("%s pictures at xrEndFrame: %d, the GPU not finished with %d of them, the latest by %.1f ms; the others were "
           "finished %.1f ms before, on average",
           name[d], w->pictures, w->unfinished, w->longest_ns / 1e6,
           w->pictures > w->unfinished ? w->age_ns / 1e6 / (w->pictures - w->unfinished) : 0.0);
    *w = (struct LateWay){0};
  }
}

// The file of a semaphore just submitted to be signalled (-1: none, or done already).
static int fence_of(VkSemaphore semaphore) {
  if (!g.semaphore_file) return -1;
  const VkSemaphoreGetFdInfoKHR gi = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR,
                                      .semaphore = semaphore,
                                      .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
  int fence = -1;
  return g.semaphore_file(g.device, &gi, &fence) == VK_SUCCESS ? fence : -1;
}

// ---- the images ----

static struct {
  uint32_t set, last;  // the set the host was told of (0: none), and the last number given to one
  int under;           // a fence of what was drawn into the image held, and will not be shown (-1: none)
  int offers, waits;   // since the last report; waits: no image was free to offer
  bool failed;         // said once a session
  // Whether what the host draws into the images is the guest's picture (direct_looked).
  int stage;           // kLook...
  int64_t stage_ns;    // since when
  bool right;          // it was: not looked at again in this session
  int differ, most;    // how the copied picture was unlike the direct one before it
  int wrong, moved;    // as said last; and the looks in a row in which the picture changed
  uint8_t points[4 * kAlphaColumns * kAlphaRows];  // of the direct picture looked at
} g_direct = {.under = -1};

// gpu-host's drawing into an image that goes now, or that is drawn into anew: the runtime is not to get an image back
// that is still written, as it gets no fence with it. A host that hangs is not waited for longer.
#define DIRECT_SETTLE_MS 250
static void direct_settle(int fence) {
  if (fence < 0 || xsync_fence_wait(fence, 0) != 0) return;
  const int done = xsync_fence_wait(fence, DIRECT_SETTLE_MS);
  if (done == 0) LOGW("the host's drawing into an image of the panel's was not finished after %d ms: the image goes all the same", DIRECT_SETTLE_MS);
  else LOGI("waited for the host's drawing into an image of the panel's");
}

static void direct_under(int fence) {
  if (g_direct.under >= 0) close(g_direct.under);
  g_direct.under = fence;
}

// ---- whether a picture drawn into the panel's image has the guest's bytes ----
//
// A copied picture is held against the buffer it came from (report_panel). One that the host drew into the panel's
// image has no such buffer, so it is held against the next picture, which for this once is copied: no image is offered
// until it came. Where the two differ, the direct picture after them tells why: unlike the first one too, the scene
// moved meanwhile, and the next look tries again; the same as the first one, the host's drawing is wrong. Once it was
// right with a picture of more than one colour, it is not looked at again in this session, nor after kLooksMoved
// looks at a scene that moved. The points are those of sample_alpha, every five seconds.
enum { kLookNone, kLookWantsCopy, kLookWantsDirect };
enum { kLooksMoved = 12 };                // after so many looks in a row with a picture that changed there is no other:
                                          // each costs a copied picture, which a wearer whose head never rests would
                                          // get every five seconds
#define DIRECT_LOOK_NS 1000000000LL       // a look waits no longer for its copied or its direct picture

static bool direct_look_wants(int stage) {
  if (g_direct.stage != kLookNone && mono_ns() - g_direct.stage_ns > DIRECT_LOOK_NS) g_direct.stage = kLookNone;
  return g_direct.stage == stage;
}

// Whether the points of the picture to be shown are looked at: every five seconds, and where such a look waits for
// this kind of picture.
static bool sample_due(bool rgba, int look) {
  return alpha_due(rgba) || (direct_look_wants(look) && alpha_now(rgba));
}

// A picture's points have arrived (g.alpha_pixels): of one drawn into the panel's image, or of a copied one's buffer.
static void direct_looked(bool direct) {
  enum { kPoints = kAlphaColumns * kAlphaRows };
  const uint8_t* now = g.alpha_pixels;
  if (!g_direct.set || g_direct.right || g_direct.moved >= kLooksMoved) return;
  if (direct && g_direct.stage == kLookNone) {
    memcpy(g_direct.points, now, sizeof g_direct.points);
    g_direct.stage = kLookWantsCopy, g_direct.stage_ns = mono_ns();
  } else if (!direct && g_direct.stage == kLookWantsCopy) {
    int differ = 0, most = 0, varied = 0;
    for (int i = 0; i < kPoints; ++i) {
      differ += memcmp(now + 4 * i, g_direct.points + 4 * i, 4) != 0;
      varied += memcmp(now + 4 * i, now, 4) != 0;
      for (int k = 0; k < 4; ++k) {
        const int by = abs(now[4 * i + k] - g_direct.points[4 * i + k]);
        if (by > most) most = by;
      }
    }
    g_direct.differ = differ, g_direct.most = most;
    g_direct.stage = differ ? kLookWantsDirect : kLookNone, g_direct.stage_ns = mono_ns();
    if (differ || !varied) return;
    g_direct.right = true;
    g_direct.moved = 0;
    LOGI("the panel's image as the host draws into it has the bytes of the next picture, which was copied, at all %d points "
         "looked at, %d of them unlike the first",
         kPoints, varied);
  } else if (direct && g_direct.stage == kLookWantsDirect) {
    g_direct.stage = kLookNone;
    if (!memcmp(g_direct.points, now, sizeof g_direct.points)) {
      if (g_direct.differ != g_direct.wrong)
        LOGW("the panel's image as the host draws into it is not the guest's picture: %d of %d points differ from the next "
             "picture, which was copied, by up to %d of 255, and the picture after that was as the first",
             g_direct.differ, kPoints, g_direct.most);
      g_direct.wrong = g_direct.differ;
      g_direct.moved = 0;
    } else if (++g_direct.moved == kLooksMoved) {
      LOGI("whether the host draws the guest's picture into the panel's image is not known: the picture changed in each of "
           "%d looks, and it is not looked at again in this session",
           kLooksMoved);
    }
  }
}

#ifndef XR_DIRECT_FAKE
enum { kDirectFiles = 256 };

// The buffers this process has open: one descriptor each, their inodes in `inodes`.
static int buffer_files(int* fds, ino_t* inodes, int most) {
  DIR* d = opendir("/proc/self/fd");
  int n = 0;
  for (struct dirent* e; d && (e = readdir(d));) {
    char link[64];
    const ssize_t got = readlinkat(dirfd(d), e->d_name, link, sizeof link - 1);
    link[got > 0 ? got : 0] = 0;
    struct stat s;
    const int fd = atoi(e->d_name);
    if (!strstr(link, "dmabuf") || fstat(fd, &s)) continue;
    int i = 0;
    while (i < n && inodes[i] != s.st_ino) ++i;
    if (i == n && n < most) fds[n] = fd, inodes[n++] = s.st_ino;
  }
  if (d) closedir(d);
  return n;
}

static VkImage direct_take(void* context, uint32_t* index) {
  struct Swapchain* s = context;
  XrSwapchainImageWaitInfo wi = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
  wi.timeout = 1000000000;
  if (panel_acquire(&s->handle, index) || *index >= s->count) return VK_NULL_HANDLE;
  return xrWaitSwapchainImage(s->handle, &wi) == XR_SUCCESS ? s->images[*index].image : VK_NULL_HANDLE;
}

static bool direct_give(void* context) {
  struct Swapchain* s = context;
  XrSwapchainImageReleaseInfo ri = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
  return XR_SUCCEEDED(xrReleaseSwapchainImage(s->handle, &ri));
}

// The panel's swapchain, and the file of the memory of each image (the caller's to close). False: no
// swapchain. *why: NULL where the files are known, or what kept them from being known.
//
// The runtime does not say which memory its images have. It is what the process has new after the swapchain was
// made, but not that alone: gpu-host's pictures come as files of memory too, on the display's thread, and when
// visionOS begins to draw another size a new one comes with every picture. So the new files are only
// where to look. Which of them are the images, and which is which, the pixels say (xr_direct_vk.h): first by reading
// alone, where there are more files than images, and then by painting into those that were found.
static bool make_with_files(uint32_t width, uint32_t height, int files[kDisplayMostImages], const char** why) {
  static int before_fds[kDirectFiles], after_fds[kDirectFiles];
  static ino_t before[kDirectFiles], after[kDirectFiles];
  const int had = buffer_files(before_fds, before, kDirectFiles);
  if (!make_swapchain(&g.panel, width, height, g.format, XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT)) return false;
  const int have = buffer_files(after_fds, after, kDirectFiles);
  int fresh[kDirectCandidates];
  uint32_t n = 0, more = 0;
  for (int i = 0; i < have; ++i) {
    int k = 0;
    while (k < had && before[k] != after[i]) ++k;
    if (k < had) continue;
    if (n < kDirectCandidates) fresh[n++] = dup(after_fds[i]);
    else ++more;
  }
  const uint32_t count = g.panel.count;
  const struct XdirectGpu gpu = {g.gpu, g.device, g.queue, g.copies[0].commands, g.copies[0].done, g.family};
  const struct XdirectImages images = {direct_take, direct_give, &g.panel};
  int own[kDirectImages], chosen[kDirectImages], file_of[kDirectImages];
  uint32_t fit = n;
  *why = NULL;
  if (n + more < count) *why = "the runtime opens no memory for them";
  else if (more || count > kDirectImages) *why = "too many new buffers at once, or too many images";
  else if (n > count) *why = xdirect_choose(&gpu, fresh, n, count, width, height, &images, chosen, &fit);
  for (uint32_t i = 0; !*why && i < count; ++i) own[i] = n > count ? fresh[chosen[i]] : fresh[i];
  if (!*why) *why = xdirect_find(&gpu, own, count, width, height, &images, file_of);
  // The counts, whatever came of it: a start that fails is to be read from the log.
  LOGI("the panel's %u images: %u new buffers in the process (%d before, %d now), %u of the images' size%s", count, n + more,
       had, have, fit, *why ? "" : n > count ? "; the images' own were found by reading" : "; each is an image's");
  for (uint32_t i = 0; !*why && i < count; ++i) files[i] = dup(own[file_of[i]]);
  for (uint32_t i = 0; i < n; ++i)
    if (fresh[i] >= 0) close(fresh[i]);
  for (uint32_t i = 0; !*why && i < count; ++i)
    if (files[i] < 0) *why = "no descriptor left";
  return true;
}
#else
static bool make_with_files(uint32_t width, uint32_t height, int files[kDisplayMostImages], const char** why);
#endif

// The host is told that there are none any more, where it still listens, and the panel's swapchain goes. Every
// copy has been waited for.
static void drop_panel(void) {
  static const uint8_t nobody[32];
  if (g_direct.set && g_images) g_images(g.panel_generation, g_direct.set, 0, 0, 0, NULL, nobody);
  g_direct.set = 0;
  g_direct.stage = kLookNone;
  direct_settle(g_direct.under);
  direct_under(-1);
  pthread_mutex_lock(&g_frame_lock);
  g_offer.made = false;
  pthread_mutex_unlock(&g_frame_lock);
  drop_swapchain(&g.panel);
}

// The panel's swapchain for a frame such as `f`, and its images told to a host that can draw into them.
static bool make_panel(const struct Frame* f) {
  if (!(f->flags & kDisplayTakesImages) || !g_images || !g_offer_image || !g.import_semaphore ||
      !g.semaphore_file || !g.memory_fd || g_direct.failed)
    // Readable for report_panel, where the runtime allows it.
    return make_swapchain(&g.panel, f->width, f->height, g.format, XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT) ||
           make_swapchain(&g.panel, f->width, f->height, g.format, 0);
  int files[kDisplayMostImages];
  const char* why = NULL;
  const int64_t began = mono_ns();
  finish_copies();
  if (!make_with_files(f->width, f->height, files, &why)) return false;
  if (!why) {
    VkPhysicalDeviceIDProperties id = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 p = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &id};
    vkGetPhysicalDeviceProperties2(g.gpu, &p);
    uint8_t uuids[32];
    memcpy(uuids, id.deviceUUID, 16);
    memcpy(uuids + 16, id.driverUUID, 16);
    const uint32_t set = ++g_direct.last ? g_direct.last : ++g_direct.last;
    if (g_images(f->generation, set, g.panel.count, f->width, f->height, files, uuids)) g_direct.set = set;
    for (uint32_t i = 0; i < g.panel.count; ++i) close(files[i]);
    LOGI("the panel's %u images are the host's to draw into (%.1f ms)", g.panel.count, (mono_ns() - began) / 1e6);
  } else {
    g_direct.failed = true;
    LOGW("the host does not draw into the panel's images: %s", why);
  }
  return true;
}

// The next image, where one is free now.
static int panel_look(void* context) {
  XrSwapchainImageWaitInfo wi = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
  wi.timeout = 0;
  const XrResult r = xrWaitSwapchainImage(*(XrSwapchain*)context, &wi);
  return r == XR_TIMEOUT_EXPIRED ? 0 : XR_FAILED(r) ? -1 : 1;
}

// Offers the host the image to be shown next, unless it has one or a frame waits to be copied into it.
static void offer_image(void) {
  if (!g_direct.set || direct_look_wants(kLookWantsCopy)) return;
  pthread_mutex_lock(&g_frame_lock);
  const bool wanted = !g_offer.made && !frame_there(&g_pending) && g_offer.link == g.panel_generation;
  pthread_mutex_unlock(&g_frame_lock);
  uint32_t index;
  if (!wanted) return;
  const int next = xsync_next_image(&g.panel.next, panel_acquire, panel_look, &g.panel.handle, &index);
  marker_at("offer_image: xrAcquireSwapchainImage and xrWaitSwapchainImage without a timeout, for the panel's next image");
  if (next != 1) {
    ++g_direct.waits;
    return;
  }
  pthread_mutex_lock(&g_frame_lock);
  const bool still = !frame_there(&g_pending) && g_offer.link == g.panel_generation;
  const uint32_t seen = g_offer.seen;
  if (still)
    g_offer.made = true, g_offer.set = g_direct.set, g_offer.index = index, g_offer.width = g.panel.width,
    g_offer.height = g.panel.height;
  pthread_mutex_unlock(&g_frame_lock);
  if (!still) return;
  ++g_direct.offers;
  const bool offered = g_offer_image(g.panel_generation, g_direct.set, index, seen);
  marker_at("offer_image: the offer to gpu-host");
  if (offered) return;
  pthread_mutex_lock(&g_frame_lock);
  g_offer.made = false;
  pthread_mutex_unlock(&g_frame_lock);
}

// Shows a picture that the host drew into the image held.
static void show_direct(struct Frame* f) {
  if (!g_direct.set || f->set != g_direct.set || f->generation != g.panel_generation || !g.panel.next.waited ||
      f->image != g.panel.next.index) {
    if (f->fence >= 0) close(f->fence);  // of images that are gone
    return;
  }
  struct Copy* c = &g.copies[g.next_copy];
  if (c->busy) {
    const int64_t since = mono_ns();
    reap_copies(true);
    split(kXsplitSlot, since);
  }
  // Not to be shown: its place in the room is lost, or the GPU is that far behind. The image stays held, and the next
  // picture goes into it.
  if (!full_takes(f) || c->busy || !wait_on_gpu(c->acquire, &f->fence)) {
    direct_under(f->fence);
    return;
  }
  const bool waits = f->fence == kFenceTaken;
  direct_under(-1);  // earlier work in the same image, of the same queue as what is waited for now
  g.next_copy = (g.next_copy + 1) % kCopies;
  // The compositor's own work is behind this in the queue, so it is behind the host's drawing too.
  VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkResetCommandBuffer(c->commands, 0);
  vkBeginCommandBuffer(c->commands, &cbi);
  const VkImage image = g.panel.images[f->image].image;
  const VkImageLayout home = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, read = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  const VkPipelineStageFlags all = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
  const bool samples = sample_due(true, kLookWantsDirect);
  barrier(c->commands, image, home, samples ? read : home, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
          VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT, all, all);
  if (samples) {
    sample_alpha(c->commands, image, g.panel.width, g.panel.height);
    barrier(c->commands, image, read, home, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, 0, VK_ACCESS_MEMORY_READ_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, all);
  }
  vkEndCommandBuffer(c->commands);
  VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submit.waitSemaphoreCount = waits ? 1 : 0;
  submit.pWaitSemaphores = &c->acquire;
  submit.pWaitDstStageMask = &all;
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &c->commands;
  submit.signalSemaphoreCount = 1;
  submit.pSignalSemaphores = &c->finished;
  c->submitted_ns = mono_ns();
  const VkResult r = vkQueueSubmit(g.queue, 1, &submit, c->done);
  if (r != VK_SUCCESS) {
    LOGW("a direct picture not submitted: %d", (int)r);
    if (samples) g.alpha_busy = false;
    return;
  }
  c->busy = c->direct = true;
  c->samples_alpha = samples;
  const int finished = fence_of(c->finished);
  if (!release_panel(f)) {
    if (finished >= 0) close(finished);
    return;
  }
  late_released(finished, true);
  ++g_pace.direct;
}
