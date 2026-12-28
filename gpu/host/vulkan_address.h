// SPDX-License-Identifier: GPL-3.0-or-later
// Pision: VK_EXT_device_address_binding_report for a diagnostic start. Part of vulkan_memory.c.
// As in the memory shim, the runtime has one Vulkan instance. The compile helpers have their own
// processes, so even identical Vulkan handles and addresses must be matched within a PID.
#pragma once

#include <inttypes.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

static PFN_vkGetInstanceProcAddr address_loader;
static PFN_vkCreateInstance address_create;
static PFN_vkDestroyInstance address_destroy;
static PFN_vkDestroyDebugUtilsMessengerEXT address_remove;
static VkDebugUtilsMessengerEXT address_messenger;
static VkInstance address_instance;
// Nonzero only for a callback synchronous with this thread's vkFreeMemory.
static _Thread_local VkDeviceMemory address_freeing;

static uint64_t address_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

// No Vulkan calls or memory-accounting locks in a driver callback. Bindings of internal
// objects can have no object handle. Record them too, without guessing a memory handle.
static VkBool32 VKAPI_CALL address_report(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                          VkDebugUtilsMessageTypeFlagsEXT type,
                                          const VkDebugUtilsMessengerCallbackDataEXT* data, void* user) {
    (void)severity;
    (void)user;
    if (!(type & VK_DEBUG_UTILS_MESSAGE_TYPE_DEVICE_ADDRESS_BINDING_BIT_EXT)) return VK_FALSE;
    for (const VkBaseInStructure* s = data->pNext; s; s = s->pNext) {
        if (s->sType != VK_STRUCTURE_TYPE_DEVICE_ADDRESS_BINDING_CALLBACK_DATA_EXT) continue;
        const VkDeviceAddressBindingCallbackDataEXT* b = (const VkDeviceAddressBindingCallbackDataEXT*)s;
        const uint64_t at = address_ns();
        char thread[64] = "?";
#ifdef __linux__
        prctl(PR_GET_NAME, thread, 0, 0, 0);
#elif defined(__APPLE__)
        pthread_getname_np(pthread_self(), thread, sizeof thread);
#endif
        for (uint32_t i = 0; i == 0 || i < data->objectCount; i++) {
            const VkDebugUtilsObjectNameInfoEXT* o = data->objectCount ? &data->pObjects[i] : NULL;
            fprintf(stderr, "gpu-va pid=%d at=%" PRIu64 " %s base=0x%" PRIx64 " size=%" PRIu64
                    " type=%u object=0x%" PRIx64 " internal=%u free=0x%" PRIx64 " thread=%s\n",
                    (int)getpid(), at, b->bindingType == VK_DEVICE_ADDRESS_BINDING_TYPE_BIND_EXT ? "bind" : "unbind",
                    b->baseAddress, b->size, o ? (unsigned)o->objectType : 0, o ? o->objectHandle : UINT64_C(0),
                    !!(b->flags & VK_DEVICE_ADDRESS_BINDING_INTERNAL_OBJECT_BIT_EXT), (uint64_t)address_freeing, thread);
        }
    }
    return VK_FALSE;
}

static bool address_has(const char* const* names, uint32_t count, const char* name) {
    for (uint32_t i = 0; i < count; i++) if (!strcmp(names[i], name)) return true;
    return false;
}

static VkResult VKAPI_CALL address_make_instance(const VkInstanceCreateInfo* info,
                                                 const VkAllocationCallbacks* alloc, VkInstance* out) {
    const char* ext = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    const char* names[info->enabledExtensionCount + 1];
    VkInstanceCreateInfo more = *info;
    if (!address_has(info->ppEnabledExtensionNames, info->enabledExtensionCount, ext)) {
        for (uint32_t i = 0; i < info->enabledExtensionCount; i++) names[i] = info->ppEnabledExtensionNames[i];
        names[more.enabledExtensionCount++] = ext;
        more.ppEnabledExtensionNames = names;
    }
    VkResult r = address_create(&more, alloc, out);
    if (r == VK_ERROR_EXTENSION_NOT_PRESENT && more.enabledExtensionCount != info->enabledExtensionCount) {
        fprintf(stderr, "gpu-va: no %s\n", ext);
        return address_create(info, alloc, out);
    }
    if (r != VK_SUCCESS) return r;
    PFN_vkCreateDebugUtilsMessengerEXT make =
        (PFN_vkCreateDebugUtilsMessengerEXT)address_loader(*out, "vkCreateDebugUtilsMessengerEXT");
    address_remove = (PFN_vkDestroyDebugUtilsMessengerEXT)address_loader(*out, "vkDestroyDebugUtilsMessengerEXT");
    const VkDebugUtilsMessengerCreateInfoEXT watch = {
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
        .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT,
        .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_DEVICE_ADDRESS_BINDING_BIT_EXT,
        .pfnUserCallback = address_report,
    };
    if (make && address_remove && make(*out, &watch, NULL, &address_messenger) == VK_SUCCESS)
        address_instance = *out;
    else
        fprintf(stderr, "gpu-va: no address messenger\n");
    return r;
}

static void VKAPI_CALL address_drop_instance(VkInstance in, const VkAllocationCallbacks* alloc) {
    if (in && in == address_instance) {
        address_remove(in, address_messenger, NULL);
        address_instance = VK_NULL_HANDLE;
    }
    address_destroy(in, alloc);
}

static VkResult address_make_device(VkPhysicalDevice gpu, const VkDeviceCreateInfo* info,
                                    const VkAllocationCallbacks* alloc, VkDevice* out) {
    const char* ext = VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME;
    VkPhysicalDeviceAddressBindingReportFeaturesEXT report = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ADDRESS_BINDING_REPORT_FEATURES_EXT,
    };
    VkPhysicalDeviceFeatures2 features = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &report};
    PFN_vkGetPhysicalDeviceFeatures2 query =
        (PFN_vkGetPhysicalDeviceFeatures2)address_loader(address_instance, "vkGetPhysicalDeviceFeatures2");
    if (query) query(gpu, &features);
    if (!report.reportAddressBinding || address_has(info->ppEnabledExtensionNames, info->enabledExtensionCount, ext)) {
        fprintf(stderr, "gpu-va: %s unavailable or already requested\n", ext);
        return create_device(gpu, info, alloc, out);
    }
    const char* names[info->enabledExtensionCount + 1];
    for (uint32_t i = 0; i < info->enabledExtensionCount; i++) names[i] = info->ppEnabledExtensionNames[i];
    VkDeviceCreateInfo more = *info;
    names[more.enabledExtensionCount++] = ext;
    more.ppEnabledExtensionNames = names;
    report.pNext = (void*)info->pNext;
    more.pNext = &report;
    VkResult r = create_device(gpu, &more, alloc, out);
    fprintf(stderr, "gpu-va: pid=%d %s result=%d\n", (int)getpid(), ext, (int)r);
    if (r == VK_ERROR_FEATURE_NOT_PRESENT || r == VK_ERROR_EXTENSION_NOT_PRESENT)
        return create_device(gpu, info, alloc, out);
    return r;
}
