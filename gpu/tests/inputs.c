// SPDX-License-Identifier: GPL-3.0-or-later
// Four threads write one lazily allocated image into a descriptor set each, as input attachment,
// at the same time and as its first use. On an Adreno 840 each write can commit the whole image:
// the driver reports one copy (vkGetDeviceMemoryCommitment) and keeps the others after
// vkFreeMemory, until the process ends. `guarded` lets one thread at a time through until the image
// is committed, as metal2vulkan does (gpu/patches/metal2vulkan); `plain` does not.
//
//   . gpu/env.sh
//   "$CC_aarch64_linux_android" -std=gnu11 -O2 -Wall -Wextra -pthread gpu/tests/inputs.c -lvulkan -o inputs
//   inputs plain|guarded        one case a process, 7 to 40 MiB of graphics memory
//
// It prints, in KiB, what the driver reports as committed and what the kernel charges this process
// for (KGSL) once written and once freed. Exit 0: one copy, all of it given back. 1: more than that.
// 77: no lazily allocated memory, or no KGSL. It submits nothing and shows nothing.
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#define VK(call)                                                                                   \
    do {                                                                                           \
        VkResult result = (call);                                                                  \
        if (result != VK_SUCCESS) {                                                                \
            fprintf(stderr, "%s: %d\n", #call, result);                                            \
            exit(2);                                                                               \
        }                                                                                          \
    } while (0)

enum { THREADS = 4, WIDTH = 1920, HEIGHT = 640 };
static const VkFormat FORMAT = VK_FORMAT_R16G16B16A16_SFLOAT;

static VkDevice device;
static VkDeviceMemory memory;
static VkDeviceSize size;
static bool guarded;
static bool full; // Under `first`.
static pthread_mutex_t first = PTHREAD_MUTEX_INITIALIZER;
static pthread_barrier_t start;

struct writer {
    pthread_t thread;
    VkImageView view;
    VkDescriptorSet set;
};

static long long kgsl(void) {
    char path[64];
    snprintf(path, sizeof path, "/sys/class/kgsl/kgsl/proc/%d/kernel", getpid());
    FILE* file = fopen(path, "r");
    long long bytes = -1;
    if (file) {
        if (fscanf(file, "%lld", &bytes) != 1)
            bytes = -1;
        fclose(file);
    }
    if (bytes < 0) {
        fprintf(stderr, "%s cannot be read\n", path);
        exit(77);
    }
    return bytes;
}

static VkDeviceSize committed(void) {
    VkDeviceSize bytes;
    vkGetDeviceMemoryCommitment(device, memory, &bytes);
    return bytes;
}

static void* write_input(void* arg) {
    struct writer* writer = arg;
    VkDescriptorImageInfo input = {.imageView = writer->view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet write = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                  .dstSet = writer->set,
                                  .descriptorCount = 1,
                                  .descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT,
                                  .pImageInfo = &input};
    pthread_barrier_wait(&start);
    if (guarded)
        pthread_mutex_lock(&first);
    bool locked = guarded;
    if (locked && full) {
        pthread_mutex_unlock(&first);
        locked = false;
    }
    vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    if (locked) {
        full = committed() >= size;
        pthread_mutex_unlock(&first);
    }
    return NULL;
}

static void make_device(VkPhysicalDevice* gpu) {
    VkInstance instance;
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1};
    VkInstanceCreateInfo info = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VK(vkCreateInstance(&info, NULL, &instance));
    uint32_t count = 1;
    VkResult found = vkEnumeratePhysicalDevices(instance, &count, gpu);
    if (found < 0 || !count)
        exit(77);
    float priority = 1;
    VkDeviceQueueCreateInfo queue = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &priority};
    VkDeviceCreateInfo made = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue};
    VK(vkCreateDevice(*gpu, &made, NULL, &device));
}

static VkImage make_image(VkPhysicalDevice gpu) {
    VkImage image;
    VkImageCreateInfo info = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                              .imageType = VK_IMAGE_TYPE_2D,
                              .format = FORMAT,
                              .extent = {WIDTH, HEIGHT, 1},
                              .mipLevels = 1,
                              .arrayLayers = 1,
                              .samples = VK_SAMPLE_COUNT_1_BIT,
                              .tiling = VK_IMAGE_TILING_OPTIMAL,
                              .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                       VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT |
                                       VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT};
    VK(vkCreateImage(device, &info, NULL, &image));
    VkMemoryRequirements needs;
    vkGetImageMemoryRequirements(device, image, &needs);
    VkPhysicalDeviceMemoryProperties types;
    vkGetPhysicalDeviceMemoryProperties(gpu, &types);
    uint32_t type = 0;
    while (type < types.memoryTypeCount &&
           !(needs.memoryTypeBits & 1u << type &&
             types.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT))
        type++;
    if (type == types.memoryTypeCount) {
        fprintf(stderr, "no lazily allocated memory\n");
        exit(77);
    }
    size = needs.size;
    VkMemoryDedicatedAllocateInfo own = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = image};
    VkMemoryAllocateInfo allocate = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                     .pNext = &own,
                                     .allocationSize = size,
                                     .memoryTypeIndex = type};
    VK(vkAllocateMemory(device, &allocate, NULL, &memory));
    VK(vkBindImageMemory(device, image, memory, 0));
    return image;
}

int main(int argc, char** argv) {
    guarded = argc == 2 && !strcmp(argv[1], "guarded");
    if (!guarded && (argc != 2 || strcmp(argv[1], "plain"))) {
        fprintf(stderr, "inputs plain|guarded\n");
        return 2;
    }
    VkPhysicalDevice gpu;
    make_device(&gpu);
    VkDescriptorSetLayoutBinding binding = {.descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT,
                                            .descriptorCount = 1,
                                            .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT};
    VkDescriptorSetLayoutCreateInfo layout_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &binding};
    VkDescriptorSetLayout layout;
    VK(vkCreateDescriptorSetLayout(device, &layout_info, NULL, &layout));
    // A pool a thread: only the image is shared.
    VkDescriptorPoolSize one = {VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, 1};
    VkDescriptorPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                            .maxSets = 1,
                                            .poolSizeCount = 1,
                                            .pPoolSizes = &one};
    struct writer writers[THREADS];
    for (int i = 0; i < THREADS; i++) {
        VkDescriptorPool pool;
        VK(vkCreateDescriptorPool(device, &pool_info, NULL, &pool));
        VkDescriptorSetAllocateInfo sets = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                            .descriptorPool = pool,
                                            .descriptorSetCount = 1,
                                            .pSetLayouts = &layout};
        VK(vkAllocateDescriptorSets(device, &sets, &writers[i].set));
    }

    VkImage image = make_image(gpu);
    for (int i = 0; i < THREADS; i++) {
        VkImageViewCreateInfo view = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                      .image = image,
                                      .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                      .format = FORMAT,
                                      .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        VK(vkCreateImageView(device, &view, NULL, &writers[i].view));
    }
    if (pthread_barrier_init(&start, NULL, THREADS + 1))
        return 2;
    for (int i = 0; i < THREADS; i++)
        if (pthread_create(&writers[i].thread, NULL, write_input, &writers[i]))
            return 2;
    long long before = kgsl();
    pthread_barrier_wait(&start);
    for (int i = 0; i < THREADS; i++)
        pthread_join(writers[i].thread, NULL);
    long long written = kgsl() - before;
    long long reported = committed();

    for (int i = 0; i < THREADS; i++)
        vkDestroyImageView(device, writers[i].view, NULL);
    vkDestroyImage(device, image, NULL);
    vkFreeMemory(device, memory, NULL);
    usleep(50000);
    long long left = kgsl() - before;
    printf("%s: size %llu, committed %lld, KGSL +%lld written, %+lld freed\n", argv[1],
           (unsigned long long)size / 1024, reported / 1024, written / 1024, left / 1024);
    // The driver takes a few pages of its own beside the image.
    bool once = written < reported + reported / 2 && left < reported / 2;
    return once ? 0 : 1;
}
