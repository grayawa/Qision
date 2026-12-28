// SPDX-License-Identifier: GPL-3.0-or-later
// What vulkan_shim.c asks of vulkan_memory.c.
#pragma once

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

// The function to hand the runtime for `name` where the one below is `fn`: `fn` itself but for those
// that make a device, give out its functions, and allocate and free its memory.
PFN_vkVoidFunction vulkan_memory_function(PFN_vkGetInstanceProcAddr next, VkInstance instance, const char* name,
                                          PFN_vkVoidFunction fn);
