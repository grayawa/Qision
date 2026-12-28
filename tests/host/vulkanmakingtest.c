// SPDX-License-Identifier: GPL-3.0-or-later

// The time the driver makes pipelines (gpu/host/vulkan_making.c), over a driver that is none: no GPU is needed.
#include <time.h>
static int fake_clock(clockid_t id, struct timespec* t);
#define clock_gettime fake_clock
#include "../../gpu/host/vulkan_making.c"
#undef clock_gettime

#include <stdio.h>
#include <setjmp.h>

static sigjmp_buf fault;
static int abort_create;

static int failures;
#define CHECK(ok) \
    do { \
        if (!(ok)) printf("FAIL line %d: %s\n", __LINE__, #ok), failures++; \
    } while (0)

#define S 1000000000ull
static uint64_t at = 100 * S, takes, inside;
static PFN_vkCreateComputePipelines from_within;

static int fake_clock(clockid_t id, struct timespec* t) {
    (void)id;
    t->tv_sec = (time_t)(at / S), t->tv_nsec = (long)(at % S);
    return 0;
}

static VkResult VKAPI_CALL driver_compute(VkDevice d, VkPipelineCache c, uint32_t n, const VkComputePipelineCreateInfo* i,
                                          const VkAllocationCallbacks* a, VkPipeline* out) {
    (void)d, (void)c, (void)n, (void)i, (void)a, (void)out;
    at += takes;
    if (abort_create) siglongjmp(fault, 1);
    return VK_SUCCESS;
}
static VkResult VKAPI_CALL driver_graphics(VkDevice d, VkPipelineCache c, uint32_t n, const VkGraphicsPipelineCreateInfo* i,
                                           const VkAllocationCallbacks* a, VkPipeline* out) {
    (void)c, (void)n, (void)i, (void)a;
    at += takes / 2;
    inside = idroid_pipelines_made_ns();  // as gpu-host's thread asks meanwhile
    if (abort_create) siglongjmp(fault, 1);
    if (from_within) {                    // another thread's, at the same time
        const uint64_t all = takes;
        takes = S;
        from_within(d, 0, 1, NULL, NULL, out);
        takes = all;
    }
    at += takes / 2;
    return VK_ERROR_OUT_OF_HOST_MEMORY;
}
static void VKAPI_CALL driver_other(void) {}
static PFN_vkVoidFunction VKAPI_CALL driver_function(VkDevice d, const char* name) {
    (void)d;
    if (!strcmp(name, "vkCreateGraphicsPipelines")) return (PFN_vkVoidFunction)driver_graphics;
    if (!strcmp(name, "vkCreateComputePipelines")) return (PFN_vkVoidFunction)driver_compute;
    return strcmp(name, "vkNone") ? (PFN_vkVoidFunction)driver_other : NULL;
}

static void* overlap(void* unused) {
    (void)unused;
    VkPipeline out;
    if (!sigsetjmp(fault, 1)) {
        from_within(NULL, 0, 1, NULL, NULL, &out);
        return (void*)1;
    }
    idroid_pipeline_aborted();
    return NULL;
}

int main(void) {
    const VkInstance in = (VkInstance)(uintptr_t)1;
    const VkDevice d = (VkDevice)(uintptr_t)2;
    const PFN_vkVoidFunction next = (PFN_vkVoidFunction)driver_function;
    // Only the way to a device's functions is another's, and of those only the two that make pipelines.
    CHECK(vulkan_making_function(NULL, "vkGetDeviceProcAddr", next) == next);
    CHECK(vulkan_making_function(in, "vkCreateDevice", next) == next && !vulkan_making_function(in, "vkGetDeviceProcAddr", NULL));
    const PFN_vkGetDeviceProcAddr get = (PFN_vkGetDeviceProcAddr)vulkan_making_function(in, "vkGetDeviceProcAddr", next);
    CHECK(get && get != driver_function);
    CHECK(get(d, "vkQueueSubmit") == (PFN_vkVoidFunction)driver_other && !get(d, "vkNone"));
    const PFN_vkCreateGraphicsPipelines draw = (PFN_vkCreateGraphicsPipelines)get(d, "vkCreateGraphicsPipelines");
    const PFN_vkCreateComputePipelines work = (PFN_vkCreateComputePipelines)get(d, "vkCreateComputePipelines");
    VkPipeline out;

    CHECK(idroid_pipelines_made_ns() == 0);
    at += 50 * S;
    CHECK(idroid_pipelines_made_ns() == 0);  // idle time is none
    takes = 8 * S;
    CHECK(work(d, 0, 1, NULL, NULL, &out) == VK_SUCCESS);
    at += 5 * S;
    CHECK(idroid_pipelines_made_ns() == 8 * S);
    // It counts while the create goes on, and the driver's answer goes on as it is.
    CHECK(draw(d, 0, 1, NULL, NULL, &out) == VK_ERROR_OUT_OF_HOST_MEMORY);
    CHECK(inside == 12 * S && idroid_pipelines_made_ns() == 16 * S);
    // Two at once count once.
    from_within = work;
    draw(d, 0, 1, NULL, NULL, &out);
    from_within = NULL;
    CHECK(idroid_pipelines_made_ns() == 25 * S);
    // A driver that is stuck in one counts for a minute.
    takes = 1000 * S;
    draw(d, 0, 1, NULL, NULL, &out);
    CHECK(inside == 85 * S && idroid_pipelines_made_ns() == 85 * S && !going);

    // The Android guard jumps over a failed create, then tells the shim on the same thread.
    takes = 2 * S;
    abort_create = 1;
    if (!sigsetjmp(fault, 1)) {
        draw(d, 0, 1, NULL, NULL, &out);
        return 1;
    }
    idroid_pipeline_aborted();
    if (going) return puts("aborted graphics create still active"), 1;
    at += 4 * S;
    CHECK(idroid_pipelines_made_ns() == 86 * S);
    if (!sigsetjmp(fault, 1)) {
        work(d, 0, 1, NULL, NULL, &out);
        return 1;
    }
    CHECK(idroid_pipelines_made_ns() == 88 * S);  // a poll even before the guard reports it
    idroid_pipeline_aborted();
    CHECK(!going);
    abort_create = 0;
    at += 4 * S;
    CHECK(work(d, 0, 1, NULL, NULL, &out) == VK_SUCCESS);
    CHECK(idroid_pipelines_made_ns() == 90 * S && !going);

    // A second thread fails during a longer call. Only the first remains active afterwards.
    struct Making* outer = begin();
    at += S;
    from_within = work;
    abort_create = 1;
    pthread_t thread;
    void* answer;
    if (pthread_create(&thread, NULL, overlap, NULL) || pthread_join(thread, &answer)) return 1;
    CHECK(!answer && going == current && current && !current->next);
    at += 3 * S;
    end(outer);
    CHECK(!going && idroid_pipelines_made_ns() == 96 * S);
    if (failures) return 1;
    puts("vulkan making: ok");
    return 0;
}
