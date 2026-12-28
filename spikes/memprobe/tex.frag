// SPDX-License-Identifier: GPL-3.0-or-later
#version 450
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 colour;
layout(set = 0, binding = 0) uniform sampler2D source;
layout(push_constant) uniform Push {
    vec4 place;  // scale.xy, offset.xy
    float alpha;
} push;
void main() {
    colour = vec4(texture(source, uv * push.place.xy + push.place.zw).rgb, push.alpha);
}
