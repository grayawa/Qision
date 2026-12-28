// SPDX-License-Identifier: GPL-3.0-or-later
// What vulkan_shim.c and gpu-host ask of vulkan_making.c.
#pragma once

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <stdint.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

// The function to hand the runtime for `name` where the one below is `fn`: `fn` itself but for those that give out a
// device's functions and make pipelines.
PFN_vkVoidFunction vulkan_making_function(VkInstance instance, const char* name, PFN_vkVoidFunction fn);

// For how many nanoseconds in all the driver has been making pipelines, one or several at once. A create that has gone
// on for longer than IDROID_MAKING_MOST_NS counts no more: that driver is stuck.
typedef uint64_t (*IdroidPipelinesMade)(void);
#define IDROID_PIPELINES_MADE "idroid_pipelines_made_ns"
#define IDROID_MAKING_MOST_NS (60ull * 1000000000)

#ifdef __cplusplus
}
#endif
