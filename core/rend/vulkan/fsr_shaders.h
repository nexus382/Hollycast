/*
	Copyright (c) 2021 Advanced Micro Devices, Inc. All rights reserved.
	Portions Copyright 2026 The Hollycast Authors

	Permission is hereby granted, free of charge, to any person obtaining a copy
	of this software and associated documentation files (the "Software"), to deal
	in the Software without restriction, including without limitation the rights
	to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
	copies of the Software, and to permit persons to whom the Software is
	furnished to do so, subject to the following conditions:

	The above copyright notice and this permission notice shall be included in
	all copies or substantial portions of the Software.

	THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
	IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
	FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
	AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
	LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
	OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
	THE SOFTWARE.
*/
#pragma once

// FP32 fragment adaptation of FsrEasuF and FsrRcasF, including the low precision
// reciprocal approximations from ffx_a.h. Each sample is RGB, clamped to the
// viewport by the quad's nearest sampler. No shaderFloat16 or compute required.
// https://github.com/GPUOpen-Effects/FidelityFX-FSR/tree/a21ffb8f6c13233ba336352bdff293894c706575/ffx-fsr
static const char FsrEasuFragmentShaderSource[] = R"(
layout (set = 0, binding = 0) uniform sampler2D tex;
layout (location = 0) in vec2 inUV;
layout (location = 0) out vec4 FragColor;

float approxRcp(float value)
{
	return uintBitsToFloat(0x7ef07ebbu - floatBitsToUint(value));
}

float luma2(vec3 rgb)
{
	return dot(rgb, vec3(0.5, 1.0, 0.5));
}

// Estimate a gradient from a cross and reduce its influence at reversals.
void easuSet(inout vec2 direction, inout float edge, float weight,
		float top, float left, float center, float right, float bottom)
{
	vec2 delta = vec2(right - left, bottom - top);
	vec2 span = max(abs(vec2(right, bottom) - center), abs(center - vec2(left, top)));
	vec2 strength = min(abs(delta) * vec2(approxRcp(span.x), approxRcp(span.y)), vec2(1.0));
	direction += delta * weight;
	edge += dot(strength, strength) * weight;
}

vec4 easuTap(vec2 offset, float lobe, float window, vec3 rgb)
{
	float d2 = min(dot(offset, offset), window);
	float base = 0.4 * d2 - 1.0;
	float falloff = lobe * d2 - 1.0;
	float weight = (1.5625 * base * base - 0.5625) * falloff * falloff;
	return vec4(rgb, 1.0) * weight;
}

void main()
{
	// Quad interpolation supplies the output pixel center mapping of FsrEasuCon.
	vec2 size = vec2(textureSize(tex, 0));
	vec2 pos = inUV * size - 0.5;
	vec2 uv = (floor(pos) + 0.5) / size;
	vec2 t = fract(pos);
	//    b c
	//  e f g h
	//  i j k l
	//    n o
	vec3 f = textureLodOffset(tex, uv, 0.0, ivec2( 0,  0)).rgb;
	vec3 g = textureLodOffset(tex, uv, 0.0, ivec2( 1,  0)).rgb;
	vec3 j = textureLodOffset(tex, uv, 0.0, ivec2( 0,  1)).rgb;
	vec3 k = textureLodOffset(tex, uv, 0.0, ivec2( 1,  1)).rgb;
	// The output clamp fixes every channel when the central four agree.
	vec3 low = min(min(f, g), min(j, k));
	vec3 high = max(max(f, g), max(j, k));
	if (all(equal(low, high))) {
		FragColor = vec4(f, 1.0);
		return;
	}
	vec3 b = textureLodOffset(tex, uv, 0.0, ivec2( 0, -1)).rgb;
	vec3 c = textureLodOffset(tex, uv, 0.0, ivec2( 1, -1)).rgb;
	vec3 e = textureLodOffset(tex, uv, 0.0, ivec2(-1,  0)).rgb;
	vec3 h = textureLodOffset(tex, uv, 0.0, ivec2( 2,  0)).rgb;
	vec3 i = textureLodOffset(tex, uv, 0.0, ivec2(-1,  1)).rgb;
	vec3 l = textureLodOffset(tex, uv, 0.0, ivec2( 2,  1)).rgb;
	vec3 n = textureLodOffset(tex, uv, 0.0, ivec2( 0,  2)).rgb;
	vec3 o = textureLodOffset(tex, uv, 0.0, ivec2( 1,  2)).rgb;
	float lb = luma2(b), lc = luma2(c), le = luma2(e), lf = luma2(f);
	float lg = luma2(g), lh = luma2(h), li = luma2(i), lj = luma2(j);
	float lk = luma2(k), ll = luma2(l), ln = luma2(n), lo = luma2(o);

	vec2 dir = vec2(0.0);
	float edge = 0.0;
	easuSet(dir, edge, (1.0 - t.x) * (1.0 - t.y), lb, le, lf, lg, lj);
	easuSet(dir, edge, t.x * (1.0 - t.y),         lc, lf, lg, lh, lk);
	easuSet(dir, edge, (1.0 - t.x) * t.y,         lf, li, lj, lk, ln);
	easuSet(dir, edge, t.x * t.y,                 lg, lj, lk, ll, lo);

	float dir2 = dot(dir, dir);
	if (dir2 < 1.0 / 32768.0)
		dir.x = 1.0;
	else
		dir *= uintBitsToFloat(0x5f347d74u - (floatBitsToUint(dir2) >> 1u));
	edge = 0.25 * edge * edge;
	float stretch = dot(dir, dir) * approxRcp(max(abs(dir.x), abs(dir.y)));
	vec2 axes = vec2(mix(1.0, stretch, edge), 1.0 - 0.5 * edge);
	// Rotate into the local gradient basis and scale both axes.
	mat2 transform = mat2(axes * vec2(dir.x, -dir.y), axes * dir.yx);
	float lobe = mix(0.5, 0.21, edge);
	float window = approxRcp(lobe);

	// Each outer tap is one source texel from a central tap. The columns
	// of the transform are those steps in the gradient basis.
	vec2 pf = transform * -t;
	vec2 pg = transform * (vec2(1, 0) - t);
	vec2 pj = transform * (vec2(0, 1) - t);
	vec2 pk = transform * (vec2(1, 1) - t);
	vec4 sum = easuTap(pf - transform[1], lobe, window, b);
	sum += easuTap(pg - transform[1], lobe, window, c);
	sum += easuTap(pj - transform[0], lobe, window, i);
	sum += easuTap(pj, lobe, window, j);
	sum += easuTap(pf, lobe, window, f);
	sum += easuTap(pf - transform[0], lobe, window, e);
	sum += easuTap(pk, lobe, window, k);
	sum += easuTap(pk + transform[0], lobe, window, l);
	sum += easuTap(pg + transform[0], lobe, window, h);
	sum += easuTap(pg, lobe, window, g);
	sum += easuTap(pk + transform[1], lobe, window, o);
	sum += easuTap(pj + transform[1], lobe, window, n);
	FragColor = vec4(clamp(sum.rgb / sum.a, low, high), 1.0);
}
)";

static const char FsrRcasFragmentShaderSource[] = R"(
layout (set = 0, binding = 0) uniform sampler2D tex;
layout (push_constant) uniform pushBlock
{
	int scaling;
	int antiRinging;
	int sharpening;
	float sharpness;
} pc;
layout (location = 0) in vec2 inUV;
layout (location = 0) out vec4 FragColor;

void main()
{
	vec3 b = textureLodOffset(tex, inUV, 0.0, ivec2( 0, -1)).rgb;
	vec3 d = textureLodOffset(tex, inUV, 0.0, ivec2(-1,  0)).rgb;
	vec3 e = textureLod(tex, inUV, 0.0).rgb;
	vec3 f = textureLodOffset(tex, inUV, 0.0, ivec2( 1,  0)).rgb;
	vec3 h = textureLodOffset(tex, inUV, 0.0, ivec2( 0,  1)).rgb;
	vec3 low = min(min(b, d), min(f, h));
	vec3 high = max(max(b, d), max(f, h));
	vec3 minSample = min(low, e);
	vec3 maxSample = max(high, e);
	if (all(equal(minSample, maxSample))) {
		FragColor = vec4(e, 1.0);
		return;
	}
	// An all-black or all-white ring has no corresponding limiter. Avoid
	// 0/0 on saturated channels, common on flat, brightly colored sprites.
	vec3 hitMin = minSample / max(4.0 * high, vec3(1e-6));
	vec3 hitMax = (1.0 - maxSample) / max(4.0 - 4.0 * low, vec3(1e-6));
	hitMin = mix(hitMin, vec3(1.0), equal(high, vec3(0.0)));
	hitMax = mix(hitMax, vec3(1.0), equal(low, vec3(1.0)));
	vec3 limit = min(hitMin, hitMax);
	float lobe = -min(0.1875, min(min(limit.r, limit.g), limit.b)) * pc.sharpness;
	FragColor = vec4((e + lobe * (b + d + f + h)) / (1.0 + 4.0 * lobe), 1.0);
}
)";
