// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#version 450

layout (location = 0) in vec2 uv;
layout (location = 0) out vec4 color;

layout (binding = 0) uniform sampler2D texSampler;

layout (push_constant) uniform settings {
    float gamma;
    bool hdr;
    bool srgb_input;
    vec4 picture; // spartanport: x0, y0, x1, y1 of the part shown; the rest is black (cutscene bars)
} pp;

const float cutoff = 0.0031308, a = 1.055, b = 0.055, d = 12.92;
vec3 gamma(vec3 rgb) {
    return mix(
        a * pow(rgb, vec3(1.0 / (2.4 + 1.0 - pp.gamma))) - b,
        d * rgb / pp.gamma,
        lessThan(rgb, vec3(cutoff))
    );
}

// Exact inverse of gamma() at unit gamma, for buffers that are sRGB encoded but must be sampled
// through a UNORM view because Vulkan has no sRGB variant of the 10-bit format.
vec3 degamma(vec3 rgb) {
    return mix(
        pow(max(rgb + b, 0.0) / a, vec3(2.4)),
        rgb / d,
        lessThan(rgb, vec3(d * cutoff))
    );
}

vec4 fetch(vec2 at) {
    vec4 c = texture(texSampler, at);
    if (!pp.hdr && pp.srgb_input) c.rgb = degamma(c.rgb);
    return c;
}

// spartanport: supersampling. When the frame is bigger than the window (a draw size above the
// screen's), one bilinear sample per window pixel skips source pixels (shimmering edges at 1.5x).
// Instead average the whole footprint: an n x n grid of bilinear taps spread over it (n = the
// footprint in source pixels, rounded up, at most 4), each tap itself averaging 2x2 pixels, so every
// source pixel under the window pixel counts. At exactly 2x the taps land between pixel centres: a
// plain 2x2 box. Averaged in linear light (texture() decodes sRGB views; 10-bit sRGB input is
// decoded per tap).
vec4 resolve(vec2 at) {
    vec2 size = vec2(textureSize(texSampler, 0));
    vec2 footprint = vec2(length(dFdx(at) * size), length(dFdy(at) * size));
    if (footprint.x <= 1.01 && footprint.y <= 1.01) return fetch(at);
    ivec2 n = clamp(ivec2(ceil(footprint - 0.01)), ivec2(1), ivec2(4));
    vec2 step_uv = footprint / vec2(n) / size;
    vec2 first = at - step_uv * (vec2(n) - 1.0) * 0.5;
    vec4 sum = vec4(0.0);
    for (int y = 0; y < n.y; ++y)
        for (int x = 0; x < n.x; ++x)
            sum += fetch(first + step_uv * vec2(x, y));
    return sum / float(n.x * n.y);
}

void main() {
    if (any(lessThan(uv, pp.picture.xy)) || any(greaterThan(uv, pp.picture.zw))) {
        color = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    vec4 color_linear = resolve(uv);
    if (pp.hdr) {
        color = color_linear;
    } else {
        color = vec4(gamma(color_linear.rgb), color_linear.a);
    }
}
