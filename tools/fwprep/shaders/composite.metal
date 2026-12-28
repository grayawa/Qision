// SPDX-License-Identifier: GPL-3.0-or-later
//
// Pision: the functions wakeboardd composites a frame with, in place of its own of the same names
// (vision_composite.go). Theirs show the first layer of each texture; these show the layer of the eye
// whose part of the display is drawn, as visionOS draws with a layer for each eye. A texture of one
// layer is shown as theirs show it.
//
// scripts/build-composite-shader.sh makes composite.metallib of this file; both are committed, for
// fwprep is built on computers without Apple's compiler too.
#include <metal_stdlib>
using namespace metal;

struct Shown {
  float4 position [[position]];
  float2 uv;
  uint eye [[flat]];
};

// As wakeboardd fills them in, 64 bytes for up to five layers of visionOS's, the lowest first.
struct Part {
  float alpha;
  bool upside_down;
};
template <int N>
struct Parts {
  float4 below;  // what is under the lowest
  Part part[N];
};

// A triangle over the viewport. The draw of eye `e` begins at vertex 3 e (vision.go).
vertex Shown composite_N_layers_vertex_func(uint id [[vertex_id]]) {
  const uint corner = id % 3, eye = id / 3;
  Shown out = {};
  out.uv = float2(corner == 1 ? 2 : 0, corner == 2 ? 2 : 0);
  out.position = float4(2 * out.uv.x - 1, 1 - 2 * out.uv.y, 0, 1);
  out.eye = eye;
  return out;
}

template <int N>
fragment float4 composite(Shown in [[stage_in]], const device Parts<N>& parts [[buffer(0)]],
                          array<texture2d_array<float>, N> pictures [[texture(0)]]) {
  constexpr sampler smooth(filter::linear);
  float4 seen = parts.below;
  for (int i = 0; i < N; ++i) {
    const float2 at(in.uv.x, parts.part[i].upside_down ? 1 - in.uv.y : in.uv.y);
    const uint layer = min(in.eye, pictures[i].get_array_size() - 1);
    const float4 over = parts.part[i].alpha * pictures[i].sample(smooth, at, layer);
    seen = over + (1 - over.a) * seen;
  }
  return seen;
}

#define COMPOSITE(N)                                         \
  template [[host_name("composite_" #N "_layers_frag_func")]] \
  fragment float4 composite<N>(Shown, const device Parts<N>&, array<texture2d_array<float>, N>);
COMPOSITE(1)
COMPOSITE(2)
COMPOSITE(3)
COMPOSITE(4)
COMPOSITE(5)
