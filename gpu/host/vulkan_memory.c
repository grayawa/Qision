// SPDX-License-Identifier: GPL-3.0-or-later

// How much graphics memory gpu-host holds, and for what (Pision), as a part of libidroid_vulkan.so.
//
// Android can neither swap such memory out nor drop it, and on the headset it was most of what was
// gone when Android ended the app while visionOS started (docs/vision/memory.md). Android
// says how much a process has, not what it is for. So every vkAllocateMemory is counted here by kind,
// and a line goes to gpu-host.log whenever the sum has risen by 64 MiB since the last line or fallen
// by 256:
//
//   graphics memory 12:46:17.192: 1840 MiB, the most so far 1840 | private 1200 in 75, shared 160 in 10,
//   images 430 in 9, lazy 50 of 420 in 4, from elsewhere 0 in 0 | the largest 106
//
// - private, shared: memory the GPU alone reaches, and memory the CPU reaches too. metal2vulkan takes
//   both in pieces of 16 MiB and hands out ranges of them, so a piece may be nearly empty.
// - images: memory that is one image's or one buffer's alone.
// - lazy: memory the driver backs only once a pass needs it: how much of it is backed.
// - from elsewhere: what another program allocated and this one only uses. Not in the sum.
//
// The separate graphics balance samples the kernel's numbers even when this total stays flat.
// Android's dumpsys gpu --gpumem also counts imported pictures, once per process using them.
#define VK_NO_PROTOTYPES
#include "vulkan_memory.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum Kind { kPrivate, kShared, kImage, kLazy, kElsewhere, kKinds };

struct Piece {
    struct Piece* next;
    VkDevice device;
    VkDeviceMemory memory;
    VkDeviceSize size;
    enum Kind kind;
};

#define PIECE_ROWS 1024u
static const VkDeviceSize kRise = 64ull << 20, kFall = 256ull << 20;
static const uint64_t kAskMs = 100;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct Piece* rows[PIECE_ROWS];
static VkDeviceSize sum[kKinds], said, most;
static uint64_t asked_ms;
static unsigned count[kKinds];
static VkMemoryPropertyFlags type_flags[VK_MAX_MEMORY_TYPES];

static PFN_vkGetInstanceProcAddr next_instance;
static VkInstance instance;
static PFN_vkGetDeviceProcAddr next_device;
static PFN_vkCreateDevice create_device;
static PFN_vkAllocateMemory allocate;
static PFN_vkFreeMemory free_memory;
static PFN_vkGetDeviceMemoryCommitment commitment;

#include "vulkan_address.h"

static struct Piece** row_of(VkDeviceMemory memory) {
    const uint64_t n = (uint64_t)memory;
    return &rows[(n ^ n >> 12 ^ n >> 24) % PIECE_ROWS];
}

static enum Kind kind_of(const VkMemoryAllocateInfo* info) {
    bool own = false;
    for (const VkBaseInStructure* s = info->pNext; s; s = s->pNext) {
        switch ((int)s->sType) {
            case VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR:
            case VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT:
            case 1000129003:  // VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID
                return kElsewhere;
            case VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO: {
                const VkMemoryDedicatedAllocateInfo* d = (const VkMemoryDedicatedAllocateInfo*)s;
                own |= d->image || d->buffer;
                break;
            }
            default: break;
        }
    }
    const VkMemoryPropertyFlags f = info->memoryTypeIndex < VK_MAX_MEMORY_TYPES ? type_flags[info->memoryTypeIndex] : 0;
    if (f & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT) return kLazy;
    if (own) return kImage;
    return f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT ? kShared : kPrivate;
}

// Under the lock, so no piece it asks about is freed meanwhile.
static VkDeviceSize lazy_backing(VkDeviceSize* largest) {
    VkDeviceSize backed = 0;
    for (unsigned r = 0; r < PIECE_ROWS; r++)
        for (const struct Piece* p = rows[r]; p; p = p->next) {
            VkDeviceSize n = p->kind == kElsewhere ? 0 : p->size;
            if (p->kind == kLazy) {
                n = 0;
                if (commitment) commitment(p->device, p->memory, &n);
                backed += n;
            }
            if (largest && n > *largest) *largest = n;
        }
    return backed;
}

#include "graphics_balance.h"

static void say_if_due(void) {
    VkDeviceSize now = sum[kPrivate] + sum[kShared] + sum[kImage];
    if (now + sum[kLazy] < said + kRise && now + kFall > said) return;  // even if all of the lazy ones are backed
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    const uint64_t ms = (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
    // Asking the driver of each lazy one is not for every target a picture makes: ten times a second.
    if (now < said + kRise && now + kFall > said && ms < asked_ms + kAskMs) return;
    asked_ms = ms;
    VkDeviceSize largest = 0;
    const VkDeviceSize backed = lazy_backing(&largest);
    now += backed;
    if (now < said + kRise && now + kFall > said) return;
    said = now;
    if (now > most) most = now;
    struct tm utc;
    clock_gettime(CLOCK_REALTIME, &t);
    gmtime_r(&t.tv_sec, &utc);
#define MIB(n) (unsigned long long)((n) >> 20)
    fprintf(stderr,
            "libidroid_vulkan: graphics memory %02d:%02d:%02d.%03ld: %llu MiB, the most so far %llu | private %llu in %u, "
            "shared %llu in %u, images %llu in %u, lazy %llu of %llu in %u, from elsewhere %llu in %u | the largest %llu\n",
            utc.tm_hour, utc.tm_min, utc.tm_sec, t.tv_nsec / 1000000, MIB(now), MIB(most), MIB(sum[kPrivate]),
            count[kPrivate], MIB(sum[kShared]), count[kShared], MIB(sum[kImage]), count[kImage], MIB(backed),
            MIB(sum[kLazy]), count[kLazy], MIB(sum[kElsewhere]), count[kElsewhere], MIB(largest));
#undef MIB
}

static VkResult VKAPI_CALL count_allocate(VkDevice device, const VkMemoryAllocateInfo* info,
                                          const VkAllocationCallbacks* alloc, VkDeviceMemory* out) {
    const VkResult r = allocate(device, info, alloc, out);
    struct Piece* p = r == VK_SUCCESS ? malloc(sizeof *p) : NULL;
    if (!p) return r;
    *p = (struct Piece){NULL, device, *out, info->allocationSize, kind_of(info)};
    pthread_mutex_lock(&lock);
    struct Piece** row = row_of(*out);
    p->next = *row;
    *row = p;
    sum[p->kind] += p->size;
    count[p->kind]++;
    say_if_due();
    pthread_mutex_unlock(&lock);
    return r;
}

static void VKAPI_CALL count_free(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks* alloc) {
    if (memory) {
        // Before the driver's: the handle may come back at once.
        pthread_mutex_lock(&lock);
        struct Piece** at = row_of(memory);
        while (*at && ((*at)->memory != memory || (*at)->device != device)) at = &(*at)->next;
        struct Piece* p = *at;
        if (p) {
            *at = p->next;
            sum[p->kind] -= p->size;
            count[p->kind]--;
            say_if_due();
        }
        pthread_mutex_unlock(&lock);
        free(p);
    }
    if (address_instance) address_freeing = memory;
    free_memory(device, memory, alloc);
    if (address_instance) address_freeing = VK_NULL_HANDLE;
}

static PFN_vkVoidFunction VKAPI_CALL device_function(VkDevice device, const char* name) {
    const PFN_vkVoidFunction fn = next_device(device, name);
    if (!fn || !name) return fn;
    if (!strcmp(name, "vkAllocateMemory")) {
        commitment = (PFN_vkGetDeviceMemoryCommitment)next_device(device, "vkGetDeviceMemoryCommitment");
        free_memory = (PFN_vkFreeMemory)next_device(device, "vkFreeMemory");
        allocate = (PFN_vkAllocateMemory)fn;
        return free_memory ? (PFN_vkVoidFunction)count_allocate : fn;
    }
    if (!strcmp(name, "vkFreeMemory")) {
        free_memory = (PFN_vkFreeMemory)fn;
        return (PFN_vkVoidFunction)count_free;
    }
    return fn;
}

static VkResult VKAPI_CALL make_device(VkPhysicalDevice gpu, const VkDeviceCreateInfo* info,
                                       const VkAllocationCallbacks* alloc, VkDevice* out) {
    const PFN_vkGetPhysicalDeviceMemoryProperties properties =
        (PFN_vkGetPhysicalDeviceMemoryProperties)next_instance(instance, "vkGetPhysicalDeviceMemoryProperties");
    if (properties) {
        VkPhysicalDeviceMemoryProperties m;
        properties(gpu, &m);
        for (uint32_t i = 0; i < m.memoryTypeCount; i++) type_flags[i] = m.memoryTypes[i].propertyFlags;
    }
    if (address_instance && instance == address_instance) return address_make_device(gpu, info, alloc, out);
    return create_device(gpu, info, alloc, out);
}

PFN_vkVoidFunction vulkan_memory_function(PFN_vkGetInstanceProcAddr next, VkInstance in, const char* name,
                                          PFN_vkVoidFunction fn) {
    if (!fn || !name) return fn;
    if (!in) {
        if (!strcmp(name, "vkCreateInstance")) {
            const char* va = getenv("PISION_GPU_VA");
            if (va && !strcmp(va, "1")) {
                address_loader = next;
                address_create = (PFN_vkCreateInstance)fn;
                return (PFN_vkVoidFunction)address_make_instance;
            }
        }
        return fn;
    }
    if (in == address_instance && !strcmp(name, "vkDestroyInstance")) {
        address_destroy = (PFN_vkDestroyInstance)fn;
        return (PFN_vkVoidFunction)address_drop_instance;
    }
    if (!strcmp(name, "vkGetDeviceProcAddr")) {
        next_device = (PFN_vkGetDeviceProcAddr)fn;
        return (PFN_vkVoidFunction)device_function;
    }
    if (!strcmp(name, "vkCreateDevice")) {
        next_instance = next;
        instance = in;
        create_device = (PFN_vkCreateDevice)fn;
        return (PFN_vkVoidFunction)make_device;
    }
    return fn;
}
