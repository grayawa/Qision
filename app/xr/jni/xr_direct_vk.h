// SPDX-License-Identifier: GPL-3.0-or-later

// Which file of memory is which image of the runtime's, found out with pixels: every file is
// opened as gpu-host will open it (gpu/host/direct_image.h) and painted with tiles of its own,
// and the tiles are read back through the runtime's images. Only where each image shows exactly
// one file's tiles is any of them offered. The images are left clear.
//
// That paints into every file it is given, so it is given the images' files alone. Where the process
// got more new files of memory than the runtime has images (gpu-host's own pictures come as such files
// at the same moment), xdirect_choose first tells the images' files from the others by reading: it
// paints through the runtime's own image and looks for the tiles through each file. No file is
// written to that is not known to be an image's.
//
// Vulkan alone, so that a computer's driver can run it (tests/host/vulkandirecttest.c).
#pragma once
#include <stdlib.h>

#include "../../../gpu/host/direct_image.h"

enum { kDirectTile = 32, kDirectColumns = 16, kDirectRows = 8, kDirectTiles = kDirectColumns * kDirectRows,
       kDirectTileWords = kDirectTile * kDirectTile, kDirectWords = kDirectTiles * kDirectTileWords };
enum { kDirectCandidates = 16 };  // at most this many files to choose the images' among

struct XdirectGpu {
  VkPhysicalDevice gpu;
  VkDevice device;
  VkQueue queue;
  VkCommandBuffer commands;  // of a pool whose buffers can be reset, and not in use
  VkFence done;              // unsignalled
  uint32_t family;           // the queue's
};

// The runtime's images, one after another: takes the next (NULL: none), and gives it back.
struct XdirectImages {
  VkImage (*take)(void* context, uint32_t* index);
  bool (*give)(void* context);
  void* context;
};

static inline uint32_t xdirect_word(uint32_t file, uint32_t i) {
  uint32_t n = i * 1664525u + (file + 1) * 1013904223u;
  n ^= n >> 15;
  n *= 2246822519u;
  return n ^ n >> 13;
}

static inline struct DirectVk xdirect_vk(const struct XdirectGpu* g) {
  VkPhysicalDeviceMemoryProperties m;
  vkGetPhysicalDeviceMemoryProperties(g->gpu, &m);
  struct DirectVk vk = {g->device, 0, vkCreateImage, vkDestroyImage, vkGetImageMemoryRequirements,
                        vkAllocateMemory, vkFreeMemory, vkBindImageMemory};
  for (uint32_t i = 0; i < m.memoryTypeCount; ++i)
    if (m.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) vk.device_local |= 1u << i;
  return vk;
}

static inline void xdirect_move(VkCommandBuffer cb, VkImage image, VkImageLayout from, VkImageLayout to) {
  const VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                  .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                                  .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                                  .oldLayout = from,
                                  .newLayout = to,
                                  .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                  .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                  .image = image,
                                  .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1,
                       &b);
}

static inline bool xdirect_run(const struct XdirectGpu* g) {
  const VkSubmitInfo s = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &g->commands};
  return vkEndCommandBuffer(g->commands) == VK_SUCCESS && vkQueueSubmit(g->queue, 1, &s, g->done) == VK_SUCCESS &&
         vkWaitForFences(g->device, 1, &g->done, VK_TRUE, UINT64_MAX) == VK_SUCCESS &&
         vkResetFences(g->device, 1, &g->done) == VK_SUCCESS;
}

// A buffer of `size` bytes that the CPU reads and writes. False: none.
static inline bool xdirect_buffer(const struct XdirectGpu* g, VkDeviceSize size, VkBuffer* buffer, VkDeviceMemory* memory,
                                  uint32_t** words) {
  const VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                 .size = size,
                                 .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
  const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  VkPhysicalDeviceMemoryProperties m;
  vkGetPhysicalDeviceMemoryProperties(g->gpu, &m);
  VkMemoryRequirements need = {0};
  uint32_t type = 0;
  if (vkCreateBuffer(g->device, &bi, NULL, buffer) == VK_SUCCESS) vkGetBufferMemoryRequirements(g->device, *buffer, &need);
  while (type < m.memoryTypeCount && !((need.memoryTypeBits >> type & 1) && (m.memoryTypes[type].propertyFlags & want) == want))
    ++type;
  const VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = need.size, .memoryTypeIndex = type};
  return type < m.memoryTypeCount && vkAllocateMemory(g->device, &ai, NULL, memory) == VK_SUCCESS &&
         vkBindBufferMemory(g->device, *buffer, *memory, 0) == VK_SUCCESS &&
         vkMapMemory(g->device, *memory, 0, VK_WHOLE_SIZE, 0, (void**)words) == VK_SUCCESS;
}

// Where the tiles lie: spread over the whole image, its last row and column among them, and none on a multiple of
// its size alone.
static inline void xdirect_tiles(VkBufferImageCopy at[kDirectTiles], uint32_t width, uint32_t height) {
  for (uint32_t t = 0; t < kDirectTiles; ++t) {
    const uint32_t x = (width - kDirectTile) * (t % kDirectColumns) / (kDirectColumns - 1);
    const uint32_t y = (height - kDirectTile) * (t / kDirectColumns) / (kDirectRows - 1);
    at[t] = (VkBufferImageCopy){.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                .imageOffset = {(int32_t)x, (int32_t)y, 0},
                                .imageExtent = {kDirectTile, kDirectTile, 1}};
  }
}

// An image opened from a file is taken from whoever else has the memory, to be read as it is, and given back.
static inline void xdirect_borrow(const struct XdirectGpu* g, VkImage image, bool back) {
  const VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                  .dstAccessMask = back ? 0 : VK_ACCESS_TRANSFER_READ_BIT,
                                  .oldLayout = back ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL,
                                  .newLayout = back ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                  .srcQueueFamilyIndex = back ? g->family : VK_QUEUE_FAMILY_EXTERNAL,
                                  .dstQueueFamilyIndex = back ? VK_QUEUE_FAMILY_EXTERNAL : g->family,
                                  .image = image,
                                  .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
  vkCmdPipelineBarrier(g->commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                       NULL, 1, &b);
}

// Of `count` files, which are the runtime's `wanted` images: files[chosen[k]] for k below `wanted`, in no order.
// NULL, or what is not so. *fit: how many files are memory of such an image's size at all. Every image is taken once,
// painted through the runtime's own image and looked for through the files; it is left clear. The files are read
// alone, and those that are no image's are not even that after they failed to open.
static inline const char* xdirect_choose(const struct XdirectGpu* g, const int* files, uint32_t count, uint32_t wanted,
                                         uint32_t width, uint32_t height, const struct XdirectImages* images,
                                         int chosen[kDirectImages], uint32_t* fit) {
  *fit = 0;
  if (!wanted || wanted > kDirectImages || count > kDirectCandidates || count < wanted || width < kDirectColumns * kDirectTile ||
      height < kDirectRows * kDirectTile)
    return "images or files not meant for this";
  const struct DirectVk vk = xdirect_vk(g);
  const VkDeviceSize part = kDirectWords * 4ull;
  struct DirectImage opened[kDirectCandidates] = {{0}};
  bool taken[kDirectCandidates] = {false};
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  uint32_t* words = NULL;
  VkBufferImageCopy* at = calloc(kDirectTiles, sizeof *at);
  const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                          .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
  const VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  const char* why = at ? NULL : "no memory";
  // A file that does not open as such an image is none of them: another size, or no memory of this driver's.
  for (uint32_t i = 0; !why && i < count; ++i)
    if (files[i] >= 0 && !direct_image_open(&vk, files[i], width, height, &opened[i])) ++*fit;
  if (!why && *fit < wanted) why = "fewer new buffers of the images' size than images";
  // The first part is what is painted, and one a file to read into.
  if (!why && !xdirect_buffer(g, part * (count + 1), &buffer, &memory, &words)) why = "no buffer";
  if (!why) xdirect_tiles(at, width, height);
  for (uint32_t k = 0; !why && k < wanted; ++k) {
    uint32_t index = 0;
    const VkImage image = images->take(images->context, &index);
    if (!image) {
      why = "an image is not to be had";
      break;
    }
    // Other tiles for each image, and none that xdirect_find paints.
    for (uint32_t w = 0; w < kDirectWords; ++w) words[w] = xdirect_word(kDirectCandidates + k, w);
    memset(words + kDirectWords, 0, part * count);
    for (uint32_t t = 0; t < kDirectTiles; ++t) at[t].bufferOffset = t * kDirectTileWords * 4ull;
    bool ran = vkBeginCommandBuffer(g->commands, &begin) == VK_SUCCESS;
    if (ran) {
      xdirect_move(g->commands, image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
      vkCmdCopyBufferToImage(g->commands, buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, kDirectTiles, at);
      xdirect_move(g->commands, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
      ran = xdirect_run(g);
    }
    // The painting is done before any file is read: two images of one memory are nothing the driver orders.
    ran = ran && vkBeginCommandBuffer(g->commands, &begin) == VK_SUCCESS;
    if (ran) {
      for (uint32_t i = 0; i < count; ++i) {
        if (!opened[i].image || taken[i]) continue;
        for (uint32_t t = 0; t < kDirectTiles; ++t) at[t].bufferOffset = (i + 1) * part + t * kDirectTileWords * 4ull;
        xdirect_borrow(g, opened[i].image, false);
        vkCmdCopyImageToBuffer(g->commands, opened[i].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, kDirectTiles, at);
        xdirect_borrow(g, opened[i].image, true);
      }
      ran = xdirect_run(g);
    }
    int found = -1, times = 0;
    for (uint32_t i = 0; ran && i < count; ++i)
      if (opened[i].image && !taken[i] && !memcmp(words + (i + 1) * kDirectWords, words, part)) found = (int)i, ++times;
    // Clear again, also where it was not found.
    const VkClearColorValue nothing = {.float32 = {0, 0, 0, 0}};
    bool cleared = vkBeginCommandBuffer(g->commands, &begin) == VK_SUCCESS;
    if (cleared) {
      xdirect_move(g->commands, image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
      vkCmdClearColorImage(g->commands, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &nothing, 1, &all);
      xdirect_move(g->commands, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
      cleared = xdirect_run(g);
    }
    const bool given = images->give(images->context);
    if (!ran || !cleared || !given) why = "an image is not to be painted and read";
    else if (!times) why = "an image shows in none of the new buffers";
    else if (times > 1) why = "an image shows in more than one buffer";
    else chosen[k] = found, taken[found] = true;
  }
  for (uint32_t i = 0; i < kDirectCandidates; ++i) direct_image_drop(&vk, &opened[i]);
  if (buffer) vkDestroyBuffer(g->device, buffer, NULL);
  if (memory) vkFreeMemory(g->device, memory, NULL);
  free(at);
  return why;
}

// files[file_of[i]] is image i, for each of the `count` images. NULL, or what is not so.
static inline const char* xdirect_find(const struct XdirectGpu* g, const int* files, uint32_t count, uint32_t width,
                                       uint32_t height, const struct XdirectImages* images, int file_of[kDirectImages]) {
  if (!count || count > kDirectImages || width < kDirectColumns * kDirectTile || height < kDirectRows * kDirectTile)
    return "images of a size not meant for this";
  const struct DirectVk vk = xdirect_vk(g);
  const VkDeviceSize part = kDirectWords * 4ull;
  struct DirectImage opened[kDirectImages] = {{0}};
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  uint32_t* words = NULL;
  VkBufferImageCopy* at = calloc(kDirectTiles, sizeof *at);
  const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                          .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
  const VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  const char* why = at ? NULL : "no memory";
  for (uint32_t i = 0; !why && i < count; ++i) why = direct_image_open(&vk, files[i], width, height, &opened[i]);
  // One part a file, and the last to read into.
  if (!why && !xdirect_buffer(g, part * (count + 1), &buffer, &memory, &words)) why = "no buffer";
  if (!why) xdirect_tiles(at, width, height);
  if (!why && vkBeginCommandBuffer(g->commands, &begin) != VK_SUCCESS) why = "no commands";
  for (uint32_t i = 0; !why && i < count; ++i) {
    for (uint32_t w = 0; w < kDirectWords; ++w) words[i * kDirectWords + w] = xdirect_word(i, w);
    for (uint32_t t = 0; t < kDirectTiles; ++t) at[t].bufferOffset = i * part + t * kDirectTileWords * 4ull;
    const VkClearColorValue flat = {.float32 = {0.25f * (float)(i + 1), 0.5f, 0.75f, 1}};
    xdirect_move(g->commands, opened[i].image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vkCmdClearColorImage(g->commands, opened[i].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &flat, 1, &all);
    xdirect_move(g->commands, opened[i].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vkCmdCopyBufferToImage(g->commands, buffer, opened[i].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, kDirectTiles, at);
    xdirect_move(g->commands, opened[i].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  }
  if (!why && !xdirect_run(g)) why = "the GPU does not paint them";
  for (uint32_t i = 0; i < kDirectImages; ++i) file_of[i] = -1;
  uint32_t used = 0;
  for (uint32_t k = 0; !why && k < count; ++k) {
    uint32_t index = 0;
    const VkImage image = images->take(images->context, &index);
    if (!image) {
      why = "an image is not to be had";
      break;
    }
    uint32_t* const back = words + count * kDirectWords;
    memset(back, 0, part);
    for (uint32_t t = 0; t < kDirectTiles; ++t) at[t].bufferOffset = count * part + t * kDirectTileWords * 4ull;
    const VkClearColorValue nothing = {.float32 = {0, 0, 0, 0}};
    bool ran = vkBeginCommandBuffer(g->commands, &begin) == VK_SUCCESS;
    if (ran) {
      xdirect_move(g->commands, image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
      vkCmdCopyImageToBuffer(g->commands, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, kDirectTiles, at);
      xdirect_move(g->commands, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
      vkCmdClearColorImage(g->commands, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &nothing, 1, &all);
      xdirect_move(g->commands, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
      ran = xdirect_run(g);
    }
    const bool given = images->give(images->context);
    int found = -1;
    for (uint32_t i = 0; ran && i < count && found < 0; ++i)
      if (!memcmp(back, words + i * kDirectWords, part)) found = (int)i;
    if (!ran || !given) why = "an image is not to be read";
    else if (index >= count || found < 0 || (used >> found & 1) || file_of[index] >= 0) why = "an image does not show what was painted";
    else file_of[index] = found, used |= 1u << found;
  }
  for (uint32_t i = 0; i < kDirectImages; ++i) direct_image_drop(&vk, &opened[i]);
  if (buffer) vkDestroyBuffer(g->device, buffer, NULL);
  if (memory) vkFreeMemory(g->device, memory, NULL);
  free(at);
  return why;
}
