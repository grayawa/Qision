// SPDX-License-Identifier: GPL-3.0-or-later
//
// The way of a colour chart from a window to the display's bytes, as visionOS's pictures go it: into a 10-bit
// extended-range window, over a backdrop into an eye's picture, through the composite, and out by its codes.
// tools/colour-chart/README.md; the test of metal2vulkan's that runs it is colour_chart.rs.
#include <metal_stdlib>
using namespace metal;

struct Placed {
  float4 position [[position]];
};

vertex Placed chart_vertex(uint id [[vertex_id]]) {
  return {float4(float2(id & 1, id >> 1) * 4 - 1, 0, 1)};
}

// The chart's colours, a texel each, linear and premultiplied.
fragment float4 chart_fill(Placed in [[stage_in]], const device float4* colours [[buffer(0)]],
                           constant uint& width [[buffer(1)]]) {
  const uint2 at = uint2(in.position.xy);
  return colours[at.y * width + at.x];
}

// A picture over what is there, as RealityKit puts a window and wakeboardd a layer; and by its codes, through a view that
// decodes nothing, as gpu-host puts the display's surface into the image for the headset. `by`: where to sample, in texels.
fragment float4 chart_show(Placed in [[stage_in]], texture2d<float> picture [[texture(0)]],
                           constant float2& by [[buffer(0)]]) {
  constexpr sampler smooth(filter::linear);
  return picture.sample(smooth, (in.position.xy + by) / float2(picture.get_width(), picture.get_height()));
}
