// SPDX-License-Identifier: GPL-3.0-or-later

// An image of the headset's OpenXR runtime, opened by the file of its memory (Pision; display_link.h,
// "The app's own images"). The runtime does not say how it makes its images, so this says it: found by
// trying on PICO OS 6 (docs/vision/frames.md), and held to it by three things. The memory the
// image needs has to be the file's size to the page; the app writes through images opened here and reads
// through the runtime's own before it offers any (app/xr/jni/xr_direct.h); and both ends must have the
// same driver, which OPAQUE_FD asks for in any case.
//
// Both ends include it, so that both describe the same image: the app and libidroid_vulkan.so
// (vulkan_direct.c). Vulkan is reached through a table, for the second has no loader to link to.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

enum { kDirectImages = 8 };  // at most this many images in a set

struct DirectVk {
  VkDevice device;
  uint32_t device_local;  // the memory types on the device
  PFN_vkCreateImage create_image;
  PFN_vkDestroyImage destroy_image;
  PFN_vkGetImageMemoryRequirements requirements;
  PFN_vkAllocateMemory allocate;
  PFN_vkFreeMemory free;
  PFN_vkBindImageMemory bind;
};

struct DirectImage {
  VkImage image;
  VkDeviceMemory memory;
};

#define DIRECT_IMAGE_FORMAT VK_FORMAT_R8G8B8A8_UNORM
#define DIRECT_IMAGE_USAGE                                                                                         \
  (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | \
   VK_IMAGE_USAGE_SAMPLED_BIT)

static inline void direct_image_drop(const struct DirectVk* vk, struct DirectImage* i) {
  if (i->image) vk->destroy_image(vk->device, i->image, NULL);
  if (i->memory) vk->free(vk->device, i->memory, NULL);
  *i = (struct DirectImage){0};
}

// What a driver keeps in a file beside the memory itself: nothing on the headset, and something in
// the driver that tests/host/vulkandirecttest.c runs on.
#ifndef DIRECT_FILE_EXTRA
#define DIRECT_FILE_EXTRA 0
#endif

// Opens the memory in `fd` (which stays the caller's) as an image of `width` x `height`. NULL, or what failed.
static inline const char* direct_image_open(const struct DirectVk* vk, int fd, uint32_t width, uint32_t height,
                                            struct DirectImage* out) {
  *out = (struct DirectImage){0};
  VkExternalMemoryImageCreateInfo ext = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
                                         .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
  VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                          .pNext = &ext,
                          .imageType = VK_IMAGE_TYPE_2D,
                          .format = DIRECT_IMAGE_FORMAT,
                          .extent = {width, height, 1},
                          .mipLevels = 1,
                          .arrayLayers = 1,
                          .samples = VK_SAMPLE_COUNT_1_BIT,
                          .tiling = VK_IMAGE_TILING_OPTIMAL,
                          .usage = DIRECT_IMAGE_USAGE,
                          .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
  if (vk->create_image(vk->device, &ci, NULL, &out->image) != VK_SUCCESS) return "no such image";
  VkMemoryRequirements need;
  vk->requirements(vk->device, out->image, &need);
  const off_t size = lseek(fd, 0, SEEK_END) - DIRECT_FILE_EXTRA;
  const char* why = NULL;
  const uint32_t types = need.memoryTypeBits & vk->device_local;
  if (size <= 0 || ((need.size + 4095) & ~(VkDeviceSize)4095) != (((VkDeviceSize)size + 4095) & ~(VkDeviceSize)4095))
    why = "its memory has another size";
  else if (!types)
    why = "no memory type";
  if (!why) {
    VkMemoryDedicatedAllocateInfo own = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = out->image};
    VkImportMemoryFdInfoKHR from = {.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
                                    .pNext = &own,
                                    .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT,
                                    .fd = dup(fd)};
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                               .pNext = &from,
                               .allocationSize = (VkDeviceSize)size,
                               .memoryTypeIndex = (uint32_t)__builtin_ctz(types)};
    if (from.fd < 0 || vk->allocate(vk->device, &ai, NULL, &out->memory) != VK_SUCCESS) {
      if (from.fd >= 0) close(from.fd);  // a failed import leaves it ours
      out->memory = VK_NULL_HANDLE;
      why = "its memory does not open";
    } else if (vk->bind(vk->device, out->image, out->memory, 0) != VK_SUCCESS) {
      why = "its memory does not fit the image";
    }
  }
  if (why) direct_image_drop(vk, out);
  return why;
}
