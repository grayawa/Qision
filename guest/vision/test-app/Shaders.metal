// SPDX-License-Identifier: GPL-3.0-or-later
#include <metal_stdlib>
using namespace metal;

struct Pose {  // as in Solid.swift
  float4x4 turn;
  float zoom, shape;
};

struct Point {
  float4 at [[position]];
  float3 normal, place;
  float around;
};

// A ring of 96 by 32 tiles, two triangles each, made from the number of the corner alone.
vertex Point ringAt(uint i [[vertex_id]], constant Pose& pose [[buffer(0)]]) {
  const uint tile = i / 6, corner = i % 6;
  const uint right = corner == 1 || corner == 2 || corner == 4, up = corner == 2 || corner == 4 || corner == 5;
  const float around = float(tile / 32 + right) / 96, tube = float(tile % 32 + up) / 32;
  const float a = around * 2 * M_PI_F, t = tube * 2 * M_PI_F;
  const float3 out = float3(cos(a), sin(a), 0);
  const float3 normal = out * cos(t) + float3(0, 0, sin(t));
  const float3 p = (pose.turn * float4(out * 0.62 + normal * 0.26, 0)).xyz;
  Point r;
  r.normal = (pose.turn * float4(normal, 0)).xyz;
  r.place = p;
  r.around = around;
  // The eye is 3 in front of it. Depth from 0 at 1 to 1 at 5.
  const float far = 3 - p.z;
  const float2 flat = p.xy * pose.zoom * 2.6 / float2(max(pose.shape, 1.0), max(1 / pose.shape, 1.0));
  r.at = float4(flat, (far - 1) * 5 / 4, far);
  return r;
}

// One lamp from above, some light from everywhere, a highlight, and twelve fields that show how it turns.
fragment float4 ringLit(Point in [[stage_in]]) {
  const float3 n = normalize(in.normal), lamp = normalize(float3(-0.5, 0.8, 0.9)), eye = normalize(float3(0, 0, 3) - in.place);
  const float3 paint = int(in.around * 12) % 2 ? float3(1.0, 0.55, 0.16) : float3(0.05, 0.55, 0.5);
  const float shine = pow(max(dot(n, normalize(lamp + eye)), 0.0), 40);
  return float4(paint * (0.18 + 0.82 * max(dot(n, lamp), 0.0)) + 0.5 * shine, 1);
}
