// SPDX-License-Identifier: GPL-3.0-or-later

// vkprobe: a small vulkaninfo for an Android device, run from adb shell. Prints the Vulkan
// physical devices (name, driver, API version), the device extensions (all of them, then the
// ones metal2vulkan's floor and the GPU host name, marked present or missing), a few features
// and limits, and which AHardwareBuffer formats the system allocates for a GPU texture and
// colour attachment.
// Build: $NDK/toolchains/llvm/prebuilt/*/bin/aarch64-linux-android33-clang -O2 vkprobe.c \
//          -lvulkan -landroid -o vkprobe
#include <android/hardware_buffer.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

static const char *wanted[] = {
    // metal2vulkan floor.rs: required device extensions.
    "VK_KHR_swapchain", "VK_EXT_line_rasterization",
    // Calibrated timestamps (one of the two).
    "VK_KHR_calibrated_timestamps", "VK_EXT_calibrated_timestamps",
    // Optional extensions the runtime uses when present.
    "VK_EXT_robustness2", "VK_KHR_shader_maximal_reconvergence",
    "VK_KHR_shader_subgroup_uniform_control_flow", "VK_KHR_shader_quad_control",
    "VK_EXT_fragment_shader_interlock", "VK_EXT_shader_stencil_export",
    "VK_KHR_vertex_attribute_divisor", "VK_EXT_vertex_attribute_divisor",
    "VK_EXT_external_memory_host", "VK_KHR_external_memory_fd", "VK_KHR_external_fence_fd",
    "VK_EXT_external_memory_dma_buf", "VK_EXT_queue_family_foreign",
    "VK_KHR_external_semaphore_fd", "VK_EXT_image_drm_format_modifier",
    "VK_EXT_device_fault", "VK_EXT_pipeline_robustness", "VK_EXT_extended_dynamic_state",
    "VK_EXT_sample_locations", "VK_KHR_maintenance8",
    // Framebuffer reads (attachment feedback loop / tile image).
    "VK_EXT_attachment_feedback_loop_layout", "VK_EXT_attachment_feedback_loop_dynamic_state",
    "VK_KHR_dynamic_rendering_local_read", "VK_EXT_shader_tile_image",
    "VK_KHR_unified_image_layouts", "VK_EXT_rasterization_order_attachment_access",
    "VK_EXT_custom_border_color", "VK_EXT_border_color_swizzle",
    "VK_KHR_fragment_shader_barycentric", "VK_EXT_mesh_shader", "VK_KHR_pipeline_library",
    "VK_EXT_graphics_pipeline_library",
    // Android buffer sharing (gpu-host, the display path).
    "VK_ANDROID_external_memory_android_hardware_buffer", "VK_KHR_external_memory",
    "VK_KHR_external_semaphore", "VK_KHR_sampler_ycbcr_conversion",
    // Multiview and foveation, for the later OpenXR stages.
    "VK_KHR_multiview", "VK_EXT_fragment_density_map", "VK_EXT_fragment_density_map2",
    "VK_QCOM_fragment_density_map_offset", "VK_KHR_fragment_shading_rate",
    NULL};

static int has(VkExtensionProperties *e, uint32_t n, const char *name) {
  for (uint32_t i = 0; i < n; i++)
    if (!strcmp(e[i].extensionName, name)) return (int)e[i].specVersion;
  return 0;
}

static void ahb_formats(void) {
  static const struct { uint32_t f; const char *name; } fmts[] = {
      {AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8_UNORM"},
      {AHARDWAREBUFFER_FORMAT_R8G8B8X8_UNORM, "R8G8B8X8_UNORM"},
      {AHARDWAREBUFFER_FORMAT_R8G8B8_UNORM, "R8G8B8_UNORM"},
      {AHARDWAREBUFFER_FORMAT_R5G6B5_UNORM, "R5G6B5_UNORM"},
      {AHARDWAREBUFFER_FORMAT_R16G16B16A16_FLOAT, "R16G16B16A16_FLOAT"},
      {AHARDWAREBUFFER_FORMAT_R10G10B10A2_UNORM, "R10G10B10A2_UNORM"},
      {AHARDWAREBUFFER_FORMAT_BLOB, "BLOB"},
      {AHARDWAREBUFFER_FORMAT_D16_UNORM, "D16_UNORM"},
      {AHARDWAREBUFFER_FORMAT_D24_UNORM, "D24_UNORM"},
      {AHARDWAREBUFFER_FORMAT_D24_UNORM_S8_UINT, "D24_UNORM_S8_UINT"},
      {AHARDWAREBUFFER_FORMAT_D32_FLOAT, "D32_FLOAT"},
      {AHARDWAREBUFFER_FORMAT_D32_FLOAT_S8_UINT, "D32_FLOAT_S8_UINT"},
      {AHARDWAREBUFFER_FORMAT_S8_UINT, "S8_UINT"},
      {AHARDWAREBUFFER_FORMAT_Y8Cb8Cr8_420, "Y8Cb8Cr8_420"},
      {AHARDWAREBUFFER_FORMAT_YCbCr_P010, "YCbCr_P010"},
      {AHARDWAREBUFFER_FORMAT_R8_UNORM, "R8_UNORM"},
      {AHARDWAREBUFFER_FORMAT_R16_UINT, "R16_UINT"},
      {AHARDWAREBUFFER_FORMAT_R16G16_UINT, "R16G16_UINT"},
      {AHARDWAREBUFFER_FORMAT_R10G10B10A10_UNORM, "R10G10B10A10_UNORM"},
      {5 /* HAL_PIXEL_FORMAT_BGRA_8888 */, "B8G8R8A8_UNORM (5)"},
  };
  printf("AHardwareBuffer formats (1024x1024, GPU sampled | GPU colour output):\n");
  for (size_t i = 0; i < sizeof fmts / sizeof fmts[0]; i++) {
    int blob = fmts[i].f == AHARDWAREBUFFER_FORMAT_BLOB;
    AHardwareBuffer_Desc d = {.width = blob ? 1 << 20 : 1024, .height = 1, .layers = 1,
                              .format = fmts[i].f};
    if (!blob) d.height = 1024;
    d.usage = blob ? AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER
                   : AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE;
    int sampled = AHardwareBuffer_isSupported(&d);
    d.usage = blob ? AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER | AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN
                   : AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
                         AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER;
    int rt = AHardwareBuffer_isSupported(&d);
    printf("  %-22s sampled=%d %s=%d\n", fmts[i].name, sampled, blob ? "cpu-read" : "render",
           rt);
  }
}

int main(void) {
  uint32_t iv = 0;
  vkEnumerateInstanceVersion(&iv);
  printf("instance API %u.%u.%u\n", VK_API_VERSION_MAJOR(iv), VK_API_VERSION_MINOR(iv),
         VK_API_VERSION_PATCH(iv));
  VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                           .pApplicationName = "vkprobe", .apiVersion = VK_API_VERSION_1_3};
  VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                              .pApplicationInfo = &app};
  VkInstance inst;
  VkResult r = vkCreateInstance(&ici, NULL, &inst);
  if (r) { printf("vkCreateInstance: %d\n", r); return 1; }
  uint32_t ni = 0;
  vkEnumerateInstanceExtensionProperties(NULL, &ni, NULL);
  VkExtensionProperties *ie = calloc(ni, sizeof *ie);
  vkEnumerateInstanceExtensionProperties(NULL, &ni, ie);
  printf("instance extensions (%u):", ni);
  for (uint32_t i = 0; i < ni; i++) printf(" %s", ie[i].extensionName);
  printf("\n");

  uint32_t np = 0;
  vkEnumeratePhysicalDevices(inst, &np, NULL);
  VkPhysicalDevice *pd = calloc(np, sizeof *pd);
  vkEnumeratePhysicalDevices(inst, &np, pd);
  for (uint32_t p = 0; p < np; p++) {
    VkPhysicalDeviceDriverProperties drv = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 pr = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
                                      .pNext = &drv};
    vkGetPhysicalDeviceProperties2(pd[p], &pr);
    VkPhysicalDeviceProperties *P = &pr.properties;
    printf("\ndevice %u: %s\n", p, P->deviceName);
    printf("  vendor 0x%04x device 0x%08x type %d\n", P->vendorID, P->deviceID, P->deviceType);
    printf("  apiVersion %u.%u.%u driverVersion 0x%08x\n", VK_API_VERSION_MAJOR(P->apiVersion),
           VK_API_VERSION_MINOR(P->apiVersion), VK_API_VERSION_PATCH(P->apiVersion),
           P->driverVersion);
    printf("  driverID %d driverName \"%s\" driverInfo \"%s\" conformance %u.%u.%u.%u\n",
           drv.driverID, drv.driverName, drv.driverInfo, drv.conformanceVersion.major,
           drv.conformanceVersion.minor, drv.conformanceVersion.subminor,
           drv.conformanceVersion.patch);
    VkPhysicalDeviceLimits *L = &P->limits;
    printf("  limits: maxImageDimension2D %u maxBoundDescriptorSets %u "
           "maxPerStageDescriptorSamplers %u maxPerStageDescriptorSampledImages %u "
           "maxPerStageDescriptorStorageBuffers %u maxComputeWorkGroupInvocations %u "
           "maxColorAttachments %u maxViewports %u timestampPeriod %.3f\n",
           L->maxImageDimension2D, L->maxBoundDescriptorSets, L->maxPerStageDescriptorSamplers,
           L->maxPerStageDescriptorSampledImages, L->maxPerStageDescriptorStorageBuffers,
           L->maxComputeWorkGroupInvocations, L->maxColorAttachments, L->maxViewports,
           L->timestampPeriod);

    VkPhysicalDeviceVulkan13Features f13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features f12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &f13};
    VkPhysicalDeviceVulkan11Features f11 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .pNext = &f12};
    VkPhysicalDeviceFeatures2 f = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                   .pNext = &f11};
    vkGetPhysicalDeviceFeatures2(pd[p], &f);
    VkPhysicalDeviceFeatures *F = &f.features;
    printf("  features: robustBufferAccess %u geometryShader %u tessellationShader %u "
           "dualSrcBlend %u logicOp %u multiDrawIndirect %u depthClamp %u fillModeNonSolid %u "
           "samplerAnisotropy %u textureCompressionBC %u textureCompressionASTC_LDR %u "
           "textureCompressionETC2 %u shaderClipDistance %u imageCubeArray %u "
           "fragmentStoresAndAtomics %u vertexPipelineStoresAndAtomics %u "
           "shaderStorageImageWriteWithoutFormat %u shaderFloat64 %u shaderInt64 %u "
           "shaderInt16 %u\n",
           F->robustBufferAccess, F->geometryShader, F->tessellationShader, F->dualSrcBlend,
           F->logicOp, F->multiDrawIndirect, F->depthClamp, F->fillModeNonSolid,
           F->samplerAnisotropy, F->textureCompressionBC, F->textureCompressionASTC_LDR,
           F->textureCompressionETC2, F->shaderClipDistance, F->imageCubeArray,
           F->fragmentStoresAndAtomics, F->vertexPipelineStoresAndAtomics,
           F->shaderStorageImageWriteWithoutFormat, F->shaderFloat64, F->shaderInt64,
           F->shaderInt16);
    printf("  1.1: multiview %u shaderDrawParameters %u samplerYcbcrConversion %u "
           "storageBuffer16BitAccess %u\n",
           f11.multiview, f11.shaderDrawParameters, f11.samplerYcbcrConversion,
           f11.storageBuffer16BitAccess);
    printf("  1.2: descriptorIndexing %u bufferDeviceAddress %u timelineSemaphore %u "
           "shaderFloat16 %u shaderInt8 %u scalarBlockLayout %u "
           "runtimeDescriptorArray %u descriptorBindingPartiallyBound %u "
           "samplerFilterMinmax %u shaderOutputLayer %u shaderOutputViewportIndex %u "
           "vulkanMemoryModel %u\n",
           f12.descriptorIndexing, f12.bufferDeviceAddress, f12.timelineSemaphore,
           f12.shaderFloat16, f12.shaderInt8, f12.scalarBlockLayout, f12.runtimeDescriptorArray,
           f12.descriptorBindingPartiallyBound, f12.samplerFilterMinmax, f12.shaderOutputLayer,
           f12.shaderOutputViewportIndex, f12.vulkanMemoryModel);
    printf("  1.3: dynamicRendering %u synchronization2 %u maintenance4 %u "
           "robustImageAccess %u subgroupSizeControl %u computeFullSubgroups %u "
           "shaderDemoteToHelperInvocation %u\n",
           f13.dynamicRendering, f13.synchronization2, f13.maintenance4, f13.robustImageAccess,
           f13.subgroupSizeControl, f13.computeFullSubgroups,
           f13.shaderDemoteToHelperInvocation);

    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd[p], &mp);
    printf("  memory heaps:");
    for (uint32_t i = 0; i < mp.memoryHeapCount; i++)
      printf(" [%u] %llu MiB flags 0x%x", i,
             (unsigned long long)(mp.memoryHeaps[i].size >> 20), mp.memoryHeaps[i].flags);
    printf("\n  memory types:");
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
      printf(" [%u] heap %u flags 0x%x", i, mp.memoryTypes[i].heapIndex,
             mp.memoryTypes[i].propertyFlags);
    printf("\n");

    uint32_t nq = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(pd[p], &nq, NULL);
    VkQueueFamilyProperties *q = calloc(nq, sizeof *q);
    vkGetPhysicalDeviceQueueFamilyProperties(pd[p], &nq, q);
    for (uint32_t i = 0; i < nq; i++)
      printf("  queue family %u: flags 0x%x count %u timestampValidBits %u\n", i,
             q[i].queueFlags, q[i].queueCount, q[i].timestampValidBits);
    free(q);

    uint32_t ne = 0;
    vkEnumerateDeviceExtensionProperties(pd[p], NULL, &ne, NULL);
    VkExtensionProperties *e = calloc(ne, sizeof *e);
    vkEnumerateDeviceExtensionProperties(pd[p], NULL, &ne, e);
    printf("  device extensions (%u):\n", ne);
    for (uint32_t i = 0; i < ne; i++) printf("    %s %u\n", e[i].extensionName, e[i].specVersion);
    printf("  extensions iDroid's GPU path names:\n");
    for (const char **w = wanted; *w; w++) {
      int v = has(e, ne, *w);
      printf("    %-52s %s\n", *w, v ? "present" : "MISSING");
    }
    free(e);
  }
  free(pd);
  vkDestroyInstance(inst, NULL);
  ahb_formats();
  return 0;
}
