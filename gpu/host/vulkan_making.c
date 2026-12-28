// SPDX-License-Identifier: GPL-3.0-or-later

// For how long the driver makes pipelines (Pision), as a part of libidroid_vulkan.so.
//
// With an empty cache the headset's driver takes up to 23 s for one pipeline, and a draw that needs it waits, so that no
// picture comes meanwhile (docs/vision/gpu.md). From outside that is what a visionOS that hangs looks
// like. gpu-host reads the time counted here and tells the app of it (display_out.hpp, making_loop).
#include "vulkan_making.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// A guarded create may leave the driver's stack by siglongjmp. Its entry must live until the
// guard calls idroid_pipeline_aborted, including while the display reads the list meanwhile.
struct Making {
    struct Making* next;
    struct Making* outer;
    uint64_t began;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct Making* going;
static _Thread_local struct Making* current;
static uint64_t all_ns, until_ns;  // the time counted, and up to when

static PFN_vkGetDeviceProcAddr next_device;
static PFN_vkCreateGraphicsPipelines make_graphics;
static PFN_vkCreateComputePipelines make_compute;

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000 + (uint64_t)t.tv_nsec;
}

// Counts the time since the last call if a create went on in it (lock held): up to now, or up to when the youngest of
// them had taken too long.
static void count(uint64_t now) {
    uint64_t upto = 0;
    for (const struct Making* m = going; m; m = m->next)
        if (m->began + IDROID_MAKING_MOST_NS > upto) upto = m->began + IDROID_MAKING_MOST_NS;
    if (upto > now) upto = now;
    if (upto > until_ns) all_ns += upto - until_ns;
    until_ns = now;
}

static struct Making* begin(void) {
    struct Making* m = malloc(sizeof *m);
    struct Making* outer = current;
    current = m;
    if (!m) return outer;  // skip timing this call only
    m->outer = outer;
    pthread_mutex_lock(&lock);
    m->began = now_ns();
    count(m->began);
    m->next = going;
    going = m;
    pthread_mutex_unlock(&lock);
    return outer;
}

static void end(struct Making* outer) {
    struct Making* m = current;
    current = outer;
    if (!m) return;
    pthread_mutex_lock(&lock);
    count(now_ns());
    struct Making** at = &going;
    while (*at != m) at = &(*at)->next;
    *at = m->next;
    pthread_mutex_unlock(&lock);
    free(m);
}

// Called by the Android pipeline guard on the creating thread, outside the signal handler.
__attribute__((visibility("default"))) void idroid_pipeline_aborted(void) {
    if (current) end(current->outer);
}

__attribute__((visibility("default"))) uint64_t idroid_pipelines_made_ns(void) {
    pthread_mutex_lock(&lock);
    count(now_ns());
    const uint64_t all = all_ns;
    pthread_mutex_unlock(&lock);
    return all;
}

static VkResult VKAPI_CALL graphics(VkDevice device, VkPipelineCache cache, uint32_t n, const VkGraphicsPipelineCreateInfo* infos,
                                    const VkAllocationCallbacks* alloc, VkPipeline* out) {
    struct Making* outer = begin();
    const VkResult r = make_graphics(device, cache, n, infos, alloc, out);
    end(outer);
    return r;
}

static VkResult VKAPI_CALL compute(VkDevice device, VkPipelineCache cache, uint32_t n, const VkComputePipelineCreateInfo* infos,
                                   const VkAllocationCallbacks* alloc, VkPipeline* out) {
    struct Making* outer = begin();
    const VkResult r = make_compute(device, cache, n, infos, alloc, out);
    end(outer);
    return r;
}

static PFN_vkVoidFunction VKAPI_CALL device_function(VkDevice device, const char* name) {
    const PFN_vkVoidFunction fn = next_device(device, name);
    if (!fn || !name) return fn;
    if (!strcmp(name, "vkCreateGraphicsPipelines")) {
        make_graphics = (PFN_vkCreateGraphicsPipelines)fn;
        return (PFN_vkVoidFunction)graphics;
    }
    if (!strcmp(name, "vkCreateComputePipelines")) {
        make_compute = (PFN_vkCreateComputePipelines)fn;
        return (PFN_vkVoidFunction)compute;
    }
    return fn;
}

PFN_vkVoidFunction vulkan_making_function(VkInstance instance, const char* name, PFN_vkVoidFunction fn) {
    if (!instance || !fn || !name || strcmp(name, "vkGetDeviceProcAddr")) return fn;
    next_device = (PFN_vkGetDeviceProcAddr)fn;
    return (PFN_vkVoidFunction)device_function;
}
