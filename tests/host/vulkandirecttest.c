// SPDX-License-Identifier: GPL-3.0-or-later
//
// The window's swapchain with images of another program's (gpu/host/vulkan_direct.c), over a real
// Vulkan driver: one that has VK_EXT_headless_surface and sync files, as Mesa's lavapipe on Linux.
// A second device stands for the app: it makes the images as a runtime does, exports their memory,
// finds out which file is which (app/xr/jni/xr_direct_vk.h) and reads the pictures. The first one
// draws as reims-vgpu does: acquire with a fence, a semaphore from its drawing to the present.
//
// Not among scripts/test-host.sh's, which run on the device: it needs a surface without a window.
//   cc -std=gnu11 -Wall tests/host/vulkandirecttest.c -o vulkandirecttest -lvulkan
//   VK_DRIVER_FILES=.../lvp_icd.json ./vulkandirecttest [validate]
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>

#define DIRECT_FILE_EXTRA (4096 + 40)  // lavapipe's: a page, and what its allocation is

// The shim's file names its own functions as Vulkan does not; only the loader's prototypes are missing in it.
#include <vulkan/vulkan.h>
#undef VK_NO_PROTOTYPES
#include "../../app/xr/jni/xr_direct_vk.h"
#include "../../gpu/host/vulkan_direct.c"

static int failures;
#define CHECK(cond) \
  do { \
    if (!(cond)) ++failures, fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
  } while (0)
#define VK(call) \
  do { \
    const VkResult r_ = (call); \
    if (r_ != VK_SUCCESS) fprintf(stderr, "%s:%d: %s: %d\n", __FILE__, __LINE__, #call, r_), exit(1); \
  } while (0)

enum { kWidth = 1024, kHeight = 512, kCount = 3 };

static VkInstance vk;
static VkPhysicalDevice gpu;
static uint32_t family;
static int complaints;

static VkBool32 VKAPI_CALL complain(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT type,
                                    const VkDebugUtilsMessengerCallbackDataEXT* d, void* context) {
  (void)severity, (void)type, (void)context;
  if (++complaints <= 12) fprintf(stderr, "validation: %s\n", d->pMessage);
  return VK_FALSE;
}

// ---- a device with its queue, one command buffer and a buffer to read into ----

struct Side {
  VkDevice device;
  VkQueue queue;
  VkCommandPool pool;
  VkCommandBuffer commands;
  VkFence done;
  VkBuffer buffer;
  VkDeviceMemory memory;
  uint32_t* pixels;
};

static uint32_t type_of(uint32_t bits, VkMemoryPropertyFlags want) {
  VkPhysicalDeviceMemoryProperties m;
  vkGetPhysicalDeviceMemoryProperties(gpu, &m);
  for (uint32_t i = 0; i < m.memoryTypeCount; ++i)
    if ((bits >> i & 1) && (m.memoryTypes[i].propertyFlags & want) == want) return i;
  exit(1);
}

static void open_side(struct Side* s, PFN_vkCreateDevice create, const char* const* names, uint32_t count) {
  const float one = 1;
  const VkDeviceQueueCreateInfo q = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family,
                                     .queueCount = 1, .pQueuePriorities = &one};
  const VkDeviceCreateInfo di = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &q,
                                 .enabledExtensionCount = count, .ppEnabledExtensionNames = names};
  VK(create(gpu, &di, NULL, &s->device));
  vkGetDeviceQueue(s->device, family, 0, &s->queue);
  const VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                      .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = family};
  VK(vkCreateCommandPool(s->device, &pi, NULL, &s->pool));
  const VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = s->pool, .commandBufferCount = 1};
  VK(vkAllocateCommandBuffers(s->device, &ai, &s->commands));
  const VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  VK(vkCreateFence(s->device, &fi, NULL, &s->done));
  const VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = kWidth * kHeight * 4, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
  VK(vkCreateBuffer(s->device, &bi, NULL, &s->buffer));
  VkMemoryRequirements need;
  vkGetBufferMemoryRequirements(s->device, s->buffer, &need);
  const VkMemoryAllocateInfo mi = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = need.size,
                                   .memoryTypeIndex = type_of(need.memoryTypeBits, 2 | 4)};
  VK(vkAllocateMemory(s->device, &mi, NULL, &s->memory));
  VK(vkBindBufferMemory(s->device, s->buffer, s->memory, 0));
  VK(vkMapMemory(s->device, s->memory, 0, VK_WHOLE_SIZE, 0, (void**)&s->pixels));
}

static void close_side(struct Side* s) {
  vkDeviceWaitIdle(s->device);
  vkDestroyBuffer(s->device, s->buffer, NULL);
  vkFreeMemory(s->device, s->memory, NULL);
  vkDestroyFence(s->device, s->done, NULL);
  vkDestroyCommandPool(s->device, s->pool, NULL);
  vkDestroyDevice(s->device, NULL);
}

static void begin(struct Side* s) {
  const VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  VK(vkBeginCommandBuffer(s->commands, &bi));
}

// ---- the app: a runtime's images ----

static struct Side app;
static struct Runtime {
  VkImage image[kCount];
  VkDeviceMemory memory[kCount];
  int file[kCount];
  uint32_t next;
  bool wrong;  // the test's: gives an image again
} runtime;

static void make_runtime(void) {
  runtime = (struct Runtime){0};
  const PFN_vkGetMemoryFdKHR file_of = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(app.device, "vkGetMemoryFdKHR");
  for (int i = 0; i < kCount; ++i) {
    const VkExternalMemoryImageCreateInfo ext = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
                                                 .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
    const VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = &ext, .imageType = VK_IMAGE_TYPE_2D,
                                  .format = DIRECT_IMAGE_FORMAT, .extent = {kWidth, kHeight, 1}, .mipLevels = 1, .arrayLayers = 1,
                                  .samples = 1, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = DIRECT_IMAGE_USAGE};
    VK(vkCreateImage(app.device, &ci, NULL, &runtime.image[i]));
    VkMemoryRequirements need;
    vkGetImageMemoryRequirements(app.device, runtime.image[i], &need);
    const VkMemoryDedicatedAllocateInfo own = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = runtime.image[i]};
    const VkExportMemoryAllocateInfo ex = {.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, .pNext = &own,
                                           .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
    const VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &ex, .allocationSize = need.size,
                                     .memoryTypeIndex = type_of(need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    VK(vkAllocateMemory(app.device, &ai, NULL, &runtime.memory[i]));
    VK(vkBindImageMemory(app.device, runtime.image[i], runtime.memory[i], 0));
    const VkMemoryGetFdInfoKHR gi = {.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, .memory = runtime.memory[i],
                                     .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
    VK(file_of(app.device, &gi, &runtime.file[i]));
    begin(&app);
    xdirect_move(app.commands, runtime.image[i], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    const struct XdirectGpu g = {gpu, app.device, app.queue, app.commands, app.done, family};
    CHECK(xdirect_run(&g));
  }
}

static void drop_runtime(void) {
  vkDeviceWaitIdle(app.device);
  for (int i = 0; i < kCount; ++i) {
    vkDestroyImage(app.device, runtime.image[i], NULL);
    vkFreeMemory(app.device, runtime.memory[i], NULL);
    if (runtime.file[i] >= 0) close(runtime.file[i]);
  }
}

// An image as the runtime's own, of `width` pixels, that is somebody else's: all of one colour, and its memory in a file.
struct Other {
  VkImage image;
  VkDeviceMemory memory;
  int file;
};
static struct Other make_other(uint32_t width, uint32_t rgba) {
  struct Other o;
  const PFN_vkGetMemoryFdKHR file_of = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(app.device, "vkGetMemoryFdKHR");
  const VkExternalMemoryImageCreateInfo ext = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
                                               .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
  const VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = &ext, .imageType = VK_IMAGE_TYPE_2D,
                                .format = DIRECT_IMAGE_FORMAT, .extent = {width, kHeight, 1}, .mipLevels = 1, .arrayLayers = 1,
                                .samples = 1, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = DIRECT_IMAGE_USAGE};
  VK(vkCreateImage(app.device, &ci, NULL, &o.image));
  VkMemoryRequirements need;
  vkGetImageMemoryRequirements(app.device, o.image, &need);
  const VkMemoryDedicatedAllocateInfo own = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = o.image};
  const VkExportMemoryAllocateInfo ex = {.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, .pNext = &own,
                                         .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
  const VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &ex, .allocationSize = need.size,
                                   .memoryTypeIndex = type_of(need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
  VK(vkAllocateMemory(app.device, &ai, NULL, &o.memory));
  VK(vkBindImageMemory(app.device, o.image, o.memory, 0));
  const VkMemoryGetFdInfoKHR gi = {.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, .memory = o.memory,
                                   .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
  VK(file_of(app.device, &gi, &o.file));
  const VkClearColorValue flat = {.float32 = {(rgba & 255) / 255.f, (rgba >> 8 & 255) / 255.f, (rgba >> 16 & 255) / 255.f,
                                              (rgba >> 24) / 255.f}};
  const VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  begin(&app);
  xdirect_move(app.commands, o.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  vkCmdClearColorImage(app.commands, o.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &flat, 1, &all);
  xdirect_move(app.commands, o.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  const struct XdirectGpu g = {gpu, app.device, app.queue, app.commands, app.done, family};
  CHECK(xdirect_run(&g));
  return o;
}
// The colour of all of it: 0xffffffff where it is not one.
static uint32_t colour_of_other(const struct Other* o, uint32_t width) {
  begin(&app);
  xdirect_move(app.commands, o->image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  const VkBufferImageCopy at = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {width, kHeight, 1}};
  vkCmdCopyImageToBuffer(app.commands, o->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, app.buffer, 1, &at);
  xdirect_move(app.commands, o->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  const struct XdirectGpu g = {gpu, app.device, app.queue, app.commands, app.done, family};
  CHECK(xdirect_run(&g));
  for (uint32_t k = 1; k < width * kHeight; ++k)
    if (app.pixels[k] != app.pixels[0]) return 0xffffffffu;
  return app.pixels[0];
}
static void drop_other(struct Other* o) {
  vkDestroyImage(app.device, o->image, NULL);
  vkFreeMemory(app.device, o->memory, NULL);
  close(o->file);
}

static VkImage take(void* context, uint32_t* index) {
  (void)context;
  *index = runtime.wrong ? 0 : runtime.next % kCount;
  return runtime.image[*index];
}
static bool give(void* context) { return (void)context, ++runtime.next, true; }

// The colour of all of image `i`, read after `fence` (which is taken): 0xffffffff where it is not one.
static uint32_t colour_of(uint32_t i, int fence) {
  VkSemaphore wait;
  const VkSemaphoreCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  VK(vkCreateSemaphore(app.device, &si, NULL, &wait));
  if (fence >= 0) {
    const PFN_vkImportSemaphoreFdKHR import = (PFN_vkImportSemaphoreFdKHR)vkGetDeviceProcAddr(app.device, "vkImportSemaphoreFdKHR");
    const VkImportSemaphoreFdInfoKHR in = {.sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR, .semaphore = wait,
                                           .flags = VK_SEMAPHORE_IMPORT_TEMPORARY_BIT,
                                           .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT, .fd = fence};
    VK(import(app.device, &in));
  }
  begin(&app);
  xdirect_move(app.commands, runtime.image[i], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  const VkBufferImageCopy at = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {kWidth, kHeight, 1}};
  vkCmdCopyImageToBuffer(app.commands, runtime.image[i], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, app.buffer, 1, &at);
  xdirect_move(app.commands, runtime.image[i], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  VK(vkEndCommandBuffer(app.commands));
  const VkPipelineStageFlags all = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
  const VkSubmitInfo s = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = fence >= 0, .pWaitSemaphores = &wait,
                          .pWaitDstStageMask = &all, .commandBufferCount = 1, .pCommandBuffers = &app.commands};
  VK(vkQueueSubmit(app.queue, 1, &s, app.done));
  VK(vkWaitForFences(app.device, 1, &app.done, VK_TRUE, UINT64_MAX));
  VK(vkResetFences(app.device, 1, &app.done));
  vkDestroySemaphore(app.device, wait, NULL);
  for (uint32_t k = 1; k < kWidth * kHeight; ++k)
    if (app.pixels[k] != app.pixels[0]) return 0xffffffffu;
  return app.pixels[0];
}

// ---- gpu-host: the display's side, and the library's window ----

static const struct IdroidDirect* direct;
static struct {
  uint32_t set, index;
  int fence, times;
  bool hidden;
  uint32_t sequence;
} came;
static char said[256];

static void say(const char* fmt, ...) {
  va_list a;
  va_start(a, fmt);
  vsnprintf(said, sizeof said, fmt, a);
  va_end(a);
  if (getenv("SAY")) puts(said);
}
static void picture(void* context, uint32_t set_, uint32_t index, int fence) {
  CHECK(context == &came);
  if (came.hidden) {
    if (fence >= 0) close(fence);
    direct->not_sent();
    return;
  }
  came.set = set_, came.index = index, came.fence = fence, ++came.times;
  direct->sent(++came.sequence, 1);
}

static struct Side lib;
#define FN(name) PFN_##name name##_
static struct {
  FN(vkCreateSwapchainKHR);
  FN(vkDestroySwapchainKHR);
  FN(vkGetSwapchainImagesKHR);
  FN(vkAcquireNextImageKHR);
  FN(vkQueuePresentKHR);
} fn;
static VkSurfaceKHR surface;
static struct {
  VkSwapchainKHR raw;
  VkImage images[24];
  VkImageLayout returned[24];
  bool presented[24];
  VkSemaphore ready[24];
  uint32_t count, own;
  VkFence taken;
} window;

static void make_window(void) {
  VkSurfaceCapabilitiesKHR caps;
  VK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps));
  const VkSwapchainKHR old = window.raw;
  VkSwapchainCreateInfoKHR ci = {.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = surface,
                                 .minImageCount = caps.minImageCount + 1, .imageFormat = DIRECT_IMAGE_FORMAT,
                                 .imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, .imageExtent = {kWidth, kHeight},
                                 .imageArrayLayers = 1, .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                 .preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR, .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
                                 .presentMode = VK_PRESENT_MODE_FIFO_KHR, .clipped = VK_TRUE, .oldSwapchain = old};
  VK(fn.vkCreateSwapchainKHR_(lib.device, &ci, NULL, &window.raw));
  vkDeviceWaitIdle(lib.device);
  for (uint32_t i = 0; i < window.count; ++i) vkDestroySemaphore(lib.device, window.ready[i], NULL);
  if (old) fn.vkDestroySwapchainKHR_(lib.device, old, NULL);
  VK(fn.vkGetSwapchainImagesKHR_(lib.device, window.raw, &window.count, NULL));
  CHECK(window.count <= 24);
  VK(fn.vkGetSwapchainImagesKHR_(lib.device, window.raw, &window.count, window.images));
  VK(((PFN_vkGetSwapchainImagesKHR)vkGetDeviceProcAddr(lib.device, "vkGetSwapchainImagesKHR"))(lib.device, window.raw, &window.own, NULL));
  const VkSemaphoreCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  for (uint32_t i = 0; i < window.count; ++i) {
    VK(vkCreateSemaphore(lib.device, &si, NULL, &window.ready[i]));
    window.presented[i] = false;
    window.returned[i] = idroid_direct_return_layout(lib.device, window.images[i]);
    CHECK(window.returned[i] == (i < window.own ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL));
  }
}

static VkResult next_image(uint32_t* index) {
  const VkResult r = fn.vkAcquireNextImageKHR_(lib.device, window.raw, UINT64_MAX, VK_NULL_HANDLE, window.taken, index);
  if (r != VK_SUCCESS) return r;
  VK(vkWaitForFences(lib.device, 1, &window.taken, VK_TRUE, UINT64_MAX));
  VK(vkResetFences(lib.device, 1, &window.taken));
  return r;
}

// Paints image `index` or keeps its last picture, then presents it.
static VkResult paint(uint32_t index, uint32_t rgba, bool keep) {
  VK(vkWaitForFences(lib.device, 1, &lib.done, VK_TRUE, UINT64_MAX));
  VK(vkResetFences(lib.device, 1, &lib.done));
  begin(&lib);
  VkClearColorValue c;
  for (int k = 0; k < 4; ++k) c.float32[k] = (rgba >> (8 * k) & 255) / 255.0f;
  const VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  const VkImageLayout old = window.presented[index] ? window.returned[index] : VK_IMAGE_LAYOUT_UNDEFINED;
  xdirect_move(lib.commands, window.images[index], old, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  if (!keep) vkCmdClearColorImage(lib.commands, window.images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &c, 1, &all);
  window.presented[index] = true;
  xdirect_move(lib.commands, window.images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
  VK(vkEndCommandBuffer(lib.commands));
  const VkSubmitInfo s = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &lib.commands,
                          .signalSemaphoreCount = 1, .pSignalSemaphores = &window.ready[index]};
  VK(vkQueueSubmit(lib.queue, 1, &s, lib.done));
  const VkPresentInfoKHR p = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1, .pWaitSemaphores = &window.ready[index],
                              .swapchainCount = 1, .pSwapchains = &window.raw, .pImageIndices = &index};
  return fn.vkQueuePresentKHR_(lib.queue, &p);
}

static VkResult show(uint32_t index, uint32_t rgba) { return paint(index, rgba, false); }

// A picture of the window's own image reached the app as a frame, as display_out.hpp tells it.
static void copied(void) {
  direct->sent(++came.sequence, 0);
  direct->arrived();
}

// Every descriptor open now.
static int open_files(void) {
  int n = 0;
  for (int fd = 0; fd < 1024; ++fd) n += fcntl(fd, F_GETFD) >= 0;
  return n;
}

int main(int argc, char** argv) {
  const bool validate = argc > 1 && !strcmp(argv[1], "validate");
  const char* const layer = "VK_LAYER_KHRONOS_validation";
  const char* const names[] = {"VK_KHR_surface", "VK_EXT_headless_surface", "VK_EXT_debug_utils"};
  const VkApplicationInfo ai = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
  const VkInstanceCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai,
                                   .enabledLayerCount = validate, .ppEnabledLayerNames = &layer,
                                   .enabledExtensionCount = validate ? 3 : 2, .ppEnabledExtensionNames = names};
  VK(vkCreateInstance(&ii, NULL, &vk));
  VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
  if (validate) {
    const VkDebugUtilsMessengerCreateInfoEXT mi = {.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
        .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT, .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT,
        .pfnUserCallback = complain};
    VK(((PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(vk, "vkCreateDebugUtilsMessengerEXT"))(vk, &mi, NULL, &messenger));
  }
  uint32_t one = 1;
  vkEnumeratePhysicalDevices(vk, &one, &gpu);
  VkPhysicalDeviceProperties props;
  vkGetPhysicalDeviceProperties(gpu, &props);
  const VkHeadlessSurfaceCreateInfoEXT hi = {.sType = VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT};
  VK(((PFN_vkCreateHeadlessSurfaceEXT)vkGetInstanceProcAddr(vk, "vkCreateHeadlessSurfaceEXT"))(vk, &hi, NULL, &surface));

  // Not asked for, every function is the loader's.
  const PFN_vkVoidFunction plain = vkGetInstanceProcAddr(vk, "vkCreateDevice");
  CHECK(vulkan_direct_function(vkGetInstanceProcAddr, vk, "vkCreateDevice", plain) == plain);

  const struct IdroidDirectHost display = {say, &came, picture};
  direct = idroid_vulkan_direct(&display);
  const char* const theirs[] = {VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME, VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME};
  open_side(&app, vkCreateDevice, theirs, 2);
  // The library asks for the swapchain alone; the rest is added for it.
  const char* const ours_[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
  open_side(&lib, (PFN_vkCreateDevice)vulkan_direct_function(vkGetInstanceProcAddr, vk, "vkCreateDevice", plain), ours_, 1);
  CHECK(strstr(said, "can go into"));
  const PFN_vkGetDeviceProcAddr of_device = (PFN_vkGetDeviceProcAddr)vulkan_direct_function(
      vkGetInstanceProcAddr, vk, "vkGetDeviceProcAddr", vkGetInstanceProcAddr(vk, "vkGetDeviceProcAddr"));
#define GET(name) fn.name##_ = (PFN_##name)of_device(lib.device, #name)
  GET(vkCreateSwapchainKHR);
  GET(vkDestroySwapchainKHR);
  GET(vkGetSwapchainImagesKHR);
  GET(vkAcquireNextImageKHR);
  GET(vkQueuePresentKHR);
  CHECK(of_device(lib.device, "vkCreateFence") == vkGetDeviceProcAddr(lib.device, "vkCreateFence"));
  VK(vkQueueSubmit(lib.queue, 0, NULL, lib.done));
  const VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  VK(vkCreateFence(lib.device, &fi, NULL, &window.taken));

  // The window by itself: its own images, whoever asks.
  make_window();
  CHECK(window.count == window.own);
  uint32_t index;
  VK(next_image(&index));
  VK(show(index, 0xff0000ff));
  copied();
  CHECK(came.times == 0);

  // The app finds out which file is which: mixed up, and it is told apart; the images are left clear.
  make_runtime();
  const struct XdirectGpu g = {gpu, app.device, app.queue, app.commands, app.done, family};
  const struct XdirectImages images = {take, give, NULL};
  const int mixed[kCount] = {runtime.file[2], runtime.file[0], runtime.file[1]};
  int file_of[kDirectImages];
  const char* why = xdirect_find(&g, mixed, kCount, kWidth, kHeight, &images, file_of);
  CHECK(!why && file_of[0] == 1 && file_of[1] == 2 && file_of[2] == 0);
  if (why) puts(why);
  for (uint32_t i = 0; i < kCount; ++i) CHECK(colour_of(i, -1) == 0);
  // The same file twice, an image that comes twice, and files of another size are no set.
  const int twice[kCount] = {runtime.file[0], runtime.file[0], runtime.file[1]};
  CHECK(xdirect_find(&g, twice, kCount, kWidth, kHeight, &images, file_of));
  runtime.wrong = true;
  CHECK(xdirect_find(&g, mixed, kCount, kWidth, kHeight, &images, file_of));
  runtime.wrong = false, runtime.next = 0;
  CHECK(xdirect_find(&g, mixed, kCount, kWidth * 2, kHeight, &images, file_of));

  // More new files than images, as when gpu-host's own pictures come into the process while the swapchain is made:
  // the images' files are told from the others by reading. A file of the images' size that is somebody else's keeps
  // every byte, one of another size is not opened, and the images are left clear.
  struct Other same = make_other(kWidth, 0xff336699), narrow = make_other(kWidth / 2, 0xff112233);
  const int many[5] = {same.file, runtime.file[1], narrow.file, runtime.file[2], runtime.file[0]};
  const int place_of[kCount] = {4, 1, 3};  // of image i's file in `many`
  int chosen[kDirectImages];
  uint32_t fit = 0;
  const uint32_t first = runtime.next % kCount;
  why = xdirect_choose(&g, many, 5, kCount, kWidth, kHeight, &images, chosen, &fit);
  CHECK(!why && fit == 4);
  if (why) puts(why);
  for (uint32_t k = 0; !why && k < kCount; ++k) CHECK(chosen[k] == place_of[(first + k) % kCount]);
  CHECK(colour_of_other(&same, kWidth) == 0xff336699 && colour_of_other(&narrow, kWidth / 2) == 0xff112233);
  for (uint32_t i = 0; i < kCount; ++i) CHECK(colour_of(i, -1) == 0);
  // What it chose is a set for the painting, which then says which is which.
  int own[kCount];
  for (uint32_t k = 0; k < kCount; ++k) own[k] = many[why ? 0 : chosen[k]];
  runtime.next = 0;
  why = xdirect_find(&g, own, kCount, kWidth, kHeight, &images, file_of);
  CHECK(!why);
  for (uint32_t i = 0; !why && i < kCount; ++i) CHECK(own[file_of[i]] == runtime.file[i]);
  CHECK(colour_of_other(&same, kWidth) == 0xff336699);
  // An image whose file is not among them, too few of the size, and an image that shows in two files: no choice, and
  // still nothing written to the others.
  const int without[4] = {same.file, runtime.file[1], narrow.file, runtime.file[2]};
  runtime.next = 0;
  CHECK(xdirect_choose(&g, without, 4, kCount, kWidth, kHeight, &images, chosen, &fit) && fit == 3);
  const int short_of[4] = {narrow.file, runtime.file[1], -1, runtime.file[2]};
  CHECK(xdirect_choose(&g, short_of, 4, kCount, kWidth, kHeight, &images, chosen, &fit) && fit == 2);
  const int doubled[4] = {runtime.file[0], runtime.file[0], runtime.file[1], runtime.file[2]};
  runtime.next = 0;
  CHECK(xdirect_choose(&g, doubled, 4, kCount, kWidth, kHeight, &images, chosen, &fit) && fit == 4);
  CHECK(xdirect_choose(&g, many, 5, kDirectImages + 1, kWidth, kHeight, &images, chosen, &fit));
  CHECK(xdirect_choose(&g, many, 2, kCount, kWidth, kHeight, &images, chosen, &fit));
  CHECK(colour_of_other(&same, kWidth) == 0xff336699 && colour_of_other(&narrow, kWidth / 2) == 0xff112233);
  for (uint32_t i = 0; i < kCount; ++i) CHECK(colour_of(i, -1) == 0);
  runtime.next = 0;
  drop_other(&same), drop_other(&narrow);

  // Another driver's files are not opened, and the window stays as it is.
  uint8_t uuids[32];
  VkPhysicalDeviceIDProperties id = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
  VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &id};
  vkGetPhysicalDeviceProperties2(gpu, &p2);
  memcpy(uuids, id.deviceUUID, 16), memcpy(uuids + 16, id.driverUUID, 16);
  uuids[17] ^= 1;
  direct->set(7, kCount, kWidth, kHeight, runtime.file, uuids);
  CHECK(strstr(said, "another driver"));
  VK(next_image(&index));
  VK(show(index, 0xff00ff00));
  copied();
  uuids[17] ^= 1;

  // Told of the images, the window is out of date once, and has them after that.
  direct->set(7, kCount, kWidth, kHeight, runtime.file, uuids);
  CHECK(next_image(&index) == VK_ERROR_OUT_OF_DATE_KHR);
  make_window();
  CHECK(window.count == window.own + kCount);
  uint32_t few = window.count - 1;
  CHECK(fn.vkGetSwapchainImagesKHR_(lib.device, window.raw, &few, (VkImage[24]){0}) == VK_INCOMPLETE && few == window.count - 1);

  // Nothing offered: the window's own.
  VK(next_image(&index));
  CHECK(index < window.own);
  // One offered now is not for the picture that is on its way as a frame, and that voids it.
  CHECK(direct->offer(7, 1, came.sequence));
  VK(show(index, 0xff0000ff));
  CHECK(came.times == 0);
  copied();
  VK(next_image(&index));
  CHECK(index < window.own);
  VK(show(index, 0xff0000ff));
  // It is still in the window's queue: an offer waits until it is through.
  CHECK(direct->offer(7, 1, came.sequence));
  VK(next_image(&index));
  CHECK(index < window.own);
  VK(show(index, 0xff0000ff));
  copied(), copied();
  CHECK(!direct->offer(7, 1, came.sequence - 1));  // an app that has not had the last frame
  CHECK(!direct->offer(6, 1, came.sequence) && !direct->offer(7, kCount, came.sequence));

  // Picture after picture into the app's images, each read there once its fence says so.
  const int files = open_files();
  for (uint32_t k = 0; k < 60; ++k) {
    const uint32_t colour = 0xff000000u | (k * 4 + 3) | (255 - k * 4) << 8 | (k * 7 % 256) << 16;
    CHECK(direct->offer(7, k % kCount, came.sequence));
    VK(next_image(&index));
    CHECK(index == window.own + k % kCount);
    if (!k) CHECK(!idroid_direct_handoff(1200, 1));  // still taken, do not pause its producer
    VK(paint(index, colour, k == kCount));  // the first delivered picture comes back intact
    if (!k) {
      CHECK(idroid_direct_handoff(1200, 1));  // frame and fence handed off
      CHECK(idroid_direct_handoff(0, 0));
    }
    CHECK(came.times == (int)k + 1 && came.set == 7 && came.index == k % kCount);
    CHECK(colour_of(k % kCount, came.fence) == (k == kCount ? 0xff00ff03u : colour));
  }
  CHECK(open_files() <= files + kCount);  // a fence for each image at most

  // One that nothing shows: the offer stays, and the next picture goes there, after the GPU's last work in it.
  CHECK(direct->offer(7, 0, came.sequence));
  VK(next_image(&index));
  came.hidden = true;
  VK(show(index, 0xff112233));
  came.hidden = false;
  VK(next_image(&index));
  CHECK(index == window.own);
  VK(paint(index, 0, true));
  CHECK(came.times == 61 && colour_of(0, came.fence) == 0xff112233);

  // An image taken when the window's are made again is the app's offer still.
  CHECK(direct->offer(7, 2, came.sequence));
  VK(next_image(&index));
  CHECK(index == window.own + 2);
  make_window();
  CHECK(window.count == window.own + kCount);
  VK(next_image(&index));
  CHECK(index == window.own + 2);
  // The app goes while it is drawn into: nobody is told, and the window is itself again.
  direct->relinked();
  came.sequence = 0;
  VK(show(index, 0xff777777));
  CHECK(came.times == 61);
  CHECK(next_image(&index) == VK_ERROR_OUT_OF_DATE_KHR);
  make_window();
  CHECK(window.count == window.own);
  VK(next_image(&index));
  VK(show(index, 0xff0000ff));
  copied();

  // Images of another size than the window's: said once, and nothing is made again.
  direct->set(2, kCount, kWidth, kHeight / 2, runtime.file, uuids);
  VK(next_image(&index));
  CHECK(strstr(said, "another size"));
  VK(show(index, 0xff0000ff));
  copied();
  VK(next_image(&index));
  VK(show(index, 0xff0000ff));
  copied();

  // Files that do not open are said once, and the window goes on without.
  int broken[2];
  CHECK(pipe(broken) == 0);
  direct->set(1, 2, kWidth, kHeight, broken, uuids);
  CHECK(next_image(&index) == VK_ERROR_OUT_OF_DATE_KHR);
  make_window();
  CHECK(strstr(said, "its memory has another size") && window.count == window.own);
  VK(next_image(&index));
  VK(show(index, 0xff0000ff));
  copied();
  close(broken[0]), close(broken[1]);

  // The next app's images, by the number the last one had.
  drop_runtime();
  make_runtime();
  direct->set(7, kCount, kWidth, kHeight, runtime.file, uuids);
  CHECK(next_image(&index) == VK_ERROR_OUT_OF_DATE_KHR);
  make_window();
  CHECK(direct->offer(7, 1, came.sequence));
  VK(next_image(&index));
  VK(show(index, 0xff0a0b0c));
  CHECK(came.times == 62 && colour_of(1, came.fence) == 0xff0a0b0c);

  vkDeviceWaitIdle(lib.device);
  for (uint32_t i = 0; i < window.count; ++i) vkDestroySemaphore(lib.device, window.ready[i], NULL);
  fn.vkDestroySwapchainKHR_(lib.device, window.raw, NULL);
  CHECK(!chains);
  vkDestroyFence(lib.device, window.taken, NULL);
  close_side(&lib);
  drop_runtime();
  close_side(&app);
  vkDestroySurfaceKHR(vk, surface, NULL);
  if (messenger)
    ((PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(vk, "vkDestroyDebugUtilsMessengerEXT"))(vk, messenger, NULL);
  vkDestroyInstance(vk, NULL);
  if (failures || complaints) return fprintf(stderr, "vulkandirecttest: %d failed, %d validation errors\n", failures, complaints), 1;
  printf("vulkandirecttest: ok on %s%s\n", props.deviceName, validate ? ", validated" : "");
  return 0;
}
