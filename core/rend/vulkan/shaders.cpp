/*
 *  Created on: Oct 3, 2019

	Copyright 2019 flyinghead
	Portions Copyright 2026 The Hollycast Authors

	This file is part of Flycast.

    Flycast is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    Flycast is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Flycast.  If not, see <https://www.gnu.org/licenses/>.
*/
#include "vulkan.h"
#include "shaders.h"
#include "fast_scaling_shader.h"
#include "fsr_shaders.h"
#include "compiler.h"
#include "utils.h"

static const char VertexShaderSource[] = R"(
layout (std140, set = 0, binding = 0) uniform VertexShaderUniforms
{
	mat4 ndcMat;
	vec4 stereoParams;
} uniformBuffer;

layout (location = 0) in vec4         in_pos;
layout (location = 1) in vec4        in_base;
layout (location = 2) in vec4        in_offs;
layout (location = 3) in mediump vec2 in_uv;

layout (location = 0) INTERPOLATION out highp vec4 vtx_base;
layout (location = 1) INTERPOLATION out highp vec4 vtx_offs;
layout (location = 2) out highp vec3 vtx_uv;

void main()
{
	vec4 vpos = uniformBuffer.ndcMat * in_pos;
	// The first four TA vertices form a background plane shared by both eyes.
	// Dreamcast vertices carry reciprocal depth before the host perspective divide.
	vec4 stereo = uniformBuffer.stereoParams;
	if (stereo.x != 0.0 && gl_VertexIndex >= 4 && in_pos.z > 0.0 && !isinf(in_pos.z))
	{
		float disparity = clamp(stereo.x * (in_pos.z - stereo.y), -stereo.z, stereo.z);
		if (stereo.w > 0.0)
			disparity *= 1.0 - smoothstep(stereo.w * 0.75, stereo.w, in_pos.z);
		vpos.x += disparity;
	}
	vtx_base = in_base;
	vtx_offs = in_offs;
	vtx_uv = vec3(in_uv * vpos.z, vpos.z);
	#if pp_Gouraud == 1
		vtx_base *= vpos.z;
		vtx_offs *= vpos.z;
	#endif
	#if SCALE_POS == 1
		float s = 1.0 / max(1.0, max(abs(vpos.x), abs(vpos.y)));
		vpos = vec4(vpos.xy * s, 0.0, s);
		vtx_uv *= s;
		#if pp_Gouraud == 1
			vtx_base *= s;
			vtx_offs *= s;
		#endif
	#else
		vpos.w = 1.0;
		vpos.z = 0.0;
	#endif
	gl_Position = vpos;
}
)";

static const char FragmentShaderTop[] = R"(
layout (location = 0) out vec4 FragColor;
#define gl_FragColor FragColor

layout (std140, set = 0, binding = 1) uniform FragmentShaderUniforms
{
	vec4 colorClampMin;
	vec4 colorClampMax;
	vec4 sp_FOG_COL_RAM;
	vec4 sp_FOG_COL_VERT;
	vec4 ditherDivisor;
	float cp_AlphaTestValue;
	float sp_FOG_DENSITY;
} uniformBuffer;

layout (push_constant) uniform pushBlock
{
	vec4 clipTest;
	float trilinearAlpha;
	float palette_index;
} pushConstants;

#if pp_Texture == 1
layout (set = 1, binding = 0) uniform sampler2D tex;
#endif
#if pp_FogCtrl != 2
layout (set = 0, binding = 2) uniform sampler2D fog_table;
#endif
#if pp_Palette != 0
layout (set = 0, binding = 3) uniform sampler2D palette;
#endif
#if SECACCUM == 1
layout (input_attachment_index = 1, set = 0, binding = 4) uniform subpassInput secAccum;
#endif

// Vertex input
layout (location = 0) INTERPOLATION in highp vec4 vtx_base;
layout (location = 1) INTERPOLATION in highp vec4 vtx_offs;
layout (location = 2) in highp vec3 vtx_uv;
)";

const char *FragmentShaderCommon = R"(
#define PI 3.1415926

#if pp_FogCtrl != 2 || pp_TwoVolumes == 1
float fog_mode2(float w)
{
	float z = clamp(uniformBuffer.sp_FOG_DENSITY * w, 1.0, 255.9999);
	// The clamped depth is a positive normal float. Each exponent has 16
	// fog entries, so the top four significand bits select the entry and
	// the remaining 19 bits give the interpolation weight.
	uint bits = floatBitsToUint(z) - 0x3f800000u;
	float idx = float(bits >> 19u) + 0.5;
	float weight = float(bits & 0x7ffffu) * (1.0 / 524288.0);
	vec2 uv = vec2(idx / 128.0, 0.75 - weight * 0.5);
#if defined(DISCARD_TRANSPARENT) && DISCARD_TRANSPARENT
	// Avoid implicit derivatives after a non-uniform discard. Fog has one level.
	return textureLod(fog_table, uv, 0.0).r;
#else
	return texture(fog_table, uv).r;
#endif
}
#endif

vec4 colorClamp(vec4 col)
{
#if ColorClamping == 1
	return clamp(col, uniformBuffer.colorClampMin, uniformBuffer.colorClampMax);
#else
	return col;
#endif
}

#if pp_Palette != 0

vec4 getPaletteEntry(float colIdx)
{
	vec2 c = vec2(colIdx * 255.0 / 1023.0 + pushConstants.palette_index, 0.5);
#if defined(pp_EdgeSampling) && pp_EdgeSampling == 4
	// The HUD selects its sampling pattern in potentially nonuniform control flow.
	return textureLod(palette, c, 0.0);
#else
	return texture(palette, c);
#endif
}

#endif

#if pp_Palette == 1

vec4 palettePixel(sampler2D tex, vec3 coords)
{
	return getPaletteEntry(textureProj(tex, coords).r);
}

#elif pp_Palette == 2

vec4 palettePixelBilinear(sampler2D tex, vec3 coords)
{
	coords.xy /= coords.z;
	vec2 texSize = vec2(textureSize(tex, 0));
	vec2 pixCoord = coords.xy * texSize - 0.5;			// coordinates of top left pixel
	vec2 originPixCoord = floor(pixCoord);

	// GPU palette indices have no mipmaps. Center the gather between the
	// four texels and decode each index before interpolating the colours.
	vec4 indices = textureGather(tex, (originPixCoord + 1.0) / texSize, 0);
	vec4 c00 = getPaletteEntry(indices.w);
	vec4 c01 = getPaletteEntry(indices.x);
	vec4 c11 = getPaletteEntry(indices.y);
	vec4 c10 = getPaletteEntry(indices.z);

	vec2 weight = pixCoord - originPixCoord;

    // Bi-linear mixing
    vec4 temp0 = mix(c00, c10, weight.x);
    vec4 temp1 = mix(c01, c11, weight.x);
    return mix(temp0, temp1, weight.y);
}

#endif

#if pp_Texture == 1 && pp_SampleTextureFilter != 0

#ifndef PI
#define PI 3.1415926
#endif

vec2 projectTextureCoords(vec3 coords)
{
	return coords.xy / coords.z;
}

// Decoding and effective alpha belong to the sampled area, not the whole polygon.
struct TextureSampleState
{
	bool palette;
	bool ignoreAlpha;
};

vec4 sampleSourceTexel(TextureSampleState state, sampler2D sourceTex, vec2 uv)
{
	// Reconstruction coordinates and tap spacing are defined against mip level zero.
	vec4 color = textureLod(sourceTex, uv, 0.0);
#if pp_Palette != 0
	if (state.palette)
		color = getPaletteEntry(color.r);
#endif
	// IgnoreTexA must take effect before any alpha-weighted reconstruction.
	if (state.ignoreAlpha)
		color.a = 1.0;
	return color;
}

vec4 legacyTextureSample(TextureSampleState state, sampler2D sourceTex, vec3 coords)
{
#if pp_Palette != 0
	if (state.palette)
	{
#if pp_Palette == 1
		return palettePixel(sourceTex, coords);
#else
		return palettePixelBilinear(sourceTex, coords);
#endif
	}
#endif
	return textureProj(sourceTex, coords);
}

bool sampleTextureFilterEligible(sampler2D sourceTex)
{
#if pp_MaxFilteredTextureSize >= 1024
	return true;
#else
	vec2 texSize = vec2(textureSize(sourceTex, 0));
	float maxFilteredTextureSize = float(pp_MaxFilteredTextureSize);
	// Match the xBRZ size buckets by texture width: 8x16 matches 8x8, while 16x8 matches 16x16.
	return texSize.x <= maxFilteredTextureSize;
#endif
}

float jincDistance(vec2 a, vec2 b)
{
	vec2 v = b - a;
	return sqrt(dot(v, v));
}

vec4 jincResampler(vec4 x)
{
	// Windowed Jinc2 constants adapted from Hyllian's MIT-licensed shader.
	const float wa = 1.382300768;
	const float wb = 2.576105976;
	const float wawb = wa * wb;
	vec4 a = sin(x * wa) * sin(x * wb) / (x * x);
	bvec4 zero = equal(x, vec4(0.0));
	return vec4(zero.x ? wawb : a.x, zero.y ? wawb : a.y, zero.z ? wawb : a.z, zero.w ? wawb : a.w);
}

vec4 alphaWeightedBilinear(TextureSampleState state, sampler2D sourceTex, vec2 uv, bool noEdgeBlend)
{
	vec2 texSize = vec2(textureSize(sourceTex, 0));
	vec2 pixCoord = uv * texSize - 0.5;
	vec2 originPixCoord = floor(pixCoord);
	vec2 sampleUV = (originPixCoord + 0.5) / texSize;
	vec2 texel = vec2(1.0) / texSize;

	vec4 c00 = sampleSourceTexel(state, sourceTex, sampleUV);
	vec4 c10 = sampleSourceTexel(state, sourceTex, sampleUV + vec2(texel.x, 0.0));
	vec4 c01 = sampleSourceTexel(state, sourceTex, sampleUV + vec2(0.0, texel.y));
	vec4 c11 = sampleSourceTexel(state, sourceTex, sampleUV + texel);

	vec2 weight = pixCoord - originPixCoord;
	vec4 p00 = vec4(c00.rgb * c00.a, c00.a);
	vec4 p10 = vec4(c10.rgb * c10.a, c10.a);
	vec4 p01 = vec4(c01.rgb * c01.a, c01.a);
	vec4 p11 = vec4(c11.rgb * c11.a, c11.a);
	vec4 color = mix(mix(p00, p10, weight.x), mix(p01, p11, weight.x), weight.y);

	if (color.a > 0.0)
		color.rgb /= color.a;
	if (noEdgeBlend)
		color.a = color.a >= 0.5 ? 1.0 : 0.0;
	return color;
}

vec4 jinc2Sample(TextureSampleState state, sampler2D sourceTex, vec2 uv, bool noEdgeBlend)
{
	const float arStrength = 0.8;
	vec2 texSize = vec2(textureSize(sourceTex, 0));
	vec2 pc = uv * texSize;
	vec2 tc = floor(pc - vec2(0.5)) + vec2(0.5);
	vec2 dx = vec2(1.0, 0.0);
	vec2 dy = vec2(0.0, 1.0);

	vec4 w0 = jincResampler(vec4(jincDistance(pc, tc - dx - dy), jincDistance(pc, tc - dy), jincDistance(pc, tc + dx - dy), jincDistance(pc, tc + dx * 2.0 - dy)));
	vec4 w1 = jincResampler(vec4(jincDistance(pc, tc - dx), jincDistance(pc, tc), jincDistance(pc, tc + dx), jincDistance(pc, tc + dx * 2.0)));
	vec4 w2 = jincResampler(vec4(jincDistance(pc, tc - dx + dy), jincDistance(pc, tc + dy), jincDistance(pc, tc + dx + dy), jincDistance(pc, tc + dx * 2.0 + dy)));
	vec4 w3 = jincResampler(vec4(jincDistance(pc, tc - dx + dy * 2.0), jincDistance(pc, tc + dy * 2.0), jincDistance(pc, tc + dx + dy * 2.0), jincDistance(pc, tc + dx * 2.0 + dy * 2.0)));

	vec2 baseUV = tc / texSize;
	dx /= texSize;
	dy /= texSize;

	vec4 c00 = sampleSourceTexel(state, sourceTex, baseUV - dx - dy);
	vec4 c10 = sampleSourceTexel(state, sourceTex, baseUV - dy);
	vec4 c20 = sampleSourceTexel(state, sourceTex, baseUV + dx - dy);
	vec4 c30 = sampleSourceTexel(state, sourceTex, baseUV + dx * 2.0 - dy);
	vec4 c01 = sampleSourceTexel(state, sourceTex, baseUV - dx);
	vec4 c11 = sampleSourceTexel(state, sourceTex, baseUV);
	vec4 c21 = sampleSourceTexel(state, sourceTex, baseUV + dx);
	vec4 c31 = sampleSourceTexel(state, sourceTex, baseUV + dx * 2.0);
	vec4 c02 = sampleSourceTexel(state, sourceTex, baseUV - dx + dy);
	vec4 c12 = sampleSourceTexel(state, sourceTex, baseUV + dy);
	vec4 c22 = sampleSourceTexel(state, sourceTex, baseUV + dx + dy);
	vec4 c32 = sampleSourceTexel(state, sourceTex, baseUV + dx * 2.0 + dy);
	vec4 c03 = sampleSourceTexel(state, sourceTex, baseUV - dx + dy * 2.0);
	vec4 c13 = sampleSourceTexel(state, sourceTex, baseUV + dy * 2.0);
	vec4 c23 = sampleSourceTexel(state, sourceTex, baseUV + dx + dy * 2.0);
	vec4 c33 = sampleSourceTexel(state, sourceTex, baseUV + dx * 2.0 + dy * 2.0);

	c00.rgb *= c00.a; c10.rgb *= c10.a; c20.rgb *= c20.a; c30.rgb *= c30.a;
	c01.rgb *= c01.a; c11.rgb *= c11.a; c21.rgb *= c21.a; c31.rgb *= c31.a;
	c02.rgb *= c02.a; c12.rgb *= c12.a; c22.rgb *= c22.a; c32.rgb *= c32.a;
	c03.rgb *= c03.a; c13.rgb *= c13.a; c23.rgb *= c23.a; c33.rgb *= c33.a;

	float wsum = max(dot(w0, vec4(1.0)) + dot(w1, vec4(1.0)) + dot(w2, vec4(1.0)) + dot(w3, vec4(1.0)), 0.000001);
	vec4 color = vec4(
		dot(w0, vec4(c00.r, c10.r, c20.r, c30.r)) + dot(w1, vec4(c01.r, c11.r, c21.r, c31.r)) + dot(w2, vec4(c02.r, c12.r, c22.r, c32.r)) + dot(w3, vec4(c03.r, c13.r, c23.r, c33.r)),
		dot(w0, vec4(c00.g, c10.g, c20.g, c30.g)) + dot(w1, vec4(c01.g, c11.g, c21.g, c31.g)) + dot(w2, vec4(c02.g, c12.g, c22.g, c32.g)) + dot(w3, vec4(c03.g, c13.g, c23.g, c33.g)),
		dot(w0, vec4(c00.b, c10.b, c20.b, c30.b)) + dot(w1, vec4(c01.b, c11.b, c21.b, c31.b)) + dot(w2, vec4(c02.b, c12.b, c22.b, c32.b)) + dot(w3, vec4(c03.b, c13.b, c23.b, c33.b)),
		dot(w0, vec4(c00.a, c10.a, c20.a, c30.a)) + dot(w1, vec4(c01.a, c11.a, c21.a, c31.a)) + dot(w2, vec4(c02.a, c12.a, c22.a, c32.a)) + dot(w3, vec4(c03.a, c13.a, c23.a, c33.a))) / wsum;

	vec4 unclamped = color;
	color = mix(unclamped, clamp(color, min(min(c11, c21), min(c12, c22)), max(max(c11, c21), max(c12, c22))), arStrength);
	if (color.a > 0.0)
		color.rgb /= color.a;
	if (noEdgeBlend)
		color.a = color.a >= 0.5 ? 1.0 : 0.0;
	return color;
}

)" R"(

vec4 clampToSourceNeighborhood(TextureSampleState state, sampler2D sourceTex, vec2 uv, vec4 color)
{
	vec2 texSize = vec2(textureSize(sourceTex, 0));
	vec2 base = floor(uv * texSize);
	vec2 invTexSize = vec2(1.0) / texSize;
	vec4 minColor = vec4(1.0);
	vec4 maxColor = vec4(0.0);

	for (int y = -1; y <= 1; y++)
	{
		for (int x = -1; x <= 1; x++)
		{
			vec4 sampleColor = sampleSourceTexel(state, sourceTex, (base + vec2(x, y) + 0.5) * invTexSize);
			minColor = min(minColor, sampleColor);
			maxColor = max(maxColor, sampleColor);
		}
	}
	return clamp(color, minColor, maxColor);
}

vec4 sharpenAgainstCenter(TextureSampleState state, sampler2D sourceTex, vec2 uv, vec4 color, float strength)
{
	vec2 texSize = vec2(textureSize(sourceTex, 0));
	vec2 centerUV = (floor(uv * texSize) + 0.5) / texSize;
	vec4 center = sampleSourceTexel(state, sourceTex, centerUV);
	color.rgb += (color.rgb - center.rgb) * strength;
	return color;
}

vec4 jinc2AntiRingSample(TextureSampleState state, sampler2D sourceTex, vec2 uv, float sharpness)
{
	vec4 color = jinc2Sample(state, sourceTex, uv, false);
	if (sharpness > 0.0)
		color = sharpenAgainstCenter(state, sourceTex, uv, color, sharpness);
	return clampToSourceNeighborhood(state, sourceTex, uv, color);
}

float sincWeight(float x)
{
	x = abs(x);
	if (x < 0.00001)
		return 1.0;
	float pix = PI * x;
	return sin(pix) / pix;
}

float lanczosWeight(float x, float radius)
{
	x = abs(x);
	if (x >= radius)
		return 0.0;
	return sincWeight(x) * sincWeight(x / radius);
}

float cubicWeight(float x, float b, float c)
{
	x = abs(x);
	if (x < 1.0)
		return ((12.0 - 9.0 * b - 6.0 * c) * x * x * x
			+ (-18.0 + 12.0 * b + 6.0 * c) * x * x
			+ (6.0 - 2.0 * b)) / 6.0;
	if (x < 2.0)
		return ((-b - 6.0 * c) * x * x * x
			+ (6.0 * b + 30.0 * c) * x * x
			+ (-12.0 * b - 48.0 * c) * x
			+ (8.0 * b + 24.0 * c)) / 6.0;
	return 0.0;
}

float reconstructionWeight(float x, int filterMode)
{
	if (filterMode == 0)
		return lanczosWeight(x, 2.0);
	if (filterMode == 1)
		return lanczosWeight(x, 3.0);
	if (filterMode == 2)
		return cubicWeight(x, 0.378215755, 0.310892122); // Robidoux
	if (filterMode == 3)
		return cubicWeight(x, 0.262014512, 0.368992744); // Robidoux Sharp
	if (filterMode == 4)
		return cubicWeight(x, 0.0, 0.5); // Catmull-Rom
	return cubicWeight(x, 1.0 / 3.0, 1.0 / 3.0); // Mitchell-Netravali
}

vec4 separableReconstructionSample(TextureSampleState state, sampler2D sourceTex, vec2 uv, int filterMode, bool antiRing)
{
	vec2 texSize = vec2(textureSize(sourceTex, 0));
	vec2 pc = uv * texSize - 0.5;
	vec2 base = floor(pc);
	vec2 f = pc - base;
	vec2 invTexSize = vec2(1.0) / texSize;
	vec4 color = vec4(0.0);
	float weightSum = 0.0;

	// Only Lanczos3 needs six taps per axis; the other kernels have radius two.
	int radius = filterMode == 1 ? 3 : 2;
	for (int y = 1 - radius; y <= radius; y++)
	{
		float wy = reconstructionWeight(float(y) - f.y, filterMode);
		for (int x = 1 - radius; x <= radius; x++)
		{
			float weight = reconstructionWeight(float(x) - f.x, filterMode) * wy;
			vec4 sampleColor = sampleSourceTexel(state, sourceTex, (base + vec2(x, y) + 0.5) * invTexSize);
			sampleColor.rgb *= sampleColor.a;
			color += sampleColor * weight;
			weightSum += weight;
		}
	}

	if (abs(weightSum) > 0.00001)
		color /= weightSum;
	if (color.a > 0.0)
		color.rgb /= color.a;
	color = clamp(color, 0.0, 1.0);
	if (antiRing)
		color = clampToSourceNeighborhood(state, sourceTex, uv, color);
	return color;
}

)" R"(

uint packSourceTexel(TextureSampleState state, sampler2D sourceTex, vec2 baseUV, vec2 texelOffset, vec2 invTexSize)
{
	return packUnorm4x8(clamp(sampleSourceTexel(state, sourceTex, baseUV + texelOffset * invTexSize), 0.0, 1.0));
}

uint mmpxLuma(uint color)
{
	uint alpha = (color & 0xFF000000u) >> 24;
	return (((color & 0x000000FFu) + ((color & 0x0000FF00u) >> 8) + ((color & 0x00FF0000u) >> 16) + 1u) * (256u - alpha));
}

bool mmpxAllEq2(uint value, uint a, uint b) { return ((value ^ a) | (value ^ b)) == 0u; }
bool mmpxAllEq4(uint value, uint a, uint b, uint c, uint d) { return ((value ^ a) | (value ^ b) | (value ^ c) | (value ^ d)) == 0u; }
bool mmpxAnyEq3(uint value, uint a, uint b, uint c) { return value == a || value == b || value == c; }
bool mmpxNoneEq4(uint value, uint a, uint b, uint c, uint d) { return value != a && value != b && value != c && value != d; }

vec4 mmpxResultColor(uint result, uint center)
{
	vec4 color = unpackUnorm4x8(result);
	if (pp_SampleTextureFilter == 6 && result != center)
		color = mix(color, unpackUnorm4x8(center), 0.25);
	return color;
}

vec4 mmpxSample(TextureSampleState state, sampler2D sourceTex, vec2 uv)
{
	vec2 texSize = vec2(textureSize(sourceTex, 0));
	vec2 bcoords = floor(uv * texSize);
	vec2 baseUV = (bcoords + 0.5) / texSize;
	vec2 invTexSize = vec2(1.0) / texSize;

	// MMPX is a MIT-licensed style-preserving pixel-art magnifier by Morgan McGuire and Mara Gagiu.
	uint A = packSourceTexel(state, sourceTex, baseUV, vec2(-1.0, -1.0), invTexSize);
	uint B = packSourceTexel(state, sourceTex, baseUV, vec2( 0.0, -1.0), invTexSize);
	uint C = packSourceTexel(state, sourceTex, baseUV, vec2( 1.0, -1.0), invTexSize);
	uint D = packSourceTexel(state, sourceTex, baseUV, vec2(-1.0,  0.0), invTexSize);
	uint E = packSourceTexel(state, sourceTex, baseUV, vec2( 0.0,  0.0), invTexSize);
	uint F = packSourceTexel(state, sourceTex, baseUV, vec2( 1.0,  0.0), invTexSize);
	uint G = packSourceTexel(state, sourceTex, baseUV, vec2(-1.0,  1.0), invTexSize);
	uint H = packSourceTexel(state, sourceTex, baseUV, vec2( 0.0,  1.0), invTexSize);
	uint I = packSourceTexel(state, sourceTex, baseUV, vec2( 1.0,  1.0), invTexSize);
	uint J = E, K = E, L = E, M = E;

	if (((A ^ E) | (B ^ E) | (C ^ E) | (D ^ E) | (F ^ E) | (G ^ E) | (H ^ E) | (I ^ E)) != 0u)
	{
		uint P = packSourceTexel(state, sourceTex, baseUV, vec2( 0.0, -2.0), invTexSize);
		uint Q = packSourceTexel(state, sourceTex, baseUV, vec2(-2.0,  0.0), invTexSize);
		uint R = packSourceTexel(state, sourceTex, baseUV, vec2( 2.0,  0.0), invTexSize);
		uint S = packSourceTexel(state, sourceTex, baseUV, vec2( 0.0,  2.0), invTexSize);
		uint Bl = mmpxLuma(B), Dl = mmpxLuma(D), El = mmpxLuma(E), Fl = mmpxLuma(F), Hl = mmpxLuma(H);

		if ((D == B && D != H && D != F) && (El >= Dl || E == A) && mmpxAnyEq3(E, A, C, G) && ((El < Dl) || A != D || E != P || E != Q)) J = D;
		if ((B == F && B != D && B != H) && (El >= Bl || E == C) && mmpxAnyEq3(E, A, C, I) && ((El < Bl) || C != B || E != P || E != R)) K = B;
		if ((H == D && H != F && H != B) && (El >= Hl || E == G) && mmpxAnyEq3(E, A, G, I) && ((El < Hl) || G != H || E != S || E != Q)) L = H;
		if ((F == H && F != B && F != D) && (El >= Fl || E == I) && mmpxAnyEq3(E, C, G, I) && ((El < Fl) || I != H || E != R || E != S)) M = F;

		if (pp_SampleTextureFilter == 7)
		{
			if ((E != F && mmpxAllEq4(E, C, I, D, Q) && mmpxAllEq2(F, B, H)) && (F != packSourceTexel(state, sourceTex, baseUV, vec2( 3.0,  0.0), invTexSize))) K = M = F;
			if ((E != D && mmpxAllEq4(E, A, G, F, R) && mmpxAllEq2(D, B, H)) && (D != packSourceTexel(state, sourceTex, baseUV, vec2(-3.0,  0.0), invTexSize))) J = L = D;
			if ((E != H && mmpxAllEq4(E, G, I, B, P) && mmpxAllEq2(H, D, F)) && (H != packSourceTexel(state, sourceTex, baseUV, vec2( 0.0,  3.0), invTexSize))) L = M = H;
			if ((E != B && mmpxAllEq4(E, A, C, H, S) && mmpxAllEq2(B, D, F)) && (B != packSourceTexel(state, sourceTex, baseUV, vec2( 0.0, -3.0), invTexSize))) J = K = B;
			if (Bl < El && mmpxAllEq4(E, G, H, I, S) && mmpxNoneEq4(E, A, D, C, F)) J = K = B;
			if (Hl < El && mmpxAllEq4(E, A, B, C, P) && mmpxNoneEq4(E, D, G, I, F)) L = M = H;
			if (Fl < El && mmpxAllEq4(E, A, D, G, Q) && mmpxNoneEq4(E, B, C, I, H)) K = M = F;
			if (Dl < El && mmpxAllEq4(E, C, F, I, R) && mmpxNoneEq4(E, B, A, G, H)) J = L = D;
		}
	}

	vec2 fpart = fract(uv * texSize);
	uint result = (fpart.x < 0.5) ? ((fpart.y < 0.5) ? J : L) : ((fpart.y < 0.5) ? K : M);
	return mmpxResultColor(result, E);
}

vec4 filteredTextureSample(TextureSampleState state, sampler2D sourceTex, vec3 coords)
{
	// Bump-map channels encode angles, not color or coverage.
	if (pp_BumpMap != 0 || !sampleTextureFilterEligible(sourceTex))
		return legacyTextureSample(state, sourceTex, coords);

	vec2 uv = projectTextureCoords(coords);
	if (pp_SampleTextureFilter == 19)
		return sampleSourceTexel(state, sourceTex, uv);
	if (pp_SampleTextureFilter == 1)
		return alphaWeightedBilinear(state, sourceTex, uv, false);
	if (pp_SampleTextureFilter == 2)
		return alphaWeightedBilinear(state, sourceTex, uv, true);
	if (pp_SampleTextureFilter == 3)
		return jinc2Sample(state, sourceTex, uv, false);
	if (pp_SampleTextureFilter == 4)
		return jinc2Sample(state, sourceTex, uv, true);
	if (pp_SampleTextureFilter == 5 || pp_SampleTextureFilter == 6 || pp_SampleTextureFilter == 7)
		return mmpxSample(state, sourceTex, uv);
	if (pp_SampleTextureFilter == 8)
		return jinc2AntiRingSample(state, sourceTex, uv, 0.0);
	if (pp_SampleTextureFilter == 9)
		return jinc2AntiRingSample(state, sourceTex, uv, 0.18);
	if (pp_SampleTextureFilter == 10)
		return jinc2AntiRingSample(state, sourceTex, uv, 0.08);
	if (pp_SampleTextureFilter == 11)
		return jinc2AntiRingSample(state, sourceTex, uv, 0.22);
	if (pp_SampleTextureFilter == 12)
		return separableReconstructionSample(state, sourceTex, uv, 0, true);
	if (pp_SampleTextureFilter == 13)
		return separableReconstructionSample(state, sourceTex, uv, 1, true);
	if (pp_SampleTextureFilter == 15)
		return separableReconstructionSample(state, sourceTex, uv, 2, false);
	if (pp_SampleTextureFilter == 16)
		return separableReconstructionSample(state, sourceTex, uv, 3, false);
	if (pp_SampleTextureFilter == 17)
		return separableReconstructionSample(state, sourceTex, uv, 4, false);
	if (pp_SampleTextureFilter == 18)
		return separableReconstructionSample(state, sourceTex, uv, 5, false);
	return legacyTextureSample(state, sourceTex, coords);
}

#endif
)";

static const char FragmentShaderMain[] = R"(
#if pp_EdgeSampling == 3 || pp_EdgeSampling == 4
// Integrate four samples of the sprite in premultiplied space. Decode palette
// indices before averaging and weight RGB by opacity so transparent atlas
// colors cannot darken the glyph. The guest still blends straight alpha.
vec4 hudTexel(vec2 pixel, vec2 size)
{
	vec4 c = textureLod(tex, (pixel + 0.5) / size, 0.0);
#if pp_Palette != 0
	c = getPaletteEntry(c.r);
#endif
	return vec4(c.rgb * c.a, c.a);
}

vec4 sampleEdgeMaterial()
{
	vec2 size = vec2(textureSize(tex, 0));
#if DIV_POS_Z == 1
	vec2 pos = vtx_uv.xy * size;
#else
	vec2 pos = vtx_uv.xy / vtx_uv.z * size;
#endif
	vec2 dx = dFdx(pos);
	vec2 dy = dFdy(pos);
	vec4 sum;
#if pp_EdgeSampling == 4
	// Keep the game's bilinear weights. Narrowing the transition here
	// sharpens the glyph twice when Fast Edge reconstructs the frame.
	if (all(lessThanEqual(abs(dx) + abs(dy), vec2(1.0))))
	{
		vec2 pixel = pos - 0.5;
		vec2 base = floor(pixel);
		vec2 phase = pixel - base;
		vec4 top = mix(hudTexel(base, size), hudTexel(base + vec2(1, 0), size), phase.x);
		vec4 bottom = mix(hudTexel(base + vec2(0, 1), size), hudTexel(base + vec2(1, 1), size), phase.x);
		sum = mix(top, bottom, phase.y);
	}
	else
#endif
	{
		const vec2 taps[4] = vec2[](vec2(-0.375, -0.125), vec2(0.125, -0.375),
				vec2(0.375, 0.125), vec2(-0.125, 0.375));
		sum = vec4(0.0);
		for (int i = 0; i < 4; ++i)
		{
			vec2 p = floor(pos + taps[i].x * dx + taps[i].y * dy);
			sum += hudTexel(p, size) * 0.25;
		}
	}
	return vec4(sum.rgb / max(sum.a, 0.000001), sum.a);
}
#elif pp_EdgeSampling != 0
// Keep gradients out of divergent flow. Only pixels near a triangle boundary
// or a high-contrast texel transition pay for the rotated subpixel grid.
vec4 sampleEdgeMaterial()
{
#if DIV_POS_Z == 1
	vec2 uv = vtx_uv.xy;
#else
	vec2 uv = vtx_uv.xy / vtx_uv.z;
#endif
	vec2 dx = dFdx(uv);
	vec2 dy = dFdy(uv);
	vec4 center = texture(tex, uv);
	float luma = dot(center.rgb, vec3(0.25, 0.5, 0.25));
	bool edge = fwidth(luma) > 0.125;
#if pp_EdgeSampling == 2
	vec3 bary = gl_BaryCoordNoPerspEXT;
	vec3 bx = dFdx(bary);
	vec3 by = dFdy(bary);
	edge = edge || any(lessThan(bary, (abs(bx) + abs(by)) * 0.5));
#endif
	if (!edge)
		return center;

	const vec2 taps[4] = vec2[](vec2(-0.375, -0.125), vec2(0.125, -0.375),
			vec2(0.375, 0.125), vec2(-0.125, 0.375));
	vec3 sum = center.rgb;
	float count = 1.0;
	for (int i = 0; i < 4; ++i)
	{
		vec2 p = taps[i];
#if pp_EdgeSampling == 2
		// Adjacent triangles can use unrelated textures. Never continue
		// this material outside its own projected triangle.
		if (any(lessThan(bary + p.x * bx + p.y * by, vec3(0.0))))
			continue;
#endif
		sum += textureGrad(tex, uv + p.x * dx + p.y * dy, dx, dy).rgb;
		count += 1.0;
	}
	return vec4(sum / count, center.a);
}
#endif

void main()
{
#if pp_EdgeSampling != 0
	vec4 edgeMaterial = sampleEdgeMaterial();
#endif
	// Clip inside the box
	#if pp_ClipInside == 1
		if (gl_FragCoord.x >= pushConstants.clipTest.x && gl_FragCoord.x <= pushConstants.clipTest.z
				&& gl_FragCoord.y >= pushConstants.clipTest.y && gl_FragCoord.y <= pushConstants.clipTest.w)
			discard;
	#endif
	#if SCALE_POS == 1
		#define depth (vtx_uv.z * gl_FragCoord.w)
	#else
		#define depth vtx_uv.z
	#endif
#if SECACCUM == 0
	highp vec4 color = vtx_base;
	highp vec4 offset = vtx_offs;
	#if pp_Gouraud == 1
		color /= vtx_uv.z;
		offset /= vtx_uv.z;
	#endif
	#if pp_UseAlpha == 0
		color.a = 1.0;
	#endif
	#if pp_FogCtrl == 3
		color = vec4(uniformBuffer.sp_FOG_COL_RAM.rgb, fog_mode2(depth));
	#endif
	#if pp_Texture == 1
	{
		#if pp_EdgeSampling != 0
			vec4 texcol = edgeMaterial;
		#elif pp_SampleTextureFilter != 0
			TextureSampleState sampleState;
			sampleState.palette = pp_Palette != 0;
			sampleState.ignoreAlpha = pp_IgnoreTexA != 0;
			vec4 texcol = filteredTextureSample(sampleState, tex, vtx_uv);
		#else
		#if pp_Palette == 0
			vec4 texcol = textureProj(tex, vtx_uv);
		#else
			#if pp_Palette == 1
				vec4 texcol = palettePixel(tex, vtx_uv);
			#else
				vec4 texcol = palettePixelBilinear(tex, vtx_uv);
			#endif
		#endif
		#endif
		
		#if pp_BumpMap == 1
			float s = PI / 2.0 * (texcol.a * 15.0 * 16.0 + texcol.r * 15.0) / 255.0;
			float r = 2.0 * PI * (texcol.g * 15.0 * 16.0 + texcol.b * 15.0) / 255.0;
			texcol.a = clamp(offset.a + offset.r * sin(s) + offset.g * cos(s) * cos(r - 2.0 * PI * offset.b), 0.0, 1.0);
			texcol.rgb = vec3(1.0, 1.0, 1.0);	
		#else
			#if pp_IgnoreTexA == 1
				texcol.a = 1.0;
			#endif
		#endif
		#if pp_ShadInstr == 0
		{
			color = texcol;
		}
		#endif
		#if pp_ShadInstr == 1
		{
			color.rgb *= texcol.rgb;
			color.a = texcol.a;
		}
		#endif
		#if pp_ShadInstr == 2
		{
			color.rgb = mix(color.rgb, texcol.rgb, texcol.a);
		}
		#endif
		#if  pp_ShadInstr == 3
		{
			color *= texcol;
		}
		#endif
		
		#if pp_Offset == 1 && pp_BumpMap == 0
		{
			color.rgb += offset.rgb;
		}
		#endif
	}
	#endif
	
	color = colorClamp(color);
	#if DISCARD_TRANSPARENT
		if (color.a == 0.0)
			discard;
	#endif
	
	#if pp_FogCtrl == 0
	{
		color.rgb = mix(color.rgb, uniformBuffer.sp_FOG_COL_RAM.rgb, fog_mode2(depth));
	}
	#endif
	#if pp_FogCtrl == 1 && pp_Offset==1 && pp_BumpMap == 0
	{
		color.rgb = mix(color.rgb, uniformBuffer.sp_FOG_COL_VERT.rgb, offset.a);
	}
	#endif
	
	#if pp_TriLinear == 1
	color *= pushConstants.trilinearAlpha;
	#endif
	
	#if cp_AlphaTest == 1
		color.a = round(color.a * 255.0) / 255.0;
		if (uniformBuffer.cp_AlphaTestValue > color.a)
			discard;
		color.a = 1.0;
	#endif

	//color.rgb = vec3(gl_FragCoord.w * uniformBuffer.sp_FOG_DENSITY / 128.0);
#else
	// SECACCUM == 1
	highp vec4 color = subpassLoad(secAccum);
#endif

	highp float w = 100000.0 * depth;
	gl_FragDepth = log2(1.0 + max(w, -0.999999)) / 34.0;

#if DITHERING == 1
	float ditherTable[16] = float[](
		5., 13.,  7., 15.,
		9.,  1., 11.,  3.,
		6., 14.,  4., 12.,
		10., 2.,  8.,  0.
	);
	float r = ditherTable[int(mod(gl_FragCoord.y, 4.)) * 4 + int(mod(gl_FragCoord.x, 4.))];
	vec4 dv = vec4(r, r, r, 1.) / uniformBuffer.ditherDivisor;
	color = clamp(floor(color * 255. + dv) / 255., 0., 1.);
#endif
	gl_FragColor = color;
}
)";

extern const char ModVolVertexShaderSource[] = R"(
layout (std140, set = 0, binding = 0) uniform VertexShaderUniforms
{
	mat4 ndcMat;
#if CLASSIC_STEREO
	vec4 stereoParams;
#endif
} uniformBuffer;

layout (location = 0) in vec4 in_pos;
layout (location = 0) out highp float depth;

void main()
{
	vec4 vpos = uniformBuffer.ndcMat * in_pos;
#if CLASSIC_STEREO
	// Dreamcast vertices carry reciprocal depth before the host perspective divide.
	vec4 stereo = uniformBuffer.stereoParams;
	if (stereo.x != 0.0 && in_pos.z > 0.0 && !isinf(in_pos.z))
	{
		float disparity = clamp(stereo.x * (in_pos.z - stereo.y), -stereo.z, stereo.z);
		if (stereo.w > 0.0)
			disparity *= 1.0 - smoothstep(stereo.w * 0.75, stereo.w, in_pos.z);
		vpos.x += disparity;
	}
#endif
	depth = vpos.z;
	#if SCALE_POS == 1
		float s = 1.0 / max(1.0, max(abs(vpos.x), abs(vpos.y)));
		vpos = vec4(vpos.xy * s, 0.0, s);
		depth *= s;
	#else
		vpos.w = 1.0;
		vpos.z = 0.0;
	#endif
	gl_Position = vpos;
}
)";

static const char ModVolFragmentShaderSource[] = R"(
layout (location = 0) in highp float depth;
layout (location = 0) out vec4 FragColor;

layout (push_constant) uniform pushBlock
{
	float sp_ShaderColor;
} pushConstants;

void main()
{
#if SCALE_POS == 1
	highp float w = 100000.0 * depth * gl_FragCoord.w;
#else
	highp float w = 100000.0 * depth;
#endif
	gl_FragDepth = log2(1.0 + max(w, -0.999999)) / 34.0;
	FragColor = vec4(0.0, 0.0, 0.0, pushConstants.sp_ShaderColor);
}
)";

static const char QuadVertexShaderSource[] = R"(
layout (location = 0) in vec3 in_pos;
layout (location = 1) in vec2 in_uv;

layout (location = 0) out vec2 outUV;

void main()
{
#if ROTATE == 0
	gl_Position = vec4(in_pos, 1.0);
#else
	gl_Position = vec4(in_pos.y, -in_pos.x, in_pos.z, 1.0);
#endif
	outUV = in_uv;
}
)";

static const char QuadFragmentShaderSource[] = R"(
layout (set = 0, binding = 0) uniform sampler2D tex;

layout (push_constant) uniform pushBlock
{
	vec4 color;
	vec2 uClamp;
} pushConstants;

layout (location = 0) in vec2 inUV;
layout (location = 0) out vec4 FragColor;

void main() 
{
	vec2 uv = inUV;
	if (pushConstants.uClamp.x <= pushConstants.uClamp.y)
		uv.x = clamp(uv.x, pushConstants.uClamp.x, pushConstants.uClamp.y);
#if IGNORE_TEX_ALPHA == 1
	FragColor.rgb = pushConstants.color.rgb * texture(tex, uv).rgb;
	FragColor.a = pushConstants.color.a;
#else
	FragColor = pushConstants.color * texture(tex, uv);
#endif
}
)";

static const char QuadDetailSource[] = R"(
struct Detail {
	int sharpening;
	float sharpness;
	float edgeAA;
};

float luma(vec3 rgb)
{
	return dot(rgb, vec3(0.2126, 0.7152, 0.0722));
}

bool detailEnabled(Detail d)
{
	return d.sharpness > 0.0 || d.edgeAA > 0.0;
}

// Require a continuing diagonal, not just a bright corner. The two normal
// taps must straddle the step (rejecting thin strokes), and at least one
// tangent must stay on this side (rejecting square corners and glyph tips).
// These comparisons use relative contrast in the texture's own color space.
float diagonalSupport(sampler2D sourceTex, vec2 uv, vec2 normal, float side)
{
	vec2 tangent = vec2(normal.x, -normal.y);
	float light = luma(textureLod(sourceTex, uv + normal, 0.0).rgb);
	float dark = luma(textureLod(sourceTex, uv - normal, 0.0).rgb);
	float span = light - dark;
	float same = side > 0.0 ? dark : light;
	float a = abs(luma(textureLod(sourceTex, uv + tangent, 0.0).rgb) - same);
	float b = abs(luma(textureLod(sourceTex, uv - tangent, 0.0).rgb) - same);
	float invSpan = 1.0 / max(span, 0.001);
	return smoothstep(0.003, 0.035, span)
			* (1.0 - smoothstep(0.20, 0.70, min(a, b) * invSpan))
			* (1.0 - 0.45 * smoothstep(0.25, 0.85, max(a, b) * invSpan));
}

vec3 resolveDetail(Detail d, sampler2D sourceTex, vec2 uv, vec2 stepUV,
		vec3 center, vec3 left, vec3 right, vec3 up, vec3 down)
{
	vec2 slope = vec2(luma(right - left), luma(down - up));
	vec2 gradient = abs(slope);
	float strongest = max(gradient.x, gradient.y);
	if (d.edgeAA > 0.0 && min(gradient.x, gradient.y) > 0.035) {
		vec2 bend = vec2(luma(left + right - 2.0 * center), luma(up + down - 2.0 * center));
		float stepWeight = smoothstep(0.035, 0.18, min(gradient.x, gradient.y))
				* smoothstep(0.05, 0.50, bend.x * bend.y / (strongest * strongest));
		if (stepWeight > 0.0) {
			float support = diagonalSupport(sourceTex, uv, sign(slope) * stepUV, bend.x);
			if (support > 0.0) {
				// Resolve toward the opposite side, weighted by the normal.
				// Never apply an opposing unsharp mask to a resolved silhouette.
				vec3 x = slope.x * bend.x > 0.0 ? right : left;
				vec3 y = slope.y * bend.y > 0.0 ? down : up;
				vec3 target = mix(x, y, gradient.y / (gradient.x + gradient.y));
				return mix(center, target, 0.28 * d.edgeAA * stepWeight * support);
			}
		}
	}
	if (d.sharpness <= 0.0)
		return center;

	vec3 low = min(center, min(min(left, right), min(up, down)));
	vec3 high = max(center, max(max(left, right), max(up, down)));
	float contrast = luma(high - low);
	// Limit gain in noise, at hard silhouettes and near the channel bounds.
	float gain = 1.5 * d.sharpness * smoothstep(0.003, 0.025, contrast)
			* (1.0 - smoothstep(0.20, 0.80, strongest));
	vec2 axis = vec2(0.5);
	if (d.sharpening >= 2) {
		axis = (gradient.yx + 0.04) / (gradient.x + gradient.y + 0.08);
		if (d.sharpening == 3) {
			gain *= smoothstep(0.006, 0.04, strongest);
		}
	}
	vec3 mean = 0.5 * (axis.x * (left + right) + axis.y * (up + down));
	vec3 limit = 0.5 * min(center - low, high - center);
	return center + clamp(gain * (center - mean), -limit, limit);
}
)";


static const char FinalFragmentShaderSource[] = R"(
layout (set = 0, binding = 0) uniform sampler2D tex;
layout (push_constant) uniform pushBlock
{
	int scaling;
	int antiRinging;
	Detail detail;
	vec2 footprint;
} pc;
layout (location = 0) in vec2 inUV;
layout (location = 0) out vec4 FragColor;

// Four taps per axis. Widen the kernel on a minified axis and normalize
// the truncated window so that constant colors survive any aspect ratio.
vec4 weights(float t, float footprint)
{
	vec4 d = abs(vec4(-1.0, 0.0, 1.0, 2.0) - t) / max(1.0, footprint);
	vec4 w;
	if (pc.scaling == 1) {
		// Catmull-Rom bicubic.
		w = mix(2.0 + d * (-4.0 + d * (2.5 - 0.5 * d)),
				1.0 + d * d * (1.5 * d - 2.5), lessThan(d, vec4(1.0)));
	} else if (footprint <= 1.0001) {
		// For Lanczos-2 the four sinc numerators share a sin(pi*t) factor.
		// Cancel it before normalization and handle exact texel centers.
		if (t < 0.00001)
			return vec4(0.0, 1.0, 0.0, 0.0);
		if (t > 0.99999)
			return vec4(0.0, 0.0, 1.0, 0.0);
		float s = sin(1.570796327 * t);
		float c = cos(1.570796327 * t);
		w = vec4(-c, s, c, -s) / (d * d);
	} else {
		vec4 x = max(d * 3.141592654, vec4(0.00001));
		w = sin(x) * sin(0.5 * x) / (x * x);
	}
	return w / dot(w, vec4(1.0));
}

vec3 resample(out vec3 low, out vec3 high)
{
	ivec2 size = textureSize(tex, 0);
	vec2 pos = inUV * vec2(size) - 0.5;
	vec4 wx = weights(fract(pos.x), pc.footprint.x);
	vec4 wy = weights(fract(pos.y), pc.footprint.y);
	ivec2 origin = ivec2(floor(pos)) - 1;
	vec3 result = vec3(0.0);
	low = vec3(1.0);
	high = vec3(0.0);
	if (all(lessThanEqual(pc.footprint, vec2(1.0)))) {
		// During enlargement the inner weights are nonnegative. A linear
		// fetch between those texels evaluates their weighted sum. Keep
		// both negative lobes separate for Bicubic and Lanczos.
		vec3 ax = vec3(wx.x, wx.y + wx.z, wx.w);
		vec3 ay = vec3(wy.x, wy.y + wy.z, wy.w);
		vec3 u = (float(origin.x) + vec3(0.5, 1.5 + wx.z / ax.y, 3.5)) / float(size.x);
		vec3 v = (float(origin.y) + vec3(0.5, 1.5 + wy.z / ay.y, 3.5)) / float(size.y);
		for (int y = 0; y < 3; ++y) {
			vec3 row = vec3(0.0);
			for (int x = 0; x < 3; ++x)
				row += ax[x] * textureLod(tex, vec2(u[x], v[y]), 0.0).rgb;
			result += ay[y] * row;
		}
		if (pc.antiRinging != 0) {
			// Keep the exact four-texel bounds even at clamped borders.
			for (int y = 1; y <= 2; ++y) for (int x = 1; x <= 2; ++x) {
				ivec2 tap = clamp(origin + ivec2(x, y), ivec2(0), size - 1);
				vec3 value = texelFetch(tex, tap, 0).rgb;
				low = min(low, value);
				high = max(high, value);
			}
		}
		return result;
	}
	for (int y = 0; y < 4; ++y) {
		vec3 row = vec3(0.0);
		for (int x = 0; x < 4; ++x) {
			ivec2 tap = clamp(origin + ivec2(x, y), ivec2(0), size - 1);
			vec3 value = texelFetch(tex, tap, 0).rgb;
			row += wx[x] * value;
			// Use the four enclosing texels plus any positive outer taps
			// when minifying. Negative lobes must not widen the clamp.
			if (pc.antiRinging != 0 && ((x >= 1 && x <= 2) || wx[x] > 0.0)
					&& ((y >= 1 && y <= 2) || wy[y] > 0.0)) {
				low = min(low, value);
				high = max(high, value);
			}
		}
		result += wy[y] * row;
	}
	return result;
}

void main()
{
	vec3 low, high;
	vec3 rgb;
	if (pc.scaling != 0) {
		rgb = resample(low, high);
		if (pc.antiRinging != 0)
			rgb = clamp(rgb, low, high);
	} else
		rgb = textureLod(tex, inUV, 0.0).rgb;
	if (detailEnabled(pc.detail)) {
		// Keep offsets symmetric for point sampling when minifying.
		vec2 radius = pc.detail.edgeAA > 0.0
				? clamp(round(pc.footprint), 1.0, 2.0) : vec2(1.0);
		vec2 stepUV = radius / vec2(textureSize(tex, 0));
		vec2 dx = vec2(stepUV.x, 0.0);
		vec2 dy = vec2(0.0, stepUV.y);
		rgb = resolveDetail(pc.detail, tex, inUV, stepUV, rgb,
				textureLod(tex, inUV - dx, 0.0).rgb, textureLod(tex, inUV + dx, 0.0).rgb,
				textureLod(tex, inUV - dy, 0.0).rgb, textureLod(tex, inUV + dy, 0.0).rgb);
	}
	FragColor = vec4(rgb, 1.0);
}
)";

extern const char N2LightShaderSource[] = R"(

layout (std140, set = 1, binding = 2) uniform N2VertexShaderUniforms
{
	mat4 mvMat;
	mat4 normalMat;
	mat4 projMat;
	ivec2 envMapping;
	int bumpMapping;
	int polyNumber;

	vec2 glossCoef;
	ivec2 constantColor;
} n2Uniform;

#define PI 3.1415926

#define LMODE_SINGLE_SIDED 0
#define LMODE_DOUBLE_SIDED 1
#define LMODE_DOUBLE_SIDED_WITH_TOLERANCE 2
#define LMODE_SPECIAL_EFFECT 3
#define LMODE_THIN_SURFACE 4
#define LMODE_BUMP_MAP 5

#define ROUTING_SPEC_TO_OFFSET 1
#define ROUTING_DIFF_TO_OFFSET 2
#define ROUTING_ATTENUATION 1	// not handled
#define ROUTING_FOG 2			// not handled
#define ROUTING_ALPHA 4
#define ROUTING_SUB 8

struct N2Light
{
	vec4 color;
	vec4 direction;	// For parallel/spot
	vec4 position;	// For spot/point

	int parallel;
	int routing;
	int dmode;
	int smode;

	ivec2 diffuse;
	ivec2 specular;

	float attnDistA;
	float attnDistB;
	float attnAngleA;	// For spot
	float attnAngleB;

	int distAttnMode;	// For spot/point
	int _pad1;
	int _pad2;
	int _pad3;
};

layout (std140, set = 1, binding = 3) uniform N2Lights
{
	N2Light lights[16];
	vec4 ambientBase[2];
	vec4 ambientOffset[2];
	ivec2 ambientMaterialBase;
	ivec2 ambientMaterialOffset;
	int lightCount;
	int useBaseOver;
	int bumpId0;
	int bumpId1;
} n2Lights;

void computeColors(inout vec4 baseCol, inout vec4 offsetCol, in int volIdx, in vec3 position, in vec3 normal)
{
	if (n2Uniform.constantColor[volIdx] == 1)
		return;
	vec3 diffuse = vec3(0.0);
	vec3 specular = vec3(0.0);
	float diffuseAlpha = 0.0;
	float specularAlpha = 0.0;
	vec3 reflectDir = reflect(normalize(position), normal);
	const float BASE_FACTOR = 2.0;

	for (int i = 0; i < n2Lights.lightCount; i++)
	{
		vec3 lightDir; // direction to the light
		vec3 lightColor = n2Lights.lights[i].color.rgb;
		if (n2Lights.lights[i].parallel == 1)
		{
			lightDir = normalize(n2Lights.lights[i].direction.xyz);
		}
		else
		{
			lightDir = normalize(n2Lights.lights[i].position.xyz - position);
			if (n2Lights.lights[i].attnDistA != 1.0 || n2Lights.lights[i].attnDistB != 0.0)
			{
				float distance = length(n2Lights.lights[i].position.xyz - position);
				if (n2Lights.lights[i].distAttnMode == 0)
					distance = 1.0 / distance;
				lightColor *= clamp(n2Lights.lights[i].attnDistB * distance + n2Lights.lights[i].attnDistA, 0.0, 1.0);
			}
			if (n2Lights.lights[i].attnAngleA != 1.0 || n2Lights.lights[i].attnAngleB != 0.0)
			{
				vec3 spotDir = n2Lights.lights[i].direction.xyz;
				float cosAngle = 1.0 - max(0.0, dot(lightDir, spotDir));
				lightColor *= clamp(cosAngle * n2Lights.lights[i].attnAngleB + n2Lights.lights[i].attnAngleA, 0.0, 1.0);
			}
		}
		if (n2Lights.lights[i].diffuse[volIdx] == 1)
		{
			float factor = (n2Lights.lights[i].routing & ROUTING_SUB) != 0 ? -BASE_FACTOR : BASE_FACTOR;
			if (n2Lights.lights[i].dmode == LMODE_SINGLE_SIDED)
				factor *= max(dot(normal, lightDir), 0.0);
			else if (n2Lights.lights[i].dmode == LMODE_DOUBLE_SIDED)
				factor *= abs(dot(normal, lightDir));

			if ((n2Lights.lights[i].routing & ROUTING_ALPHA) != 0)
				diffuseAlpha += lightColor.r * factor;
			else
			{
				if ((n2Lights.lights[i].routing & ROUTING_DIFF_TO_OFFSET) == 0)
					diffuse += lightColor * factor * baseCol.rgb;
				else
					specular += lightColor * factor * baseCol.rgb;
			}
		}
		if (n2Lights.lights[i].specular[volIdx] == 1)
		{
			float factor = (n2Lights.lights[i].routing & ROUTING_SUB) != 0 ? -BASE_FACTOR : BASE_FACTOR;
			if (n2Lights.lights[i].smode == LMODE_SINGLE_SIDED)
				factor *= clamp(pow(max(dot(lightDir, reflectDir), 0.0), n2Uniform.glossCoef[volIdx]), 0.0, 1.0);
			else if (n2Lights.lights[i].smode == LMODE_DOUBLE_SIDED)
				factor *= clamp(pow(abs(dot(lightDir, reflectDir)), n2Uniform.glossCoef[volIdx]), 0.0, 1.0);

			if ((n2Lights.lights[i].routing & ROUTING_ALPHA) != 0)
				specularAlpha += lightColor.r * factor;
			else
			{
				if ((n2Lights.lights[i].routing & ROUTING_SPEC_TO_OFFSET) == 0)
					diffuse += lightColor * factor * offsetCol.rgb;
				else
					specular += lightColor * factor * offsetCol.rgb;
			}
		}
	}
	// ambient light
	if (n2Lights.ambientMaterialBase[volIdx] == 1)
		diffuse += n2Lights.ambientBase[volIdx].rgb * baseCol.rgb;
	else
		diffuse += n2Lights.ambientBase[volIdx].rgb;
	if (n2Lights.ambientMaterialOffset[volIdx] == 1)
		specular += n2Lights.ambientOffset[volIdx].rgb * offsetCol.rgb;
	else
		specular += n2Lights.ambientOffset[volIdx].rgb;
	baseCol.rgb = diffuse;
	offsetCol.rgb = specular;

	baseCol.a += diffuseAlpha;
	offsetCol.a += specularAlpha;
	if (n2Lights.useBaseOver == 1)
	{
		vec4 overflow = max(baseCol - vec4(1.0), 0.0);
		offsetCol += overflow;
	}
	baseCol = clamp(baseCol, 0.0, 1.0);
	offsetCol = clamp(offsetCol, 0.0, 1.0);
}

void computeEnvMap(inout vec2 uv, in vec3 position, in vec3 normal)
{
	// Spherical mapping
	//vec3 r = reflect(normalize(position), normal);
	//float m = 2.0 * sqrt(r.x * r.x + r.y * r.y + (r.z + 1.0) * (r.z + 1.0));
	//uv += r.xy / m + 0.5;

	// Cheap env mapping
	uv += normal.xy / 2.0 + 0.5;
	uv = clamp(uv, 0.0, 1.0);
}

void computeBumpMap(inout vec4 color0, in vec4 color1, in vec3 position, in vec3 normal, in mat4 normalMat)
{
	// TODO
	//if (n2Lights.bumpId0 == -1)
		return;
	normal = normalize(normal);
	vec3 tangent = color0.xyz;
	if (tangent.x > 0.5)
		tangent.x -= 1.0;
	if (tangent.y > 0.5)
		tangent.y -= 1.0;
	if (tangent.z > 0.5)
		tangent.z -= 1.0;
	tangent = normalize(tangent);
	vec3 bitangent = color1.xyz;
	if (bitangent.x > 0.5)
		bitangent.x -= 1.0;
	if (bitangent.y > 0.5)
		bitangent.y -= 1.0;
	if (bitangent.z > 0.5)
		bitangent.z -= 1.0;
	bitangent = normalize(bitangent);

	float scaleDegree = color0.w;
	float scaleOffset = color1.w;

	vec3 lightDir; // direction to the light
	if (n2Lights.lights[n2Lights.bumpId0].parallel == 1)
		lightDir = n2Lights.lights[n2Lights.bumpId0].direction.xyz;
	else
		lightDir = n2Lights.lights[n2Lights.bumpId0].position.xyz - position;
	lightDir = normalize(lightDir * mat3(normalMat));

	float n = dot(lightDir, normal);
	float cosQ = dot(lightDir, tangent);
	float sinQ = dot(lightDir, bitangent);

	float sinT = clamp(n, 0.0, 1.0);
	float k1 = 1.0 - scaleDegree;
	float k2 = scaleDegree * sinT;
	float k3 = scaleDegree * sqrt(1.0 - sinT * sinT); // cos T

	float q = acos(cosQ);
	if (sinQ < 0.0)
		q = 2.0 * PI - q;

	color0.r = k2;
	color0.g = k3;
	color0.b = q / PI / 2.0;
	color0.a = k1;
	color0 = clamp(color0, 0.0, 1.0);
}
)";

static const char N2VertexShaderSource[] = R"(
layout (std140, set = 0, binding = 0) uniform VertexShaderUniforms
{
	mat4 ndcMat;
} uniformBuffer;

layout (location = 0) in vec4         in_pos;
layout (location = 1) in vec4         in_base;
layout (location = 2) in vec4         in_offs;
layout (location = 3) in mediump vec2 in_uv;
layout (location = 4) in vec3         in_normal;

layout (location = 0) INTERPOLATION out highp vec4 vtx_base;
layout (location = 1) INTERPOLATION out highp vec4 vtx_offs;
layout (location = 2) out highp vec3 vtx_uv;

void wDivide(inout vec4 vpos)
{
	vpos = vec4(vpos.xy / vpos.w, 1.0 / vpos.w, 1.0);
	vpos = uniformBuffer.ndcMat * vpos;
#if pp_Gouraud == 1
	vtx_base *= vpos.z;
	vtx_offs *= vpos.z;
#endif
	vtx_uv = vec3(vtx_uv.xy * vpos.z, vpos.z);
	vpos.w = 1.0;
	vpos.z = 0.0;
}

void main()
{
	vec4 vpos = n2Uniform.mvMat * in_pos;
	vtx_base = in_base;
	vtx_offs = in_offs;

	vec3 vnorm = normalize(mat3(n2Uniform.normalMat) * in_normal);

	// TODO bump mapping
	if (n2Uniform.bumpMapping == 0)
	{
		computeColors(vtx_base, vtx_offs, 0, vpos.xyz, vnorm);
		#if pp_Texture == 0
				vtx_base += vtx_offs;
		#endif
	}

	vtx_uv.xy = in_uv;
	if (n2Uniform.envMapping[0] == 1)
		computeEnvMap(vtx_uv.xy, vpos.xyz, vnorm);

	vpos = n2Uniform.projMat * vpos;
	wDivide(vpos);

	gl_Position = vpos;
}
)";

extern const char N2ModVolVertexShaderSource[] = R"(
layout (std140, set = 0, binding = 0) uniform VertexShaderUniforms
{
	mat4 ndcMat;
} uniformBuffer;

layout (std140, set = 1, binding = 2) uniform N2VertexShaderUniforms
{
	mat4 mvMat;
	mat4 normalMat;
	mat4 projMat;
	ivec2 envMapping;
	int bumpMapping;
	int polyNumber;

	vec2 glossCoef;
	ivec2 constantColor;
} n2Uniform;

layout (location = 0) in vec4 in_pos;
layout (location = 0) out highp float depth;

void wDivide(inout vec4 vpos)
{
	vpos = vec4(vpos.xy / vpos.w, 1.0 / vpos.w, 1.0);
	vpos = uniformBuffer.ndcMat * vpos;
	depth = vpos.z;
	vpos.w = 1.0;
	vpos.z = 0.0;
}

void main()
{
	vec4 vpos = n2Uniform.mvMat * in_pos;
	vpos.z = min(vpos.z, -0.001);
	vpos = n2Uniform.projMat * vpos;
	wDivide(vpos);

	gl_Position = vpos;
}
)";

vk::UniqueShaderModule ShaderManager::compileShader(const VertexShaderParams& params)
{
	VulkanSource src;
	if (!params.naomi2)
	{
		src.addConstant("pp_Gouraud", (int)params.gouraud)
				.addConstant("SCALE_POS", (int)params.scalePos)
				.addSource(GouraudSource)
				.addSource(VertexShaderSource);
	}
	else
	{
		src.addConstant("pp_Gouraud", (int)params.gouraud)
				.addConstant("pp_Texture", (int)params.texture)
				.addSource(GouraudSource)
				.addSource(N2LightShaderSource)
				.addSource(N2VertexShaderSource);
	}
	return ShaderCompiler::Compile(vk::ShaderStageFlagBits::eVertex, src.generate());
}

vk::UniqueShaderModule ShaderManager::compileShader(const FragmentShaderParams& params)
{
	VulkanSource src;
	if (params.edgeSampling == EdgeSampling::Triangle)
		src.setHeader("#version 450\n#extension GL_EXT_fragment_shader_barycentric : require");
	src.addConstant("cp_AlphaTest", (int)params.alphaTest)
		.addConstant("pp_EdgeSampling", (int)params.edgeSampling)
		.addConstant("pp_ClipInside", (int)params.insideClipTest)
		.addConstant("pp_UseAlpha", (int)params.useAlpha)
		.addConstant("pp_Texture", (int)params.texture)
		.addConstant("pp_IgnoreTexA", (int)params.ignoreTexAlpha)
		.addConstant("pp_ShadInstr", params.shaderInstr)
		.addConstant("pp_Offset", (int)params.offset)
		.addConstant("pp_FogCtrl", params.fog)
		.addConstant("pp_Gouraud", (int)params.gouraud)
		.addConstant("pp_BumpMap", (int)params.bumpmap)
		.addConstant("ColorClamping", (int)params.clamping)
		.addConstant("pp_TriLinear", (int)params.trilinear)
		.addConstant("pp_Palette", params.palette)
		.addConstant("pp_SampleTextureFilter", params.sampleTextureFilter)
		.addConstant("pp_MaxFilteredTextureSize", params.maxFilteredTextureSize)
		.addConstant("SCALE_POS", (int)params.scalePos)
		.addConstant("DITHERING", (int)params.dithering)
		.addConstant("SECACCUM", (int)params.secAccum)
		.addConstant("DISCARD_TRANSPARENT", (int)params.discardTransparent)
		.addSource(GouraudSource)
		.addSource(FragmentShaderTop)
		.addSource(FragmentShaderCommon)
		.addSource(FragmentShaderMain);
	const bool hud = params.edgeSampling == EdgeSampling::Hud || params.edgeSampling == EdgeSampling::HudLinear;
	if (params.edgeSampling == EdgeSampling::Triangle || hud)
	{
		vk::UniqueShaderModule shader;
		std::string error;
		if (ShaderCompiler::TryCompile(vk::ShaderStageFlagBits::eFragment, src.generate(), shader, error))
			return shader;
		WARN_LOG(RENDERER, "Vulkan %s sampling unavailable: %s", hud ? "HUD" : "triangle edge", error.c_str());
		auto fallback = params;
		fallback.edgeSampling = hud ? EdgeSampling::Off : EdgeSampling::Texture;
		return compileShader(fallback);
	}
	return ShaderCompiler::Compile(vk::ShaderStageFlagBits::eFragment, src.generate());
}

vk::UniqueShaderModule ShaderManager::compileShader(const ModVolShaderParams& params)
{
	return ShaderCompiler::Compile(vk::ShaderStageFlagBits::eVertex,
			VulkanSource().addConstant("SCALE_POS", (int)params.scalePos)
				.addConstant("CLASSIC_STEREO", (int)params.stereo)
				.addSource(params.naomi2 ? N2ModVolVertexShaderSource : ModVolVertexShaderSource).generate());
}

vk::UniqueShaderModule ShaderManager::compileModVolFragmentShader(bool scalePos)
{
	return ShaderCompiler::Compile(vk::ShaderStageFlagBits::eFragment,
			VulkanSource().addConstant("SCALE_POS", (int)scalePos)
				.addSource(ModVolFragmentShaderSource).generate());
}

vk::UniqueShaderModule ShaderManager::compileQuadVertexShader(bool rotate)
{
	VulkanSource src;
	src.addConstant("ROTATE", (int)rotate)
			.addSource(QuadVertexShaderSource);
	return ShaderCompiler::Compile(vk::ShaderStageFlagBits::eVertex, src.generate());
}

vk::UniqueShaderModule ShaderManager::compileQuadFragmentShader(bool ignoreTexAlpha)
{
	VulkanSource src;
	src.addConstant("IGNORE_TEX_ALPHA", (int)ignoreTexAlpha)
			.addSource(QuadFragmentShaderSource);
	return ShaderCompiler::Compile(vk::ShaderStageFlagBits::eFragment,src.generate());
}

vk::ShaderModule ShaderManager::GetFinalFragmentShader()
{
	if (!finalFragmentShader)
		finalFragmentShader = ShaderCompiler::CompileOptional(vk::ShaderStageFlagBits::eFragment,
				VulkanSource().addSource(QuadDetailSource).addSource(FinalFragmentShaderSource).generate());
	return finalFragmentShader.get();
}

vk::ShaderModule ShaderManager::GetFastFragmentShader()
{
	if (!fastFragmentShader)
		fastFragmentShader = ShaderCompiler::CompileOptional(vk::ShaderStageFlagBits::eFragment,
				VulkanSource().addSource(FastFragmentShaderSource).generate());
	return fastFragmentShader.get();
}

vk::ShaderModule ShaderManager::GetFSRFragmentShader(bool rcas)
{
	auto& shader = rcas ? rcasFragmentShader : easuFragmentShader;
	if (!shader)
		shader = ShaderCompiler::CompileOptional(vk::ShaderStageFlagBits::eFragment,
				VulkanSource().addSource(rcas ? FsrRcasFragmentShaderSource : FsrEasuFragmentShaderSource).generate());
	return shader.get();
}
