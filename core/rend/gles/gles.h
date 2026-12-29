// Portions Copyright 2026 The Hollycast Authors
#pragma once
#include "rend/sample_filter.h"
#include "hw/pvr/ta_structs.h"
#include "hw/pvr/ta_ctx.h"
#include "hw/pvr/elan_struct.h"
#include "rend/TexCache.h"
#include "wsi/gl_context.h"
#include "glcache.h"
#include "frame_readback.h"
#include "rend/shader_util.h"
#include "rend/transform_matrix.h"
#ifndef LIBRETRO
#include "ui/imgui_driver.h"
#endif

#include <array>
#include <unordered_map>
#include <glm/glm.hpp>

#ifndef GL_TEXTURE_MAX_ANISOTROPY
#define GL_TEXTURE_MAX_ANISOTROPY         0x84FE
#endif
#ifndef GL_MAX_TEXTURE_MAX_ANISOTROPY
#define GL_MAX_TEXTURE_MAX_ANISOTROPY     0x84FF
#endif
#ifndef GL_PRIMITIVE_RESTART_FIXED_INDEX
#define GL_PRIMITIVE_RESTART_FIXED_INDEX  0x8D69
#endif
#ifndef GL_RGBA8
#define GL_RGBA8 0x8058
#endif
#ifndef GL_R8
#define GL_R8 0x8229
#endif

#define glCheck() do { if (unlikely(config::OpenGlChecks)) { verify(glGetError()==GL_NO_ERROR); } } while(0)

#define VERTEX_POS_ARRAY 0
#define VERTEX_COL_BASE_ARRAY 1
#define VERTEX_COL_OFFS_ARRAY 2
#define VERTEX_UV_ARRAY 3
// OIT only
#define VERTEX_COL_BASE1_ARRAY 4
#define VERTEX_COL_OFFS1_ARRAY 5
#define VERTEX_UV1_ARRAY 6
// Naomi2
#define VERTEX_NORM_ARRAY 7
#ifdef HOLLYCAST_HAVE_STEREO_SBS
// These inputs belong to different shader programs. Reuse the slot on legacy GL.
#define VERTEX_BACKGROUND_ARRAY VERTEX_COL_BASE1_ARRAY
#endif

struct PipelineShader
{
	GLuint program;

	GLint depth_scale;
	GLint pp_ClipTest;
	GLint cp_AlphaTestValue;
	GLint sp_FOG_COL_RAM;
	GLint sp_FOG_COL_VERT;
	GLint sp_FOG_DENSITY;
	GLint trilinear_alpha;
	GLint fog_clamp_min, fog_clamp_max;
	GLint ndcMat;
#ifdef HOLLYCAST_HAVE_STEREO_SBS
	GLint stereoParams;
#endif
	GLint palette_index;
	GLint ditherDivisor;
	GLint texSize;
	GLint secAccumSize;

	// Naomi2
	GLint mvMat;
	GLint normalMat;
	GLint projMat;
	GLint glossCoef[2];
	GLint envMapping[2];
	GLint bumpMapping;
	GLint constantColor[2];

	GLint lightCount;
	GLint ambientBase[2];
	GLint ambientOffset[2];
	GLint ambientMaterialBase[2];
	GLint ambientMaterialOffset[2];
	GLint useBaseOver;
	GLint bumpId0;
	GLint bumpId1;
	struct {
		GLint color;
		GLint direction;
		GLint position;
		GLint parallel;
		GLint diffuse[2];
		GLint specular[2];
		GLint routing;
		GLint dmode;
		GLint smode;
		GLint distAttnMode;
		GLint attnDistA;
		GLint attnDistB;
		GLint attnAngleA;
		GLint attnAngleB;
	} lights[elan::MAX_LIGHTS];

	int lastMvMat;
	int lastNormalMat;
	int lastProjMat;
	int lastLightModel;

	//
	bool cp_AlphaTest;
	bool pp_InsideClipping;
	bool pp_Texture;
	bool pp_UseAlpha;
	bool pp_IgnoreTexA;
	u32 pp_ShadInstr;
	bool pp_Offset;
	u32 pp_FogCtrl;
	bool pp_Gouraud;
	bool pp_BumpMap;
	bool fog_clamping;
	bool trilinear;
	int palette;	// 1 if nearest, 2 if bilinear
	int sampleTextureFilter;
	int maxFilteredTextureSize;
	bool naomi2;
	bool scalePos;
	bool dithering;
	bool secAccum;
};

class GlBuffer
{
public:
	GlBuffer(GLenum type, GLenum usage =  GL_STREAM_DRAW)
		: type(type), usage(usage), size(0) {
		glGenBuffers(1, &name);
	}

	~GlBuffer() {
		glDeleteBuffers(1, &name);
	}

	void bind() const {
		glBindBuffer(type, name);
	}

	GLuint getName() const {
		return name;
	}

	void update(const void *data, GLsizeiptr size)
	{
		bind();
		if (size > this->size)
		{
			glBufferData(type, size, data, usage);
			this->size = size;
		}
		else
		{
			glBufferSubData(type, 0, size, data);
		}
	}

private:
	GLenum type;
	GLenum usage;
	GLsizeiptr size;
	GLuint name;
};

class GlFramebuffer
{
public:
	GlFramebuffer(int width, int height, bool withDepth = false, GLuint texture = 0);
	GlFramebuffer(int width, int height, bool withDepth, bool withTexture);
	GlFramebuffer(int width, int height, bool withDepth, GLuint texture, GLenum internalFormat,
			GLenum pixelFormat, GLenum pixelType);
	explicit GlFramebuffer(int width, int height, GLuint depthBuffer, GLuint depthTexture = 0);
	~GlFramebuffer();

	void bind(GLenum type = GL_FRAMEBUFFER) const {
		glBindFramebuffer(type, framebuffer);
	}

	int getWidth() const { return width; }
	int getHeight() const { return height; }

	GLuint getTexture() const { return texture; }
	GLuint getDepthTexture() const { return depthTexture; }
	GLuint detachTexture() {
		GLuint t = texture;
		texture = 0;
		return t;
	}
	// Replace the color texture, keeping the framebuffer and its depth buffer
	void attachTexture(GLuint newTexture);
	GLuint getFramebuffer() const { return framebuffer; }
	GLuint getDepthBuffer() const { return depthBuffer; }

protected:
	GlFramebuffer() = default;
	void makeFramebuffer(bool withDepth, GLuint depthBuffer = 0);

	int width;
	int height;
	GLuint texture;
	GLuint framebuffer = 0;
	GLuint colorBuffer = 0;
	GLuint depthBuffer = 0;
	GLuint depthTexture = 0;
	bool ownsDepthAttachment = true;
};

class GlVertexArray
{
public:
	virtual ~GlVertexArray() = default;
	void bind(GlBuffer *buffer, GlBuffer *indexBuffer = nullptr);
	static void unbind();
	void term();

protected:
	virtual void defineVtxAttribs() = 0;

private:
	static void bindVertexArray(GLuint vao);
	GLuint vertexArray = 0;
};

class MainVertexArray final : public GlVertexArray
{
protected:
	void defineVtxAttribs() override;
};

class ModvolVertexArray final : public GlVertexArray
{
protected:
	void defineVtxAttribs() override;
};

class GlQuadDrawer;
#ifndef LIBRETRO
class GlShaderChain;
#endif

struct gl_ctx
{
	struct
	{
		GLuint program;
		bool scalePos;

		GLint depth_scale;
		GLint sp_ShaderColor;
		GLint ndcMat;
#ifdef HOLLYCAST_HAVE_STEREO_SBS
		GLint stereoParams;
#endif
	} modvol_shader;

	struct
	{
		GLuint program;

		GLint depth_scale;
		GLint sp_ShaderColor;
		GLint ndcMat;

		GLint mvMat;
		GLint projMat;
	} n2ModVolShader;

	std::unordered_map<u32, PipelineShader> shaders;

	struct
	{
		MainVertexArray mainVAO;
		ModvolVertexArray modvolVAO;
		std::unique_ptr<GlBuffer> geometry;
		std::unique_ptr<GlBuffer> modvols;
		std::unique_ptr<GlBuffer> idxs;
#ifdef HOLLYCAST_HAVE_STEREO_SBS
		std::unique_ptr<GlBuffer> backgroundVertices;
		std::size_t backgroundVertexCapacity = 0;
#endif
	} vbo;

	struct
	{
		std::unique_ptr<GlFramebuffer> framebuffer;
	} rtt;

	struct
	{
		std::unique_ptr<GlFramebuffer> framebuffer;
		float aspectRatio;
		GLuint origFbo = 0;
		float shiftX, shiftY;
	} ofbo;

	struct
	{
		GLuint tex = 0;
		int width = 0;
		int height = 0;
		int textureWidth = 0;
		int textureHeight = 0;
	} dcfb;
	PixelBuffer<u32> framebufferBuffer;

	struct
	{
		std::unique_ptr<GlFramebuffer> framebuffer;
	} fbscaling;

	struct
	{
		std::unique_ptr<GlFramebuffer> framebuffer;
		bool ready = false;
	} ofbo2;

	struct
	{
		std::unique_ptr<GlFramebuffer> framebuffer;
	} videorouting;

	std::unique_ptr<GlFramebuffer> secondaryBuffer;

	std::unique_ptr<GlQuadDrawer> quadDrawer;
#ifndef LIBRETRO
	std::unique_ptr<GlShaderChain> shaderChain;
	GLuint postProcessDepthTexture = 0;
	int postProcessDepthWidth = 0;
	int postProcessDepthHeight = 0;
#endif
	const char *gl_version;
	const char *glsl_version_header;
	int gl_major;
	int gl_minor;
	bool is_gles;
	GLuint single_channel_format;
	GLenum index_type;
	bool GL_OES_packed_depth_stencil_supported;
	bool GL_OES_depth24_supported;
	bool highp_float_supported;
	bool textureStorageSupported;
	float max_anisotropy;
	bool mesa_nouveau;
	bool mali;
	bool border_clamp_supported;
	bool prim_restart_supported;
	bool prim_restart_fixed_supported;
	bool bogusBlitFramebuffer;
	rend_context *rendContext = nullptr;
	TransformMatrix matrices;

	size_t get_index_size() { return index_type == GL_UNSIGNED_INT ? sizeof(u32) : sizeof(u16); }
};

extern gl_ctx gl;

inline void GlVertexArray::bindVertexArray(GLuint vao)
{
#ifndef GLES2
	if (gl.gl_major >= 3)
		glBindVertexArray(vao);
#endif
}

inline void GlVertexArray::bind(GlBuffer *buffer, GlBuffer *indexBuffer)
{
	if (vertexArray == 0)
	{
#ifndef GLES2
		if (gl.gl_major >= 3)
		{
			glGenVertexArrays(1, &vertexArray);
			glBindVertexArray(vertexArray);
		}
#endif
		buffer->bind();
		if (indexBuffer != nullptr)
			indexBuffer->bind();
		else
			glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
		defineVtxAttribs();
	}
	else
	{
		bindVertexArray(vertexArray);
		buffer->bind();
		if (indexBuffer != nullptr)
			indexBuffer->bind();
		else
			glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
	}
}

inline void GlVertexArray::unbind()
{
	bindVertexArray(0);
}

inline void GlVertexArray::term()
{
#ifndef GLES2
	if (gl.gl_major >= 3)
		glDeleteVertexArrays(1, &vertexArray);
#endif
	vertexArray = 0;
}

enum ModifierVolumeMode { Xor, Or, Inclusion, Exclusion, ModeCount };

void termGLCommon();
void findGLVersion();
bool hasGlExtension(const char *wanted);
bool allocateImmutableTextureStorage(GLsizei levels, GLenum internalFormat,
		GLsizei width, GLsizei height);
void uploadCompressedTextureSubImage2D(GLint level, GLsizei width, GLsizei height,
		GLenum format, GLsizei imageSize, const void *data);

GlFramebuffer *BindRTT(bool withDepthBuffer = true);
void ReadRTTBuffer();
void glUploadFramebuffer();
GlFramebuffer *init_output_framebuffer(int width, int height);
void writeFramebufferToVRAM();

PipelineShader *GetProgram(bool cp_AlphaTest, bool pp_InsideClipping,
		bool pp_Texture, bool pp_UseAlpha, bool pp_IgnoreTexA, u32 pp_ShadInstr, bool pp_Offset,
		u32 pp_FogCtrl, bool pp_Gouraud, bool pp_BumpMap, bool fog_clamping, bool trilinear,
		int palette, int sampleTextureFilter, int maxFilteredTextureSize, bool naomi2, bool dithering, bool secAccum);

GLuint gl_CompileShader(const char* shader, GLuint type, std::string *diagnostics = nullptr);
GLuint gl_CompileAndLink(const char *vertexShader, const char *fragmentShader,
		std::string *diagnostics = nullptr);
bool CompilePipelineShader(PipelineShader* s);
extern const char* GouraudSource;

template <typename Shader>
void glUpdateModVolScale(Shader& shader)
{
	bool scalePos = !settings.platform.isNaomi2() && config::ScaleVertexPos;
	if (shader.scalePos != scalePos)
	{
		glcache.DeleteProgram(shader.program);
		shader.program = 0;
		shader.scalePos = scalePos;
	}
}

extern struct ShaderUniforms_t
{
	float PT_ALPHA;
	float depth_coefs[4];
	float fog_den_float;
	float ps_FOG_COL_RAM[3];
	float ps_FOG_COL_VERT[3];
	float fog_clamp_min[4];
	float fog_clamp_max[4];
	glm::mat4 ndcMat;
#ifdef HOLLYCAST_HAVE_STEREO_SBS
	glm::vec4 stereoParams { 0.f };
#endif
	struct {
		bool enabled;
		int x;
		int y;
		int width;
		int height;
	} base_clipping;
	bool dithering;
	float ditherDivisor[4];

	void Set(const PipelineShader* s)
	{
		if (s->cp_AlphaTestValue!=-1)
			glUniform1f(s->cp_AlphaTestValue,PT_ALPHA);

		if (s->depth_scale!=-1)
			glUniform4fv( s->depth_scale, 1, depth_coefs);

		if (s->sp_FOG_DENSITY!=-1)
			glUniform1f( s->sp_FOG_DENSITY,fog_den_float);

		if (s->sp_FOG_COL_RAM!=-1)
			glUniform3fv( s->sp_FOG_COL_RAM, 1, ps_FOG_COL_RAM);

		if (s->sp_FOG_COL_VERT!=-1)
			glUniform3fv( s->sp_FOG_COL_VERT, 1, ps_FOG_COL_VERT);

		if (s->fog_clamp_min != -1)
			glUniform4fv(s->fog_clamp_min, 1, fog_clamp_min);
		if (s->fog_clamp_max != -1)
			glUniform4fv(s->fog_clamp_max, 1, fog_clamp_max);

		if (s->ndcMat != -1)
			glUniformMatrix4fv(s->ndcMat, 1, GL_FALSE, &ndcMat[0][0]);

#ifdef HOLLYCAST_HAVE_STEREO_SBS
		if (s->stereoParams != -1)
			glUniform4fv(s->stereoParams, 1, &stereoParams[0]);
#endif
		if (s->ditherDivisor != -1)
			glUniform4fv(s->ditherDivisor, 1, ditherDivisor);
	}

} ShaderUniforms;

class TextureCacheData final : public BaseTextureCacheData
{
public:
	TextureCacheData(TSP tsp, TCW tcw, int area) : BaseTextureCacheData(tsp, tcw, area) {
	}
	TextureCacheData(TextureCacheData&& other) : BaseTextureCacheData(std::move(other)) {
		std::swap(texID, other.texID);
		std::swap(immutableStorage, other.immutableStorage);
		std::swap(uploadedWidth, other.uploadedWidth);
		std::swap(customTextureObject, other.customTextureObject);
	}

	GLuint texID = 0;   //gl texture
	// Width, height, mip levels and format of storage created by UploadToGPUGl4.
	std::array<int, 4> immutableStorage {};
	// Level-zero width, including upscaling, custom textures and render targets.
	u32 uploadedWidth = 0;
	bool customTextureObject = false;
	std::string GetId() override { return std::to_string(texID); }
	void UploadToGPU(int width, int height, const u8 *temp_tex_buffer, bool mipmapped, bool mipmapsIncluded = false) override;
	bool uploadCustomTexture(const PreparedCustomTexture& texture, bool mipmapped) override;
	bool useGpuPreloadedTexture(const GpuPreloadedTexture::Ptr& texture) override;
	bool Delete() override;
	static GpuPreloadedTexture::Ptr createGpuPreloadedTexture(const PreparedCustomTexture& texture);
	static CustomTextureCapabilities getCustomTextureCapabilities();

	static void setUploadToGPUFlavor();

private:
	void UploadToGPUGl2(int width, int height, const u8 *temp_tex_buffer, bool mipmapped, bool mipmapsIncluded);
	void UploadToGPUGl4(int width, int height, const u8 *temp_tex_buffer, bool mipmapped, bool mipmapsIncluded);

	static void (TextureCacheData::*uploadToGpu)(int, int, const u8 *, bool, bool);
};

class GlTextureCache final : public BaseTextureCache<TextureCacheData>
{
public:
	void Cleanup()
	{
		if (!texturesToDelete.empty())
		{
			glcache.DeleteTextures((GLsizei)texturesToDelete.size(), &texturesToDelete[0]);
			texturesToDelete.clear();
		}
		CollectCleanup();
	}
	void DeleteLater(GLuint texId) { texturesToDelete.push_back(texId); }

private:
	std::vector<GLuint> texturesToDelete;
};
extern GlTextureCache TexCache;

struct OpenGLRenderer : Renderer
{
	friend class OpenGLGpuTimingScope;

	bool Init() override;
	void Term() override;

	void Process(TA_context* ctx) override;

	bool Render() override;

	void RenderFramebuffer(const FramebufferInfo& info) override;
	bool CanPresentStereoSbs() const override;
	bool HasStereoSbsFrame() const override;

	bool RenderLastFrame() override
	{
		if (clearLastFrame)
			return false;
		saveCurrentFramebuffer();
		bool ret = renderLastFrame();
		restoreCurrentFramebuffer();

		return ret;
	}
	bool GetLastFrame(std::vector<u8>& data, int& width, int& height) override;
#ifdef HOLLYCAST_HAVE_REMOTE_PLAY
#ifdef __ANDROID__
	bool SubmitRemotePlaySurface(int width, const RemotePlaySurfaceSubmit& submit) override;
#endif
	bool GetLastFrameForRemotePlay(std::vector<u8>& data, int& width, int& height) override;
#endif
	void processCustomTexturePreloads() override;
	bool supportsGpuTexturePreload() const override { return gl.textureStorageSupported; }

	BaseTextureCacheData *GetTexture(TSP tsp, TCW tcw, int area) override;

	bool Present() override
	{
		if (!frameRendered || clearLastFrame)
			return false;
#ifndef LIBRETRO
		imguiDriver->setFrameRendered();
#endif
		frameRendered = false;
		return true;
	}

	static void setCull(u32 CullMode);
	static void setModVolMode(ModifierVolumeMode mv_mode, ISP_Modvol ispc);
	static GLenum depthModeToGL(u32 depthMode);
	static GLenum srcBlendToGL(u32 mode);
	static GLenum dstBlendToGL(u32 mode);

protected:
	void clearTextureCache() override
	{
		TexCache.Clear();
		TexCache.Cleanup();
	}

	virtual GLenum getFogTextureSlot() const {
		return GL_TEXTURE1;
	}
	virtual GLenum getPaletteTextureSlot() const {
		return GL_TEXTURE2;
	}

	void saveCurrentFramebuffer() {
#ifdef LIBRETRO
		gl.ofbo.origFbo = glsm_get_current_framebuffer();
#else
		gl.ofbo.origFbo = 0;
		glGetIntegerv(GL_FRAMEBUFFER_BINDING, (GLint *)&gl.ofbo.origFbo);
#endif
	}
	void restoreCurrentFramebuffer() {
		glBindFramebuffer(GL_FRAMEBUFFER, gl.ofbo.origFbo);
	}

	bool renderLastFrame();
#ifndef LIBRETRO
	// Owned by the shader chain until the next presentation.
	GlFramebuffer *comparisonOutput = nullptr;
	bool comparisonTransformed = false;
	bool comparisonFull = false;
#endif
	void renderVideoRouting();
	void drawOSD();

	void initGpuTiming();
	void termGpuTiming();
	void pollGpuTiming();
	void beginGpuTiming();
	void endGpuTiming();

	virtual GlFramebuffer *getPrimaryFB() {
		return outputFB;
	}

	GlFramebuffer *getSecondaryAccum()
	{
		GlFramebuffer *primaryFB = getPrimaryFB();
		verify(primaryFB != nullptr);
#ifdef HOLLYCAST_HAVE_STEREO_SBS
		auto& secAccum = primaryFB == stereoRightFramebuffer.get() ? stereoRightSecondary : gl.secondaryBuffer;
#else
		auto& secAccum = gl.secondaryBuffer;
#endif
		if (secAccum == nullptr || secAccum->getWidth() != primaryFB->getWidth()
				|| secAccum->getHeight() != primaryFB->getHeight()
				|| secAccum->getDepthBuffer() != primaryFB->getDepthBuffer()
				|| secAccum->getDepthTexture() != primaryFB->getDepthTexture())
		{
			secAccum.reset();
			secAccum = std::make_unique<GlFramebuffer>(primaryFB->getWidth(), primaryFB->getHeight(),
					primaryFB->getDepthBuffer(), primaryFB->getDepthTexture());
			glcache.Disable(GL_SCISSOR_TEST);
			glcache.ClearColor(0.f, 0.f, 0.f, 0.f);
			glClear(GL_COLOR_BUFFER_BIT);
		}
		return secAccum.get();
	}

private:
#if defined(HOLLYCAST_HAVE_REMOTE_PLAY) && !defined(GLES2)
	GlFrameReadback remotePlayReadback;
#endif
	static constexpr std::size_t GpuTimingQueryCount = 4;
	std::array<GLuint, GpuTimingQueryCount> gpuTimingQueries {};
	std::array<u32, GpuTimingQueryCount> gpuTimingEpochs {};
	std::array<bool, GpuTimingQueryCount> gpuTimingDiscarded {};
	std::size_t gpuTimingReadIndex = 0;
	std::size_t gpuTimingWriteIndex = 0;
	std::size_t gpuTimingWaitingCount = 0;
	bool gpuTimingAvailable = false;
	bool gpuTimingActive = false;

#ifdef HOLLYCAST_HAVE_STEREO_SBS
	// Each eye keeps its own color, depth, stencil and secondary accumulation history.
	std::unique_ptr<GlFramebuffer> stereoRightFramebuffer;
	std::unique_ptr<GlFramebuffer> stereoRightSecondary;
	glm::ivec2 failedStereoTargetSize { 0 };
	bool stereoFrameReady = false;
	bool stereoSbsRequested() const;
	bool presentStereoFrame(const GlFramebuffer& left, const GlFramebuffer& right, int topInset);
#endif
	bool renderFrame(int width, int height);
	void drawStrips();
	template <u32 Type, bool SortingEnabled>
	void drawList(const std::vector<PolyParam>& gply, int first, int count);
	void drawSorted(int first, int count, bool multipass);
	template <u32 Type, bool SortingEnabled>
	void setGPState(const PolyParam *gp, u32 cflip = 0);
	void drawModVols(int first, int count);

protected:
	bool frameRendered = false;
	int width = 640;
	int height = 480;
	GlFramebuffer *outputFB = nullptr;
	void initVideoRoutingFrameBuffer();
	bool renderingToSecAccum = false;
};

// OpenGLRenderer::Render needs exception-safe query closure, mirroring DX11GpuTimingScope.
class OpenGLGpuTimingScope
{
public:
	explicit OpenGLGpuTimingScope(OpenGLRenderer *renderer, bool enabled)
		: renderer(enabled ? renderer : nullptr)
	{
		if (this->renderer != nullptr)
			this->renderer->beginGpuTiming();
	}

	~OpenGLGpuTimingScope()
	{
		if (renderer != nullptr)
			renderer->endGpuTiming();
	}

	OpenGLGpuTimingScope(const OpenGLGpuTimingScope&) = delete;
	OpenGLGpuTimingScope& operator=(const OpenGLGpuTimingScope&) = delete;

private:
	OpenGLRenderer *const renderer;
};

extern const char* ShaderCompatSource;
extern const char *VertexCompatShader;
extern const char *PixelCompatShader;

class OpenGlSource : public ShaderSource
{
public:
	OpenGlSource() : ShaderSource(gl.glsl_version_header) {
		addConstant("TARGET_GL", gl.gl_version);
		addSource(ShaderCompatSource);
	}
};

void drawVmusAndCrosshairs(int width, int height, bool stereo);
void termVmuLightgun();

#ifdef LIBRETRO
extern "C" struct retro_hw_render_callback hw_render;
#endif
