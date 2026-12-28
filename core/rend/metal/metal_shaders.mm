// Copyright 2025 flyinghead
// Copyright 2026 The Hollycast Authors
// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later

#include "metal_shaders.h"
#include "metal_reconstruction.h"

// The vertex descriptor defines the byte layout of the shared PVR Vertex.
// Uniforms are float4/uint4 aligned on both sides of the API boundary.
const char *metalRegularShaderSource = R"MSL(
#include <metal_stdlib>
using namespace metal;
)MSL" METAL_RECONSTRUCTION_SOURCE R"MSL(
struct Uniforms {
    float4x4 matrix;
    float4 clip;
    float4 fogColor;
    float4 fogVert;
    float4 fogClampMin;
    float4 fogClampMax;
    float4 values; // alpha reference, trilinear weight, fog density, mip LOD bias
    uint4 flags; // texture, use alpha, ignore texture alpha, shading instruction
    uint4 flags2; // offset, punch-through, clip-inside, fog mode
    uint4 flags3; // color clamp, bump map, palette mode, palette base
    uint4 flags4; // gouraud, reconstruction mode, scale vertex position
};
struct VertexIn {
    float3 position [[attribute(0)]];
    float4 color [[attribute(1)]];
    float4 offset [[attribute(2)]];
    float2 uv [[attribute(3)]];
};
struct Varyings {
    float4 position [[position]];
    float4 color;
    float4 offset;
    float4 flatColor [[flat]];
    float4 flatOffset [[flat]];
    float3 uv;
};
Varyings pvrMakeVertex(VertexIn in, constant Uniforms& u) {
    Varyings out;
    float4 p = u.matrix * float4(in.position, 1.0);
    // Scale clip XY and W together to keep the same screen position.
    float s = u.flags4.z ? 1.0 / max(1.0, max(abs(p.x), abs(p.y))) : 1.0;
    out.position = float4(p.xy * s, 0.0, s);
    float z = p.z * s;
    out.color = in.color * z;
    out.offset = in.offset * z;
    out.uv = float3(in.uv * z, z);
    out.flatColor = in.color;
    out.flatOffset = in.offset;
    return out;
}
vertex Varyings pvr_vertex(VertexIn in [[stage_in]], constant Uniforms& u [[buffer(1)]]) {
    return pvrMakeVertex(in, u);
}
// Naomi 2 supplies object-space positions, normals and two sets of material
// inputs. The light table is shared by all polygons in the submitted frame.
struct N2VertexIn {
    float3 position [[attribute(0)]];
    float4 color [[attribute(1)]];
    float4 offset [[attribute(2)]];
    float2 uv [[attribute(3)]];
    float4 color1 [[attribute(4)]];
    float4 offset1 [[attribute(5)]];
    float2 uv1 [[attribute(6)]];
    float3 normal [[attribute(7)]];
};
struct N2Uniforms {
    float4x4 modelView, normal, projection;
    int2 envMapping;
    int bumpMapping, lightModel;
    float2 glossCoef;
    int2 constantColor;
};
struct N2Light {
    float4 color, direction, position;
    int parallel, routing, dmode, smode;
    int2 diffuse, specular;
    float attnDistA, attnDistB, attnAngleA, attnAngleB;
    int distAttnMode;
    int padding[3];
};
struct N2LightModel {
    N2Light lights[16];
    float4 ambientBase[2], ambientOffset[2];
    int2 ambientMaterialBase, ambientMaterialOffset;
    int lightCount, useBaseOver, bumpId1, bumpId2;
};
void n2LightMaterial(thread float4& base, thread float4& offset, int area, float3 position, float3 normal,
                     constant N2Uniforms& u, const device N2LightModel& model) {
    if (u.constantColor[area]) return;
    constexpr int specToOffset = 1, diffToOffset = 2, routeAlpha = 4, subtract = 8;
    float3 diffuse = 0.0, specular = 0.0;
    float3 reflected = reflect(normalize(position), normal);
    for (int i = 0; i < model.lightCount && i < 16; ++i) {
        const device N2Light& light = model.lights[i];
        float3 color = light.color.rgb;
        float3 direction = light.parallel ? light.direction.xyz : light.position.xyz - position;
        float3 toLight = normalize(direction);
        if (!light.parallel) {
            if (light.attnDistA != 1.0 || light.attnDistB != 0.0) {
                float d = length(direction);
                if (!light.distAttnMode) d = 1.0 / d;
                color *= saturate(d * light.attnDistB + light.attnDistA);
            }
            if (light.attnAngleA != 1.0 || light.attnAngleB != 0.0) {
                float angle = 1.0 - max(0.0, dot(toLight, light.direction.xyz));
                color *= saturate(angle * light.attnAngleB + light.attnAngleA);
            }
        }
        float strength = (light.routing & subtract) ? -2.0 : 2.0;
        if (light.diffuse[area]) {
            float factor = strength;
            if (light.dmode == 0) factor *= max(dot(normal, toLight), 0.0);
            else if (light.dmode == 1) factor *= abs(dot(normal, toLight));
            if (light.routing & routeAlpha) base.a += color.r * factor;
            else if (light.routing & diffToOffset) specular += color * factor * base.rgb;
            else diffuse += color * factor * base.rgb;
        }
        if (light.specular[area]) {
            float factor = strength;
            float cosine = dot(toLight, reflected);
            if (light.smode == 0) factor *= saturate(powr(max(cosine, 0.0), u.glossCoef[area]));
            else if (light.smode == 1) factor *= saturate(powr(abs(cosine), u.glossCoef[area]));
            if (light.routing & routeAlpha) offset.a += color.r * factor;
            else if (light.routing & specToOffset) specular += color * factor * offset.rgb;
            else diffuse += color * factor * offset.rgb;
        }
    }
    base.rgb = diffuse + model.ambientBase[area].rgb * (model.ambientMaterialBase[area] ? base.rgb : float3(1.0));
    offset.rgb = specular + model.ambientOffset[area].rgb * (model.ambientMaterialOffset[area] ? offset.rgb : float3(1.0));
    if (model.useBaseOver) offset += max(base - 1.0, 0.0);
    base = saturate(base);
    offset = saturate(offset);
}
N2VertexIn transformNaomi2(N2VertexIn in, constant N2Uniforms& u, const device N2LightModel* lights,
                           bool textured, bool twoVolumes) {
    float4 eye = u.modelView * float4(in.position, 1.0);
    float3 normal = normalize(float3x3(u.normal[0].xyz, u.normal[1].xyz, u.normal[2].xyz) * in.normal);
    if (!u.bumpMapping) {
        n2LightMaterial(in.color, in.offset, 0, eye.xyz, normal, u, lights[u.lightModel]);
        if (!textured) in.color += in.offset;
        if (twoVolumes) {
            n2LightMaterial(in.color1, in.offset1, 1, eye.xyz, normal, u, lights[u.lightModel]);
            if (!textured) in.color1 += in.offset1;
        }
    }
    if (u.envMapping.x) in.uv = saturate(in.uv + normal.xy * 0.5 + 0.5);
    if (twoVolumes && u.envMapping.y) in.uv1 = saturate(in.uv1 + normal.xy * 0.5 + 0.5);
    float4 p = u.projection * eye;
    // The shared PVR path expects screen coordinates and reciprocal depth.
    in.position = float3(p.xy / p.w, 1.0 / p.w);
    return in;
}
vertex Varyings pvr_naomi2_vertex(N2VertexIn input [[stage_in]], constant Uniforms& u [[buffer(1)]],
                                  constant N2Uniforms& n2 [[buffer(2)]], const device N2LightModel* lights [[buffer(3)]]) {
    N2VertexIn v = transformNaomi2(input, n2, lights, u.flags.x != 0, false);
    return pvrMakeVertex(VertexIn{v.position, v.color, v.offset, v.uv}, u);
}
struct FragmentOut { float4 color [[color(0)]]; float depth [[depth(any)]]; };
float4 paletteSample(texture2d<float> tex, sampler samp, texture2d<float> palette, float2 uv, uint base) {
    uint index = uint(round(tex.sample(samp, uv).r * 255.0)) + base;
    return palette.read(uint2(min(index, 1023u), 0));
}
FragmentOut pvrShade(Varyings in, constant Uniforms& u,
        texture2d<float> tex, sampler samp, texture2d<float> palette, texture2d<float> fog) {
    if (u.flags2.z && in.position.x >= u.clip.x && in.position.y >= u.clip.y &&
        in.position.x <= u.clip.z && in.position.y <= u.clip.w) discard_fragment();
    float z = max(in.uv.z, 1e-20);
    float actualZ = u.flags4.z ? z * in.position.w : z;
    float4 color = u.flags4.x ? in.color / z : in.flatColor;
    float4 offset = u.flags4.x ? in.offset / z : in.flatOffset;
    if (!u.flags.y) color.a = 1.0;
    float fogZ = clamp(u.values.z * actualZ, 1.0, 255.9999);
    float e = floor(log2(fogZ));
    float m = fogZ * 16.0 / exp2(e) - 16.0;
    constexpr sampler fogSampler(coord::normalized, address::clamp_to_edge, filter::linear);
    float fogFactor = fog.sample(fogSampler, float2((floor(m) + e * 16.0 + 0.5) / 128.0, 0.75 - fract(m) / 2.0)).r;
    if (u.flags2.w == 3) color = float4(u.fogColor.rgb, fogFactor);
    if (u.flags.x) {
        float2 uv = in.uv.xy / z;
        float4 t = tex.sample(samp, uv, bias(u.values.w));
        if (u.flags4.y != 0)
            t = metalSampleReconstruction(tex, samp, palette, u.flags4.y, u.flags.z != 0,
                    u.flags3.z, u.flags3.w, uv);
        else if (u.flags3.z) {
            if (u.flags3.z == 1) t = paletteSample(tex, samp, palette, uv, u.flags3.w);
            else {
                float2 size = float2(tex.get_width(), tex.get_height());
                float2 pixel = uv * size - 0.5;
                float2 base = (floor(pixel) + 0.5) / size;
                float2 f = fract(pixel);
                float4 a = paletteSample(tex, samp, palette, base, u.flags3.w);
                float4 b = paletteSample(tex, samp, palette, base + float2(1.0 / size.x, 0.0), u.flags3.w);
                float4 c = paletteSample(tex, samp, palette, base + float2(0.0, 1.0 / size.y), u.flags3.w);
                float4 d = paletteSample(tex, samp, palette, base + 1.0 / size, u.flags3.w);
                t = mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
            }
        }
        if (u.flags3.y) {
            float s = M_PI_F / 2.0 * (t.a * 240.0 + t.r * 15.0) / 255.0;
            float r = 2.0 * M_PI_F * (t.g * 240.0 + t.b * 15.0) / 255.0;
            t = float4(1.0, 1.0, 1.0, clamp(offset.a + offset.r * sin(s) + offset.g * cos(s) * cos(r - 2.0 * M_PI_F * offset.b), 0.0, 1.0));
        }
        if (u.flags.z && !u.flags3.y) t.a = 1.0;
        switch (u.flags.w) {
            case 0: color = t; break;
            case 1: color = float4(color.rgb * t.rgb, t.a); break;
            case 2: color.rgb = mix(color.rgb, t.rgb, t.a); break;
            case 3: color *= t; break;
        }
        if (u.flags2.x && !u.flags3.y) color.rgb += offset.rgb;
    }
    if ((u.flags4.w & 1u) != 0) color.rgb *= u.fogVert.w;
    if (u.flags3.x) color = clamp(color, u.fogClampMin, u.fogClampMax);
    if (u.flags2.w == 0) color.rgb = mix(color.rgb, u.fogColor.rgb, fogFactor);
    if (u.flags2.w == 1 && u.flags2.x && !u.flags3.y) color.rgb = mix(color.rgb, u.fogVert.rgb, offset.a);
    color *= u.values.y;
    if (u.flags2.y && round(color.a * 255.0) / 255.0 < u.values.x) discard_fragment();
    FragmentOut out;
    if (u.flags2.y) color.a = 1.0;
    out.color = color;
    out.depth = log2(1.0 + max(100000.0 * actualZ, -0.999999)) / 34.0;
    return out;
}
fragment FragmentOut pvr_fragment(Varyings in [[stage_in]], constant Uniforms& u [[buffer(1)]],
        texture2d<float> tex [[texture(0)]], sampler samp [[sampler(0)]],
        texture2d<float> palette [[texture(1)]], texture2d<float> fog [[texture(2)]]) {
    return pvrShade(in, u, tex, samp, palette, fog);
}
fragment FragmentOut pvr_secondary(Varyings in [[stage_in]], constant Uniforms& u [[buffer(1)]],
        texture2d<float, access::read> secondary [[texture(3)]]) {
    if (u.flags2.z && in.position.x >= u.clip.x && in.position.y >= u.clip.y &&
            in.position.x <= u.clip.z && in.position.y <= u.clip.w) discard_fragment();
    float z = max(in.uv.z, 1e-20);
    float actualZ = u.flags4.z ? z * in.position.w : z;
    return {secondary.read(uint2(in.position.xy)), log2(1.0 + max(100000.0 * actualZ, -0.999999)) / 34.0};
}
struct MirrorOut { float4 color [[color(0)]]; float depthMirror [[color(1)]]; float depth [[depth(any)]]; };
fragment MirrorOut pvr_mirror(Varyings in [[stage_in]], constant Uniforms& u [[buffer(1)]],
        texture2d<float> tex [[texture(0)]], sampler samp [[sampler(0)]],
        texture2d<float> palette [[texture(1)]], texture2d<float> fog [[texture(2)]]) {
    FragmentOut result = pvrShade(in, u, tex, samp, palette, fog);
    return {result.color, result.depth, result.depth};
}
)MSL";
