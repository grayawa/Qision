// SPDX-License-Identifier: GPL-3.0-or-later

// The count of the graphics memory by kind (gpu/host/vulkan_memory.c), over a driver that is none:
// no GPU is needed. What it prints is read back.
#include "../../gpu/host/vulkan_memory.c"

#include <unistd.h>

static int failures;
#define CHECK(ok, what) \
    do { \
        if (!(ok)) printf("FAIL line %d: %s\n", __LINE__, what), failures++; \
    } while (0)

static uint64_t made;
static int freed, asked;
static VkDeviceSize backs;
static bool fails;
static PFN_vkDebugUtilsMessengerCallbackEXT report;
static bool extension, removed;

static VkResult VKAPI_CALL fake_allocate(VkDevice d, const VkMemoryAllocateInfo* i, const VkAllocationCallbacks* a,
                                         VkDeviceMemory* out) {
    (void)d, (void)i, (void)a;
    if (fails) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    *out = (VkDeviceMemory)(uintptr_t)(0x1000 * ++made);
    return VK_SUCCESS;
}
static void VKAPI_CALL fake_free(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks* a) {
    (void)d, (void)m, (void)a;
    freed++;
    if (report) {
        const VkDeviceAddressBindingCallbackDataEXT range = {
            .sType = VK_STRUCTURE_TYPE_DEVICE_ADDRESS_BINDING_CALLBACK_DATA_EXT,
            .baseAddress = UINT64_C(0xda6fd8090000), .size = 4096, .bindingType = VK_DEVICE_ADDRESS_BINDING_TYPE_UNBIND_EXT};
        const VkDebugUtilsObjectNameInfoEXT object = {.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
            .objectType = VK_OBJECT_TYPE_DEVICE_MEMORY, .objectHandle = (uint64_t)m};
        const VkDebugUtilsMessengerCallbackDataEXT data = {.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CALLBACK_DATA_EXT,
            .pNext = &range, .objectCount = 1, .pObjects = &object};
        CHECK(!report(VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT,
                      VK_DEBUG_UTILS_MESSAGE_TYPE_DEVICE_ADDRESS_BINDING_BIT_EXT, &data, NULL), "report continues");
    }
}
static void VKAPI_CALL fake_commitment(VkDevice d, VkDeviceMemory m, VkDeviceSize* n) {
    (void)d, (void)m;
    asked++;
    *n = backs;
}
static void VKAPI_CALL fake_other(void) {}
static PFN_vkVoidFunction VKAPI_CALL fake_device_function(VkDevice d, const char* name) {
    (void)d;
    if (!strcmp(name, "vkAllocateMemory")) return (PFN_vkVoidFunction)fake_allocate;
    if (!strcmp(name, "vkFreeMemory")) return (PFN_vkVoidFunction)fake_free;
    if (!strcmp(name, "vkGetDeviceMemoryCommitment")) return (PFN_vkVoidFunction)fake_commitment;
    return strcmp(name, "vkNone") ? (PFN_vkVoidFunction)fake_other : NULL;
}
static void VKAPI_CALL fake_properties(VkPhysicalDevice g, VkPhysicalDeviceMemoryProperties* m) {
    (void)g;
    memset(m, 0, sizeof *m);
    m->memoryTypeCount = 3;
    m->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    m->memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    m->memoryTypes[2].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT;
}
static VkResult VKAPI_CALL fake_create(VkPhysicalDevice g, const VkDeviceCreateInfo* i, const VkAllocationCallbacks* a,
                                       VkDevice* out) {
    (void)g, (void)i, (void)a;
    if (i) {
        CHECK(i->enabledExtensionCount == 1u + extension, "only a supported optional extension");
        CHECK(!strcmp(i->ppEnabledExtensionNames[0], "original"), "keeps original extension");
        if (extension) {
            const VkPhysicalDeviceAddressBindingReportFeaturesEXT* f = i->pNext;
            CHECK(f && f->reportAddressBinding && f->pNext, "enabled in front of the original features");
            CHECK(!strcmp(i->ppEnabledExtensionNames[1], VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME),
                  "binding reports enabled");
        }
    }
    *out = (VkDevice)(uintptr_t)8;
    return VK_SUCCESS;
}
static VkResult VKAPI_CALL fake_start(const VkInstanceCreateInfo* i, const VkAllocationCallbacks* a, VkInstance* out) {
    (void)a;
    CHECK(i->enabledExtensionCount == 1 && !strcmp(i->ppEnabledExtensionNames[0], VK_EXT_DEBUG_UTILS_EXTENSION_NAME),
          "debug utils enabled once");
    *out = (VkInstance)(uintptr_t)4;
    return VK_SUCCESS;
}
static void VKAPI_CALL fake_features(VkPhysicalDevice gpu, VkPhysicalDeviceFeatures2* features) {
    (void)gpu;
    ((VkPhysicalDeviceAddressBindingReportFeaturesEXT*)features->pNext)->reportAddressBinding = extension;
}
static VkResult VKAPI_CALL fake_watch(VkInstance in, const VkDebugUtilsMessengerCreateInfoEXT* i,
                                     const VkAllocationCallbacks* a, VkDebugUtilsMessengerEXT* out) {
    (void)in, (void)a;
    CHECK(i->messageType == VK_DEBUG_UTILS_MESSAGE_TYPE_DEVICE_ADDRESS_BINDING_BIT_EXT, "only bindings");
    report = i->pfnUserCallback;
    *out = (VkDebugUtilsMessengerEXT)(uintptr_t)11;
    return VK_SUCCESS;
}
static void VKAPI_CALL fake_remove(VkInstance in, VkDebugUtilsMessengerEXT m, const VkAllocationCallbacks* a) {
    (void)in, (void)a;
    removed = (uintptr_t)m == 11;
    report = NULL;
}
static void VKAPI_CALL fake_drop(VkInstance in, const VkAllocationCallbacks* a) {
    (void)in, (void)a;
    CHECK(removed, "messenger removed before instance");
}
static PFN_vkVoidFunction VKAPI_CALL fake_instance_function(VkInstance i, const char* name) {
    (void)i;
    if (!strcmp(name, "vkGetPhysicalDeviceFeatures2")) return (PFN_vkVoidFunction)fake_features;
    if (!strcmp(name, "vkCreateDebugUtilsMessengerEXT")) return (PFN_vkVoidFunction)fake_watch;
    if (!strcmp(name, "vkDestroyDebugUtilsMessengerEXT")) return (PFN_vkVoidFunction)fake_remove;
    return !strcmp(name, "vkGetPhysicalDeviceMemoryProperties") ? (PFN_vkVoidFunction)fake_properties : NULL;
}

// The lines since the last call.
static int out_fd;
static const char* lines(void) {
    static char text[8192];
    static off_t from;
    fflush(stderr);
    const ssize_t n = pread(out_fd, text, sizeof text - 1, from);
    text[n > 0 ? n : 0] = 0;
    from += n > 0 ? n : 0;
    return text;
}

int main(void) {
    char file[] = "/tmp/vulkanmemory.XXXXXX", device_file[] = "/data/local/tmp/vulkanmemory.XXXXXX", *used = file;
    if ((out_fd = mkstemp(file)) < 0) out_fd = mkstemp(used = device_file);
    unlink(used);
    if (out_fd < 0 || dup2(out_fd, 2) < 0) return printf("vulkanmemorytest: no file\n"), 1;

    const VkInstance in = (VkInstance)(uintptr_t)4;
    const PFN_vkVoidFunction other = (PFN_vkVoidFunction)fake_other;
    CHECK(vulkan_memory_function(fake_instance_function, in, "vkDestroyInstance", other) == other, "others pass");
    CHECK(!vulkan_memory_function(fake_instance_function, in, "vkCreateDevice", NULL), "what is not there stays so");
    const PFN_vkCreateDevice create = (PFN_vkCreateDevice)vulkan_memory_function(
        fake_instance_function, in, "vkCreateDevice", (PFN_vkVoidFunction)fake_create);
    VkDevice dev;
    CHECK(create(NULL, NULL, NULL, &dev) == VK_SUCCESS, "a device is made");
    const PFN_vkGetDeviceProcAddr of = (PFN_vkGetDeviceProcAddr)vulkan_memory_function(
        fake_instance_function, in, "vkGetDeviceProcAddr", (PFN_vkVoidFunction)fake_device_function);
    CHECK(of(dev, "vkQueueSubmit") == other && !of(dev, "vkNone"), "the device's others pass");
    const PFN_vkAllocateMemory take = (PFN_vkAllocateMemory)of(dev, "vkAllocateMemory");
    const PFN_vkFreeMemory give = (PFN_vkFreeMemory)of(dev, "vkFreeMemory");

    VkDeviceMemory m[8], x;
    VkMemoryAllocateInfo i = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = 16u << 20};
    for (int k = 0; k < 3; k++) take(dev, &i, NULL, &m[k]);
    CHECK(!*lines(), "48 MiB are not worth a line");
    i.memoryTypeIndex = 1;
    take(dev, &i, NULL, &m[3]);
    const char* l = lines();
    CHECK(strstr(l, "64 MiB, the most so far 64 | private 48 in 3, shared 16 in 1, images 0 in 0, lazy 0 of 0 in 0, "
                    "from elsewhere 0 in 0 | the largest 16\n"), l);

    // An image's own memory, in a chain behind something else.
    VkMemoryDedicatedAllocateInfo own = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
                                         .image = (VkImage)(uintptr_t)16};
    VkMemoryAllocateFlagsInfo flags = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .pNext = &own};
    i = (VkMemoryAllocateInfo){.sType = i.sType, .pNext = &flags, .allocationSize = 100u << 20};
    take(dev, &i, NULL, &m[4]);
    l = lines();
    CHECK(strstr(l, ": 164 MiB") && strstr(l, "images 100 in 1") && strstr(l, "the largest 100"), l);

    // Another program's memory is told, and is not in the sum.
    VkImportMemoryFdInfoKHR file_of = {.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR};
    i.pNext = &file_of;
    take(dev, &i, NULL, &m[5]);
    CHECK(!*lines(), "another's memory brings no line");

    // Lazy memory counts as far as it is backed.
    i = (VkMemoryAllocateInfo){.sType = i.sType, .allocationSize = 200u << 20, .memoryTypeIndex = 2};
    asked = 0;
    usleep(120000);
    take(dev, &i, NULL, &m[6]);
    CHECK(asked == 1 && !*lines(), "nothing of it is backed");
    for (int k = 0; k < 50; k++) take(dev, &i, NULL, &x), give(dev, x, NULL);
    CHECK(asked < 20, "a picture's targets do not each ask the driver");
    backs = 90u << 20;
    usleep(120000);
    take(dev, &i, NULL, &m[7]);
    l = lines();
    CHECK(strstr(l, ": 344 MiB") && strstr(l, "lazy 180 of 400 in 2, from elsewhere 100 in 1"), l);

    // Only the kernel's number moves. Imported memory is reported separately and
    // the old peak log must still use its own last sample.
    char info[] = "MemTotal: 15000000 kB\nGfxSystem: 4096 kB\nGfxTotal:  2097152 kB\n";
    FILE* mem = fmemopen(info, sizeof info - 1, "r");
    CHECK(mem && graphics_kib(mem) == 2097152, "GfxTotal in KiB");
    if (mem) {
        CHECK(graphics_kib(mem) == -1, "missing GfxTotal");
        fclose(mem);
    }
    say_balance(-1, 0, 0);
    CHECK(!*lines(), "no system figure");
    say_balance(2097152, 350LL << 20, 92LL << 20);
    l = lines();
    CHECK(strstr(l, "GfxTotal 2048, Vulkan 344 (lazy 180), system minus Vulkan +1704") &&
          strstr(l, "KGSL 350, KGSL minus Vulkan +6, imported 92"), l);
    say_balance(2097152, 1350LL << 20, 92LL << 20);
    CHECK(strstr(lines(), "KGSL minus Vulkan +1006"), "growth with no allocation calls");
    backs = 91u << 20;
    say_balance(2097152, 344LL << 20, -1);
    CHECK(strstr(lines(), "KGSL minus Vulkan -2\n"), "fresh commitment, signed gaps, unavailable imports");
    say_balance(2097152, -1, -1);
    CHECK(strstr(lines(), "KGSL unavailable"), "still gives the system figure");
    CHECK(said == 344u << 20, "independent of peak log");

    fails = true;
    i.allocationSize = 1ull << 32;
    CHECK(take(dev, &i, NULL, &x) == VK_ERROR_OUT_OF_DEVICE_MEMORY && !*lines(), "what failed is not counted");
    fails = false;

    freed = 0;
    give(dev, VK_NULL_HANDLE, NULL);
    give(dev, (VkDeviceMemory)(uintptr_t)0x999, NULL);
    CHECK(freed == 2, "every free reaches the driver, also of what was never counted");
    for (int k = 0; k < 8; k++) give(dev, m[k], NULL);
    l = lines();
    CHECK(strstr(l, "the most so far 344"), l);
    for (int k = 0; k < kKinds; k++) CHECK(!sum[k] && !count[k], "nothing is left");
    unsetenv("PISION_GPU_VA");
    const PFN_vkVoidFunction start = (PFN_vkVoidFunction)fake_start;
    CHECK(vulkan_memory_function(fake_instance_function, NULL, "vkCreateInstance", start) == start, "off by default");
    setenv("PISION_GPU_VA", "1", 1);
    PFN_vkCreateInstance open = (PFN_vkCreateInstance)vulkan_memory_function(
        fake_instance_function, NULL, "vkCreateInstance", start);
    VkInstance watched;
    const VkInstanceCreateInfo initial = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    CHECK(open(&initial, NULL, &watched) == VK_SUCCESS && report, "watch established");
    const char* original = "original";
    VkPhysicalDeviceFeatures2 features = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    const VkDeviceCreateInfo device = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &features,
                                       .enabledExtensionCount = 1, .ppEnabledExtensionNames = &original};
    CHECK(create(NULL, &device, NULL, &dev) == VK_SUCCESS, "feature absent");
    extension = true;
    CHECK(create(NULL, &device, NULL, &dev) == VK_SUCCESS, "feature present");
    give(dev, (VkDeviceMemory)(uintptr_t)0x42, NULL);
    l = lines();
    CHECK(strstr(l, " unbind base=0xda6fd8090000 size=4096 type=8 object=0x42 internal=0 free=0x42 thread="), l);
    CHECK(!address_freeing, "free tag ends with the call");
    PFN_vkDestroyInstance drop = (PFN_vkDestroyInstance)vulkan_memory_function(
        fake_instance_function, watched, "vkDestroyInstance", (PFN_vkVoidFunction)fake_drop);
    drop(watched, NULL);
    CHECK(!report && !address_instance, "watch removed");
    printf("vulkanmemorytest: %s\n", failures ? "FAIL" : "PASS");
    return failures != 0;
}
