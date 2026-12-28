// SPDX-License-Identifier: GPL-3.0-or-later

// Another program's picture into an image of the runtime's, its bytes as they are, by drawing it. The picture's
// buffer is UNORM for Vulkan, the runtime's image sRGB. A vkCmdCopyImage between the two gives the same bytes, but
// PICO's driver (Adreno 840) takes 16 bytes a pixel for it, for each command buffer, for as long as that lives
// (docs/vision/memory.md). Here the picture is read through a view with the target's format: what
// reading decodes, writing encodes again, and in 8 bits each value comes back as it was.
//
// Vulkan alone, no Android and no OpenXR: tests/host/xrdrawtest.c runs it on a computer.
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

enum { kXdrawSets = 4 };

struct Xdraw {
  VkDevice device;  // null: there is none, and pictures are copied
  VkFormat format;  // the target's, and that of the view the picture is read through
  VkSampler sampler;
  VkDescriptorSetLayout sets;
  VkPipelineLayout layout;
  VkDescriptorPool pool;
  VkDescriptorSet set[kXdrawSets];  // one for each command buffer that may be at work
  VkRenderPass pass;
  VkPipeline pipeline;
};

// Both from glslangValidator -V --target-env vulkan1.0 -g0 -Os.
static const uint32_t kXdrawCorners[] = {
    // #version 450
    // void main() { gl_Position = vec4(gl_VertexIndex == 1 ? 3 : -1, gl_VertexIndex == 2 ? 3 : -1, 0, 1); }
    0x7230203, 0x10000, 0x8000b, 0x24, 0, 0x20011, 1, 0x6000b, 1, 0x4c534c47, 0x6474732e, 0x3035342e, 0, 0x3000e, 0,
    1, 0x7000f, 0, 4, 0x6e69616d, 0, 0xd, 0x11, 0x30047, 0xb, 2, 0x50048, 0xb, 0, 0xb, 0, 0x50048, 0xb, 1, 0xb, 1,
    0x50048, 0xb, 2, 0xb, 3, 0x50048, 0xb, 3, 0xb, 4, 0x40047, 0x11, 0xb, 0x2a, 0x20013, 2, 0x30021, 3, 2, 0x30016,
    6, 0x20, 0x40017, 7, 6, 4, 0x40015, 8, 0x20, 0, 0x4002b, 8, 9, 1, 0x4001c, 0xa, 6, 9, 0x6001e, 0xb, 7, 6, 0xa,
    0xa, 0x40020, 0xc, 3, 0xb, 0x4003b, 0xc, 0xd, 3, 0x40015, 0xe, 0x20, 1, 0x4002b, 0xe, 0xf, 0, 0x40020, 0x10, 1,
    0xe, 0x4003b, 0x10, 0x11, 1, 0x4002b, 0xe, 0x13, 1, 0x20014, 0x14, 0x4002b, 0xe, 0x16, 3, 0x4002b, 0xe, 0x17,
    0xffffffff, 0x4002b, 0xe, 0x1b, 2, 0x4002b, 6, 0x1f, 0, 0x4002b, 6, 0x20, 0x3f800000, 0x40020, 0x22, 3, 7,
    0x50036, 2, 4, 0, 3, 0x200f8, 5, 0x4003d, 0xe, 0x12, 0x11, 0x500aa, 0x14, 0x15, 0x12, 0x13, 0x600a9, 0xe, 0x18,
    0x15, 0x16, 0x17, 0x4006f, 6, 0x19, 0x18, 0x500aa, 0x14, 0x1c, 0x12, 0x1b, 0x600a9, 0xe, 0x1d, 0x1c, 0x16, 0x17,
    0x4006f, 6, 0x1e, 0x1d, 0x70050, 7, 0x21, 0x19, 0x1e, 0x1f, 0x20, 0x50041, 0x22, 0x23, 0xd, 0xf, 0x3003e, 0x23,
    0x21, 0x100fd, 0x10038,
};
static const uint32_t kXdrawPixel[] = {
    // #version 450
    // layout(set = 0, binding = 0) uniform sampler2D picture;
    // layout(location = 0) out vec4 colour;
    // void main() { colour = texelFetch(picture, ivec2(gl_FragCoord.xy), 0); }
    0x7230203, 0x10000, 0x8000b, 0x1a, 0, 0x20011, 1, 0x6000b, 1, 0x4c534c47, 0x6474732e, 0x3035342e, 0, 0x3000e, 0,
    1, 0x7000f, 4, 4, 0x6e69616d, 0, 9, 0x10, 0x30010, 4, 7, 0x40047, 9, 0x1e, 0, 0x40047, 0xd, 0x21, 0, 0x40047,
    0xd, 0x22, 0, 0x40047, 0x10, 0xb, 0xf, 0x20013, 2, 0x30021, 3, 2, 0x30016, 6, 0x20, 0x40017, 7, 6, 4, 0x40020,
    8, 3, 7, 0x4003b, 8, 9, 3, 0x90019, 0xa, 6, 1, 0, 0, 0, 1, 0, 0x3001b, 0xb, 0xa, 0x40020, 0xc, 0, 0xb, 0x4003b,
    0xc, 0xd, 0, 0x40020, 0xf, 1, 7, 0x4003b, 0xf, 0x10, 1, 0x40017, 0x11, 6, 2, 0x40015, 0x14, 0x20, 1, 0x40017,
    0x15, 0x14, 2, 0x4002b, 0x14, 0x17, 0, 0x50036, 2, 4, 0, 3, 0x200f8, 5, 0x4003d, 0xb, 0xe, 0xd, 0x4003d, 7,
    0x12, 0x10, 0x7004f, 0x11, 0x13, 0x12, 0x12, 0, 1, 0x4006e, 0x15, 0x16, 0x13, 0x40064, 0xa, 0x18, 0xe, 0x7005f,
    7, 0x19, 0x18, 0x16, 2, 0x17, 0x3003e, 9, 0x19, 0x100fd, 0x10038,
};

// Whether a picture of this format can be drawn into the target: the same four bytes in the same order.
static inline bool xdraw_takes(const struct Xdraw* d, VkFormat picture) {
  return d->device && (picture == VK_FORMAT_R8G8B8A8_UNORM || picture == VK_FORMAT_R8G8B8A8_SRGB);
}

// Everything it made; its views and targets are the caller's. No command buffer may use it any more.
static void xdraw_close(struct Xdraw* d) {
  if (!d->device) return;
  vkDestroyPipeline(d->device, d->pipeline, NULL);
  vkDestroyRenderPass(d->device, d->pass, NULL);
  vkDestroyDescriptorPool(d->device, d->pool, NULL);
  vkDestroyPipelineLayout(d->device, d->layout, NULL);
  vkDestroyDescriptorSetLayout(d->device, d->sets, NULL);
  vkDestroySampler(d->device, d->sampler, NULL);
  *d = (struct Xdraw){0};
}

static VkResult xdraw_make(struct Xdraw* d) {
  VkResult r;
#define XDRAW_OK(call) \
  if ((r = (call)) != VK_SUCCESS) return r
  const VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                  .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                  .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                  .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
  XDRAW_OK(vkCreateSampler(d->device, &si, NULL, &d->sampler));
  const VkDescriptorSetLayoutBinding binding = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                                VK_SHADER_STAGE_FRAGMENT_BIT, &d->sampler};
  const VkDescriptorSetLayoutCreateInfo li = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &binding};
  XDRAW_OK(vkCreateDescriptorSetLayout(d->device, &li, NULL, &d->sets));
  const VkPipelineLayoutCreateInfo pli = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &d->sets};
  XDRAW_OK(vkCreatePipelineLayout(d->device, &pli, NULL, &d->layout));
  const VkDescriptorPoolSize size = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kXdrawSets};
  const VkDescriptorPoolCreateInfo dpi = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                          .maxSets = kXdrawSets,
                                          .poolSizeCount = 1,
                                          .pPoolSizes = &size};
  XDRAW_OK(vkCreateDescriptorPool(d->device, &dpi, NULL, &d->pool));
  VkDescriptorSetLayout each[kXdrawSets];
  for (int i = 0; i < kXdrawSets; ++i) each[i] = d->sets;
  const VkDescriptorSetAllocateInfo dai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                           .descriptorPool = d->pool,
                                           .descriptorSetCount = kXdrawSets,
                                           .pSetLayouts = each};
  XDRAW_OK(vkAllocateDescriptorSets(d->device, &dai, d->set));

  // Every pixel of the area is written, so nothing of the image is loaded.
  const VkAttachmentDescription target = {.format = d->format,
                                          .samples = VK_SAMPLE_COUNT_1_BIT,
                                          .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                          .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                          .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                          .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                          .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                          .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  const VkAttachmentReference written = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  const VkSubpassDescription only = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1, .pColorAttachments = &written};
  const VkRenderPassCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
                                     .attachmentCount = 1,
                                     .pAttachments = &target,
                                     .subpassCount = 1,
                                     .pSubpasses = &only};
  XDRAW_OK(vkCreateRenderPass(d->device, &ri, NULL, &d->pass));

  VkPipelineShaderStageCreateInfo stage[2] = {{.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                               .stage = VK_SHADER_STAGE_VERTEX_BIT,
                                               .pName = "main"},
                                              {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                               .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
                                               .pName = "main"}};
  const VkShaderModuleCreateInfo corners = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                            .codeSize = sizeof kXdrawCorners,
                                            .pCode = kXdrawCorners};
  const VkShaderModuleCreateInfo pixel = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof kXdrawPixel, .pCode = kXdrawPixel};
  XDRAW_OK(vkCreateShaderModule(d->device, &corners, NULL, &stage[0].module));
  r = vkCreateShaderModule(d->device, &pixel, NULL, &stage[1].module);
  if (r != VK_SUCCESS) {
    vkDestroyShaderModule(d->device, stage[0].module, NULL);
    return r;
  }
  const VkPipelineVertexInputStateCreateInfo none = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  const VkPipelineInputAssemblyStateCreateInfo triangle = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
  const VkPipelineViewportStateCreateInfo area = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
  const VkPipelineRasterizationStateCreateInfo filled = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1};
  const VkPipelineMultisampleStateCreateInfo single = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
      .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
  const VkPipelineColorBlendAttachmentState as_is = {.colorWriteMask = 0xf};  // no blending, alpha too
  const VkPipelineColorBlendStateCreateInfo blend = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &as_is};
  const VkDynamicState later[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  const VkPipelineDynamicStateCreateInfo dynamic = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = later};
  const VkGraphicsPipelineCreateInfo gi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                           .stageCount = 2,
                                           .pStages = stage,
                                           .pVertexInputState = &none,
                                           .pInputAssemblyState = &triangle,
                                           .pViewportState = &area,
                                           .pRasterizationState = &filled,
                                           .pMultisampleState = &single,
                                           .pColorBlendState = &blend,
                                           .pDynamicState = &dynamic,
                                           .layout = d->layout,
                                           .renderPass = d->pass};
  r = vkCreateGraphicsPipelines(d->device, VK_NULL_HANDLE, 1, &gi, NULL, &d->pipeline);
  vkDestroyShaderModule(d->device, stage[0].module, NULL);
  vkDestroyShaderModule(d->device, stage[1].module, NULL);
  return r;
#undef XDRAW_OK
}

// For targets of `format`. False: it cannot be here, and pictures are to be copied.
static bool xdraw_open(struct Xdraw* d, VkDevice device, VkFormat format) {
  *d = (struct Xdraw){.device = device, .format = format};
  const VkResult r = xdraw_takes(d, format) ? xdraw_make(d) : VK_ERROR_FORMAT_NOT_SUPPORTED;
  if (r != VK_SUCCESS) xdraw_close(d);
  return r == VK_SUCCESS;
}

// The image as this reads and writes it, whatever its own format: that needs VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT.
static VkImageView xdraw_view(const struct Xdraw* d, VkImage image) {
  const VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                    .image = image,
                                    .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                    .format = d->format,
                                    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
  VkImageView view;
  return vkCreateImageView(d->device, &vi, NULL, &view) == VK_SUCCESS ? view : VK_NULL_HANDLE;
}

static VkFramebuffer xdraw_target(const struct Xdraw* d, VkImageView view, uint32_t width, uint32_t height) {
  const VkFramebufferCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
                                      .renderPass = d->pass,
                                      .attachmentCount = 1,
                                      .pAttachments = &view,
                                      .width = width,
                                      .height = height,
                                      .layers = 1};
  VkFramebuffer target;
  return vkCreateFramebuffer(d->device, &fi, NULL, &target) == VK_SUCCESS ? target : VK_NULL_HANDLE;
}

// Into the commands: the top left `area` of the picture (SHADER_READ_ONLY_OPTIMAL) into the target
// (COLOR_ATTACHMENT_OPTIMAL). No command buffer at work may use the same set.
static void xdraw_picture(const struct Xdraw* d, VkCommandBuffer cb, int set, VkImageView picture, VkFramebuffer target,
                          VkExtent2D area) {
  const VkDescriptorImageInfo read = {VK_NULL_HANDLE, picture, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  const VkWriteDescriptorSet write = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                      .dstSet = d->set[set],
                                      .descriptorCount = 1,
                                      .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                      .pImageInfo = &read};
  vkUpdateDescriptorSets(d->device, 1, &write, 0, NULL);
  const VkRect2D all = {{0, 0}, area};
  const VkViewport viewport = {0, 0, (float)area.width, (float)area.height, 0, 1};
  const VkRenderPassBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
                                    .renderPass = d->pass,
                                    .framebuffer = target,
                                    .renderArea = all};
  vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
  vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, d->pipeline);
  vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, d->layout, 0, 1, &d->set[set], 0, NULL);
  vkCmdSetViewport(cb, 0, 1, &viewport);
  vkCmdSetScissor(cb, 0, 1, &all);
  vkCmdDraw(cb, 3, 1, 0, 0);
  vkCmdEndRenderPass(cb);
}
