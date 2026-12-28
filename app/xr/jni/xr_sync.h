// SPDX-License-Identifier: GPL-3.0-or-later

// The OpenXR host's two waits on someone else's work, kept apart from OpenXR and Vulkan so that
// a computer can test them (app/xr/tests/sync_test.c):
//
// - A frame's acquire fence, where the CPU has to wait for it (no semaphore import): the copy
//   may only start once gpu-host is done drawing, so a fence that has not signalled in time
//   means the frame is dropped, never copied early.
// - The panel's swapchain image. xrWaitSwapchainImage returns XR_TIMEOUT_EXPIRED, a success
//   code, while the compositor still reads the image; the image stays acquired and must be
//   waited for again before it may be written or released. Acquiring another one in the
//   meantime would write one image while the wait and the release apply to the other.
#pragma once
#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

// Waits up to timeout_ms for a sync fence (or any fd that becomes readable when done).
// 1: signalled; 0: not in time; -1: not a fence that can be waited for.
static inline int xsync_fence_wait(int fd, int timeout_ms) {
  struct timespec start, now;
  clock_gettime(CLOCK_MONOTONIC, &start);
  for (;;) {
    clock_gettime(CLOCK_MONOTONIC, &now);
    const int64_t spent =
        (int64_t)(now.tv_sec - start.tv_sec) * 1000 + (now.tv_nsec - start.tv_nsec) / 1000000;
    const int left = spent >= timeout_ms ? 0 : (int)(timeout_ms - spent);
    struct pollfd p = {fd, POLLIN, 0};
    const int n = poll(&p, 1, left);
    if (n > 0) return (p.revents & (POLLERR | POLLNVAL)) ? -1 : 1;
    if (n == 0) return 0;
    if (errno != EINTR) return -1;
  }
}

// The panel swapchain's one image between acquire and release.
struct XsyncImage {
  bool held;    // acquired, not yet released
  bool waited;  // held and waited for: ready to write (a second wait would be out of order)
  uint32_t index;
};

// acquire: 0 with *index, else failed. wait: 1 ready, 0 timed out (still the compositor's),
// negative failed.
typedef int (*XsyncAcquire)(void* context, uint32_t* index);
typedef int (*XsyncWait)(void* context);

// The image to write next. 1: *index is ready, write it and then release it (xsync_released);
// 0: the held image is not ready yet, try again later with the same state; -1: failed, nothing
// held (the swapchain is in trouble: it goes with the session). An image that was ready but not
// written (the frame was dropped) stays held and ready for the next frame.
static inline int xsync_next_image(struct XsyncImage* s, XsyncAcquire acquire, XsyncWait wait, void* context,
                                   uint32_t* index) {
  if (!s->held) {
    if (acquire(context, &s->index) != 0) return -1;
    s->held = true;
    s->waited = false;
  }
  if (!s->waited) {
    const int ready = wait(context);
    if (ready < 0) {
      s->held = false;
      return -1;
    }
    if (ready == 0) return 0;
    s->waited = true;
  }
  *index = s->index;
  return 1;
}

// After xrReleaseSwapchainImage, or when the swapchain is destroyed.
static inline void xsync_released(struct XsyncImage* s) { s->held = s->waited = false; }
