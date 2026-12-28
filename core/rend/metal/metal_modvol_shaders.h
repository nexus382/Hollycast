// Copyright 2025 flyinghead
// Copyright 2026 The Hollycast Authors
// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

inline constexpr const char *metalModifierShaderSource = R"MSL(
#include <metal_stdlib>
using namespace metal;
struct U { float4x4 matrix; float4 clip, values; uint4 flags; };
struct V { float4 position [[position]]; float z; };
vertex V modifierVertex(uint i [[vertex_id]], const device packed_float3 *vertices [[buffer(0)]],
                        constant U& u [[buffer(1)]]) {
    float4 p = u.matrix * float4(float3(vertices[i]), 1.0);
    float s = u.flags.y ? 1.0 / max(1.0, max(abs(p.x), abs(p.y))) : 1.0;
    return { float4(p.xy * s, 0.0, s), p.z * s };
}
vertex V modifierNaomi2Vertex(uint i [[vertex_id]], const device packed_float3 *vertices [[buffer(0)]],
                              constant U& u [[buffer(1)]], constant float4x4 *matrices [[buffer(2)]]) {
    float4 eye = matrices[0] * float4(float3(vertices[i]), 1.0);
    // Keep volume vertices in front of the eye before the perspective divide.
    eye.z = min(eye.z, -0.001);
    float4 clip = matrices[1] * eye;
    float4 p = u.matrix * float4(clip.xy / clip.w, 1.0 / clip.w, 1.0);
    return { float4(p.xy, 0.0, 1.0), p.z };
}
vertex V shadowVertex(uint i [[vertex_id]]) {
    float2 positions[4] = { float2(-1,-1), float2(1,-1), float2(-1,1), float2(1,1) };
    return { float4(positions[i],0,1), 0 };
}
struct F { float4 color [[color(0)]]; float depth [[depth(any)]]; };
fragment F modifierFragment(V in [[stage_in]], constant U& u [[buffer(1)]]) {
    if (u.flags.x && all(in.position.xy >= u.clip.xy) && all(in.position.xy < u.clip.zw))
        discard_fragment();
    float z = u.flags.y ? in.z * in.position.w : in.z;
    return { float4(0,0,0,u.values.x), log2(1.0 + max(100000.0 * z, -0.999999)) / 34.0 };
}
)MSL";
