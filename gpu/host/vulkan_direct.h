// SPDX-License-Identifier: GPL-3.0-or-later

// The part of libidroid_vulkan.so that has the window's swapchain draw into images of the app's
// (vulkan_direct.c): what gpu-host.cpp and display_out.hpp ask of it.
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct IdroidDirectHost {
  void (*say)(const char* fmt, ...);
  void* context;
  // A picture was presented that is drawn into image `index` of set `set`; `fence` signals when
  // it is (-1: it is), and is the callee's. Called on the window's thread with no lock of the
  // shim's held. The callee answers with `sent` or `not_sent` before it returns.
  void (*presented)(void* context, uint32_t set, uint32_t index, int fence);
};

struct IdroidDirect {
  // The app's images: `count` files of memory, which stay the caller's, and the 16 bytes each by
  // which their driver names its device and itself. 0 for count: no more images.
  void (*set)(uint32_t set, uint32_t count, uint32_t width, uint32_t height, const int* files, const uint8_t uuids[32]);
  // direct_offer.h has the rest.
  void (*relinked)(void);
  int (*offer)(uint32_t set, uint32_t index, uint32_t seen);
  void (*sent)(uint32_t sequence, int direct);
  void (*not_sent)(void);
  void (*arrived)(void);
};

// Starts it, before the Vulkan device is made. The shim exports it by this name.
typedef const struct IdroidDirect* (*IdroidVulkanDirect)(const struct IdroidDirectHost* host);
#define IDROID_VULKAN_DIRECT "idroid_vulkan_direct"

// Separate entry point so an older shim's function table still has its original size.
// Stop taking images and let an existing acquisition reach the display link.
typedef int (*IdroidDirectHandoff)(uint32_t hold_ms, uint32_t wait_ms);
#define IDROID_DIRECT_HANDOFF "idroid_direct_handoff"

#ifdef __cplusplus
}
#endif
