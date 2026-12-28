// Portions Copyright 2026 The Hollycast Authors
#include "glcache.h"
#include "gles.h"
#include "quad.h"
#include "hw/pvr/ta.h"
#ifndef LIBRETRO
#include "gl_shader_chain.h"
#include "rend/stereo_sbs.h"
#include "rend/osd.h"
#include "ui/gui.h"
#include "ui/settings_new.h"
#else
#include "rend/gles/postprocess.h"
#include "vmu_xhair.h"
#endif
#include "wsi/gl_context.h"
#include "emulator.h"
#include "naomi2.h"
#include "oslib/i18n.h"
#ifndef LIBRETRO
#include "ui/performance_overlay.h"
#endif

#ifdef TEST_AUTOMATION
#include "cfg/cfg.h"
#endif

#include <cmath>
#include <memory>
#include <string>

#ifdef GLES
#ifndef GL_RED
#define GL_RED                            0x1903
#endif
#ifndef GL_MAJOR_VERSION
#define GL_MAJOR_VERSION                  0x821B
#endif
#ifndef GL_MINOR_VERSION
#define GL_MINOR_VERSION                  0x821C
#endif
#endif

namespace
{
#if defined(_WIN32)
using TextureStorage2DProc = void (__stdcall *)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
using CompressedTextureSubImage2DProc = void (__stdcall *)(GLenum, GLint, GLint, GLint,
		GLsizei, GLsizei, GLenum, GLsizei, const void *);
#else
using TextureStorage2DProc = void (*)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
using CompressedTextureSubImage2DProc = void (*)(GLenum, GLint, GLint, GLint,
		GLsizei, GLsizei, GLenum, GLsizei, const void *);
#endif

#if !defined(TARGET_IPHONE)
TextureStorage2DProc textureStorage2DProc = nullptr;
CompressedTextureSubImage2DProc compressedTextureSubImage2DProc = nullptr;
#endif
}

bool hasGlExtension(const char *wanted)
{
#if !defined(GLES2)
	if (gl.gl_major >= 3)
	{
		GLint count = 0;
		glGetIntegerv(GL_NUM_EXTENSIONS, &count);
		for (GLint i = 0; i < count; ++i)
		{
			const char *extension = reinterpret_cast<const char *>(glGetStringi(GL_EXTENSIONS, i));
			if (extension != nullptr && !strcmp(extension, wanted))
				return true;
		}
		return false;
	}
#endif
	const char *extensions = reinterpret_cast<const char *>(glGetString(GL_EXTENSIONS));
	if (extensions == nullptr)
		return false;
	const std::string allExtensions = std::string(" ") + extensions + " ";
	return allExtensions.find(std::string(" ") + wanted + " ") != std::string::npos;
}

namespace
{
void findTextureStorageSupport()
{
	gl.textureStorageSupported = false;
#if !defined(TARGET_IPHONE)
	textureStorage2DProc = nullptr;
	compressedTextureSubImage2DProc = nullptr;
#endif
	const bool core = gl.is_gles
			? gl.gl_major >= 3
			: gl.gl_major > 4 || (gl.gl_major == 4 && gl.gl_minor >= 2);
	const bool arb = !gl.is_gles && hasGlExtension("GL_ARB_texture_storage");
	const bool ext = hasGlExtension("GL_EXT_texture_storage");
	if (!core && !arb && !ext)
		return;

#if defined(TARGET_IPHONE)
	gl.textureStorageSupported = core;
#else
#if defined(LIBRETRO)
	const char *procName = core || arb ? "glTexStorage2D" : "glTexStorage2DEXT";
	glsm_ctx_proc_address_t procAddress{};
	if (glsm_ctl(GLSM_CTL_PROC_ADDRESS_GET, &procAddress) && procAddress.addr != nullptr)
	{
		textureStorage2DProc = reinterpret_cast<TextureStorage2DProc>(procAddress.addr(procName));
		compressedTextureSubImage2DProc = reinterpret_cast<CompressedTextureSubImage2DProc>(
				procAddress.addr("glCompressedTexSubImage2D"));
	}
#else
	if (core || arb)
		textureStorage2DProc = reinterpret_cast<TextureStorage2DProc>(glTexStorage2D);
	else
		textureStorage2DProc = reinterpret_cast<TextureStorage2DProc>(glTexStorage2DEXT);
	compressedTextureSubImage2DProc = reinterpret_cast<CompressedTextureSubImage2DProc>(
			glCompressedTexSubImage2D);
#endif
	gl.textureStorageSupported = textureStorage2DProc != nullptr
			&& compressedTextureSubImage2DProc != nullptr;
#endif
}
}

bool allocateImmutableTextureStorage(GLsizei levels, GLenum internalFormat,
		GLsizei width, GLsizei height)
{
	if (!gl.textureStorageSupported)
		return false;
#if defined(TARGET_IPHONE)
	glTexStorage2D(GL_TEXTURE_2D, levels, internalFormat, width, height);
#else
	textureStorage2DProc(GL_TEXTURE_2D, levels, internalFormat, width, height);
#endif
	return true;
}

void uploadCompressedTextureSubImage2D(GLint level, GLsizei width, GLsizei height,
		GLenum format, GLsizei imageSize, const void *data)
{
#if defined(TARGET_IPHONE)
	glCompressedTexSubImage2D(GL_TEXTURE_2D, level, 0, 0, width, height,
			format, imageSize, data);
#else
	compressedTextureSubImage2DProc(GL_TEXTURE_2D, level, 0, 0, width, height,
			format, imageSize, data);
#endif
}

//Fragment and vertex shaders code

const char* ShaderCompatSource = R"(
#define GLES2 0 							
#define GLES3 1 							
#define GL2 2								
#define GL3 3								
											
#if TARGET_GL == GL2 						
#define highp								
#define lowp								
#define mediump								
#endif										
#if TARGET_GL == GLES3						
out highp vec4 FragColor;					
#define gl_FragColor FragColor				
#define FOG_CHANNEL r						
#elif TARGET_GL == GL3						
out highp vec4 FragColor;					
#define gl_FragColor FragColor				
#define FOG_CHANNEL r						
#else										
#define texture texture2D					
#define FOG_CHANNEL a						
#endif										
)";

const char *VertexCompatShader = R"(
#if TARGET_GL == GLES2 || TARGET_GL == GL2
#define in attribute
#define out varying
#endif
)";

const char *PixelCompatShader = R"(
#if TARGET_GL == GLES2 || TARGET_GL == GL2
#define in varying
#endif
)";

const char* GouraudSource = R"(
#if (TARGET_GL == GL3 || TARGET_GL == GLES3) && pp_Gouraud == 0
	#define INTERPOLATION flat
#else
	#define INTERPOLATION
#endif
)";

static const char* VertexShaderSource = R"(
/* Vertex constants*/ 
uniform highp vec4 depth_scale;
uniform highp mat4 ndcMat;
uniform highp float sp_FOG_DENSITY;
#ifdef STEREO_SBS
uniform highp vec4 stereoParams;
in lowp float in_background;
#endif

/* Vertex input */
in highp vec4 in_pos;
in lowp vec4 in_base;
in lowp vec4 in_offs;
in highp vec2 in_uv;
/* output */
INTERPOLATION out highp vec4 vtx_base;
INTERPOLATION out highp vec4 vtx_offs;
out highp vec3 vtx_uv;

void main()
{
	highp vec4 vpos = ndcMat * in_pos;
#ifdef STEREO_SBS
	// Shift guest reciprocal depth in normalized screen coordinates before either
	// interpolation path applies its own homogeneous-coordinate convention.
	// A finite-positive comparison also works with legacy GLSL, which lacks isinf.
	if (stereoParams.x != 0.0 && in_background == 0.0 && in_pos.z > 0.0 && in_pos.z <= 3.402823e38)
	{
		highp float disparity = clamp((in_pos.z - stereoParams.y) * stereoParams.x, -stereoParams.z, stereoParams.z);
		if (stereoParams.w > 0.0)
			disparity *= 1.0 - smoothstep(stereoParams.w * 0.75, stereoParams.w, in_pos.z);
		vpos.x += disparity;
	}
#endif
	vtx_base = in_base;
	vtx_offs = in_offs;
#if TARGET_GL == GLES2
	vtx_uv = vec3(in_uv, vpos.z * sp_FOG_DENSITY);
	vpos.w = 1.0 / vpos.z;
	vpos.z = depth_scale.x + depth_scale.y * vpos.w;
	vpos.xy *= vpos.w;
#else
	#if pp_Gouraud == 1
		vtx_base *= vpos.z;
		vtx_offs *= vpos.z;
	#endif
	vtx_uv = vec3(in_uv * vpos.z, vpos.z);
	#if SCALE_POS == 1
		// Same screen position, but keep clip coords small so the GPU clipper
		// never sees huge values. Varyings are pre-multiplied by the clip w and
		// recovered in the fragment shader with gl_FragCoord.w.
		highp float s = 1.0 / max(1.0, max(abs(vpos.x), abs(vpos.y)));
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
#endif
	gl_Position = vpos;
}
)";

const char* PixelPipelineShader = R"(
#define PI 3.1415926

/* Shader program params*/
/* gles has no alpha test stage, so its emulated on the shader */
uniform highp float cp_AlphaTestValue;
uniform lowp vec4 pp_ClipTest;
uniform lowp vec3 sp_FOG_COL_RAM,sp_FOG_COL_VERT;
uniform highp float sp_FOG_DENSITY;
#if TARGET_GL == GLES3 && pp_SampleTextureFilter >= 5 && pp_SampleTextureFilter <= 7
// MMPX compares RGBA8 bytes, so GLES reads must retain all eight bits.
uniform highp sampler2D tex;
#else
uniform sampler2D tex;
#endif
uniform sampler2D fog_table;
uniform lowp float trilinear_alpha;
uniform lowp vec4 fog_clamp_min;
uniform lowp vec4 fog_clamp_max;
#if pp_Palette != 0
#if TARGET_GL == GLES3 && pp_SampleTextureFilter >= 5 && pp_SampleTextureFilter <= 7
uniform highp sampler2D palette;
#else
uniform sampler2D palette;
#endif
uniform mediump int palette_index;
#if TARGET_GL == GLES2 || TARGET_GL == GL2
uniform lowp vec2 texSize;
#endif
#endif
#if DITHERING == 1
uniform lowp vec4 ditherDivisor;
#endif
#if SECACCUM == 1
uniform sampler2D secAccum;
#if TARGET_GL == GLES2 || TARGET_GL == GL2
uniform lowp vec2 secAccumSize;
#endif
#endif

/* Vertex input*/
INTERPOLATION in highp vec4 vtx_base;
INTERPOLATION in highp vec4 vtx_offs;
in highp vec3 vtx_uv;

lowp float fog_mode2(highp float w)
{
	highp float z = clamp(
#if TARGET_GL == GLES2
						  vtx_uv.z
#else
						  sp_FOG_DENSITY * w
#endif
											, 1.0, 255.9999);
	mediump float exp = floor(log2(z));
	highp float m = z * 16.0 / pow(2.0, exp) - 16.0;
	mediump float idx = floor(m) + exp * 16.0 + 0.5;
	highp vec4 fog_coef = texture(fog_table, vec2(idx / 128.0, 0.75 - (m - floor(m)) / 2.0));
	return fog_coef.FOG_CHANNEL;
}

highp vec4 fog_clamp(lowp vec4 col)
{
#if FogClamping == 1
	return clamp(col, fog_clamp_min, fog_clamp_max);
#else
	return col;
#endif
}

#if pp_Palette != 0

#if TARGET_GL == GLES3 && pp_SampleTextureFilter >= 5 && pp_SampleTextureFilter <= 7
highp vec4 getPaletteEntry(highp float colorIndex)
#else
lowp vec4 getPaletteEntry(highp float colorIndex)
#endif
{
	highp int color_idx = int(floor(colorIndex * 255.0 + 0.5)) + palette_index;
#if TARGET_GL == GLES2 || TARGET_GL == GL2
    highp vec2 c = vec2((mod(float(color_idx), 32.0) * 2.0 + 1.0) / 64.0, (float(color_idx / 32) * 2.0 + 1.0) / 64.0);
	return texture(palette, c);
#else
    highp ivec2 c = ivec2(color_idx % 32, color_idx / 32);
	return texelFetch(palette, c, 0);
#endif
}

#endif

#if pp_Palette == 1		// Nearest filtering

lowp vec4 palettePixel(highp vec3 coords)
{
#if TARGET_GL == GLES2 || TARGET_GL == GL2
	return getPaletteEntry(texture(tex, coords.xy).FOG_CHANNEL);
#else
	return getPaletteEntry(textureProj(tex, coords).FOG_CHANNEL);
#endif

}

#elif pp_Palette == 2		// Bi-linear filtering

lowp vec4 palettePixelBilinear(highp vec3 coords)
{
#if TARGET_GL != GLES2 && TARGET_GL != GL2
	coords.xy /= coords.z;
#endif
#if TARGET_GL != GLES2 && TARGET_GL != GL2
	lowp vec2 texSize = vec2(textureSize(tex, 0));
#endif
	highp vec2 pixCoord = coords.xy * texSize - 0.5;		// coordinates of top left pixel
	highp vec2 originPixCoord = floor(pixCoord);

	highp vec2 sampleUV = (originPixCoord + 0.5) / texSize;	// UV coordinates of center of top left pixel

    // Sample from all surrounding texels
    lowp vec4 c00 = getPaletteEntry(texture(tex, sampleUV).FOG_CHANNEL);
#if TARGET_GL != GLES2 && TARGET_GL != GL2
    lowp vec4 c01 = getPaletteEntry(textureOffset(tex, sampleUV, ivec2(0, 1)).FOG_CHANNEL);
    lowp vec4 c11 = getPaletteEntry(textureOffset(tex, sampleUV, ivec2(1, 1)).FOG_CHANNEL);
    lowp vec4 c10 = getPaletteEntry(textureOffset(tex, sampleUV, ivec2(1, 0)).FOG_CHANNEL);
#else
	sampleUV = (originPixCoord + vec2(0.5, 1.5)) / texSize;
    lowp vec4 c01 = getPaletteEntry(texture(tex, sampleUV).FOG_CHANNEL);
	sampleUV = (originPixCoord + vec2(1.5, 1.5)) / texSize;
    lowp vec4 c11 = getPaletteEntry(texture(tex, sampleUV).FOG_CHANNEL);
	sampleUV = (originPixCoord + vec2(1.5, 0.5)) / texSize;
    lowp vec4 c10 = getPaletteEntry(texture(tex, sampleUV).FOG_CHANNEL);
#endif

	highp vec2 weight = pixCoord - originPixCoord;

    // Bi-linear mixing
    lowp vec4 temp0 = mix(c00, c10, weight.x);
    lowp vec4 temp1 = mix(c01, c11, weight.x);
    return mix(temp0, temp1, weight.y);
}

#endif

#if pp_Texture == 1 && pp_SampleTextureFilter != 0 && TARGET_GL != GLES2 && TARGET_GL != GL2

highp vec2 projectTextureCoords(highp vec3 coords)
{
	return coords.xy / coords.z;
}

// Decoding and effective alpha belong to the sampled area, not the whole polygon.
struct TextureSampleState
{
	bool palette;
	bool ignoreAlpha;
};

highp vec4 sampleSourceTexel(TextureSampleState state, highp vec2 uv)
{
	// Reconstruction coordinates and tap spacing are defined against mip level zero.
	highp vec4 color = textureLod(tex, uv, 0.0);
#if pp_Palette != 0
	if (state.palette)
		color = getPaletteEntry(color.FOG_CHANNEL);
#endif
	// IgnoreTexA must take effect before any alpha-weighted reconstruction.
	if (state.ignoreAlpha)
		color.a = 1.0;
	return color;
}

lowp vec4 legacyTextureSample(TextureSampleState state, highp vec3 coords)
{
#if pp_Palette != 0
	if (state.palette)
	{
#if pp_Palette == 1
		return palettePixel(coords);
#else
		return palettePixelBilinear(coords);
#endif
	}
#endif
	return textureProj(tex, coords);
}

bool sampleTextureFilterEligible()
{
#if pp_MaxFilteredTextureSize >= 1024
	return true;
#else
	highp vec2 sourceTexSize = vec2(textureSize(tex, 0));
	// Match the xBRZ width buckets: 8x16 matches 8x8, while 16x8 matches 16x16.
	return sourceTexSize.x <= float(pp_MaxFilteredTextureSize);
#endif
}

highp float jincDistance(highp vec2 a, highp vec2 b)
{
	highp vec2 v = b - a;
	return sqrt(dot(v, v));
}

highp vec4 jincResampler(highp vec4 x)
{
	const highp float wa = 1.382300768;
	const highp float wb = 2.576105976;
	const highp float wawb = wa * wb;
	highp vec4 a = sin(x * wa) * sin(x * wb) / (x * x);
	bvec4 zero = equal(x, vec4(0.0));
	return vec4(zero.x ? wawb : a.x, zero.y ? wawb : a.y, zero.z ? wawb : a.z, zero.w ? wawb : a.w);
}

lowp vec4 alphaWeightedBilinear(TextureSampleState state, highp vec2 uv, bool noEdgeBlend)
{
	highp vec2 sourceTexSize = vec2(textureSize(tex, 0));
	highp vec2 pixCoord = uv * sourceTexSize - 0.5;
	highp vec2 originPixCoord = floor(pixCoord);
	highp vec2 sampleUV = (originPixCoord + 0.5) / sourceTexSize;
	highp vec2 texelStep = vec2(1.0) / sourceTexSize;

	lowp vec4 c00 = sampleSourceTexel(state, sampleUV);
	lowp vec4 c10 = sampleSourceTexel(state, sampleUV + vec2(texelStep.x, 0.0));
	lowp vec4 c01 = sampleSourceTexel(state, sampleUV + vec2(0.0, texelStep.y));
	lowp vec4 c11 = sampleSourceTexel(state, sampleUV + texelStep);

	highp vec2 weight = pixCoord - originPixCoord;
	highp vec4 color = mix(mix(vec4(c00.rgb * c00.a, c00.a), vec4(c10.rgb * c10.a, c10.a), weight.x),
			mix(vec4(c01.rgb * c01.a, c01.a), vec4(c11.rgb * c11.a, c11.a), weight.x), weight.y);

	if (color.a > 0.0)
		color.rgb /= color.a;
	if (noEdgeBlend)
		color.a = color.a >= 0.5 ? 1.0 : 0.0;
	return color;
}

lowp vec4 jinc2Sample(TextureSampleState state, highp vec2 uv, bool noEdgeBlend)
{
	const highp float arStrength = 0.8;
	highp vec2 sourceTexSize = vec2(textureSize(tex, 0));
	highp vec2 pc = uv * sourceTexSize;
	highp vec2 tc = floor(pc - vec2(0.5)) + vec2(0.5);
	highp vec2 dx = vec2(1.0, 0.0);
	highp vec2 dy = vec2(0.0, 1.0);

	highp vec4 w0 = jincResampler(vec4(jincDistance(pc, tc - dx - dy), jincDistance(pc, tc - dy), jincDistance(pc, tc + dx - dy), jincDistance(pc, tc + dx * 2.0 - dy)));
	highp vec4 w1 = jincResampler(vec4(jincDistance(pc, tc - dx), jincDistance(pc, tc), jincDistance(pc, tc + dx), jincDistance(pc, tc + dx * 2.0)));
	highp vec4 w2 = jincResampler(vec4(jincDistance(pc, tc - dx + dy), jincDistance(pc, tc + dy), jincDistance(pc, tc + dx + dy), jincDistance(pc, tc + dx * 2.0 + dy)));
	highp vec4 w3 = jincResampler(vec4(jincDistance(pc, tc - dx + dy * 2.0), jincDistance(pc, tc + dy * 2.0), jincDistance(pc, tc + dx + dy * 2.0), jincDistance(pc, tc + dx * 2.0 + dy * 2.0)));

	highp vec2 baseUV = tc / sourceTexSize;
	dx /= sourceTexSize;
	dy /= sourceTexSize;

	highp vec4 c00 = sampleSourceTexel(state, baseUV - dx - dy);
	highp vec4 c10 = sampleSourceTexel(state, baseUV - dy);
	highp vec4 c20 = sampleSourceTexel(state, baseUV + dx - dy);
	highp vec4 c30 = sampleSourceTexel(state, baseUV + dx * 2.0 - dy);
	highp vec4 c01 = sampleSourceTexel(state, baseUV - dx);
	highp vec4 c11 = sampleSourceTexel(state, baseUV);
	highp vec4 c21 = sampleSourceTexel(state, baseUV + dx);
	highp vec4 c31 = sampleSourceTexel(state, baseUV + dx * 2.0);
	highp vec4 c02 = sampleSourceTexel(state, baseUV - dx + dy);
	highp vec4 c12 = sampleSourceTexel(state, baseUV + dy);
	highp vec4 c22 = sampleSourceTexel(state, baseUV + dx + dy);
	highp vec4 c32 = sampleSourceTexel(state, baseUV + dx * 2.0 + dy);
	highp vec4 c03 = sampleSourceTexel(state, baseUV - dx + dy * 2.0);
	highp vec4 c13 = sampleSourceTexel(state, baseUV + dy * 2.0);
	highp vec4 c23 = sampleSourceTexel(state, baseUV + dx + dy * 2.0);
	highp vec4 c33 = sampleSourceTexel(state, baseUV + dx * 2.0 + dy * 2.0);

	c00.rgb *= c00.a; c10.rgb *= c10.a; c20.rgb *= c20.a; c30.rgb *= c30.a;
	c01.rgb *= c01.a; c11.rgb *= c11.a; c21.rgb *= c21.a; c31.rgb *= c31.a;
	c02.rgb *= c02.a; c12.rgb *= c12.a; c22.rgb *= c22.a; c32.rgb *= c32.a;
	c03.rgb *= c03.a; c13.rgb *= c13.a; c23.rgb *= c23.a; c33.rgb *= c33.a;

	highp float wsum = max(dot(w0, vec4(1.0)) + dot(w1, vec4(1.0)) + dot(w2, vec4(1.0)) + dot(w3, vec4(1.0)), 0.000001);
	highp vec4 color = vec4(
		dot(w0, vec4(c00.r, c10.r, c20.r, c30.r)) + dot(w1, vec4(c01.r, c11.r, c21.r, c31.r)) + dot(w2, vec4(c02.r, c12.r, c22.r, c32.r)) + dot(w3, vec4(c03.r, c13.r, c23.r, c33.r)),
		dot(w0, vec4(c00.g, c10.g, c20.g, c30.g)) + dot(w1, vec4(c01.g, c11.g, c21.g, c31.g)) + dot(w2, vec4(c02.g, c12.g, c22.g, c32.g)) + dot(w3, vec4(c03.g, c13.g, c23.g, c33.g)),
		dot(w0, vec4(c00.b, c10.b, c20.b, c30.b)) + dot(w1, vec4(c01.b, c11.b, c21.b, c31.b)) + dot(w2, vec4(c02.b, c12.b, c22.b, c32.b)) + dot(w3, vec4(c03.b, c13.b, c23.b, c33.b)),
		dot(w0, vec4(c00.a, c10.a, c20.a, c30.a)) + dot(w1, vec4(c01.a, c11.a, c21.a, c31.a)) + dot(w2, vec4(c02.a, c12.a, c22.a, c32.a)) + dot(w3, vec4(c03.a, c13.a, c23.a, c33.a))) / wsum;

	color = mix(color, clamp(color, min(min(c11, c21), min(c12, c22)), max(max(c11, c21), max(c12, c22))), arStrength);
	if (color.a > 0.0)
		color.rgb /= color.a;
	if (noEdgeBlend)
		color.a = color.a >= 0.5 ? 1.0 : 0.0;
	return color;
}

// MMPX compares decoded RGBA8 values, including adjacent byte values.
bool colorEq(highp vec4 a, highp vec4 b) { return all(equal(floor(clamp(a, 0.0, 1.0) * 255.0 + 0.5), floor(clamp(b, 0.0, 1.0) * 255.0 + 0.5))); }
bool mmpxAllEq2(highp vec4 value, highp vec4 a, highp vec4 b) { return colorEq(value, a) && colorEq(value, b); }
bool mmpxAllEq4(highp vec4 value, highp vec4 a, highp vec4 b, highp vec4 c, highp vec4 d) { return colorEq(value, a) && colorEq(value, b) && colorEq(value, c) && colorEq(value, d); }
bool mmpxAnyEq3(highp vec4 value, highp vec4 a, highp vec4 b, highp vec4 c) { return colorEq(value, a) || colorEq(value, b) || colorEq(value, c); }
bool mmpxNoneEq4(highp vec4 value, highp vec4 a, highp vec4 b, highp vec4 c, highp vec4 d) { return !colorEq(value, a) && !colorEq(value, b) && !colorEq(value, c) && !colorEq(value, d); }
highp float mmpxLuma(highp vec4 color)
{
	// Match the packed RGBA8 rule, including nonzero luma for opaque texels.
	highp vec4 bytes = floor(clamp(color, 0.0, 1.0) * 255.0 + 0.5);
	return (bytes.r + bytes.g + bytes.b + 1.0) * (256.0 - bytes.a);
}
highp vec4 mmpxResultColor(highp vec4 result, highp vec4 center) { return pp_SampleTextureFilter == 6 && !colorEq(result, center) ? mix(result, center, 0.25) : result; }

highp vec4 mmpxSample(TextureSampleState state, highp vec2 uv)
{
	highp vec2 sourceTexSize = vec2(textureSize(tex, 0));
	highp vec2 bcoords = floor(uv * sourceTexSize);
	highp vec2 baseUV = (bcoords + 0.5) / sourceTexSize;
	highp vec2 invTexSize = vec2(1.0) / sourceTexSize;

	// MMPX is a MIT-licensed style-preserving pixel-art magnifier by Morgan McGuire and Mara Gagiu.
	highp vec4 A = sampleSourceTexel(state, baseUV + vec2(-1.0, -1.0) * invTexSize);
	highp vec4 B = sampleSourceTexel(state, baseUV + vec2( 0.0, -1.0) * invTexSize);
	highp vec4 C = sampleSourceTexel(state, baseUV + vec2( 1.0, -1.0) * invTexSize);
	highp vec4 D = sampleSourceTexel(state, baseUV + vec2(-1.0,  0.0) * invTexSize);
	highp vec4 E = sampleSourceTexel(state, baseUV);
	highp vec4 F = sampleSourceTexel(state, baseUV + vec2( 1.0,  0.0) * invTexSize);
	highp vec4 G = sampleSourceTexel(state, baseUV + vec2(-1.0,  1.0) * invTexSize);
	highp vec4 H = sampleSourceTexel(state, baseUV + vec2( 0.0,  1.0) * invTexSize);
	highp vec4 I = sampleSourceTexel(state, baseUV + vec2( 1.0,  1.0) * invTexSize);
	highp vec4 J = E, K = E, L = E, M = E;

	if (!mmpxAllEq4(E, A, B, C, D) || !mmpxAllEq4(E, F, G, H, I))
	{
		highp vec4 P = sampleSourceTexel(state, baseUV + vec2( 0.0, -2.0) * invTexSize);
		highp vec4 Q = sampleSourceTexel(state, baseUV + vec2(-2.0,  0.0) * invTexSize);
		highp vec4 R = sampleSourceTexel(state, baseUV + vec2( 2.0,  0.0) * invTexSize);
		highp vec4 S = sampleSourceTexel(state, baseUV + vec2( 0.0,  2.0) * invTexSize);
		highp float Bl = mmpxLuma(B), Dl = mmpxLuma(D), El = mmpxLuma(E), Fl = mmpxLuma(F), Hl = mmpxLuma(H);

		if ((colorEq(D, B) && !colorEq(D, H) && !colorEq(D, F)) && (El >= Dl || colorEq(E, A)) && mmpxAnyEq3(E, A, C, G) && ((El < Dl) || !colorEq(A, D) || !colorEq(E, P) || !colorEq(E, Q))) J = D;
		if ((colorEq(B, F) && !colorEq(B, D) && !colorEq(B, H)) && (El >= Bl || colorEq(E, C)) && mmpxAnyEq3(E, A, C, I) && ((El < Bl) || !colorEq(C, B) || !colorEq(E, P) || !colorEq(E, R))) K = B;
		if ((colorEq(H, D) && !colorEq(H, F) && !colorEq(H, B)) && (El >= Hl || colorEq(E, G)) && mmpxAnyEq3(E, A, G, I) && ((El < Hl) || !colorEq(G, H) || !colorEq(E, S) || !colorEq(E, Q))) L = H;
		if ((colorEq(F, H) && !colorEq(F, B) && !colorEq(F, D)) && (El >= Fl || colorEq(E, I)) && mmpxAnyEq3(E, C, G, I) && ((El < Fl) || !colorEq(I, H) || !colorEq(E, R) || !colorEq(E, S))) M = F;

		if (pp_SampleTextureFilter == 7)
		{
			if ((!colorEq(E, F) && mmpxAllEq4(E, C, I, D, Q) && mmpxAllEq2(F, B, H)) && !colorEq(F, sampleSourceTexel(state, baseUV + vec2( 3.0,  0.0) * invTexSize))) K = M = F;
			if ((!colorEq(E, D) && mmpxAllEq4(E, A, G, F, R) && mmpxAllEq2(D, B, H)) && !colorEq(D, sampleSourceTexel(state, baseUV + vec2(-3.0,  0.0) * invTexSize))) J = L = D;
			if ((!colorEq(E, H) && mmpxAllEq4(E, G, I, B, P) && mmpxAllEq2(H, D, F)) && !colorEq(H, sampleSourceTexel(state, baseUV + vec2( 0.0,  3.0) * invTexSize))) L = M = H;
			if ((!colorEq(E, B) && mmpxAllEq4(E, A, C, H, S) && mmpxAllEq2(B, D, F)) && !colorEq(B, sampleSourceTexel(state, baseUV + vec2( 0.0, -3.0) * invTexSize))) J = K = B;
			if (Bl < El && mmpxAllEq4(E, G, H, I, S) && mmpxNoneEq4(E, A, D, C, F)) J = K = B;
			if (Hl < El && mmpxAllEq4(E, A, B, C, P) && mmpxNoneEq4(E, D, G, I, F)) L = M = H;
			if (Fl < El && mmpxAllEq4(E, A, D, G, Q) && mmpxNoneEq4(E, B, C, I, H)) K = M = F;
			if (Dl < El && mmpxAllEq4(E, C, F, I, R) && mmpxNoneEq4(E, B, A, G, H)) J = L = D;
		}
	}

	highp vec2 fpart = fract(uv * sourceTexSize);
	highp vec4 result = (fpart.x < 0.5) ? ((fpart.y < 0.5) ? J : L) : ((fpart.y < 0.5) ? K : M);
	return mmpxResultColor(result, E);
}

)" R"(

lowp vec4 clampToSourceNeighborhood(TextureSampleState state, highp vec2 uv, lowp vec4 color)
{
	highp vec2 sourceTexSize = vec2(textureSize(tex, 0));
	highp vec2 base = floor(uv * sourceTexSize);
	highp vec2 invTexSize = vec2(1.0) / sourceTexSize;
	lowp vec4 minColor = vec4(1.0);
	lowp vec4 maxColor = vec4(0.0);

	for (int y = -1; y <= 1; y++)
		for (int x = -1; x <= 1; x++)
		{
			lowp vec4 sampleColor = sampleSourceTexel(state, (base + vec2(x, y) + 0.5) * invTexSize);
			minColor = min(minColor, sampleColor);
			maxColor = max(maxColor, sampleColor);
		}
	return clamp(color, minColor, maxColor);
}

lowp vec4 sharpenAgainstCenter(TextureSampleState state, highp vec2 uv, lowp vec4 color, highp float strength)
{
	highp vec2 sourceTexSize = vec2(textureSize(tex, 0));
	highp vec2 centerUV = (floor(uv * sourceTexSize) + 0.5) / sourceTexSize;
	lowp vec4 center = sampleSourceTexel(state, centerUV);
	color.rgb += (color.rgb - center.rgb) * strength;
	return color;
}

lowp vec4 jinc2AntiRingSample(TextureSampleState state, highp vec2 uv, highp float sharpness)
{
	lowp vec4 color = jinc2Sample(state, uv, false);
	if (sharpness > 0.0)
		color = sharpenAgainstCenter(state, uv, color, sharpness);
	return clampToSourceNeighborhood(state, uv, color);
}

highp float sincWeight(highp float x)
{
	x = abs(x);
	if (x < 0.00001)
		return 1.0;
	highp float pix = PI * x;
	return sin(pix) / pix;
}

highp float lanczosWeight(highp float x, highp float radius)
{
	x = abs(x);
	if (x >= radius)
		return 0.0;
	return sincWeight(x) * sincWeight(x / radius);
}

highp float cubicWeight(highp float x, highp float b, highp float c)
{
	x = abs(x);
	if (x < 1.0)
		return ((12.0 - 9.0 * b - 6.0 * c) * x * x * x + (-18.0 + 12.0 * b + 6.0 * c) * x * x + (6.0 - 2.0 * b)) / 6.0;
	if (x < 2.0)
		return ((-b - 6.0 * c) * x * x * x + (6.0 * b + 30.0 * c) * x * x + (-12.0 * b - 48.0 * c) * x + (8.0 * b + 24.0 * c)) / 6.0;
	return 0.0;
}

highp float reconstructionWeight(highp float x, int filterMode)
{
	if (filterMode == 0) return lanczosWeight(x, 2.0);
	if (filterMode == 1) return lanczosWeight(x, 3.0);
	if (filterMode == 2) return cubicWeight(x, 0.378215755, 0.310892122);
	if (filterMode == 3) return cubicWeight(x, 0.262014512, 0.368992744);
	if (filterMode == 4) return cubicWeight(x, 0.0, 0.5);
	return cubicWeight(x, 1.0 / 3.0, 1.0 / 3.0);
}

lowp vec4 separableReconstructionSample(TextureSampleState state, highp vec2 uv, int filterMode, bool antiRing)
{
	highp vec2 sourceTexSize = vec2(textureSize(tex, 0));
	highp vec2 pc = uv * sourceTexSize - 0.5;
	highp vec2 base = floor(pc);
	highp vec2 f = pc - base;
	highp vec2 invTexSize = vec2(1.0) / sourceTexSize;
	highp vec4 color = vec4(0.0);
	highp float weightSum = 0.0;

	// Only Lanczos3 needs six taps per axis; the other kernels have radius two.
	int radius = filterMode == 1 ? 3 : 2;
	for (int y = 1 - radius; y <= radius; y++)
	{
		highp float wy = reconstructionWeight(float(y) - f.y, filterMode);
		for (int x = 1 - radius; x <= radius; x++)
		{
			highp float weight = reconstructionWeight(float(x) - f.x, filterMode) * wy;
			lowp vec4 sampleColor = sampleSourceTexel(state, (base + vec2(x, y) + 0.5) * invTexSize);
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
		color = clampToSourceNeighborhood(state, uv, color);
	return color;
}

#if TARGET_GL == GLES3 && pp_SampleTextureFilter >= 5 && pp_SampleTextureFilter <= 7
highp vec4 filteredTextureSample(TextureSampleState state, highp vec3 coords)
#else
lowp vec4 filteredTextureSample(TextureSampleState state, highp vec3 coords)
#endif
{
	// Bump-map channels encode angles, not color or coverage.
	if (pp_BumpMap != 0 || !sampleTextureFilterEligible())
		return legacyTextureSample(state, coords);

	highp vec2 uv = projectTextureCoords(coords);
	if (pp_SampleTextureFilter == 19)
		return sampleSourceTexel(state, uv);
	if (pp_SampleTextureFilter == 1) return alphaWeightedBilinear(state, uv, false);
	if (pp_SampleTextureFilter == 2) return alphaWeightedBilinear(state, uv, true);
	if (pp_SampleTextureFilter == 3) return jinc2Sample(state, uv, false);
	if (pp_SampleTextureFilter == 4) return jinc2Sample(state, uv, true);
	if (pp_SampleTextureFilter == 5 || pp_SampleTextureFilter == 6 || pp_SampleTextureFilter == 7) return mmpxSample(state, uv);
	if (pp_SampleTextureFilter == 8) return jinc2AntiRingSample(state, uv, 0.0);
	if (pp_SampleTextureFilter == 9) return jinc2AntiRingSample(state, uv, 0.18);
	if (pp_SampleTextureFilter == 10) return jinc2AntiRingSample(state, uv, 0.08);
	if (pp_SampleTextureFilter == 11) return jinc2AntiRingSample(state, uv, 0.22);
	if (pp_SampleTextureFilter == 12) return separableReconstructionSample(state, uv, 0, true);
	if (pp_SampleTextureFilter == 13) return separableReconstructionSample(state, uv, 1, true);
	if (pp_SampleTextureFilter == 15) return separableReconstructionSample(state, uv, 2, false);
	if (pp_SampleTextureFilter == 16) return separableReconstructionSample(state, uv, 3, false);
	if (pp_SampleTextureFilter == 17) return separableReconstructionSample(state, uv, 4, false);
	if (pp_SampleTextureFilter == 18) return separableReconstructionSample(state, uv, 5, false);
	return legacyTextureSample(state, coords);
}

#endif

#if TARGET_GL == GLES2
#define depth gl_FragCoord.w
#elif SCALE_POS == 1
#define depth (vtx_uv.z * gl_FragCoord.w)
#else
#define depth vtx_uv.z
#endif

void main()
{
	// Clip inside the box
	#if pp_ClipInside == 1
		if (gl_FragCoord.x >= pp_ClipTest.x && gl_FragCoord.x <= pp_ClipTest.z
				&& gl_FragCoord.y >= pp_ClipTest.y && gl_FragCoord.y <= pp_ClipTest.w)
			discard;
	#endif
	
#if SECACCUM == 0
	highp vec4 color = vtx_base;
	highp vec4 offset = vtx_offs;
	#if pp_Gouraud == 1 && TARGET_GL != GLES2
		color /= vtx_uv.z;
		offset /= vtx_uv.z;
	#endif
	#if pp_UseAlpha==0
		color.a=1.0;
	#endif
	#if pp_FogCtrl==3
		color = vec4(sp_FOG_COL_RAM.rgb, fog_mode2(depth));
	#endif
	#if pp_Texture==1
	{
		#if pp_SampleTextureFilter != 0 && TARGET_GL != GLES2 && TARGET_GL != GL2
			TextureSampleState sampleState;
			sampleState.palette = pp_Palette != 0;
			sampleState.ignoreAlpha = pp_IgnoreTexA != 0;
			#if TARGET_GL == GLES3 && pp_SampleTextureFilter >= 5 && pp_SampleTextureFilter <= 7
				highp vec4 texcol = filteredTextureSample(sampleState, vtx_uv);
			#else
				lowp vec4 texcol = filteredTextureSample(sampleState, vtx_uv);
			#endif
		#elif pp_Palette == 0
		  #if TARGET_GL == GLES2 || TARGET_GL == GL2
			lowp vec4 texcol = texture(tex, vtx_uv.xy);
		  #else
			lowp vec4 texcol = textureProj(tex, vtx_uv);
		  #endif
		#elif pp_Palette == 1
			lowp vec4 texcol = palettePixel(vtx_uv);
		#else
			lowp vec4 texcol = palettePixelBilinear(vtx_uv);
		#endif
		
		#if pp_BumpMap == 1
			highp float s = PI / 2.0 * (texcol.a * 15.0 * 16.0 + texcol.r * 15.0) / 255.0;
			highp float r = 2.0 * PI * (texcol.g * 15.0 * 16.0 + texcol.b * 15.0) / 255.0;
			texcol.a = clamp(offset.a + offset.r * sin(s) + offset.g * cos(s) * cos(r - 2.0 * PI * offset.b), 0.0, 1.0);
			texcol.rgb = vec3(1.0, 1.0, 1.0);	
		#else
			#if pp_IgnoreTexA==1
				texcol.a=1.0;	
			#endif
		#endif
		#if pp_ShadInstr==0
		{
			color=texcol;
		}
		#endif
		#if pp_ShadInstr==1
		{
			color.rgb*=texcol.rgb;
			color.a=texcol.a;
		}
		#endif
		#if pp_ShadInstr==2
		{
			color.rgb=mix(color.rgb,texcol.rgb,texcol.a);
		}
		#endif
		#if  pp_ShadInstr==3
		{
			color*=texcol;
		}
		#endif
		
		#if pp_Offset==1 && pp_BumpMap == 0
			color.rgb += offset.rgb;
		#endif
	}
	#endif
	
	color = fog_clamp(color);
	
	#if pp_FogCtrl == 0
		color.rgb = mix(color.rgb, sp_FOG_COL_RAM.rgb, fog_mode2(depth)); 
	#endif
	#if pp_FogCtrl == 1 && pp_Offset==1 && pp_BumpMap == 0
		color.rgb = mix(color.rgb, sp_FOG_COL_VERT.rgb, offset.a);
	#endif
	
	#if pp_TriLinear == 1
	color *= trilinear_alpha;
	#endif
	
	#if cp_AlphaTest == 1
		color.a = floor(color.a * 255.0 + 0.5) / 255.0;
		if (cp_AlphaTestValue > color.a)
			discard;
		color.a = 1.0;
	#endif
	//color.rgb = vec3(vtx_uv.z * sp_FOG_DENSITY / 128.0);
#else
	// SECACCUM == 1
	#if TARGET_GL != GLES2 && TARGET_GL != GL2
		mediump vec2 secAccumSize = vec2(textureSize(secAccum, 0));
	#endif
	highp vec4 color = texture(secAccum, gl_FragCoord.xy / secAccumSize);
#endif

#if TARGET_GL != GLES2
#if SCALE_POS == 1
	highp float w = 100000.0 * vtx_uv.z * gl_FragCoord.w;
#else
	highp float w = 100000.0 * vtx_uv.z;
#endif
	gl_FragDepth = log2(1.0 + max(w, -0.999999)) / 34.0;

#if DITHERING == 1
	mediump float ditherTable[16] = float[](
		5., 13.,  7., 15.,
		9.,  1., 11.,  3.,
		6., 14.,  4., 12.,
		10., 2.,  8.,  0.
	);
	mediump float r = ditherTable[int(mod(gl_FragCoord.y, 4.)) * 4 + int(mod(gl_FragCoord.x, 4.))];
	mediump vec4 dv = vec4(r, r, r, 1.) / ditherDivisor;
	color = clamp(floor(color * 255. + dv) / 255., 0., 1.);
#endif
#endif
	gl_FragColor = color;
}
)";

static const char* ModifierVolumeShader = R"(
uniform lowp float sp_ShaderColor;

/* Vertex input*/
in highp vec3 vtx_uv;

void main()
{
#if TARGET_GL != GLES2
#if SCALE_POS == 1
	highp float w = 100000.0 * vtx_uv.z * gl_FragCoord.w;
#else
	highp float w = 100000.0 * vtx_uv.z;
#endif
	gl_FragDepth = log2(1.0 + max(w, -0.999999)) / 34.0;
#endif
	gl_FragColor=vec4(0.0, 0.0, 0.0, sp_ShaderColor);
}
)";

void os_VideoRoutingTermGL();

GLCache glcache;
gl_ctx gl;

GLuint fogTextureId;
GLuint paletteTextureId;

#ifdef TEST_AUTOMATION
void do_swap_automation()
{
	static FILE* video_file = fopen(config::loadStr("record", "rawvid").c_str(), "wb");
	extern bool do_screenshot;

	GlFramebuffer *framebuffer = gl.ofbo2.ready ? gl.ofbo2.framebuffer.get() : gl.ofbo.framebuffer.get();
	if (framebuffer == nullptr)
		return;
	int bytesz = framebuffer->getWidth() * framebuffer->getHeight() * 3;
	if (video_file)
	{
		u8* img = new u8[bytesz];
		
		framebuffer->bind(GL_READ_FRAMEBUFFER);
		glReadPixels(0, 0, framebuffer->getWidth(), framebuffer->getHeight(), GL_RGB, GL_UNSIGNED_BYTE, img);
		fwrite(img, 1, bytesz, video_file);
		delete[] img;
		fflush(video_file);
	}

	if (do_screenshot)
	{
		u8* img = new u8[bytesz];
		
		framebuffer->bind(GL_READ_FRAMEBUFFER);
		glPixelStorei(GL_PACK_ALIGNMENT, 1);
		glReadPixels(0, 0, framebuffer->getWidth(), framebuffer->getHeight(), GL_RGB, GL_UNSIGNED_BYTE, img);
		dump_screenshot(img, framebuffer->getWidth(), framebuffer->getHeight());
		delete[] img;
		dc_exit();
		void sdl_window_destroy();
		sdl_window_destroy(); // avoid crash
		flycast_term();
		exit(0);
	}
}

#endif

static void gl_delete_shaders()
{
	for (const auto& it : gl.shaders)
	{
		if (it.second.program != 0)
			glcache.DeleteProgram(it.second.program);
	}
	gl.shaders.clear();
	glcache.DeleteProgram(gl.modvol_shader.program);
	gl.modvol_shader.program = 0;
	glcache.DeleteProgram(gl.n2ModVolShader.program);
	gl.n2ModVolShader.program = 0;
}

void termGLCommon()
{
#ifdef VIDEO_ROUTING
	os_VideoRoutingTermGL();
#endif
#ifndef LIBRETRO
	gl.shaderChain.reset();
	gl.postProcessDepthTexture = 0;
	gl.postProcessDepthWidth = gl.postProcessDepthHeight = 0;
#endif
	gl.quadDrawer.reset();

	// palette, fog
	glcache.DeleteTextures(1, &fogTextureId);
	fogTextureId = 0;
	glcache.DeleteTextures(1, &paletteTextureId);
	paletteTextureId = 0;
	// RTT
	gl.rtt.framebuffer.reset();

	gl.ofbo.framebuffer.reset();
	glcache.DeleteTextures(1, &gl.dcfb.tex);
	gl.dcfb.tex = 0;
	gl.ofbo2.framebuffer.reset();
	gl.fbscaling.framebuffer.reset();
	gl.videorouting.framebuffer.reset();
	gl.secondaryBuffer.reset();
	termVmuLightgun();
#ifdef LIBRETRO
	postProcessor.term();
#endif
}

static void gles_term()
{
	gl.vbo.mainVAO.term();
	gl.vbo.modvolVAO.term();
	gl.vbo.geometry.reset();
	gl.vbo.modvols.reset();
	gl.vbo.idxs.reset();
#ifdef HOLLYCAST_HAVE_STEREO_SBS
	gl.vbo.backgroundVertices.reset();
	gl.vbo.backgroundVertexCapacity = 0;
#endif
	termGLCommon();

	gl_delete_shaders();
	// Restore the gl context to a decent state in case of exception
	if (gl.ofbo.origFbo != 0)
		glBindFramebuffer(GL_FRAMEBUFFER, gl.ofbo.origFbo);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glActiveTexture(GL_TEXTURE0);
}

bool testBlitFramebuffer();

void findGLVersion()
{
	gl.index_type = GL_UNSIGNED_INT;
	gl.gl_major = GLGraphicsContext::Instance()->getMajorVersion();
	gl.gl_minor = GLGraphicsContext::Instance()->getMinorVersion();
	gl.is_gles = GLGraphicsContext::Instance()->isGLES();
	if (gl.is_gles)
	{
		gl.border_clamp_supported = false;
		if (gl.gl_major >= 3)
		{
			gl.gl_version = "GLES3";
			gl.glsl_version_header = "#version 300 es";
			if (gl.gl_major > 3 || gl.gl_minor >= 2)
		    	gl.border_clamp_supported = true;
			gl.prim_restart_supported = false;
			gl.prim_restart_fixed_supported = true;
			gl.single_channel_format = GL_RED;
		}
		else
		{
			gl.gl_version = "GLES2";
			gl.glsl_version_header = "";
			gl.index_type = GL_UNSIGNED_SHORT;
			gl.prim_restart_supported = false;
			gl.prim_restart_fixed_supported = false;
			gl.single_channel_format = GL_ALPHA;
		}
		const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
		if (strstr(extensions, "GL_OES_packed_depth_stencil") != NULL)
			gl.GL_OES_packed_depth_stencil_supported = true;
		if (strstr(extensions, "GL_OES_depth24") != NULL)
			gl.GL_OES_depth24_supported = true;
		if (!gl.GL_OES_packed_depth_stencil_supported && gl.gl_major < 3)
			INFO_LOG(RENDERER, "Packed depth/stencil not supported: no modifier volumes when rendering to a texture");
		GLint ranges[2];
		GLint precision;
		glGetShaderPrecisionFormat(GL_FRAGMENT_SHADER, GL_HIGH_FLOAT, ranges, &precision);
		gl.highp_float_supported = (ranges[0] != 0 || ranges[1] != 0) && precision != 0;
		if (!gl.border_clamp_supported)
			gl.border_clamp_supported = strstr(extensions, "GL_EXT_texture_border_clamp") != nullptr;
	}
	else
	{
    	if (gl.gl_major >= 3)
    	{
			gl.gl_version = "GL3";
#if defined(__APPLE__)
			gl.glsl_version_header = "#version 150";
#else
			gl.glsl_version_header = "#version 130";
#endif
			gl.single_channel_format = GL_RED;
			gl.prim_restart_supported = gl.gl_major > 3 || gl.gl_minor >= 1; // 3.1 min
			gl.prim_restart_fixed_supported = gl.gl_major > 4
					|| (gl.gl_major == 4 && gl.gl_minor >= 3);				// 4.3 min
		}
		else
		{
			gl.gl_version = "GL2";
			gl.glsl_version_header = "#version 120";
			gl.single_channel_format = GL_ALPHA;
			gl.prim_restart_supported = false;
			gl.prim_restart_fixed_supported = false;
		}
    	gl.highp_float_supported = true;
    	gl.border_clamp_supported = true;
	}
	findTextureStorageSupport();
	gl.max_anisotropy = 1.f;
#if !defined(GLES2)
	if (gl.gl_major >= 3)
	{
		bool anisotropicExtension = false;
		const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
		// glGetString(GL_EXTENSIONS) is deprecated and might return NULL in core contexts.
		// In that case, use glGetStringi instead
		if (extensions == nullptr)
		{
			GLint n = 0;
			glGetIntegerv(GL_NUM_EXTENSIONS, &n);
			for (GLint i = 0; i < n; i++)
			{
				const char* extension = (const char *)glGetStringi(GL_EXTENSIONS, i);
				if (!strcmp(extension, "GL_EXT_texture_filter_anisotropic"))
				{
					anisotropicExtension = true;
					break;
				}
			}
		}
		else if (strstr(extensions, "GL_EXT_texture_filter_anisotropic") != nullptr)
			anisotropicExtension = true;
		if (anisotropicExtension)
			glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &gl.max_anisotropy);
	}
#endif
	const char *vendor = (const char *)glGetString(GL_VENDOR);
	const char *renderer = (const char *)glGetString(GL_RENDERER);
	gl.mesa_nouveau = !stricmp(vendor, "nouveau")
			|| (!stricmp(vendor, "Mesa") && !strncmp(renderer, "NV", 2));
	gl.mali = !stricmp(vendor, "arm");
	NOTICE_LOG(RENDERER, "OpenGL%s version %d.%d", gl.is_gles ? " ES" : "", gl.gl_major, gl.gl_minor);
	NOTICE_LOG(RENDERER, "Vendor '%s' Renderer '%s' Version '%s'", vendor, renderer, glGetString(GL_VERSION));
	while (glGetError() != GL_NO_ERROR)
		;
	gl.bogusBlitFramebuffer = true;	// not supported in GL/GLES 2
#ifndef GLES2
	if (gl.gl_major >= 3)
	{
		gl.bogusBlitFramebuffer = !testBlitFramebuffer();
		if (gl.bogusBlitFramebuffer)
			WARN_LOG(RENDERER, "glBlitFramebuffer is bogus. Using quad drawer instead");
		else
			NOTICE_LOG(RENDERER, "glBlitFramebuffer test successful");
	}
#endif
}

struct ShaderUniforms_t ShaderUniforms;

static void appendShaderDiagnostic(std::string *diagnostics, const char *stage, const std::string& message)
{
	if (diagnostics == nullptr || diagnostics->size() >= 4096)
		return;
	std::string entry;
	if (!diagnostics->empty())
		entry.push_back('\n');
	entry.append(stage).append(": ").append(message);
	const size_t remaining = 4096 - diagnostics->size();
	diagnostics->append(entry, 0, entry.size() < remaining ? entry.size() : remaining);
}

static void logShaderExcerpt(const char *label, const char *source)
{
	constexpr size_t MaxLoggedShaderBytes = 2048;
	const size_t length = std::char_traits<char>::length(source);
	INFO_LOG(RENDERER, "// %s (%zu bytes)\n%.*s%s\n// END", label, length,
			static_cast<int>(std::min(length, MaxLoggedShaderBytes)), source,
			length > MaxLoggedShaderBytes ? "\n// SOURCE TRUNCATED" : "");
}

GLuint gl_CompileShader(const char* shader, GLuint type, std::string *diagnostics)
{
	GLint result;
	GLint compile_log_len;
	GLuint rv=glCreateShader(type);
	glShaderSource(rv, 1,&shader, NULL);
	glCompileShader(rv);

	//lets see if it compiled ...
	glGetShaderiv(rv, GL_COMPILE_STATUS, &result);
	glGetShaderiv(rv, GL_INFO_LOG_LENGTH, &compile_log_len);

	if (!result)
	{
		std::string compileLog;
		if (compile_log_len > 0) {
			compileLog.resize(static_cast<size_t>(compile_log_len), '\0');
			glGetShaderInfoLog(rv, compile_log_len, &compile_log_len, compileLog.data());
			compileLog.resize(static_cast<size_t>(compile_log_len));
		}
		if (compileLog.empty())
			compileLog = "compilation failed without a driver diagnostic";
		WARN_LOG(RENDERER, "Shader failed to compile:\n%s", compileLog.c_str());
		appendShaderDiagnostic(diagnostics, type == GL_VERTEX_SHADER ? "Vertex shader" : "Fragment shader", compileLog);
	}

	return rv;
}

GLuint gl_CompileAndLink(const char *vertexShader, const char *fragmentShader, std::string *diagnostics)
{
	//create shaders
	GLuint vs = gl_CompileShader(vertexShader, GL_VERTEX_SHADER, diagnostics);
	GLuint ps = gl_CompileShader(fragmentShader, GL_FRAGMENT_SHADER, diagnostics);

	GLuint program = glCreateProgram();
	glAttachShader(program, vs);
	glAttachShader(program, ps);

	//bind vertex attribute to vbo inputs
	glBindAttribLocation(program, VERTEX_POS_ARRAY,      "in_pos");
	glBindAttribLocation(program, VERTEX_COL_BASE_ARRAY, "in_base");
	glBindAttribLocation(program, VERTEX_COL_OFFS_ARRAY, "in_offs");
	glBindAttribLocation(program, VERTEX_UV_ARRAY,       "in_uv");
	// Per-pixel attributes
	glBindAttribLocation(program, VERTEX_COL_BASE1_ARRAY, "in_base1");
	glBindAttribLocation(program, VERTEX_COL_OFFS1_ARRAY, "in_offs1");
	glBindAttribLocation(program, VERTEX_UV1_ARRAY,       "in_uv1");
	// Naomi 2
	glBindAttribLocation(program, VERTEX_NORM_ARRAY,     "in_normal");
#ifdef HOLLYCAST_HAVE_STEREO_SBS
	glBindAttribLocation(program, VERTEX_BACKGROUND_ARRAY, "in_background");
#endif

#ifndef GLES
	if (!gl.is_gles && gl.gl_major >= 3)
		glBindFragDataLocation(program, 0, "FragColor");
#endif

	glLinkProgram(program);

	GLint result;
	glGetProgramiv(program, GL_LINK_STATUS, &result);

	GLint compile_log_len;
	glGetProgramiv(program, GL_INFO_LOG_LENGTH, &compile_log_len);

	if (!result)
	{
		std::string linkLog;
		if (compile_log_len > 0) {
			linkLog.resize(static_cast<size_t>(compile_log_len), '\0');
			glGetProgramInfoLog(program, compile_log_len, &compile_log_len, linkLog.data());
			linkLog.resize(static_cast<size_t>(compile_log_len));
		}
		if (linkLog.empty())
			linkLog = "linking failed without a driver diagnostic";
		WARN_LOG(RENDERER, "Shader linking failed:\n%s", linkLog.c_str());
		appendShaderDiagnostic(diagnostics, "Shader link", linkLog);

		// Dump the shaders source for troubleshooting
		logShaderExcerpt("VERTEX SHADER", vertexShader);
		logShaderExcerpt("FRAGMENT SHADER", fragmentShader);
		// Candidate shader chains may fail during import. Release the failed
		// program here so a rejected candidate cannot leak GL objects.
		glDeleteProgram(program);
		glDeleteShader(vs);
		glDeleteShader(ps);
		throw RendererException(i18n::T("OpenGL shader compilation failed"));
		// FIXME MINIDUMP-8A1, MINIDUMP-8A2, MINIDUMP-7YE
	}
	glDetachShader(program, vs);
	glDetachShader(program, ps);
	glDeleteShader(vs);
	glDeleteShader(ps);

	glcache.UseProgram(program);

	return program;
}

PipelineShader *GetProgram(bool cp_AlphaTest, bool pp_InsideClipping,
		bool pp_Texture, bool pp_UseAlpha, bool pp_IgnoreTexA, u32 pp_ShadInstr, bool pp_Offset,
		u32 pp_FogCtrl, bool pp_Gouraud, bool pp_BumpMap, bool fog_clamping, bool trilinear,
		int palette, int sampleTextureFilter, int maxFilteredTextureSize, bool naomi2, bool dithering, bool secAccum)
{
	u32 rv=0;

	rv |= pp_InsideClipping;
	rv <<= 1; rv |= cp_AlphaTest;
	rv <<= 1; rv |= pp_Texture;
	rv <<= 1; rv |= pp_UseAlpha;
	rv <<= 1; rv |= pp_IgnoreTexA;
	rv <<= 2; rv |= pp_ShadInstr;
	rv <<= 1; rv |= pp_Offset;
	rv <<= 2; rv |= pp_FogCtrl;
	rv <<= 1; rv |= pp_Gouraud;
	rv <<= 1; rv |= pp_BumpMap;
	rv <<= 1; rv |= fog_clamping;
	rv <<= 1; rv |= trilinear;
	rv <<= 2; rv |= palette;
	rv <<= 9; rv |= sample_filter::Settings(sampleTextureFilter, maxFilteredTextureSize).key();
	rv <<= 1; rv |= naomi2;
	rv <<= 1, rv |= !settings.platform.isNaomi2() && config::ScaleVertexPos;
	rv <<= 1; rv |= dithering;
	rv <<= 1; rv |= secAccum;

	PipelineShader *shader = &gl.shaders[rv];
	if (shader->program == 0)
	{
		shader->cp_AlphaTest = cp_AlphaTest;
		shader->pp_InsideClipping = pp_InsideClipping;
		shader->pp_Texture = pp_Texture;
		shader->pp_UseAlpha = pp_UseAlpha;
		shader->pp_IgnoreTexA = pp_IgnoreTexA;
		shader->pp_ShadInstr = pp_ShadInstr;
		shader->pp_Offset = pp_Offset;
		shader->pp_FogCtrl = pp_FogCtrl;
		shader->pp_Gouraud = pp_Gouraud;
		shader->pp_BumpMap = pp_BumpMap;
		shader->fog_clamping = fog_clamping;
		shader->trilinear = trilinear;
		shader->palette = palette;
		shader->sampleTextureFilter = sampleTextureFilter;
		shader->maxFilteredTextureSize = maxFilteredTextureSize;
		shader->naomi2 = naomi2;
		shader->scalePos = !settings.platform.isNaomi2() && config::ScaleVertexPos;
		shader->dithering = dithering;
		shader->secAccum = secAccum;
		CompilePipelineShader(shader);
	}

	return shader;
}

class VertexSource : public OpenGlSource
{
public:
	VertexSource(bool gouraud, bool scalePos) : OpenGlSource() {
		addConstant("pp_Gouraud", gouraud);
		addConstant("SCALE_POS", scalePos);
#ifdef HOLLYCAST_HAVE_STEREO_SBS
		addConstant("STEREO_SBS", true);
#endif

		addSource(VertexCompatShader);
		addSource(GouraudSource);
		addSource(VertexShaderSource);
	}
};

class FragmentShaderSource : public OpenGlSource
{
public:
	FragmentShaderSource(const PipelineShader* s) : OpenGlSource()
	{
		addConstant("cp_AlphaTest", s->cp_AlphaTest);
		addConstant("pp_ClipInside", s->pp_InsideClipping);
		addConstant("pp_UseAlpha", s->pp_UseAlpha);
		addConstant("pp_Texture", s->pp_Texture);
		addConstant("pp_IgnoreTexA", s->pp_IgnoreTexA);
		addConstant("pp_ShadInstr", s->pp_ShadInstr);
		addConstant("pp_Offset", s->pp_Offset);
		addConstant("pp_FogCtrl", s->pp_FogCtrl);
		addConstant("pp_Gouraud", s->pp_Gouraud);
		addConstant("pp_BumpMap", s->pp_BumpMap);
		addConstant("FogClamping", s->fog_clamping);
		addConstant("pp_TriLinear", s->trilinear);
		addConstant("pp_Palette", s->palette);
		addConstant("pp_SampleTextureFilter", s->sampleTextureFilter);
		addConstant("pp_MaxFilteredTextureSize", s->maxFilteredTextureSize);
		addConstant("SCALE_POS", s->scalePos);
		addConstant("DITHERING", s->dithering);
		addConstant("SECACCUM", s->secAccum);

		addSource(PixelCompatShader);
		addSource(GouraudSource);
		addSource(PixelPipelineShader);
	}
};

bool CompilePipelineShader(PipelineShader* s)
{
	std::string vertexShader;
	if (s->naomi2)
		vertexShader = N2VertexSource(s->pp_Gouraud, false, s->pp_Texture).generate();
	else
		vertexShader = VertexSource(s->pp_Gouraud, s->scalePos).generate();
	FragmentShaderSource fragmentSource(s);

	s->program = gl_CompileAndLink(vertexShader.c_str(), fragmentSource.generate().c_str());

	//setup texture 0 as the input for the shader
	GLint gu = glGetUniformLocation(s->program, "tex");
	if (s->pp_Texture==1)
		glUniform1i(gu,0);

	//get the uniform locations
	s->depth_scale      = glGetUniformLocation(s->program, "depth_scale");

	s->pp_ClipTest      = glGetUniformLocation(s->program, "pp_ClipTest");

	s->sp_FOG_DENSITY   = glGetUniformLocation(s->program, "sp_FOG_DENSITY");

	s->cp_AlphaTestValue= glGetUniformLocation(s->program, "cp_AlphaTestValue");

	//FOG_COL_RAM,FOG_COL_VERT,FOG_DENSITY;
	if (s->pp_FogCtrl==1 && s->pp_Texture==1)
		s->sp_FOG_COL_VERT=glGetUniformLocation(s->program, "sp_FOG_COL_VERT");
	else
		s->sp_FOG_COL_VERT=-1;
	if (s->pp_FogCtrl==0 || s->pp_FogCtrl==3)
	{
		s->sp_FOG_COL_RAM=glGetUniformLocation(s->program, "sp_FOG_COL_RAM");
	}
	else
	{
		s->sp_FOG_COL_RAM=-1;
	}
	// Setup texture 1 as the fog table
	gu = glGetUniformLocation(s->program, "fog_table");
	if (gu != -1)
		glUniform1i(gu, 1);
	// And texture 2 as palette
	gu = glGetUniformLocation(s->program, "palette");
	if (gu != -1)
		glUniform1i(gu, 2);
	s->palette_index = glGetUniformLocation(s->program, "palette_index");

	s->trilinear_alpha = glGetUniformLocation(s->program, "trilinear_alpha");
	
	if (s->fog_clamping)
	{
		s->fog_clamp_min = glGetUniformLocation(s->program, "fog_clamp_min");
		s->fog_clamp_max = glGetUniformLocation(s->program, "fog_clamp_max");
	}
	else
	{
		s->fog_clamp_min = -1;
		s->fog_clamp_max = -1;
	}
	s->ndcMat = glGetUniformLocation(s->program, "ndcMat");
#ifdef HOLLYCAST_HAVE_STEREO_SBS
	s->stereoParams = glGetUniformLocation(s->program, "stereoParams");
#endif
	s->ditherDivisor = glGetUniformLocation(s->program, "ditherDivisor");
	s->texSize = glGetUniformLocation(s->program, "texSize");

	// Set secAccum uniform to texture slot 3
	gu = glGetUniformLocation(s->program, "secAccum");
	if (gu != -1)
		glUniform1i(gu, 3);
	s->secAccumSize = glGetUniformLocation(s->program, "secAccumSize");

	if (s->naomi2)
		initN2Uniforms(s);

	ShaderUniforms.Set(s);

	return true;
}

static void create_modvol_shader()
{
	auto& shader = gl.modvol_shader;
	glUpdateModVolScale(shader);
	if (shader.program != 0)
		return;
	VertexSource vertexShader(false, shader.scalePos);

	OpenGlSource fragmentShader;
	fragmentShader.addConstant("pp_Gouraud", 0)
			.addConstant("SCALE_POS", shader.scalePos)
			.addSource(PixelCompatShader)
			.addSource(GouraudSource)
			.addSource(ModifierVolumeShader);

	shader.program = gl_CompileAndLink(vertexShader.generate().c_str(), fragmentShader.generate().c_str());
	shader.ndcMat = glGetUniformLocation(shader.program, "ndcMat");
#ifdef HOLLYCAST_HAVE_STEREO_SBS
	shader.stereoParams = glGetUniformLocation(shader.program, "stereoParams");
#endif
	shader.sp_ShaderColor = glGetUniformLocation(shader.program, "sp_ShaderColor");
	shader.depth_scale = glGetUniformLocation(shader.program, "depth_scale");

	if (gl.gl_major >= 3 && gl.n2ModVolShader.program == 0)
	{
		N2VertexSource n2vertexShader(false, true, false);
		fragmentShader.setConstant("SCALE_POS", false);
		gl.n2ModVolShader.program = gl_CompileAndLink(n2vertexShader.generate().c_str(), fragmentShader.generate().c_str());
		gl.n2ModVolShader.ndcMat = glGetUniformLocation(gl.n2ModVolShader.program, "ndcMat");
		gl.n2ModVolShader.sp_ShaderColor = glGetUniformLocation(gl.n2ModVolShader.program, "sp_ShaderColor");
		gl.n2ModVolShader.depth_scale = glGetUniformLocation(gl.n2ModVolShader.program, "depth_scale");
		gl.n2ModVolShader.mvMat = glGetUniformLocation(gl.n2ModVolShader.program, "mvMat");
		gl.n2ModVolShader.projMat = glGetUniformLocation(gl.n2ModVolShader.program, "projMat");
	}
}

static void gl_create_resources()
{
	if (gl.vbo.geometry != nullptr)
		// Assume the resources have already been created
		return;

	findGLVersion();

#ifndef LIBRETRO
	if (gl.gl_major >= 3)
		// will be used later. Better fail fast
		if (glGenVertexArrays == nullptr) {
			ERROR_LOG(RENDERER, "glGenVertexArrays function is null");
			throw RendererException("OpenGL initialization failed");
		}

#endif

	//create vbos
	gl.vbo.geometry = std::make_unique<GlBuffer>(GL_ARRAY_BUFFER);
	gl.vbo.modvols = std::make_unique<GlBuffer>(GL_ARRAY_BUFFER);
	gl.vbo.idxs = std::make_unique<GlBuffer>(GL_ELEMENT_ARRAY_BUFFER);

	gl.quadDrawer = std::make_unique<GlQuadDrawer>();
#ifndef LIBRETRO
	gl.shaderChain = std::make_unique<GlShaderChain>();
#endif
}


//setup

#ifndef __APPLE__
void gl_DebugOutput(GLenum source,
        GLenum type,
        GLuint id,
        GLenum severity,
        GLsizei length,
        const GLchar *message,
        const void *userParam)
{
	if (id == 131185)
		return;
	switch (severity)
	{
	default:
	case GL_DEBUG_SEVERITY_NOTIFICATION:
	case GL_DEBUG_SEVERITY_LOW:
		DEBUG_LOG(RENDERER, "opengl:[%d] %s", id, message);
		break;
	case GL_DEBUG_SEVERITY_MEDIUM:
		INFO_LOG(RENDERER, "opengl:[%d] %s", id, message);
		break;
	case GL_DEBUG_SEVERITY_HIGH:
		WARN_LOG(RENDERER, "opengl:[%d] %s", id, message);
		break;
	}
}
#endif

bool OpenGLRenderer::Init()
{
	glcache.EnableCache();

	gl_create_resources();
	initGpuTiming();

#if 0
	glEnable(GL_DEBUG_OUTPUT);
	glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
#ifdef GLES
	glDebugMessageCallback((RGLGENGLDEBUGPROC)gl_DebugOutput, NULL);
#else
    glDebugMessageCallback(gl_DebugOutput, NULL);
#endif
	glDebugMessageControl(GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, 0, NULL, GL_TRUE);
#endif

#if defined(GL_GENERATE_MIPMAP_HINT) && !defined(__SWITCH__)
	if (gl.is_gles)
		glHint(GL_GENERATE_MIPMAP_HINT, GL_FASTEST);
#endif
	glCheck();

	if (config::TextureUpscale > 1)
	{
		// Trick to preload the tables used by xBRZ
		u32 src[] { 0x11111111, 0x22222222, 0x33333333, 0x44444444 };
		u32 dst[16];
		UpscalexBRZ(2, src, dst, 2, 2, false);
	}
	updateFogTable = true;
	TextureCacheData::SetDirectXColorOrder(false);
	TextureCacheData::setUploadToGPUFlavor();
	custom_texture.setCapabilities(TextureCacheData::getCustomTextureCapabilities());

	return true;
}

static void updateFogTexture(u8 *fog_table, GLenum texture_slot, GLint fog_image_format)
{
	glActiveTexture(texture_slot);
	if (fogTextureId == 0)
	{
		fogTextureId = glcache.GenTexture();
		glBindTexture(GL_TEXTURE_2D, fogTextureId);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	}
	else {
		glBindTexture(GL_TEXTURE_2D, fogTextureId);
	}

	u8 temp_tex_buffer[256];
	MakeFogTexture(temp_tex_buffer);

	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	GLint internalformat;
	if (gl.is_gles && fog_image_format == GL_RED)
		internalformat = GL_R8;
	else
		internalformat = fog_image_format;
	glTexImage2D(GL_TEXTURE_2D, 0, internalformat, 128, 2, 0, fog_image_format, GL_UNSIGNED_BYTE, temp_tex_buffer);
	glCheck();

	glActiveTexture(GL_TEXTURE0);
}

static void updatePaletteTexture(GLenum texture_slot)
{
	glActiveTexture(texture_slot);
	if (paletteTextureId == 0)
	{
		paletteTextureId = glcache.GenTexture();
		glBindTexture(GL_TEXTURE_2D, paletteTextureId);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	}
	else {
		glBindTexture(GL_TEXTURE_2D, paletteTextureId);
	}

    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 32, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, palette32_ram);
	glCheck();

	glActiveTexture(GL_TEXTURE0);
}

void OpenGLRenderer::drawOSD()
{
	drawVmusAndCrosshairs(width, height, CanPresentStereoSbs() && HasStereoSbsFrame());
#ifndef LIBRETRO
	gui_display_osd();
#endif
}

void OpenGLRenderer::Process(TA_context* ctx)
{
	if (gl.gl_major < 3 && settings.platform.isNaomi2())
		throw RendererException(i18n::T("OpenGL ES 3.0+ required for Naomi 2"));
	gl.rendContext = &ctx->rend;
	if (resetTextureCache) {
		TexCache.Clear();
		resetTextureCache = false;
	}
	TexCache.Cleanup();

	if (updateFogTable && config::Fog) {
		updateFogTable = false;
		updateFogTexture((u8 *)FOG_TABLE, getFogTextureSlot(), gl.single_channel_format);
	}
	if (updatePalette) {
		updatePaletteTexture(getPaletteTextureSlot());
		updatePalette = false;
	}
	// Presentation shaders reuse texture units, including the fog and palette
	// slots. Restore these bindings even when the lookup tables did not change;
	// sampling a shader's image as the fog table corrupts the next game frame.
	if (config::Fog && fogTextureId != 0) {
		glActiveTexture(getFogTextureSlot());
		glBindTexture(GL_TEXTURE_2D, fogTextureId);
	}
	if (paletteTextureId != 0) {
		glActiveTexture(getPaletteTextureSlot());
		glBindTexture(GL_TEXTURE_2D, paletteTextureId);
	}
	glActiveTexture(GL_TEXTURE0);
	if (!ctx->rend.isRTT && ctx->rend.swapInterval > 0)
		GraphicsContext::Instance()->setSwapInterval(ctx->rend.swapInterval);
	ta_parse(ctx, gl.prim_restart_fixed_supported || gl.prim_restart_supported);
}

static void upload_vertex_indices()
{
	if (gl.index_type == GL_UNSIGNED_SHORT)
	{
		static std::vector<u16> short_idx;
		short_idx.clear();
		short_idx.reserve(gl.rendContext->idx.size());
		for (u32 i : gl.rendContext->idx)
			short_idx.push_back(i);
		gl.vbo.idxs->update(short_idx.data(), short_idx.size() * sizeof(u16));
	}
	else
		gl.vbo.idxs->update(gl.rendContext->idx.data(), gl.rendContext->idx.size() * sizeof(decltype(*gl.rendContext->idx.data())));
	glCheck();
}

bool OpenGLRenderer::CanPresentStereoSbs() const
{
#ifdef HOLLYCAST_HAVE_STEREO_SBS
	const bool sceneAllocationFailed = failedStereoTargetSize.x != 0
			&& failedStereoTargetSize == glm::ivec2(width, height);
	return stereoSbsRequested() && (gl.ofbo2.ready || !sceneAllocationFailed);
#else
	return false;
#endif
}

#ifdef HOLLYCAST_HAVE_STEREO_SBS
bool OpenGLRenderer::stereoSbsRequested() const
{
	return config::RendererType.get() == RenderType::OpenGL && stereo_sbs::requested(RenderType::OpenGL)
			&& !postprocess::hasConfiguredShaderSelection() && !SettingsNew::shaderLiveTuneActive();
}
#endif

bool OpenGLRenderer::HasStereoSbsFrame() const
{
#ifdef HOLLYCAST_HAVE_STEREO_SBS
	return !clearLastFrame && (gl.ofbo2.ready ? gl.ofbo2.framebuffer != nullptr
			: stereoFrameReady && gl.ofbo.framebuffer != nullptr && stereoRightFramebuffer != nullptr);
#else
	return false;
#endif
}

bool OpenGLRenderer::renderFrame(int width, int height)
{
	if (!config::EmulateFramebuffer)
		initVideoRoutingFrameBuffer();
	
	bool is_rtt = gl.rendContext->isRTT;

	//setup render target first
	if (is_rtt) {
		outputFB = BindRTT();
	}
	else
	{
		this->width = width;
		this->height = height;
		getVideoShift(gl.ofbo.shiftX, gl.ofbo.shiftY);
#ifdef LIBRETRO
		if (config::EmulateFramebuffer) {
			outputFB = init_output_framebuffer(width, height);
		}
		else
		{
			outputFB = postProcessor.getFramebuffer(width, height);
			if (outputFB != nullptr)
				outputFB->bind();
			glViewport(0, 0, width, height);
		}
#else
		outputFB = init_output_framebuffer(width, height);
#endif
	}
	if (outputFB == nullptr)
		return false;

	float displayAspect = 0.f;
#ifdef HOLLYCAST_HAVE_STEREO_SBS
	const bool stereoRequested = !is_rtt && stereoSbsRequested();
	if (!is_rtt)
	{
		stereoFrameReady = false;
		if (stereoRightFramebuffer != nullptr && (!stereoRequested
				|| stereoRightFramebuffer->getWidth() != width || stereoRightFramebuffer->getHeight() != height))
		{
			stereoRightSecondary.reset();
			stereoRightFramebuffer.reset();
		}
		if (!stereoRequested)
			failedStereoTargetSize = { 0, 0 };
	}

	const glm::ivec2 targetSize(width, height);
	if (stereoRequested && stereoRightFramebuffer == nullptr && failedStereoTargetSize != targetSize)
	{
		// Clear unrelated errors before validating this optional allocation.
		while (glGetError() != GL_NO_ERROR) {}
		GLint previousTexture = 0;
		glGetIntegerv(GL_TEXTURE_BINDING_2D, &previousTexture);
		auto candidate = std::make_unique<GlFramebuffer>(width, height, true, true);
		const GLenum framebufferStatus = glCheckFramebufferStatus(GL_FRAMEBUFFER);
		outputFB->bind();
		if (framebufferStatus == GL_FRAMEBUFFER_COMPLETE && candidate->getFramebuffer() != 0
				&& candidate->getTexture() != 0 && !gl.rendContext->clearFramebuffer)
		{
			// Initialize retained pixels from the left eye before this frame draws either eye.
			glcache.BindTexture(GL_TEXTURE_2D, candidate->getTexture());
			glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, width, height);
		}
		const GLenum error = glGetError();
		if (framebufferStatus == GL_FRAMEBUFFER_COMPLETE && candidate->getFramebuffer() != 0
				&& candidate->getTexture() != 0 && error == GL_NO_ERROR)
			stereoRightFramebuffer = std::move(candidate);
		else
		{
			failedStereoTargetSize = targetSize;
			WARN_LOG(RENDERER, "OpenGL stereo framebuffer %dx%d unavailable (status %x, error %x)",
					width, height, framebufferStatus, error);
			while (glGetError() != GL_NO_ERROR) {}
		}
		glcache.BindTexture(GL_TEXTURE_2D, previousTexture);
	}

	const bool stereo = stereoRequested && stereoRightFramebuffer != nullptr;
	displayAspect = stereo_sbs::nativeFullEyeAspect(stereo, settings.display.width, settings.display.height, getScaledTopInset());
	ShaderUniforms.stereoParams = stereo ? stereo_sbs::vertexParams(0) : glm::vec4(0.f);
	const std::size_t vertexCount = gl.rendContext->verts.size();
	if (ShaderUniforms.stereoParams.x != 0.f && vertexCount > gl.vbo.backgroundVertexCapacity)
	{
		if (gl.vbo.backgroundVertices == nullptr)
			gl.vbo.backgroundVertices = std::make_unique<GlBuffer>(GL_ARRAY_BUFFER, GL_STATIC_DRAW);
		const std::size_t capacity = std::max(vertexCount, gl.vbo.backgroundVertexCapacity * 2);
		std::vector<u8> backgroundVertices(capacity);
		// TA reserves the first four vertices for the background and reuses them for the shadow quad.
		std::fill_n(backgroundVertices.begin(), std::min<std::size_t>(capacity, 4), 1);
		gl.vbo.backgroundVertices->update(backgroundVertices.data(), backgroundVertices.size());
		gl.vbo.backgroundVertexCapacity = capacity;
	}
#endif
	const bool needsModifierShader = config::ModifierVolumes || config::TranslucentPolygonDepthMask;

	float vtx_max_fZ = gl.rendContext->fZ_max;

	//sanitise the values, now with NaN detection (for omap)
	//0x49800000 is 1024*1024. Using integer math to avoid issues w/ infs and nans
	if ((s32&)vtx_max_fZ < 0 || (u32&)vtx_max_fZ > 0x49800000)
		vtx_max_fZ = 10 * 1024;

	//add some extra range to avoid clipping border cases
	vtx_max_fZ *= 1.001f;

	gl.matrices.CalcMatrices(gl.rendContext, width, height, displayAspect);
	ShaderUniforms.ndcMat = gl.matrices.GetNormalMatrix();

	ShaderUniforms.depth_coefs[0] = 2.f / vtx_max_fZ;
	ShaderUniforms.depth_coefs[1] = -1.f;
	ShaderUniforms.depth_coefs[2] = 0;
	ShaderUniforms.depth_coefs[3] = 0;

	//VERT and RAM fog color constants
	FOG_COL_VERT.getRGBColor(ShaderUniforms.ps_FOG_COL_VERT);
	FOG_COL_RAM.getRGBColor(ShaderUniforms.ps_FOG_COL_RAM);

	//Fog density constant
	ShaderUniforms.fog_den_float = FOG_DENSITY.get() * config::ExtraDepthScale;

	gl.rendContext->fog_clamp_min.getRGBAColor(ShaderUniforms.fog_clamp_min);
	gl.rendContext->fog_clamp_max.getRGBAColor(ShaderUniforms.fog_clamp_max);
	
	if (needsModifierShader)
	{
		create_modvol_shader();
		glcache.UseProgram(gl.modvol_shader.program);
		if (gl.modvol_shader.depth_scale != -1)
			glUniform4fv(gl.modvol_shader.depth_scale, 1, ShaderUniforms.depth_coefs);
		glUniformMatrix4fv(gl.modvol_shader.ndcMat, 1, GL_FALSE, &ShaderUniforms.ndcMat[0][0]);
		glUniform1f(gl.modvol_shader.sp_ShaderColor, 1 - FPU_SHAD_SCALE.scale_factor / 256.f);
#ifdef HOLLYCAST_HAVE_STEREO_SBS
		glUniform4fv(gl.modvol_shader.stereoParams, 1, &ShaderUniforms.stereoParams[0]);
#endif

		if (gl.n2ModVolShader.program != 0)
		{
			glcache.UseProgram(gl.n2ModVolShader.program);
			if (gl.n2ModVolShader.depth_scale != -1)
				glUniform4fv(gl.n2ModVolShader.depth_scale, 1, ShaderUniforms.depth_coefs);
			glUniformMatrix4fv(gl.n2ModVolShader.ndcMat, 1, GL_FALSE, &ShaderUniforms.ndcMat[0][0]);
			glUniform1f(gl.n2ModVolShader.sp_ShaderColor, 1 - FPU_SHAD_SCALE.scale_factor / 256.f);
		}
	}

	ShaderUniforms.PT_ALPHA=(PT_ALPHA_REF&0xFF)/255.0f;

	if (config::EmulateFramebuffer && gl.rendContext->fb_W_CTRL.fb_dither && gl.rendContext->fb_W_CTRL.fb_packmode <= 3)
	{
		ShaderUniforms.dithering = true;
		switch (gl.rendContext->fb_W_CTRL.fb_packmode)
		{
		case 0: // 0555 KRGB 16 bit
		case 3: // 1555 ARGB 16 bit
			ShaderUniforms.ditherDivisor[0] = ShaderUniforms.ditherDivisor[1] = ShaderUniforms.ditherDivisor[2] = 2.f;
			break;
		case 1: // 565 RGB 16 bit
			ShaderUniforms.ditherDivisor[0] = ShaderUniforms.ditherDivisor[2] = 2.f;
			ShaderUniforms.ditherDivisor[1] = 4.f;
			break;
		case 2: // 4444 ARGB 16 bit
			ShaderUniforms.ditherDivisor[0] = ShaderUniforms.ditherDivisor[1] = ShaderUniforms.ditherDivisor[2] = 1.f;
			break;
		default:
			break;
		}
		ShaderUniforms.ditherDivisor[3] = 1.f;
	}
	else
	{
		ShaderUniforms.dithering = false;
	}

	for (auto& it : gl.shaders)
	{
		glcache.UseProgram(it.second.program);
		ShaderUniforms.Set(&it.second);
		resetN2UniformCache(&it.second);
	}
#ifndef GLES2
	if (gl.prim_restart_fixed_supported)
		glEnable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
#ifndef GLES
	else if (gl.prim_restart_supported) {
		glEnable(GL_PRIMITIVE_RESTART);
		glPrimitiveRestartIndex(-1);
	}
#endif
#endif

	//Color is cleared by the background plane

	glcache.Disable(GL_SCISSOR_TEST);

	glcache.DepthMask(GL_TRUE);
	glClearDepthf(0.0);
	glStencilMask(0xFF); glCheck();
    glClearStencil(0);
	glClear(GL_STENCIL_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); glCheck();
	if (!is_rtt)
		glcache.ClearColor(VO_BORDER_COL.red(), VO_BORDER_COL.green(), VO_BORDER_COL.blue(), 1.f);
	else
		glcache.ClearColor(0.f, 0.f, 0.f, 0.f);

	if (is_rtt || gl.rendContext->clearFramebuffer)
		glClear(GL_COLOR_BUFFER_BIT);
	//move vertex to gpu
	//Main VBO
	gl.vbo.geometry->update(&gl.rendContext->verts[0], gl.rendContext->verts.size() * sizeof(decltype(gl.rendContext->verts[0])));

	upload_vertex_indices();

	//Modvol VBO
	if (!gl.rendContext->modtrig.empty())
		gl.vbo.modvols->update(&gl.rendContext->modtrig[0], gl.rendContext->modtrig.size() * sizeof(decltype(gl.rendContext->modtrig[0])));

	Rect scissor = gl.matrices.getBaseScissor();
	ShaderUniforms.base_clipping.x = scissor.origin.x;
	ShaderUniforms.base_clipping.y = scissor.origin.y;
	ShaderUniforms.base_clipping.width = scissor.size.x;
	ShaderUniforms.base_clipping.height = scissor.size.y;
	if (is_rtt) {
		// Render to texture
		ShaderUniforms.base_clipping.enabled = true;
	}
	else
	{
		// Render to screen
		if (scissor.origin.x != 0 || scissor.origin.y != 0
				|| scissor.size.x < (int)gl.rendContext->framebufferWidth
				|| scissor.size.y < (int)gl.rendContext->framebufferHeight)
			ShaderUniforms.base_clipping.enabled = true;
		else
			ShaderUniforms.base_clipping.enabled = false;
	}
	auto drawEye = [&] {
#ifdef HOLLYCAST_HAVE_STEREO_SBS
		if (stereo)
		{
			const auto& secondary = outputFB == stereoRightFramebuffer.get() ? stereoRightSecondary : gl.secondaryBuffer;
			const bool hasSecondary = secondary != nullptr && secondary->getWidth() == outputFB->getWidth()
					&& secondary->getHeight() == outputFB->getHeight()
					&& secondary->getDepthBuffer() == outputFB->getDepthBuffer()
					&& secondary->getDepthTexture() == outputFB->getDepthTexture();
			glActiveTexture(GL_TEXTURE3);
			glBindTexture(GL_TEXTURE_2D, hasSecondary ? secondary->getTexture() : 0);
			glActiveTexture(GL_TEXTURE0);
		}
#endif
		if (ShaderUniforms.base_clipping.enabled) {
			glcache.Scissor(ShaderUniforms.base_clipping.x, ShaderUniforms.base_clipping.y,
					ShaderUniforms.base_clipping.width, ShaderUniforms.base_clipping.height);
			glcache.Enable(GL_SCISSOR_TEST);
		}
		drawStrips();
	};
	drawEye();
#ifdef HOLLYCAST_HAVE_STEREO_SBS
	if (stereo)
	{
		GlFramebuffer *leftFramebuffer = outputFB;
		outputFB = stereoRightFramebuffer.get();
		outputFB->bind();
		glViewport(0, 0, width, height);

		glcache.Disable(GL_SCISSOR_TEST);
		glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
		glcache.DepthMask(GL_TRUE);
		glcache.StencilMask(0xFF);
		glcache.ClearColor(VO_BORDER_COL.red(), VO_BORDER_COL.green(), VO_BORDER_COL.blue(), 1.f);
		glClear(GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT
				| (gl.rendContext->clearFramebuffer ? GL_COLOR_BUFFER_BIT : 0));

		ShaderUniforms.stereoParams = stereo_sbs::vertexParams(1);
		for (const auto& it : gl.shaders)
		{
			if (it.second.stereoParams != -1)
			{
				glcache.UseProgram(it.second.program);
				glUniform4fv(it.second.stereoParams, 1, &ShaderUniforms.stereoParams[0]);
			}
		}
		if (needsModifierShader)
		{
			glcache.UseProgram(gl.modvol_shader.program);
			glUniform4fv(gl.modvol_shader.stereoParams, 1, &ShaderUniforms.stereoParams[0]);
			glUniform1f(gl.modvol_shader.sp_ShaderColor, 1 - FPU_SHAD_SCALE.scale_factor / 256.f);
		}

		drawEye();
		outputFB = leftFramebuffer;
		stereoFrameReady = true;
	}
#endif
#ifdef LIBRETRO
	if (!is_rtt && !config::EmulateFramebuffer)
		postProcessor.render(glsm_get_current_framebuffer());
#endif

	if (is_rtt)
		ReadRTTBuffer();
	else if (config::EmulateFramebuffer)
		writeFramebufferToVRAM();
	else {
		gl.ofbo.aspectRatio = getOutputFramebufferAspectRatio();
#ifndef LIBRETRO
		gl.ofbo2.ready = false;
		renderLastFrame();
#endif
	}
	GlVertexArray::unbind();

	return !is_rtt;
}

void OpenGLRenderer::initVideoRoutingFrameBuffer()
{
#ifdef VIDEO_ROUTING
	if (config::VideoRouting)
	{
		int targetWidth = (config::VideoRoutingScale ? config::VideoRoutingVRes * settings.display.width / settings.display.height : settings.display.width);
		int targetHeight = (config::VideoRoutingScale ? config::VideoRoutingVRes : settings.display.height);
		if (gl.videorouting.framebuffer != nullptr
			&& (gl.videorouting.framebuffer->getWidth() != targetWidth || gl.videorouting.framebuffer->getHeight() != targetHeight))
			gl.videorouting.framebuffer.reset();
		if (gl.videorouting.framebuffer == nullptr)
		{
			// No alpha channel: receivers that blend with alpha must get an opaque frame
			gl.videorouting.framebuffer = std::make_unique<GlFramebuffer>(targetWidth, targetHeight, true, 0,
					GL_RGB8, GL_RGB, GL_UNSIGNED_BYTE);
		}
	}
#endif
}

void OpenGLRenderer::Term()
{
#ifdef HOLLYCAST_HAVE_STEREO_SBS
	stereoRightSecondary.reset();
	stereoRightFramebuffer.reset();
	failedStereoTargetSize = { 0, 0 };
	stereoFrameReady = false;
#endif
#if defined(HOLLYCAST_HAVE_REMOTE_PLAY) && !defined(GLES2)
	remotePlayReadback.reset();
#endif
	termGpuTiming();
	TexCache.Clear();
	clearGpuPreloadedTextures();
	gles_term();
}

void OpenGLRenderer::processCustomTexturePreloads()
{
	custom_texture.processGpuPreloads([this](u32 hash,
			const PreparedCustomTexture& texture) {
		GpuPreloadedTexture::Ptr gpuTexture = TextureCacheData::createGpuPreloadedTexture(texture);
		if (!gpuTexture)
			return false;
		addGpuPreloadedTexture(hash, std::move(gpuTexture));
		return true;
	});
}

bool OpenGLRenderer::Render()
{
	saveCurrentFramebuffer();
	const bool is_rtt = gl.rendContext->isRTT;
	// The destructor closes the query when renderFrame, drawOSD, or
	// renderVideoRouting throws, so later frames keep sampling.
	{
		OpenGLGpuTimingScope gpuTiming(this, !is_rtt);
		renderFrame(gl.rendContext->framebufferWidth, gl.rendContext->framebufferHeight);
		if (is_rtt) {
			restoreCurrentFramebuffer();
			return false;
		}

		if (!config::EmulateFramebuffer)
		{
			frameRendered = true;
			clearLastFrame = false;
			drawOSD();
			renderVideoRouting();
		}
	}
	restoreCurrentFramebuffer();

	return true;
}

void OpenGLRenderer::initGpuTiming()
{
#if !defined(LIBRETRO) && !defined(TARGET_IPHONE)
	gpuTimingAvailable = gl.is_gles ? GLAD_GL_EXT_disjoint_timer_query : GLAD_GL_ARB_timer_query;
	if (!gpuTimingAvailable)
		return;
	if (gl.is_gles)
		glGenQueriesEXT(static_cast<GLsizei>(gpuTimingQueries.size()), gpuTimingQueries.data());
	else
		glGenQueries(static_cast<GLsizei>(gpuTimingQueries.size()), gpuTimingQueries.data());
	for (const GLuint query : gpuTimingQueries)
	{
		if (query == 0)
		{
			termGpuTiming();
			return;
		}
	}
#elif !defined(LIBRETRO)
	// iOS uses the native OpenGLES headers rather than GLAD. Keep GPU timing
	// explicitly unavailable until a native timer-query implementation exists.
	performance_overlay::setGpuTimingSupported(false);
#endif
}

void OpenGLRenderer::termGpuTiming()
{
#if !defined(LIBRETRO) && !defined(TARGET_IPHONE)
	if (gpuTimingQueries[0] != 0)
	{
		if (gl.is_gles)
			glDeleteQueriesEXT(static_cast<GLsizei>(gpuTimingQueries.size()), gpuTimingQueries.data());
		else
			glDeleteQueries(static_cast<GLsizei>(gpuTimingQueries.size()), gpuTimingQueries.data());
	}
#endif
#ifndef LIBRETRO
	performance_overlay::setGpuTimingSupported(false);
#endif
	gpuTimingQueries = {};
	gpuTimingEpochs = {};
	gpuTimingDiscarded = {};
	gpuTimingReadIndex = 0;
	gpuTimingWriteIndex = 0;
	gpuTimingWaitingCount = 0;
	gpuTimingAvailable = false;
	gpuTimingActive = false;
}

void OpenGLRenderer::pollGpuTiming()
{
#if !defined(LIBRETRO) && !defined(TARGET_IPHONE)
	if (!gpuTimingAvailable || gpuTimingWaitingCount == 0)
		return;

	std::array<GLuint64, GpuTimingQueryCount> results {};
	std::size_t readyCount = 0;
	while (readyCount < gpuTimingWaitingCount)
	{
		const std::size_t slot = (gpuTimingReadIndex + readyCount) % GpuTimingQueryCount;
		const GLuint query = gpuTimingQueries[slot];
		GLuint ready = GL_FALSE;
		if (gl.is_gles)
			glGetQueryObjectuivEXT(query, GL_QUERY_RESULT_AVAILABLE_EXT, &ready);
		else
			glGetQueryObjectuiv(query, GL_QUERY_RESULT_AVAILABLE, &ready);
		if (ready == GL_FALSE)
			break;

		if (!gpuTimingDiscarded[slot])
		{
			if (gl.is_gles)
				glGetQueryObjectui64vEXT(query, GL_QUERY_RESULT_EXT, &results[slot]);
			else
				glGetQueryObjectui64v(query, GL_QUERY_RESULT, &results[slot]);
		}
		++readyCount;
	}
	if (gl.is_gles)
	{
		GLint disjoint = GL_FALSE;
		glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
		// Check after fetching results: disjoint can occur while polling. This
		// read clears the flag, so invalidate every outstanding query, including
		// those not ready yet, and retire them before reusing their slots.
		if (disjoint != GL_FALSE)
			gpuTimingDiscarded.fill(true);
	}
	for (std::size_t i = 0; i < readyCount; ++i)
	{
		if (!gpuTimingDiscarded[gpuTimingReadIndex])
			performance_overlay::recordGpuTimingSample(
				static_cast<std::uint64_t>(results[gpuTimingReadIndex]), gpuTimingEpochs[gpuTimingReadIndex]);
		gpuTimingReadIndex = (gpuTimingReadIndex + 1) % GpuTimingQueryCount;
		--gpuTimingWaitingCount;
	}
#endif
}

void OpenGLRenderer::beginGpuTiming()
{
#if !defined(LIBRETRO) && !defined(TARGET_IPHONE)
	// Retire completed queries even while timing is disabled so samples from a
	// previous enabled interval cannot leak into a later one.
	pollGpuTiming();
	if (!performance_overlay::isGpuTimingRequested())
		return;
	performance_overlay::setGpuTimingSupported(gpuTimingAvailable);
	if (!gpuTimingAvailable)
		return;

	if (gpuTimingActive || gpuTimingWaitingCount == GpuTimingQueryCount)
		return;
	const GLuint query = gpuTimingQueries[gpuTimingWriteIndex];
	gpuTimingEpochs[gpuTimingWriteIndex] = performance_overlay::getGpuTimingEpoch();
	gpuTimingDiscarded[gpuTimingWriteIndex] = false;
	if (gl.is_gles)
		glBeginQueryEXT(GL_TIME_ELAPSED_EXT, query);
	else
		glBeginQuery(GL_TIME_ELAPSED, query);
	gpuTimingActive = true;
#endif
}

void OpenGLRenderer::endGpuTiming()
{
#if !defined(LIBRETRO) && !defined(TARGET_IPHONE)
	if (!gpuTimingActive)
		return;
	if (gl.is_gles)
		glEndQueryEXT(GL_TIME_ELAPSED_EXT);
	else
		glEndQuery(GL_TIME_ELAPSED);
	gpuTimingWriteIndex = (gpuTimingWriteIndex + 1) % GpuTimingQueryCount;
	++gpuTimingWaitingCount;
	gpuTimingActive = false;
#endif
}

void OpenGLRenderer::renderVideoRouting()
{
#ifdef VIDEO_ROUTING
	if (config::VideoRouting)
	{
		glBindFramebuffer(GL_READ_FRAMEBUFFER, gl.ofbo.origFbo);
		gl.videorouting.framebuffer->bind(GL_DRAW_FRAMEBUFFER);
		glcache.Disable(GL_SCISSOR_TEST);
		int targetWidth = (config::VideoRoutingScale ? config::VideoRoutingVRes * settings.display.width / settings.display.height : settings.display.width);
		int targetHeight = (config::VideoRoutingScale ? config::VideoRoutingVRes : settings.display.height);
		glBlitFramebuffer(0, 0, settings.display.width, settings.display.height,
						  0, 0, targetWidth, targetHeight,
						  GL_COLOR_BUFFER_BIT, GL_LINEAR);
		extern void os_VideoRoutingPublishFrameTexture(GLuint texID, GLuint texTarget, float w, float h);
		os_VideoRoutingPublishFrameTexture(gl.videorouting.framebuffer->getTexture(), GL_TEXTURE_2D, targetWidth, targetHeight);
	}
	else
	{
		os_VideoRoutingTermGL();
	}
#endif
}

Renderer* rend_GLES2()
{
	return new OpenGLRenderer();
}
