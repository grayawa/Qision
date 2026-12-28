// SPDX-License-Identifier: GPL-3.0-or-later
// What vulkan_shim.c asks of vulkan_direct.c.
#pragma once

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

// The function to hand the runtime for `name` where the loader's (or the adapter's) is `fn`: `fn`
// itself unless gpu-host asked for the app's images.
PFN_vkVoidFunction vulkan_direct_function(PFN_vkGetInstanceProcAddr next, VkInstance instance, const char* name,
                                          PFN_vkVoidFunction fn);
