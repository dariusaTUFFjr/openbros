// Native OpenGL ES 3.2 fullscreen post-processing shaders (passthrough copy + AMD FidelityFX
// CAS sharpen-only + FSR 1.0 RCAS) adapted from OpenWSE2 `postfx_shaders.h` to GLSL 320 es.
//
// Designed for Battle Brothers' hand-painted 2D sprites & hex tiles when running at scaled
// phone/tablet resolutions.

#pragma once

#include <algorithm>
#include <cmath>
#include <string_view>

namespace obs::graphics {

inline constexpr std::string_view kPostVertexGles32 = R"glsl(#version 320 es
precision highp float;

out vec2 v_uv;

void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    v_uv = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)glsl";

inline constexpr std::string_view kPostCopyGles32 = R"glsl(#version 320 es
precision mediump float;

in vec2 v_uv;
out vec4 fragColor;

uniform sampler2D u_src;

void main() {
    ivec2 sz = textureSize(u_src, 0);
    ivec2 mx = max(sz - ivec2(1), ivec2(0));
    fragColor = texelFetch(u_src, clamp(ivec2(v_uv * vec2(sz)), ivec2(0), mx), 0);
}
)glsl";

// AMD FidelityFX CAS sharpen-only path ported to OpenGL ES 3.2 (`#version 320 es`).
// Copyright (c) 2017-2019 Advanced Micro Devices, Inc. (MIT License).
inline constexpr std::string_view kCasGles32 = R"glsl(#version 320 es
precision highp float;

in vec2 v_uv;
out vec4 fragColor;

uniform sampler2D u_src;
uniform float u_sharpness;

float casAprxLoSqrt(float a) {
    return uintBitsToFloat((floatBitsToUint(a) >> 1u) + 0x1fbc4639u);
}

float casAprxLoRcp(float a) {
    return uintBitsToFloat(0x7ef07ebbu - floatBitsToUint(a));
}

float casAprxMedRcp(float a) {
    float b = uintBitsToFloat(0x7ef19fffu - floatBitsToUint(a));
    return b * (-b * a + 2.0);
}

void main() {
    ivec2 sz = textureSize(u_src, 0);
    ivec2 mxCoord = max(sz - ivec2(1), ivec2(0));
    ivec2 sp = ivec2(v_uv * vec2(sz));

    vec3 b = texelFetch(u_src, clamp(sp + ivec2(0, -1), ivec2(0), mxCoord), 0).rgb;
    vec3 d = texelFetch(u_src, clamp(sp + ivec2(-1, 0), ivec2(0), mxCoord), 0).rgb;
    vec4 ee = texelFetch(u_src, clamp(sp, ivec2(0), mxCoord), 0);
    vec3 e = ee.rgb;
    vec3 f = texelFetch(u_src, clamp(sp + ivec2(1, 0), ivec2(0), mxCoord), 0).rgb;
    vec3 h = texelFetch(u_src, clamp(sp + ivec2(0, 1), ivec2(0), mxCoord), 0).rgb;

    float mnG = min(min(min(d.g, e.g), f.g), min(b.g, h.g));
    float mxG = max(max(max(d.g, e.g), f.g), max(b.g, h.g));

    float rcpMG = casAprxLoRcp(max(mxG, 1e-4));
    float ampG = clamp(min(mnG, 1.0 - mxG) * rcpMG, 0.0, 1.0);
    ampG = casAprxLoSqrt(ampG);

    float peak = -1.0 / mix(8.0, 5.0, clamp(u_sharpness, 0.0, 1.0));
    float wG = ampG * peak;
    float rcpWeight = casAprxMedRcp(1.0 + 4.0 * wG);

    vec3 pix = clamp((b * wG + d * wG + f * wG + h * wG + e) * rcpWeight, 0.0, 1.0);
    fragColor = vec4(pix, ee.a);
}
)glsl";

// AMD FidelityFX FSR 1.0 RCAS ported to OpenGL ES 3.2 (`#version 320 es`).
// Copyright (c) 2021 Advanced Micro Devices, Inc. (MIT License).
inline constexpr std::string_view kFsrRcasGles32 = R"glsl(#version 320 es
precision mediump float;

in vec2 v_uv;
out vec4 fragColor;

uniform mediump sampler2D u_src;
uniform mediump float u_rcas_sharp;

void main() {
    const mediump float rcasLimit = 0.25 - (1.0 / 16.0);
    const mediump float kTiny = 1.0 / 16384.0;
    ivec2 sz = textureSize(u_src, 0);
    ivec2 mx = max(sz - ivec2(1), ivec2(0));
    ivec2 sp = ivec2(v_uv * vec2(sz));

    mediump vec3 b = texelFetch(u_src, clamp(sp + ivec2(0, -1), ivec2(0), mx), 0).rgb;
    mediump vec3 d = texelFetch(u_src, clamp(sp + ivec2(-1, 0), ivec2(0), mx), 0).rgb;
    mediump vec4 ee = texelFetch(u_src, clamp(sp, ivec2(0), mx), 0);
    mediump vec3 e = ee.rgb;
    mediump vec3 f = texelFetch(u_src, clamp(sp + ivec2(1, 0), ivec2(0), mx), 0).rgb;
    mediump vec3 h = texelFetch(u_src, clamp(sp + ivec2(0, 1), ivec2(0), mx), 0).rgb;

    mediump vec3 mn4 = min(min(b, d), min(f, h));
    mediump vec3 mx4 = max(max(b, d), max(f, h));

    mediump vec3 hitMin = min(mn4, e) / max(4.0 * mx4, vec3(kTiny));
    mediump vec3 hitMax = (1.0 - max(mx4, e)) / min(4.0 * mn4 - 4.0, vec3(-kTiny));
    mediump vec3 lobeRGB = max(-hitMin, hitMax);
    mediump float lobeMax = max(lobeRGB.r, max(lobeRGB.g, lobeRGB.b));
    mediump float lobe = max(-rcasLimit, min(lobeMax, 0.0)) * u_rcas_sharp;

    mediump float rcpL = 1.0 / (4.0 * lobe + 1.0);
    mediump vec3 pix = (lobe * b + lobe * d + lobe * h + lobe * f + e) * rcpL;
    fragColor = vec4(pix, ee.a);
}
)glsl";

[[nodiscard]] inline float rcas_linear_sharpness(float sharpness_stops) noexcept {
    return std::exp2(-std::max(0.0f, sharpness_stops));
}

}  // namespace obs::graphics
