// SPDX-License-Identifier: GPL-3.0-or-later

// The window's pictures drawn into images of the app's (Pision; kernel/display_link.h, "The
// app's own images"), as a part of libidroid_vulkan.so.
//
// reims-vgpu presents through an ordinary Vulkan swapchain on the display's window
// (display_out.hpp). Here that swapchain gets more images than the driver's: after those, one for
// each image the app has sent the memory of. The library draws into whichever it is given:
//
// - vkAcquireNextImageKHR gives an image of the app's where one is offered (direct_offer.h) and
//   one of the driver's where none is. The fence the call is given signals once the GPU's last
//   work in that image is done.
// - vkQueuePresentKHR of an image of the app's submits its move to the layout OpenXR takes a
//   colour image in, after the picture's drawing, and hands the display a fence of that. The
//   window's queue never sees the picture.
// - The app's images come and go with its session, so the library is told that its swapchain is
//   out of date, as a window's resizing tells it, and makes another with them in it. The memory
//   goes with the swapchain that had it, which the library destroys after its last frame.
//
// Nothing here is done unless gpu-host asks for it (idroid_vulkan_direct) before the device is
// made. The library calls the window's functions from one thread at a time (its WSI lock);
// `lock` is for what the display's threads change.
#define VK_NO_PROTOTYPES
#include "vulkan_direct.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#include "direct_image.h"
#include "direct_offer.h"
#include "vulkan_direct_shim.h"

struct Chain {
    struct Chain* next;
    VkSwapchainKHR raw;
    uint32_t own;            // the driver's images, before the app's
    uint32_t set, app_set;   // 0: none of the app's
    uint32_t count, width, height;
    bool takes;              // its images are such as the app's are
    VkCommandPool pool;
    struct {
        struct DirectImage image;
        VkCommandBuffer moves;
        VkSemaphore drawn;
        int last;  // a fence of the GPU's last work in it (-1: done)
    } images[kDirectImages];
};

static const struct IdroidDirectHost* host;
static PFN_vkGetInstanceProcAddr next_instance;
static PFN_vkGetDeviceProcAddr next_device;
static VkInstance instance;

// The device made last with a swapchain's extension: the library's.
static struct {
    struct DirectVk vk;
    bool ready;
    uint32_t family;
    uint8_t uuids[32];
    PFN_vkCreateSwapchainKHR create_swapchain;
    PFN_vkDestroySwapchainKHR destroy_swapchain;
    PFN_vkGetSwapchainImagesKHR swapchain_images;
    PFN_vkAcquireNextImageKHR acquire;
    PFN_vkQueuePresentKHR present;
    PFN_vkQueueSubmit submit;
    PFN_vkCreateCommandPool create_pool;
    PFN_vkDestroyCommandPool destroy_pool;
    PFN_vkAllocateCommandBuffers allocate_commands;
    PFN_vkBeginCommandBuffer begin;
    PFN_vkEndCommandBuffer end;
    PFN_vkCmdPipelineBarrier barrier;
    PFN_vkCreateSemaphore create_semaphore;
    PFN_vkDestroySemaphore destroy_semaphore;
    PFN_vkGetSemaphoreFdKHR semaphore_file;
    PFN_vkImportFenceFdKHR import_fence;
} dev;
static PFN_vkCreateDevice create_device;
static struct Chain* chains;  // the newest first (the window's thread)

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct DirectOffer offers;
static struct {
    uint32_t id, app_set, count, width, height;  // id 0: none
    int files[kDirectImages];
    bool refused;
} told = {.files = {-1, -1, -1, -1, -1, -1, -1, -1}};
static uint32_t last_id;

static int64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000LL + t.tv_nsec;
}

// ---- the display's side ----

// The display reader calls this before holding guest commits. A taken image
// may still need those commits. sent() follows the frame and its fence on the
// socket, so the handoff reply cannot overtake them. Never hold the lock
// across a wait. Only a display change pays for checking a pending frame.
int idroid_direct_handoff(uint32_t hold_ms, uint32_t wait_ms) {
    const int64_t now = now_ns(), until = now + hold_ms * 1000000LL;
    const int64_t limit = now + wait_ms * 1000000LL;
    pthread_mutex_lock(&lock);
    if (!hold_ms || offers.hold_ns <= now || until < offers.hold_ns) offers.hold_ns = until;
    while (hold_ms && offers.drawn && now_ns() < limit) {
        pthread_mutex_unlock(&lock);
        usleep(1000);
        pthread_mutex_lock(&lock);
    }
    const bool ready = !hold_ms || !offers.drawn;
    pthread_mutex_unlock(&lock);
    return ready;
}

static void forget_told(void) {  // lock held
    for (int i = 0; i < kDirectImages; i++) {
        if (told.files[i] >= 0) close(told.files[i]);
        told.files[i] = -1;
    }
    told.id = told.app_set = told.count = 0;
    told.refused = false;
}

static void set(uint32_t app_set, uint32_t count, uint32_t width, uint32_t height, const int* files,
                const uint8_t uuids[32]) {
    const char* why = NULL;
    pthread_mutex_lock(&lock);
    forget_told();
    if (count) {
        if (!dev.ready) why = "the device cannot";
        else if (count > kDirectImages || !app_set) why = "a set such as none is";
        else if (memcmp(uuids, dev.uuids, sizeof dev.uuids)) why = "the app has another driver";
        for (uint32_t i = 0; !why && i < count; i++)
            if ((told.files[i] = dup(files[i])) < 0) why = "no file";
        if (why) {
            forget_told();
        } else {
            told.id = ++last_id ? last_id : ++last_id;
            told.app_set = app_set;
            told.count = count;
            told.width = width, told.height = height;
        }
    }
    offers.free = false;
    pthread_mutex_unlock(&lock);
    if (why) host->say("the display: not into the app's images: %s", why);
}

static void relinked(void) {
    pthread_mutex_lock(&lock);
    forget_told();
    direct_offer_relinked(&offers);
    pthread_mutex_unlock(&lock);
}

static int offer(uint32_t app_set, uint32_t index, uint32_t seen) {
    pthread_mutex_lock(&lock);
    const bool good = told.id && app_set == told.app_set && index < told.count &&
                      direct_offer_made(&offers, told.id, index, seen);
    pthread_mutex_unlock(&lock);
    return good;
}

static void sent(uint32_t sequence, int direct) {
    pthread_mutex_lock(&lock);
    direct_offer_sent(&offers, sequence, direct);
    pthread_mutex_unlock(&lock);
}

static void not_sent(void) {
    pthread_mutex_lock(&lock);
    direct_offer_not_sent(&offers);
    pthread_mutex_unlock(&lock);
}

static void arrived(void) {
    pthread_mutex_lock(&lock);
    direct_offer_arrived(&offers);
    pthread_mutex_unlock(&lock);
}

const struct IdroidDirect* idroid_vulkan_direct(const struct IdroidDirectHost* asked) {
    static const struct IdroidDirect answer = {set, relinked, offer, sent, not_sent, arrived};
    host = asked;
    return &answer;
}

// ---- the library's side ----

static VkResult VKAPI_CALL make_device(VkPhysicalDevice gpu, const VkDeviceCreateInfo* info,
                                       const VkAllocationCallbacks* alloc, VkDevice* out) {
    static const char* const wants[] = {VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
                                        VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME,
                                        VK_KHR_EXTERNAL_FENCE_FD_EXTENSION_NAME};
    enum { kWants = sizeof wants / sizeof *wants };
    bool swapchain = false, has[kWants] = {false};
    for (uint32_t i = 0; i < info->enabledExtensionCount; i++) {
        const char* name = info->ppEnabledExtensionNames[i];
        swapchain |= !strcmp(name, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
        for (int k = 0; k < kWants; k++) has[k] |= !strcmp(name, wants[k]);
    }
    if (!swapchain) return create_device(gpu, info, alloc, out);
#define I(type, name) const PFN_##name type = (PFN_##name)next_instance(instance, #name)
    I(extensions, vkEnumerateDeviceExtensionProperties);
    I(properties, vkGetPhysicalDeviceProperties2);
    I(memory, vkGetPhysicalDeviceMemoryProperties);
#undef I
    uint32_t n = 0;
    VkExtensionProperties* list = NULL;
    if (extensions && !extensions(gpu, NULL, &n, NULL) && n && (list = calloc(n, sizeof *list)))
        extensions(gpu, NULL, &n, list);
    const char** names = calloc(info->enabledExtensionCount + kWants, sizeof *names);
    bool able = list && names && properties && memory && info->queueCreateInfoCount == 1;
    VkDeviceCreateInfo more = *info;
    if (names && info->enabledExtensionCount)
        memcpy(names, info->ppEnabledExtensionNames, info->enabledExtensionCount * sizeof *names);
    for (int k = 0; able && k < kWants; k++) {
        if (has[k]) continue;
        bool there = false;
        for (uint32_t i = 0; i < n; i++) there |= !strcmp(list[i].extensionName, wants[k]);
        able &= there;
        names[more.enabledExtensionCount++] = wants[k];
    }
    more.ppEnabledExtensionNames = names;
    VkResult r = create_device(gpu, able ? &more : info, alloc, out);
    if (r != VK_SUCCESS && able) able = false, r = create_device(gpu, info, alloc, out);
    free(list);
    free(names);
    if (r != VK_SUCCESS) return r;
    memset(&dev, 0, sizeof dev);
    dev.vk.device = *out;
#define D(field, name) able &= (dev.field = (PFN_##name)next_device(*out, #name)) != NULL
    D(vk.create_image, vkCreateImage);
    D(vk.destroy_image, vkDestroyImage);
    D(vk.requirements, vkGetImageMemoryRequirements);
    D(vk.allocate, vkAllocateMemory);
    D(vk.free, vkFreeMemory);
    D(vk.bind, vkBindImageMemory);
    D(create_swapchain, vkCreateSwapchainKHR);
    D(destroy_swapchain, vkDestroySwapchainKHR);
    D(swapchain_images, vkGetSwapchainImagesKHR);
    D(acquire, vkAcquireNextImageKHR);
    D(present, vkQueuePresentKHR);
    D(submit, vkQueueSubmit);
    D(create_pool, vkCreateCommandPool);
    D(destroy_pool, vkDestroyCommandPool);
    D(allocate_commands, vkAllocateCommandBuffers);
    D(begin, vkBeginCommandBuffer);
    D(end, vkEndCommandBuffer);
    D(barrier, vkCmdPipelineBarrier);
    D(create_semaphore, vkCreateSemaphore);
    D(destroy_semaphore, vkDestroySemaphore);
    D(semaphore_file, vkGetSemaphoreFdKHR);
    D(import_fence, vkImportFenceFdKHR);
#undef D
    if (able) {
        VkPhysicalDeviceIDProperties id = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 p = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &id};
        properties(gpu, &p);
        memcpy(dev.uuids, id.deviceUUID, 16);
        memcpy(dev.uuids + 16, id.driverUUID, 16);
        VkPhysicalDeviceMemoryProperties m;
        memory(gpu, &m);
        for (uint32_t i = 0; i < m.memoryTypeCount; i++)
            if (m.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) dev.vk.device_local |= 1u << i;
        dev.family = info->pQueueCreateInfos[0].queueFamilyIndex;
    }
    pthread_mutex_lock(&lock);
    dev.ready = able;
    pthread_mutex_unlock(&lock);
    host->say("the display: pictures %s", able ? "can go into the app's own images" : "cannot go into the app's own images: the device lacks a part");
    return r;
}

static void drop_images(struct Chain* c) {
    for (uint32_t i = 0; i < kDirectImages; i++) {
        if (c->images[i].drawn) dev.destroy_semaphore(dev.vk.device, c->images[i].drawn, NULL);
        direct_image_drop(&dev.vk, &c->images[i].image);
        if (c->images[i].last >= 0) close(c->images[i].last);
        c->images[i].drawn = VK_NULL_HANDLE;
        c->images[i].last = -1;
    }
    if (c->pool) dev.destroy_pool(dev.vk.device, c->pool, NULL);
    c->pool = VK_NULL_HANDLE;
    c->set = c->app_set = c->count = 0;
}

static const char* open_images(struct Chain* c, const int* files, uint32_t count) {
    VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = dev.family};
    if (dev.create_pool(dev.vk.device, &pi, NULL, &c->pool)) return "no command pool";
    for (uint32_t i = 0; i < count; i++) {
        const char* why = direct_image_open(&dev.vk, files[i], c->width, c->height, &c->images[i].image);
        if (why) return why;
        VkExportSemaphoreCreateInfo ex = {.sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO,
                                          .handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
        VkSemaphoreCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &ex};
        VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                          .commandPool = c->pool,
                                          .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                          .commandBufferCount = 1};
        // Their last run is waited for by a file of its semaphore, which Vulkan does not count as such.
        VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT};
        if (dev.create_semaphore(dev.vk.device, &si, NULL, &c->images[i].drawn) ||
            dev.allocate_commands(dev.vk.device, &ai, &c->images[i].moves) || dev.begin(c->images[i].moves, &bi))
            return "no commands";
        // From where the library leaves a picture to where OpenXR takes a colour image; the same commands each time.
        VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                  .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                                  .oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                                  .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                  .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                  .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                  .image = c->images[i].image.image,
                                  .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        dev.barrier(c->images[i].moves, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0,
                    NULL, 0, NULL, 1, &b);
        if (dev.end(c->images[i].moves)) return "no commands";
    }
    return NULL;
}

static VkResult VKAPI_CALL make_swapchain(VkDevice d, const VkSwapchainCreateInfoKHR* info,
                                          const VkAllocationCallbacks* alloc, VkSwapchainKHR* out) {
    const VkResult r = dev.create_swapchain(d, info, alloc, out);
    struct Chain* c = r == VK_SUCCESS && d == dev.vk.device ? calloc(1, sizeof *c) : NULL;
    if (!c) return r;
    c->raw = *out;
    c->width = info->imageExtent.width, c->height = info->imageExtent.height;
    c->takes = info->imageFormat == DIRECT_IMAGE_FORMAT && !(info->imageUsage & ~DIRECT_IMAGE_USAGE) &&
               info->imageArrayLayers == 1 && !info->flags;
    for (int i = 0; i < kDirectImages; i++) c->images[i].last = -1;
    c->next = chains;
    chains = c;
    // The library has settled what it took of the last one and did not present.
    int files[kDirectImages];
    uint32_t id = 0, app_set = 0, count = 0;
    pthread_mutex_lock(&lock);
    direct_offer_not_sent(&offers);
    if (told.id && !told.refused && c->takes && told.width == c->width && told.height == c->height) {
        id = told.id, app_set = told.app_set, count = told.count;
        for (uint32_t i = 0; i < count; i++) files[i] = dup(told.files[i]);
    }
    pthread_mutex_unlock(&lock);
    if (!id) return r;
    const char* why = dev.swapchain_images(d, c->raw, &c->own, NULL) ? "no images" : open_images(c, files, count);
    for (uint32_t i = 0; i < count; i++)
        if (files[i] >= 0) close(files[i]);
    if (why) {
        drop_images(c);
        pthread_mutex_lock(&lock);
        if (told.id == id) told.refused = true;
        pthread_mutex_unlock(&lock);
        host->say("the display: not into the app's images: %s", why);
        return r;
    }
    c->set = id, c->app_set = app_set, c->count = count;
    host->say("the display: the window has %u of its own images and %u of the app's, %ux%u", c->own, count, c->width,
              c->height);
    return r;
}

// Queried once per drawable while the window thread still holds its WSI lock. Only the
// imported images get the extra transition in open_images, including a frame never sent.
VkImageLayout idroid_direct_return_layout(VkDevice device, VkImage image) {
    if (device == dev.vk.device)
        for (const struct Chain* c = chains; c; c = c->next)
            for (uint32_t i = 0; i < c->count; ++i)
                if (c->images[i].image.image == image) return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    return VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
}

static struct Chain* chain_of(VkSwapchainKHR raw) {
    for (struct Chain* c = chains; c; c = c->next)
        if (c->raw == raw) return c;
    return NULL;
}

static void VKAPI_CALL drop_swapchain(VkDevice d, VkSwapchainKHR raw, const VkAllocationCallbacks* alloc) {
    for (struct Chain** at = &chains; raw && *at; at = &(*at)->next)
        if ((*at)->raw == raw) {
            struct Chain* c = *at;
            *at = c->next;
            drop_images(c);
            free(c);
            break;
        }
    dev.destroy_swapchain(d, raw, alloc);
}

static VkResult VKAPI_CALL swapchain_images(VkDevice d, VkSwapchainKHR raw, uint32_t* n, VkImage* out) {
    const struct Chain* c = chain_of(raw);
    if (!c || !c->count) return dev.swapchain_images(d, raw, n, out);
    if (!out) {
        const VkResult r = dev.swapchain_images(d, raw, n, NULL);
        *n += c->count;
        return r;
    }
    uint32_t room = *n;
    VkResult r = dev.swapchain_images(d, raw, n, out);
    for (uint32_t i = 0; r == VK_SUCCESS && i < c->count; i++) {
        if (*n >= room) return VK_INCOMPLETE;
        out[(*n)++] = c->images[i].image.image;
    }
    return r;
}

static VkResult VKAPI_CALL acquire(VkDevice d, VkSwapchainKHR raw, uint64_t timeout, VkSemaphore semaphore,
                                   VkFence fence, uint32_t* index) {
    struct Chain* c = chain_of(raw);
    int image = -1;
    bool other = false;
    const char* why = NULL;
    pthread_mutex_lock(&lock);
    if (c && c == chains) {
        if (told.id && !told.refused && told.id != c->set) {  // the app has other images
            if (!c->takes) why = "the window's are of another kind";
            else if (told.width != c->width || told.height != c->height) why = "the window's have another size";
            told.refused = why != NULL;
        }
        if (told.id != c->set) other = c->set || !told.refused;
        if (!other && c->set && fence && !semaphore) image = direct_offer_take(&offers, c->set, now_ns());
    }
    pthread_mutex_unlock(&lock);
    if (why) host->say("the display: not into the app's images: %s", why);
    if (other) return VK_ERROR_OUT_OF_DATE_KHR;
    if (image >= 0) {
        VkImportFenceFdInfoKHR in = {.sType = VK_STRUCTURE_TYPE_IMPORT_FENCE_FD_INFO_KHR,
                                     .fence = fence,
                                     .flags = VK_FENCE_IMPORT_TEMPORARY_BIT,
                                     .handleType = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT,
                                     .fd = c->images[image].last};
        if (dev.import_fence(d, &in) == VK_SUCCESS) {
            c->images[image].last = -1;
            *index = c->own + (uint32_t)image;
            return VK_SUCCESS;
        }
        host->say("the display: an image of the app's cannot be waited for");
        pthread_mutex_lock(&lock);
        offers.drawn = kDirectNotDrawn;  // and it is not offered to the window again
        pthread_mutex_unlock(&lock);
    }
    return dev.acquire(d, raw, timeout, semaphore, fence, index);
}

static VkResult present_direct(VkQueue queue, const VkPresentInfoKHR* info, struct Chain* c, uint32_t image) {
    VkFence fence = VK_NULL_HANDLE;
    for (const VkBaseInStructure* s = info->pNext; s; s = s->pNext)
        if (s->sType == VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT)
            fence = ((const VkSwapchainPresentFenceInfoEXT*)s)->pFences[0];
    VkPipelineStageFlags stages[4] = {VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                      VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT};
    if (info->waitSemaphoreCount > 4) return VK_ERROR_UNKNOWN;
    VkSubmitInfo s = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                      .waitSemaphoreCount = info->waitSemaphoreCount,
                      .pWaitSemaphores = info->pWaitSemaphores,
                      .pWaitDstStageMask = stages,
                      .commandBufferCount = 1,
                      .pCommandBuffers = &c->images[image].moves,
                      .signalSemaphoreCount = 1,
                      .pSignalSemaphores = &c->images[image].drawn};
    int file = -1;
    VkSemaphoreGetFdInfoKHR get = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR,
                                   .semaphore = c->images[image].drawn,
                                   .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
    VkResult r = dev.submit(queue, 1, &s, fence);
    if (r == VK_SUCCESS) {
        r = dev.semaphore_file(dev.vk.device, &get, &file);
        // The submit owns the present fence now. An ordinary present error would let the
        // caller reuse it at once. OUT_OF_DATE retires the chain (and its unexported
        // semaphore) after the enqueued work, with or without a present fence.
        if (r != VK_SUCCESS && r != VK_ERROR_DEVICE_LOST) r = VK_ERROR_OUT_OF_DATE_KHR;
    }
    pthread_mutex_lock(&lock);
    const bool wanted = r == VK_SUCCESS && offers.drawn == kDirectDrawn;
    if (!wanted) offers.drawn = kDirectNotDrawn;
    pthread_mutex_unlock(&lock);
    if (r != VK_SUCCESS) return r;
    if (c->images[image].last >= 0) close(c->images[image].last);
    c->images[image].last = file >= 0 ? dup(file) : -1;
    if (file >= 0 && c->images[image].last < 0) {
        // A failed dup is not the already-signalled -1. Keep the only fence for
        // reacquire and drop this delivery as we would a frame hidden meanwhile.
        c->images[image].last = file;
        if (wanted) not_sent();
        return VK_SUCCESS;
    }
    if (wanted) host->presented(host->context, c->app_set, image, file);
    else if (file >= 0) close(file);
    return VK_SUCCESS;
}

static VkResult VKAPI_CALL present(VkQueue queue, const VkPresentInfoKHR* info) {
    struct Chain* c = info->swapchainCount == 1 ? chain_of(info->pSwapchains[0]) : NULL;
    if (c && c->count && info->pImageIndices[0] >= c->own) {
        const VkResult r = present_direct(queue, info, c, info->pImageIndices[0] - c->own);
        if (info->pResults) info->pResults[0] = r;
        return r;
    }
    // Counted ahead of the call: the picture may be on its way to the app before that returns.
    if (c) {
        pthread_mutex_lock(&lock);
        direct_offer_presented(&offers, now_ns());
        pthread_mutex_unlock(&lock);
    }
    const VkResult r = dev.present(queue, info);
    if (c && r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) arrived();
    return r;
}

static PFN_vkVoidFunction ours(const char* name, PFN_vkVoidFunction next) {
#define F(vk, mine) \
    if (!strcmp(name, vk)) return (PFN_vkVoidFunction)mine
    F("vkCreateSwapchainKHR", make_swapchain);
    F("vkDestroySwapchainKHR", drop_swapchain);
    F("vkGetSwapchainImagesKHR", swapchain_images);
    F("vkAcquireNextImageKHR", acquire);
    F("vkQueuePresentKHR", present);
#undef F
    return next;
}

static PFN_vkVoidFunction VKAPI_CALL device_function(VkDevice d, const char* name) {
    const PFN_vkVoidFunction next = next_device(d, name);
    return next && name && dev.ready && d == dev.vk.device ? ours(name, next) : next;
}

PFN_vkVoidFunction vulkan_direct_function(PFN_vkGetInstanceProcAddr next, VkInstance in, const char* name,
                                          PFN_vkVoidFunction fn) {
    if (!host || !fn || !name || !in) return fn;
    if (!strcmp(name, "vkGetDeviceProcAddr")) {
        next_device = (PFN_vkGetDeviceProcAddr)fn;
        return (PFN_vkVoidFunction)device_function;
    }
    if (!strcmp(name, "vkCreateDevice")) {
        next_instance = next;
        instance = in;
        next_device = (PFN_vkGetDeviceProcAddr)next(in, "vkGetDeviceProcAddr");
        create_device = (PFN_vkCreateDevice)fn;
        return (PFN_vkVoidFunction)make_device;
    }
    return fn;
}
