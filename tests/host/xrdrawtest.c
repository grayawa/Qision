// SPDX-License-Identifier: GPL-3.0-or-later
//
// The app's drawing of a picture into the runtime's image (app/xr/jni/xr_draw.h), over a real Vulkan driver, such as
// Mesa's lavapipe: every byte must arrive as it was. A UNORM image stands for gpu-host's buffer, an sRGB one, or a
// UNORM one, for the runtime's.
//
// Not among scripts/test-host.sh's, which run on the device: it needs nothing of Android.
//   cc -std=gnu11 -Wall tests/host/xrdrawtest.c -o xrdrawtest -lvulkan
//   VK_DRIVER_FILES=.../lvp_icd.json ./xrdrawtest [validate]
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../app/xr/jni/xr_draw.h"

#define VK(call) \
  do { \
    const VkResult r_ = (call); \
    if (r_ != VK_SUCCESS) fprintf(stderr, "%s:%d: %s: %d\n", __FILE__, __LINE__, #call, r_), exit(1); \
  } while (0)

enum { kWidth = 1024, kHeight = 600, kBytes = kWidth * kHeight * 4 };

static VkPhysicalDevice gpu;
static VkDevice device;
static VkQueue queue;
static VkCommandBuffer commands;
static uint32_t* pixels;  // of `buffer`
static VkBuffer buffer;
static int failures, complaints;

static VkBool32 VKAPI_CALL complain(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT type,
                                    const VkDebugUtilsMessengerCallbackDataEXT* d, void* context) {
  (void)severity, (void)type, (void)context;
  if (++complaints <= 12) fprintf(stderr, "validation: %s\n", d->pMessage);
  return VK_FALSE;
}

// Every value of each channel with every alpha, then noise.
static uint32_t pattern(uint32_t i) {
  const uint32_t x = i % kWidth, y = i / kWidth;
  return y < 256 ? (x & 255) << (x >> 8) * 8 % 24 | y << 24 : (i * 2654435761u) ^ (i >> 7);
}

static VkDeviceMemory memory(VkMemoryRequirements need, VkMemoryPropertyFlags want) {
  VkPhysicalDeviceMemoryProperties m;
  vkGetPhysicalDeviceMemoryProperties(gpu, &m);
  for (uint32_t i = 0; i < m.memoryTypeCount; ++i)
    if ((need.memoryTypeBits >> i & 1) && (m.memoryTypes[i].propertyFlags & want) == want) {
      const VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = need.size, .memoryTypeIndex = i};
      VkDeviceMemory got;
      VK(vkAllocateMemory(device, &ai, NULL, &got));
      return got;
    }
  exit(1);
}

static VkImage image(VkFormat format, VkImageCreateFlags flags, VkImageUsageFlags usage, VkDeviceMemory* its) {
  const VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .flags = flags, .imageType = VK_IMAGE_TYPE_2D,
                                .format = format, .extent = {kWidth, kHeight, 1}, .mipLevels = 1, .arrayLayers = 1,
                                .samples = 1, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage};
  VkImage i;
  VK(vkCreateImage(device, &ci, NULL, &i));
  VkMemoryRequirements need;
  vkGetImageMemoryRequirements(device, i, &need);
  *its = memory(need, 0);
  VK(vkBindImageMemory(device, i, *its, 0));
  return i;
}

static void turn(VkImage i, VkImageLayout from, VkImageLayout to) {
  const VkAccessFlags all = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  const VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = all, .dstAccessMask = all,
                                  .oldLayout = from, .newLayout = to, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                  .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = i,
                                  .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
  vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}

static void begin(void) {
  const VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  VK(vkBeginCommandBuffer(commands, &bi));
}
static void finish(void) {
  VK(vkEndCommandBuffer(commands));
  const VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &commands};
  VK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
  VK(vkQueueWaitIdle(queue));
}

static void draws_into(VkFormat format, const char* name) {
  const VkBufferImageCopy whole = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {kWidth, kHeight, 1}};
  VkDeviceMemory from_memory, to_memory;
  const VkImage from = image(VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
                             VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &from_memory);
  // As the runtime makes it for the app: its format does not change.
  const VkImage to = image(format, 0, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &to_memory);
  struct Xdraw d;
  if (!xdraw_open(&d, device, format)) fprintf(stderr, "%s: cannot draw\n", name), exit(1);
  const VkImageView read = xdraw_view(&d, from), written = xdraw_view(&d, to);
  const VkFramebuffer target = xdraw_target(&d, written, kWidth, kHeight);
  // The second time with another set, and only a part: the rest keeps what it had.
  const VkExtent2D part = {700, 500};
  for (int pass = 0; pass < 2; ++pass) {
    for (uint32_t i = 0; i < kWidth * kHeight; ++i) pixels[i] = pass ? ~pattern(i) : pattern(i);
    begin();
    turn(from, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vkCmdCopyBufferToImage(commands, buffer, from, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &whole);
    turn(from, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    turn(to, pass ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    xdraw_picture(&d, commands, pass, read, target, pass ? part : (VkExtent2D){kWidth, kHeight});
    turn(to, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    finish();
    memset(pixels, 0x55, kBytes);
    begin();
    vkCmdCopyImageToBuffer(commands, to, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &whole);
    finish();
    int wrong = 0;
    for (uint32_t i = 0; i < kWidth * kHeight; ++i) {
      const bool again = pass && i % kWidth < part.width && i / kWidth < part.height;
      const uint32_t want = again ? ~pattern(i) : pattern(i);
      if (pixels[i] != want && !wrong++) fprintf(stderr, "%s, pass %d, %u %u: %08x, not %08x\n", name, pass, i % kWidth, i / kWidth, pixels[i], want);
    }
    if (wrong) ++failures, fprintf(stderr, "%s, pass %d: %d pixels are wrong\n", name, pass, wrong);
  }
  vkDestroyFramebuffer(device, target, NULL);
  vkDestroyImageView(device, read, NULL);
  vkDestroyImageView(device, written, NULL);
  xdraw_close(&d);
  if (d.device) ++failures;
  vkDestroyImage(device, from, NULL), vkFreeMemory(device, from_memory, NULL);
  vkDestroyImage(device, to, NULL), vkFreeMemory(device, to_memory, NULL);
}

int main(int argc, char** argv) {
  const bool validate = argc > 1 && !strcmp(argv[1], "validate");
  const char* layer = "VK_LAYER_KHRONOS_validation";
  const char* utils = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
  const VkDebugUtilsMessengerCreateInfoEXT mi = {
      .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
      .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT,
      .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT, .pfnUserCallback = complain};
  const VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1};
  const VkInstanceCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pNext = validate ? &mi : NULL,
                                   .pApplicationInfo = &app, .enabledLayerCount = validate, .ppEnabledLayerNames = &layer,
                                   .enabledExtensionCount = validate, .ppEnabledExtensionNames = &utils};
  VkInstance vk;
  VK(vkCreateInstance(&ii, NULL, &vk));
  VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
  if (validate) VK(((PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(vk, "vkCreateDebugUtilsMessengerEXT"))(vk, &mi, NULL, &messenger));
  uint32_t one = 1;
  if (vkEnumeratePhysicalDevices(vk, &one, &gpu) < 0 || !one) return fprintf(stderr, "no Vulkan device\n"), 1;
  VkPhysicalDeviceProperties props;
  vkGetPhysicalDeviceProperties(gpu, &props);
  VkQueueFamilyProperties family;  // the first one draws, on every driver this is run on
  one = 1;
  vkGetPhysicalDeviceQueueFamilyProperties(gpu, &one, &family);
  if (!(family.queueFlags & VK_QUEUE_GRAPHICS_BIT)) return fprintf(stderr, "the first queue does not draw\n"), 1;
  const float first = 1;
  const VkDeviceQueueCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &first};
  const VkDeviceCreateInfo di = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi};
  VK(vkCreateDevice(gpu, &di, NULL, &device));
  vkGetDeviceQueue(device, 0, 0, &queue);
  const VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
  VkCommandPool pool;
  VK(vkCreateCommandPool(device, &pi, NULL, &pool));
  const VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .commandBufferCount = 1};
  VK(vkAllocateCommandBuffers(device, &ai, &commands));
  const VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = kBytes,
                                 .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
  VK(vkCreateBuffer(device, &bi, NULL, &buffer));
  VkMemoryRequirements need;
  vkGetBufferMemoryRequirements(device, buffer, &need);
  const VkDeviceMemory mapped = memory(need, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  VK(vkBindBufferMemory(device, buffer, mapped, 0));
  VK(vkMapMemory(device, mapped, 0, VK_WHOLE_SIZE, 0, (void**)&pixels));

  draws_into(VK_FORMAT_R8G8B8A8_SRGB, "into sRGB");
  draws_into(VK_FORMAT_R8G8B8A8_UNORM, "into UNORM");
  struct Xdraw no;  // a target it has no way for
  if (xdraw_open(&no, device, VK_FORMAT_R16G16B16A16_SFLOAT) || no.device) ++failures, fprintf(stderr, "it takes half floats\n");

  vkDestroyBuffer(device, buffer, NULL);
  vkFreeMemory(device, mapped, NULL);
  vkDestroyCommandPool(device, pool, NULL);
  vkDestroyDevice(device, NULL);
  if (messenger) ((PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(vk, "vkDestroyDebugUtilsMessengerEXT"))(vk, messenger, NULL);
  vkDestroyInstance(vk, NULL);
  if (failures || complaints) return fprintf(stderr, "xrdrawtest: %d failed, %d complaints\n", failures, complaints), 1;
  printf("xrdrawtest: ok on %s%s\n", props.deviceName, validate ? ", validated" : "");
  return 0;
}
