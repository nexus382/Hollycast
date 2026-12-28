// Copyright 2026 The Hollycast Authors
// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later

#include "metal_context.h"
#include "metal_api.h"
#include "metal_fx.h"
#include "metal_common.h"
#include "metal_overlay.h"
#include "sdl/sdl.h"
#include "ui/imgui_driver.h"
#include "ui/gui.h"
#include "ui/mainui.h"
#include "ui/performance_overlay.h"
#include "cfg/option.h"
#include "rend/transform_matrix.h"
#include "rend/osd.h"
#ifdef TEST_AUTOMATION
#include "rend/TexCache.h"
#include <cstdlib>
#include <cstring>
#endif
#include <SDL.h>
#include <SDL_metal.h>
#include <IOKit/IOKitLib.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <chrono>
#include <thread>

#if defined(VIDEO_ROUTING) && defined(TARGET_MAC)
void os_VideoRoutingPublishMetalTexture(id<MTLDevice>, id<MTLTexture>, id<MTLCommandBuffer>);
void os_VideoRoutingTermMetal();
#endif

struct MetalContext::Impl
{
	SDL_MetalView view = nullptr;
	~Impl()
	{
		if (view)
			SDL_Metal_DestroyView(view);
	}
	static constexpr NSUInteger drawableCount = 3;
	dispatch_semaphore_t slots = dispatch_semaphore_create(drawableCount);
	id<MTLCommandQueue> presentQueue = nil;
	id<MTLSharedEvent> handoff = nil;
	uint64_t serial = 0;
	bool stallReported = false;
	std::string driverVersion;
	int swapInterval = 1;
	double videoRefreshRate = 60.0;
	CFTimeInterval nextPresentationTime = 0;
	CFTimeInterval lastGameFrameTime = 0;
	bool gameFramePending = false;
	CAMetalLayer *layer = nil;
	id<MTLRenderPipelineState> pipeline = nil;
	id<MTLSamplerState> sampler = nil;
	id<MTLSamplerState> pointSampler = nil;
	std::unique_ptr<MetalOverlay> overlay;
	MetalSpatialUpscaler spatial;
	id<MTLTexture> temporalOutput = nil;
	int temporalWidth = 0, temporalHeight = 0;
	id<MTLTexture> lastFrame = nil;
	id<MTLTexture> lastFrameDepth = nil;
	std::weak_ptr<const HikaruFrameShader> hikaruFrameShader;
	id<MTLTexture> shaderOutput = nil;
	bool shaderTransformed = false, shaderFullPresentation = false;
	std::array<int, 4> gameArea {};
	id<MTLTexture> routingFrame = nil;
	id<MTLTexture> routingScaled = nil;
	float aspect = 1;
};

static id<MTLRenderPipelineState> createPresentationPipeline(id<MTLDevice> device, NSError **error)
{
	NSString *source = @R"(
#include <metal_stdlib>
using namespace metal;
struct O { float4 pos [[position]]; float2 uv; };
vertex O frameVertex(uint i [[vertex_id]], constant float3 &params [[buffer(0)]]) {
 float2 p[4]={float2(-1,-1),float2(1,-1),float2(-1,1),float2(1,1)};
 float2 t[4]={float2(0,1),float2(1,1),float2(0,0),float2(1,0)};
 O o; o.pos=float4(p[i]+params.xy,0,1); o.uv=params.z > 0.5 ? float2(1-t[i].y,t[i].x) : t[i]; return o;
}
fragment float4 frameFragment(O i [[stage_in]], texture2d<float> tex [[texture(0)]], sampler s [[sampler(0)]]) { return tex.sample(s,i.uv); }
)";
	id<MTLLibrary> library = [device newLibraryWithSource:source options:nil error:error];
	if (!library)
		return nil;
	MTLRenderPipelineDescriptor *descriptor = [MTLRenderPipelineDescriptor new];
	descriptor.vertexFunction = [library newFunctionWithName:@"frameVertex"];
	descriptor.fragmentFunction = [library newFunctionWithName:@"frameFragment"];
	descriptor.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
	return [device newRenderPipelineStateWithDescriptor:descriptor error:error];
}

bool metalIsAvailable()
{
	static const bool available = [] {
		@autoreleasepool {
			id<MTLDevice> device = MTLCreateSystemDefaultDevice();
			if (!device || ![device newCommandQueue])
				return false;
			NSError *error = nil;
			id<MTLRenderPipelineState> pipeline = createPresentationPipeline(device, &error);
			if (!pipeline)
			{
				WARN_LOG(RENDERER, "Metal availability probe failed: %s",
				         error.localizedDescription.UTF8String ?: "pipeline creation failed");
				return false;
			}
			MTLSamplerDescriptor *sampler = [MTLSamplerDescriptor new];
			return [device newSamplerStateWithDescriptor:sampler] != nil;
		}
	}();
	return available;
}

// Probe the operations and render-target formats used by the per-pixel renderer.
// Family numbers alone do not prove the complete pipeline can be created.
bool metalSupportsPerPixel()
{
	static const bool supported = [] {
		@autoreleasepool {
			if (!metalIsAvailable())
				return false;
			id<MTLDevice> device = MTLCreateSystemDefaultDevice();
			if (!device)
				return false;
			NSString *source = @R"(
#include <metal_stdlib>
using namespace metal;
struct Result { float4 color [[color(0)]]; float depth [[color(1)]]; };
vertex float4 probeVertex(uint i [[vertex_id]]) { return float4(float(i == 1), float(i == 2), 0, 1); }
fragment Result probeFragment(device atomic_uint *values [[buffer(0)]], uint primitive [[primitive_id]]) {
    atomic_fetch_add_explicit(values, 1u, memory_order_relaxed);
    atomic_exchange_explicit(values, primitive, memory_order_relaxed);
    Result result; result.color = float4(1); result.depth = 1; return result;
}
)";
			NSError *error = nil;
			id<MTLLibrary> library = [device newLibraryWithSource:source options:nil error:&error];
			if (!library)
			{
				WARN_LOG(RENDERER, "Metal per-pixel capability shader failed: %s",
						 error.localizedDescription.UTF8String ?: "unknown error");
				return false;
			}
			MTLRenderPipelineDescriptor *desc = [MTLRenderPipelineDescriptor new];
			desc.vertexFunction = [library newFunctionWithName:@"probeVertex"];
			desc.fragmentFunction = [library newFunctionWithName:@"probeFragment"];
			desc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
			desc.colorAttachments[1].pixelFormat = MTLPixelFormatR32Float;
			id<MTLRenderPipelineState> pipeline = [device newRenderPipelineStateWithDescriptor:desc error:&error];
			if (!pipeline)
				WARN_LOG(RENDERER, "Metal per-pixel capability pipeline failed: %s",
						 error.localizedDescription.UTF8String ?: "unknown error");
			return pipeline != nil;
		}
	}();
	return supported;
}
bool MetalContext::hasPerPixel() { return metalSupportsPerPixel(); }

void metalCreateContext(void *window, void *display) { MetalContext::Create(window, display); }
void MetalContext::Create(void *window, void *display) { new MetalContext(window, display); }
MetalContext::MetalContext(void *window, void *display)
	: GraphicsContext(window, display), impl(std::make_unique<Impl>()), device(nil), queue(nil)
{
	if (!sdl_recreate_window(SDL_WINDOW_METAL))
	{
		throw FlycastException(std::string("Metal window creation failed: ") + SDL_GetError());
	}
	impl->view = SDL_Metal_CreateView((SDL_Window *)this->window);
	device = MTLCreateSystemDefaultDevice();
	queue = [device newCommandQueue];
	if (!impl->view)
		throw FlycastException(std::string("Metal view creation failed: ") + SDL_GetError());
	if (!device)
		throw FlycastException("Metal initialization failed: no Metal device available");
	if (!queue)
		throw FlycastException("Metal initialization failed: command queue creation failed");
	// A second queue keeps VSync from holding up the next scene. Fall back to
	// queue ordering on devices that cannot allocate the synchronization objects.
	impl->handoff = [device newSharedEvent];
	if (impl->handoff)
		impl->presentQueue = [device newCommandQueue];
	if (!impl->presentQueue)
	{
		impl->handoff = nil;
		impl->presentQueue = queue;
	}
	impl->layer = (__bridge CAMetalLayer *)SDL_Metal_GetLayer(impl->view);
	impl->layer.device = device;
	impl->layer.maximumDrawableCount = 2;
	impl->layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
	impl->layer.framebufferOnly = YES;
	NSError *error = nil;
	impl->pipeline = createPresentationPipeline(device, &error);
	MTLSamplerDescriptor *s = [MTLSamplerDescriptor new];
	s.minFilter = MTLSamplerMinMagFilterLinear;
	s.magFilter = MTLSamplerMinMagFilterLinear;
	impl->sampler = [device newSamplerStateWithDescriptor:s];
	s.minFilter = MTLSamplerMinMagFilterNearest;
	s.magFilter = MTLSamplerMinMagFilterNearest;
	impl->pointSampler = [device newSamplerStateWithDescriptor:s];
	if (!impl->pipeline || !impl->sampler || !impl->pointSampler)
	{
		throw FlycastException(metalErrorMessage("Metal presentation pipeline initialization failed", error));
	}
	impl->overlay = std::make_unique<MetalOverlay>(device);
	resize();
	metalInitImGui();
}
MetalContext::~MetalContext()
{
	WaitIdle();
#if defined(VIDEO_ROUTING) && defined(TARGET_MAC)
	os_VideoRoutingTermMetal();
#endif
	imguiDriver.reset();
	impl->lastFrame = nil;
	impl->lastFrameDepth = nil;
}
void MetalContext::WaitIdle()
{
	auto drain = [](id<MTLCommandQueue> source) {
		id<MTLCommandBuffer> barrier = [source commandBuffer];
		[barrier commit];
		[barrier waitUntilCompleted];
	};
	drain(queue);
	if (impl->presentQueue != queue)
		drain(impl->presentQueue);
}
void MetalContext::setSwapInterval(int interval)
{
	interval = std::max(0, interval);
	if (impl->swapInterval != interval)
	{
		impl->swapInterval = interval;
		impl->nextPresentationTime = 0;
		impl->lastGameFrameTime = 0;
	}
}
void MetalContext::setVideoMode(bool pal)
{
	const double refreshRate = pal ? 50.0 : 60.0;
	if (impl->videoRefreshRate != refreshRate)
	{
		impl->videoRefreshRate = refreshRate;
		impl->nextPresentationTime = 0;
		impl->lastGameFrameTime = 0;
	}
}
void MetalContext::resize()
{
	int w = 0, h = 0;
	SDL_Metal_GetDrawableSize((SDL_Window *)window, &w, &h);
	if (w <= 0 || h <= 0)
		return;
	impl->layer.drawableSize = CGSizeMake(w, h);
	settings.display.width = w;
	settings.display.height = h;
	int ww = 0, wh = 0;
	SDL_GetWindowSize((SDL_Window *)window, &ww, &wh);
	if (ww > 0)
		settings.display.pointScale = (float)w / ww;
}
std::string MetalContext::getDriverName() { return device.name.UTF8String ?: "Metal"; }

// Metal GPU families count up from 5000: 5001 is Metal 3, 5002 is Metal 4.
// 5000 itself isn't a family, so Metal 2 is the floor. The raw numbers build
// with any SDK, and macOS says NO to families it doesn't know.
static int metalVersion(id<MTLDevice> device)
{
	int version = 2;
	while (version < 10 && [device supportsFamily:(MTLGPUFamily)(5000 + version - 1)])
		version++;
	return version;
}

// The GPU's Metal driver bundle, e.g. AMDRadeonX6000MTLDriver. Read from the
// GPU's IORegistry entry: not documented, so it may be missing.
static NSString *metalDriverName(id<MTLDevice> device)
{
	// MACH_PORT_NULL is the default main port on every macOS version
	io_registry_entry_t entry = IOServiceGetMatchingService(MACH_PORT_NULL,
			IORegistryEntryIDMatching(device.registryID));
	if (entry == IO_OBJECT_NULL)
		return nil;
	CFTypeRef value = IORegistryEntrySearchCFProperty(entry, kIOServicePlane, CFSTR("MetalPluginName"),
			kCFAllocatorDefault, kIORegistryIterateRecursively | kIORegistryIterateParents);
	IOObjectRelease(entry);
	if (value == nullptr)
		return nil;
	if (CFGetTypeID(value) != CFStringGetTypeID()) {
		CFRelease(value);
		return nil;
	}
	return (__bridge_transfer NSString *)value;
}

// "Metal 3 - AGXMetalG14X 282.14", or just "Metal 3" if the driver isn't found
std::string MetalContext::getDriverVersion()
{
	auto& version = impl->driverVersion;
	if (!version.empty())
		return version;
	version = "Metal " + std::to_string(metalVersion(device));
	NSString *name = metalDriverName(device);
	if (name == nil)
		return version;
	version += " - " + std::string(name.UTF8String);
	NSString *path = [NSString stringWithFormat:@"/System/Library/Extensions/%@.bundle", name];
	NSString *driverVersion = [NSBundle bundleWithPath:path].infoDictionary[@"CFBundleShortVersionString"];
	if (driverVersion != nil)
		version += " " + std::string(driverVersion.UTF8String);
	return version;
}

void MetalContext::PresentFrame(id<MTLTexture> texture, float aspectRatio, id<MTLTexture> temporalOutput,
		int temporalWidth, int temporalHeight)
{
	impl->temporalOutput = temporalOutput;
	impl->temporalWidth = temporalWidth;
	impl->temporalHeight = temporalHeight;
	presentFrame(texture, nil, aspectRatio, {});
}
void MetalContext::PresentHikaruFrame(id<MTLTexture> texture, id<MTLTexture> depth, float aspectRatio,
		const std::shared_ptr<const HikaruFrameShader>& shader)
{
	impl->temporalOutput = nil;
	impl->temporalWidth = impl->temporalHeight = 0;
	presentFrame(texture, depth, aspectRatio, shader);
}
void MetalContext::presentFrame(id<MTLTexture> texture, id<MTLTexture> depth, float aspectRatio,
		const std::shared_ptr<const HikaruFrameShader>& shader)
{
	if (texture)
	{
		impl->gameFramePending = true;
		impl->lastFrame = texture;
		impl->lastFrameDepth = depth;
		impl->hikaruFrameShader = shader;
		impl->shaderOutput = nil;
		impl->shaderTransformed = impl->shaderFullPresentation = false;
		impl->aspect = aspectRatio > 0 ? aspectRatio : (float)texture.width / texture.height;
	}
	gui_draw_osd();
	imguiDriver->renderDrawData(ImGui::GetDrawData(), false);
}
void MetalContext::SetShaderOutput(id<MTLTexture> texture, bool transformed, bool fullPresentation,
		const std::array<int, 4>& gameArea)
{
	impl->shaderOutput = texture;
	impl->shaderTransformed = texture && transformed;
	impl->shaderFullPresentation = texture && fullPresentation;
	impl->gameArea = gameArea;
}
// Metal skips encoded signals if a command buffer fails. Release the other
// queue from the completion callback so a failed frame cannot block teardown.
static void signalHandoff(id<MTLCommandBuffer> command, id<MTLSharedEvent> event, uint64_t value)
{
	[command encodeSignalEvent:event value:value];
	[command addCompletedHandler:^(id<MTLCommandBuffer> completed) {
		if (completed.status == MTLCommandBufferStatusError && event.signaledValue < value)
			event.signaledValue = value;
	}];
}

void MetalContext::PresentLastFrame()
{
	@autoreleasepool
	{
#ifdef TEST_AUTOMATION
		extern bool do_screenshot;
		if (do_screenshot && impl->lastFrame)
		{
			std::vector<u8> pixels;
			int width = 0, height = 0;
			if (readFrame(pixels, width, height, false))
			{
				dump_screenshot(pixels.data(), width, height);
				std::_Exit(0);
			}
		}
		const char *backgroundTest = std::getenv("HOLLYCAST_TEST_BACKGROUND");
		if (backgroundTest != nullptr && std::strcmp(backgroundTest, "1") == 0)
			return;
#endif
		if (SDL_GetWindowFlags((SDL_Window *)window) & SDL_WINDOW_MINIMIZED)
		{
			impl->nextPresentationTime = 0;
			impl->lastGameFrameTime = 0;
			return;
		}
		resize();
		if (settings.display.width <= 0 || settings.display.height <= 0)
		{
			impl->nextPresentationTime = 0;
			impl->lastGameFrameTime = 0;
			return;
		}
		const bool variableRefresh = !settings.input.fastForwardMode && config::VariableRefreshRate;
		const bool synchronized = variableRefresh
				|| (config::VSync && !settings.input.fastForwardMode && impl->swapInterval > 0);
		if (impl->layer.displaySyncEnabled != synchronized)
			impl->layer.displaySyncEnabled = synchronized;
		// Let VRR or the shared guest-frame pacer determine when each frame is ready to present.
		const bool syncGame = synchronized && !variableRefresh && !mainui_frame_pacing_active() && !gui_is_open();
		const bool paceGame = syncGame && impl->swapInterval > 1;
		const int copies = syncGame && impl->gameFramePending && config::DupeFrames && settings.display.refreshRate >= 119.5f
				? (int)((settings.display.refreshRate + 0.5f) / 60.f) * impl->swapInterval : 1;
		const NSUInteger drawableCount = paceGame ? Impl::drawableCount : 2;
		if (impl->layer.maximumDrawableCount != drawableCount)
			impl->layer.maximumDrawableCount = drawableCount;
		const bool gameFrame = impl->gameFramePending;
		const CFTimeInterval now = CACurrentMediaTime();
		const double framePeriod = impl->swapInterval / impl->videoRefreshRate;
		// A slow game may not have a new image when the UI polls for input.
		// Keep its last image on screen; an extra swap would delay the next
		// game frame. Still redraw the OSD if the game stops producing frames.
		if (paceGame && !gameFrame && impl->lastGameFrameTime > 0
				&& now - impl->lastGameFrameTime < 3 * framePeriod)
			return;
		if (!paceGame)
		{
			impl->nextPresentationTime = 0;
			impl->lastGameFrameTime = 0;
		}
		CFTimeInterval presentationTime = 0;
		if (paceGame && gameFrame)
		{
			presentationTime = impl->nextPresentationTime;
			if (presentationTime == 0 || now - presentationTime > 3 * framePeriod)
				presentationTime = now;
			presentationTime += framePeriod;
			// A hidden window can recycle drawables without displaying them.
			// Bound that path to two future guest periods without a display callback.
			const double lead = presentationTime - CACurrentMediaTime() - 2 * framePeriod;
			if (lead > 0)
				std::this_thread::sleep_for(std::chrono::duration<double>(lead));
		}
		id<CAMetalDrawable> drawable = nil;
		id<MTLCommandBuffer> cmd = nil;
		auto acquire = [&]() {
			if (dispatch_semaphore_wait(impl->slots, dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC)) != 0)
			{
				if (!impl->stallReported)
					WARN_LOG(RENDERER, "Metal is still waiting for a presentation slot");
				impl->stallReported = true;
				return false;
			}
			impl->stallReported = false;
			// Release the previous drawable before asking the small layer pool for another.
			drawable = nil;
			cmd = nil;
			@autoreleasepool
			{
				drawable = [impl->layer nextDrawable];
				cmd = [impl->presentQueue commandBuffer];
			}
			if (!drawable || !cmd)
			{
				dispatch_semaphore_signal(impl->slots);
				return false;
			}
			dispatch_semaphore_t slots = impl->slots;
			[cmd addCompletedHandler:^(id<MTLCommandBuffer> completed) {
				if (completed.status == MTLCommandBufferStatusError)
					ERROR_LOG(RENDERER, "Metal presentation failed: %s",
							completed.error.localizedDescription.UTF8String ?: "unknown GPU error");
				dispatch_semaphore_signal(slots);
			}];
			return true;
		};
		if (!acquire())
			return;
		id<MTLTexture> renderTarget = drawable.texture;
#if defined(VIDEO_ROUTING) && defined(TARGET_MAC)
		const bool routing = config::VideoRouting;
		if (!routing)
		{
			os_VideoRoutingTermMetal();
			impl->routingScaled = nil;
		}
#else
		const bool routing = false;
#endif
		// Duplicate the completed image, including overlays, without advancing
		// temporal filters or shader history more than once per game frame.
		if (routing || copies > 1)
		{
			NSUInteger w = drawable.texture.width, h = drawable.texture.height;
			if (!impl->routingFrame || impl->routingFrame.width != w || impl->routingFrame.height != h)
			{
				MTLTextureDescriptor *desc =
					[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
																	   width:w
																	  height:h
																   mipmapped:NO];
				desc.storageMode = MTLStorageModePrivate;
				desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
				impl->routingFrame = [device newTextureWithDescriptor:desc];
			}
			if (impl->routingFrame)
				renderTarget = impl->routingFrame;
		}
		else
			impl->routingFrame = nil;
		// Process the retained scene before signaling the presentation queue so
		// it also sees any shader changes made while the game was paused.
		const bool guiOpen = gui_is_open();
		bool showFrame = impl->lastFrame && (!guiOpen || renderer);
		const auto hikaruShader = impl->hikaruFrameShader.lock();
		bool hikaruCanvas = false;
		int hikaruWidth = 0, hikaruHeight = 0, hikaruTop = 0, hikaruX = 0, hikaruY = 0;
		if (showFrame && !guiOpen)
		{
			if (hikaruShader)
			{
				const int width = (int)drawable.texture.width, height = (int)drawable.texture.height;
				hikaruTop = std::clamp(getScaledTopInset(), 0, height - 1);
				hikaruWidth = std::min(width, (int)impl->lastFrame.width);
				hikaruHeight = std::min(height - hikaruTop, (int)impl->lastFrame.height);
				if (config::IntegerScale)
				{
					getWindowboxDimensions(hikaruWidth, hikaruHeight, impl->aspect, hikaruX, hikaruY, config::Rotate90);
					hikaruWidth = std::max(1, hikaruWidth - 2 * hikaruX);
					hikaruHeight = std::max(1, hikaruHeight - 2 * hikaruY);
				}
				id<MTLTexture> output = nil;
				bool transformed = false;
				hikaruCanvas = (*hikaruShader)(impl->lastFrame, impl->lastFrameDepth, hikaruWidth, hikaruHeight,
						output, transformed);
				if (hikaruCanvas)
					SetShaderOutput(output ? output : impl->lastFrame, output && transformed, true);
				else if (impl->shaderOutput)
					SetShaderOutput(nil, false, false);
			}
			else
				impl->lastFrameDepth = nil;
		}
		// During gameplay, Hikaru owns the retained frame even when shaders are off.
		if (showFrame && renderer && (guiOpen || !hikaruShader))
			showFrame = renderer->RenderLastFrame();
		id<MTLCommandBuffer> resume = nil;
		if (impl->handoff)
		{
			// PVR, Hikaru and post-processing all submit to the render queue.
			// Bracket presentation there to protect reused color and depth textures.
			id<MTLCommandBuffer> ready = [queue commandBuffer];
			resume = [queue commandBuffer];
			if (!ready || !resume)
			{
				dispatch_semaphore_signal(impl->slots);
				return;
			}
			[ready addCompletedHandler:^(id<MTLCommandBuffer> completed) {
				if (completed.status == MTLCommandBufferStatusError)
					ERROR_LOG(RENDERER, "Metal render handoff failed: %s",
							completed.error.localizedDescription.UTF8String ?: "unknown GPU error");
			}];
			signalHandoff(ready, impl->handoff, ++impl->serial);
			[cmd encodeWaitForEvent:impl->handoff value:impl->serial];
			[ready commit];
		}
		MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
		pass.colorAttachments[0].texture = renderTarget;
		pass.colorAttachments[0].loadAction = MTLLoadActionClear;
		pass.colorAttachments[0].storeAction = MTLStoreActionStore;
		pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
		if (!config::MetalFXUpscaling)
			impl->spatial = {};
		id<MTLRenderCommandEncoder> enc = nil;
		if (showFrame)
		{
			int width = (int)drawable.texture.width, height = (int)drawable.texture.height;
			int top = hikaruCanvas ? hikaruTop : std::clamp(getScaledTopInset(), 0, height - 1);
			int dx = 0, dy = 0;
			int areaWidth = width, areaHeight = height - top;
			if (impl->gameArea[2] > 0 && impl->gameArea[3] > 0) {
				areaWidth = std::min(width, impl->gameArea[2]);
				top = std::clamp(impl->gameArea[1], 0, height - 1);
				areaHeight = std::min(height - top, impl->gameArea[3]);
			}
			if (!hikaruCanvas)
				getWindowboxDimensions(areaWidth, areaHeight, impl->aspect, dx, dy, config::Rotate90);
			const int contentWidth = std::max(1, areaWidth - 2 * dx), contentHeight = std::max(1, areaHeight - 2 * dy);
			int vw = contentWidth, vh = contentHeight;
			if (hikaruCanvas) { dx = hikaruX; dy = hikaruY; vw = hikaruWidth; vh = hikaruHeight; }
			else if (impl->shaderFullPresentation) { dx = dy = 0; vw = areaWidth; vh = areaHeight; }
			const bool rotate = config::Rotate90 && !impl->shaderTransformed;
			id<MTLTexture> source = impl->shaderOutput ?: impl->lastFrame;
			if (config::MetalFXUpscaling) {
				// The temporal output is sized for the render-time viewport. Resize,
				// rotation, scaling or inset changes since then make it stale.
				if (config::MetalFXTemporal && impl->temporalOutput && !impl->shaderOutput
						&& impl->temporalWidth == (rotate ? vh : vw) && impl->temporalHeight == (rotate ? vw : vh))
					source = impl->temporalOutput;
				else
					source = impl->spatial.encode(cmd, source, rotate ? vh : vw, rotate ? vw : vh);
			}
			enc = [cmd renderCommandEncoderWithDescriptor:pass];
			performance_overlay::recordOutputViewport(vw, vh);
			[enc setViewport:MTLViewport{(double)dx, (double)(top + dy), (double)vw, (double)vh, 0, 1}];
			// Hikaru's canvas already positions the guest image, but still needs any pending rotation.
			float scale[4] = {0.f, 0.f, rotate ? 1.f : 0.f, 0.f};
			if (!hikaruCanvas)
			{
				float shiftX, shiftY;
				getVideoShift(shiftX, shiftY);
				float x = 2.f * shiftX / impl->lastFrame.width;
				float y = 2.f * shiftY / impl->lastFrame.height;
				scale[0] = config::Rotate90 ? y : x;
				scale[1] = config::Rotate90 ? x : -y;
				if (impl->shaderFullPresentation) {
					scale[0] *= (float)contentWidth / areaWidth;
					scale[1] *= (float)contentHeight / areaHeight;
				}
			}
			[enc setScissorRect:MTLScissorRect{(NSUInteger)dx, (NSUInteger)(top + dy), (NSUInteger)vw, (NSUInteger)vh}];
			[enc setRenderPipelineState:impl->pipeline];
			[enc setVertexBytes:scale length:sizeof(scale) atIndex:0];
			[enc setFragmentTexture:source atIndex:0];
			[enc setFragmentSamplerState:config::LinearInterpolation ? impl->sampler : impl->pointSampler atIndex:0];
			[enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
			[enc setViewport:MTLViewport{0, 0, (double)width, (double)height, 0, 1}];
			[enc setScissorRect:MTLScissorRect{0, 0, (NSUInteger)width, (NSUInteger)height}];
		}
		else
			enc = [cmd renderCommandEncoderWithDescriptor:pass];
		if (!gui_is_open() && impl->lastFrame)
			impl->overlay->draw(enc, (int)drawable.texture.width, (int)drawable.texture.height,
								settings.display.uiScale, config::FloatVMUs, true);
		metalDrawImGui(enc, (int)drawable.texture.width, (int)drawable.texture.height);
		[enc endEncoding];
		auto copyTo = [&](id<MTLTexture> target)
		{
			MTLRenderPassDescriptor *copyPass = [MTLRenderPassDescriptor renderPassDescriptor];
			copyPass.colorAttachments[0].texture = target;
			copyPass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
			copyPass.colorAttachments[0].storeAction = MTLStoreActionStore;
			id<MTLRenderCommandEncoder> copy = [cmd renderCommandEncoderWithDescriptor:copyPass];
			float scale[4] = {0, 0, 0, 0};
			[copy setRenderPipelineState:impl->pipeline];
			[copy setVertexBytes:scale length:sizeof(scale) atIndex:0];
			[copy setFragmentTexture:renderTarget atIndex:0];
			[copy setFragmentSamplerState:impl->sampler atIndex:0];
			[copy drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
			[copy endEncoding];
		};
#if defined(VIDEO_ROUTING) && defined(TARGET_MAC)
		if (routing && renderTarget != drawable.texture)
		{
			id<MTLTexture> routed = renderTarget;
			if (config::VideoRoutingScale)
			{
				int height = std::clamp((int)config::VideoRoutingVRes, 1, 8192);
				int width = std::clamp((int)((double)height * renderTarget.width / renderTarget.height), 1, 8192);
				if (!impl->routingScaled || impl->routingScaled.width != width || impl->routingScaled.height != height)
				{
					MTLTextureDescriptor *desc =
						[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
																		   width:width
																		  height:height
																	   mipmapped:NO];
					desc.storageMode = MTLStorageModePrivate;
					desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
					impl->routingScaled = [device newTextureWithDescriptor:desc];
				}
				if (impl->routingScaled)
				{
					copyTo(impl->routingScaled);
					routed = impl->routingScaled;
				}
			}
			os_VideoRoutingPublishMetalTexture(device, routed, cmd);
		}
#endif
		mainui_wait_for_frame();
		if (paceGame && gameFrame)
		{
			const CFTimeInterval scheduleTime = CACurrentMediaTime();
			if (scheduleTime - presentationTime > 3 * framePeriod)
				presentationTime = scheduleTime + framePeriod;
			impl->nextPresentationTime = presentationTime;
		}
		else
			impl->nextPresentationTime = 0;
		for (int i = 0; i < copies; ++i)
		@autoreleasepool
		{
			if (i > 0 && !acquire())
				break;
			if (renderTarget != drawable.texture)
				copyTo(drawable.texture);
			if (presentationTime > 0)
				[cmd presentDrawable:drawable atTime:presentationTime + i * framePeriod / copies];
			else
				[cmd presentDrawable:drawable];
			if (@available(macOS 10.15.4, *))
			{
				if (performance_overlay::isPresentationTimingRequested())
				{
					const std::uint32_t epoch = performance_overlay::getPresentationTimingEpoch();
					[drawable addPresentedHandler:^(id<MTLDrawable> presented) {
						const double seconds = presented.presentedTime;
						if (std::isfinite(seconds) && seconds > 0
								&& seconds < static_cast<double>(std::numeric_limits<std::uint64_t>::max()) / 1000000.0)
							performance_overlay::recordPresentedFrameAt(static_cast<std::uint64_t>(seconds * 1000000.0), epoch);
					}];
				}
			}
			else
				performance_overlay::recordPresentedFrame();
			if (i == 0 && resume)
			{
				// Further copies only use the presentation queue's private image.
				signalHandoff(cmd, impl->handoff, ++impl->serial);
				[resume encodeWaitForEvent:impl->handoff value:impl->serial];
			}
			[cmd commit];
			if (i == 0)
			{
				[resume commit];
				if (renderTarget == drawable.texture)
					break;
			}
		}
		impl->gameFramePending = false;
		if (paceGame && gameFrame)
			impl->lastGameFrameTime = CACurrentMediaTime();
	}
}
bool MetalContext::GetLastFrame(std::vector<u8> &data, int &width, int &height)
{
	return readFrame(data, width, height, true);
}
bool MetalContext::readFrame(std::vector<u8> &data, int &width, int &height, bool normalize)
{
	id<MTLTexture> texture = normalize && impl->shaderOutput ? impl->shaderOutput : impl->lastFrame;
	if (!texture)
		return false;
	const bool rotate = config::Rotate90 && !(normalize && impl->shaderTransformed);
	const float aspect = normalize && impl->shaderFullPresentation ? (float)texture.width / texture.height : impl->aspect;
	int sw = (int)texture.width, sh = (int)texture.height;
	if (sw <= 0 || sh <= 0)
		return false;
	if (!normalize)
	{
		width = sw;
		height = sh;
	}
	else if (width > 0 && height > 0)
	{
		if ((float)width / height > aspect)
			width = std::max(1, (int)(height * aspect));
		else
			height = std::max(1, (int)(width / aspect));
	}
	else if (width > 0)
		height = std::max(1, (int)(width / aspect));
	else if (height > 0)
		width = std::max(1, (int)(height * aspect));
	else
	{
		width = sw;
		height = sh;
		if (rotate)
			std::swap(width, height);
		int w = std::max(1, (int)(aspect * height));
		if (width > w)
			height = std::max(1, (int)(width / aspect));
		else
			width = w;
	}
	NSUInteger row = ((NSUInteger)sw * 4 + 255) & ~255u;
	id<MTLBuffer> buffer = [device newBufferWithLength:row * sh options:MTLResourceStorageModeShared];
	if (!buffer)
		return false;
	id<MTLCommandBuffer> cmd = [queue commandBuffer];
	id<MTLBlitCommandEncoder> blit = [cmd blitCommandEncoder];
	[blit copyFromTexture:texture
					 sourceSlice:0
					 sourceLevel:0
					sourceOrigin:MTLOriginMake(0, 0, 0)
					  sourceSize:MTLSizeMake(sw, sh, 1)
						toBuffer:buffer
			   destinationOffset:0
		  destinationBytesPerRow:row
		destinationBytesPerImage:row * sh];
	[blit endEncoding];
	[cmd commit];
	[cmd waitUntilCompleted];
	if (cmd.status != MTLCommandBufferStatusCompleted)
		return false;
	const u8 *src = (const u8 *)buffer.contents;
	data.resize((size_t)width * height * 3);
	const bool bgra = texture.pixelFormat == MTLPixelFormatBGRA8Unorm;
	if (!normalize)
	{
		for (int y = 0; y < height; ++y)
			for (int x = 0; x < width; ++x)
			{
				const u8 *pixel = src + y * row + x * 4;
				u8 *dst = data.data() + ((size_t)y * width + x) * 3;
				dst[0] = pixel[bgra ? 2 : 0];
				dst[1] = pixel[1];
				dst[2] = pixel[bgra ? 0 : 2];
			}
		return true;
	}
	for (int y = 0; y < height; y++)
		for (int x = 0; x < width; x++)
		{
			float sx = ((x + .5f) * sw / width) - .5f;
			float sy = ((y + .5f) * sh / height) - .5f;
			if (rotate)
			{
				sx = sw - (y + .5f) * sw / height - .5f;
				sy = (x + .5f) * sh / width - .5f;
			}
			sx = std::clamp(sx, 0.f, (float)(sw - 1));
			sy = std::clamp(sy, 0.f, (float)(sh - 1));
			int x0 = (int)sx, y0 = (int)sy;
			int x1 = std::min(x0 + 1, sw - 1), y1 = std::min(y0 + 1, sh - 1);
			float fx = sx - x0, fy = sy - y0;
			u8 *dst = data.data() + ((size_t)y * width + x) * 3;
			for (int channel = 0; channel < 3; ++channel)
			{
				int sourceChannel = bgra ? 2 - channel : channel;
				float top = src[y0 * row + x0 * 4 + sourceChannel] * (1 - fx)
					+ src[y0 * row + x1 * 4 + sourceChannel] * fx;
				float bottom = src[y1 * row + x0 * 4 + sourceChannel] * (1 - fx)
					+ src[y1 * row + x1 * 4 + sourceChannel] * fx;
				dst[channel] = (u8)std::lround(top * (1 - fy) + bottom * fy);
			}
		}
	return true;
}
