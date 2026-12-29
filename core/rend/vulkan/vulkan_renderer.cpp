/*
    Created on: Oct 2, 2019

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
#include "vulkan_renderer.h"
#include "drawer.h"
#include "hw/pvr/ta.h"
#include "rend/transform_matrix.h"
#ifndef LIBRETRO
#include "cfg/final_scaling.h"
#ifdef __ANDROID__
#include "android_power.h"
#endif
#include "ui/performance_overlay.h"
#include "ui/graphics_compare.h"
#include "ui/settings_new.h"
#include "rend/postprocess/shader_chain.h"
#include "cfg/frame_generation.h"
#endif

#if defined(__ANDROID__) && defined(HOLLYCAST_HAVE_REMOTE_PLAY) && defined(HOLLYCAST_HAVE_WEBRTC) && !defined(LIBRETRO)
#include "ui/remoteplay/h264_encoder.h"

bool BaseVulkanRenderer::SubmitRemotePlaySurface(int width, const RemotePlaySurfaceSubmit& submit)
{
	auto *ctx = GetContext();
	auto extent = ctx->RemotePlayExtent(width);
	extent.width &= ~1u;
	extent.height &= ~1u;
	if (clearLastFrame || !extent.width || !extent.height)
		return false;
	return submit(extent.width, extent.height, [&](remoteplay::H264Encoder& encoder) {
		return ctx->DrawRemotePlaySurface(encoder.inputWindow(), extent);
	});
}
#endif

bool BaseVulkanRenderer::BaseInit(vk::RenderPass renderPass, int subpass)
{
	custom_texture.setCapabilities(Texture::getCustomTextureCapabilities());
	texCommandPool.Init();
	fbCommandPool.Init();
	quadPipeline = std::make_unique<QuadPipeline>(false, false);
	quadPipeline->Init(&shaderManager, renderPass, subpass);
	framebufferDrawer = std::make_unique<QuadDrawer>();
	framebufferDrawer->Init(quadPipeline.get());

	return true;
}

void BaseVulkanRenderer::Term()
{
	GetContext()->WaitIdle();
	GetContext()->ResetGpuTiming();
#if defined(HOLLYCAST_HAVE_REMOTE_PLAY) && !defined(LIBRETRO)
	GetContext()->ResetRemotePlayCapture();
#endif
	GetContext()->PresentFrame(nullptr, nullptr, vk::Extent2D(), 0);
#if defined(VIDEO_ROUTING) && defined(TARGET_MAC)
	os_VideoRoutingTermVk();
#endif
	framebufferDrawer.reset();
	quadPipeline.reset();
	textureCache.Clear();
	clearGpuPreloadedTextures();
	fogTexture = nullptr;
	paletteTexture = nullptr;
	texCommandPool.Term();
	fbCommandPool.Term();
	framebufferTextures.clear();
	framebufferTexIndex = 0;
	shaderManager.term();
}

void BaseVulkanRenderer::processCustomTexturePreloads()
{
	custom_texture.processGpuPreloads([this](u32 hash,
			const PreparedCustomTexture& texture) {
		GpuPreloadedTexture::Ptr gpuTexture;
		try
		{
			texCommandPool.BeginFrame();
			vk::CommandBuffer commandBuffer = texCommandPool.Allocate();
			commandBuffer.begin(vk::CommandBufferBeginInfo(vk::CommandBufferUsageFlagBits::eOneTimeSubmit));
			gpuTexture = Texture::createGpuPreloadedTexture(texture, commandBuffer);
			commandBuffer.end();
			texCommandPool.EndFrameAndWait();
		}
		catch (const vk::SystemError& exception)
		{
			texCommandPool.abortFrame();
			throw FlycastException(exception.what());
		}
		catch (...)
		{
			texCommandPool.abortFrame();
			throw;
		}
		if (!gpuTexture)
			return false;
		Texture::releaseGpuPreloadStaging(gpuTexture);
		addGpuPreloadedTexture(hash, std::move(gpuTexture));
		return true;
	});
}

BaseTextureCacheData *BaseVulkanRenderer::GetTexture(TSP tsp, TCW tcw, int area)
{
	Texture* tf = textureCache.getTextureCacheData(tsp, tcw, area);

	//update if needed
	if (tf->NeedsUpdate())
	{
		// This kills performance when a frame is skipped and lots of texture updated each frame
		//if (textureCache.IsInFlight(tf, true))
		//	textureCache.DestroyLater(tf);
		tf->SetCommandBuffer(texCommandBuffer, &texCommandPool);
		if (!tf->Update())
		{
			tf->SetCommandBuffer(nullptr);
			return nullptr;
		}
	}
	else if (tf->IsCustomTextureAvailable())
	{
		tf->SetCommandBuffer(texCommandBuffer, &texCommandPool);
		tf->CheckCustomTexture();
	}
	tf->SetCommandBuffer(nullptr, nullptr);
	textureCache.SetInFlight(tf);

	return tf;
}

void BaseVulkanRenderer::Process(TA_context* ctx)
{
	rendContext = &ctx->rend;
	if (!ctx->rend.isRTT) {
		framebufferRendered = false;
		if (!config::EmulateFramebuffer)
			clearLastFrame = false;
	}
	if (resetTextureCache) {
		textureCache.Clear();
		resetTextureCache = false;
	}

	// Let the driver reuse pool allocations for texture uploads on subsequent frames.
	texCommandPool.BeginFrame({});
	textureCache.SetCurrentIndex(texCommandPool.GetIndex());
	textureCache.Cleanup();

	texCommandBuffer = texCommandPool.Allocate();
	texCommandBuffer.begin(vk::CommandBufferBeginInfo(vk::CommandBufferUsageFlagBits::eOneTimeSubmit));

	if (!ctx->rend.isRTT && ctx->rend.swapInterval > 0)
		GetContext()->setSwapInterval(ctx->rend.swapInterval);

	ta_parse(ctx, true);

	// TODO can't update fog or palette twice in multi render
	CheckFogTexture();
	CheckPaletteTexture();
	texCommandBuffer.end();
}

void BaseVulkanRenderer::ReInitOSD()
{
	texCommandPool.Init();
	fbCommandPool.Init();
}

void BaseVulkanRenderer::RenderFramebuffer(const FramebufferInfo& info)
{
	try {
		rendContext = nullptr;
		framebufferTexIndex = (framebufferTexIndex + 1) % GetContext()->GetSwapChainSize();

		if (framebufferTextures.size() != GetContext()->GetSwapChainSize())
			framebufferTextures.resize(GetContext()->GetSwapChainSize());
		std::unique_ptr<Texture>& curTexture = framebufferTextures[framebufferTexIndex];
		if (!curTexture)
		{
			curTexture = std::make_unique<Texture>();
			curTexture->tex_type = TextureType::_8888;
		}

		fbCommandPool.BeginFrame();
		vk::CommandBuffer commandBuffer = fbCommandPool.Allocate();

		commandBuffer.begin(vk::CommandBufferBeginInfo(vk::CommandBufferUsageFlagBits::eOneTimeSubmit));
		GetContext()->BeginGpuTiming(commandBuffer);
		curTexture->SetCommandBuffer(commandBuffer);
		{
			static const float scopeColor[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
			CommandBufferDebugScope _(commandBuffer, "RenderFramebuffer", scopeColor);

			if (info.fb_r_ctrl.fb_enable == 0 || info.vo_control.blank_video == 1)
			{
				// Video output disabled
				u8 rgba[]{ (u8)info.vo_border_col._red, (u8)info.vo_border_col._green, (u8)info.vo_border_col._blue, 255 };
				curTexture->UploadToGPU(1, 1, rgba, false);
			}
			else
			{
				PixelBuffer<u32> pb;
				int width;
				int height;
				ReadFramebuffer(info, pb, width, height);

				curTexture->UploadToGPU(width, height, (u8*)pb.data(), false);
			}
		}
		curTexture->SetCommandBuffer(nullptr);
		GetContext()->EndGpuTiming(commandBuffer);
		commandBuffer.end();
		fbCommandPool.EndFrame();
		framebufferRendered = true;
		clearLastFrame = false;
#ifndef LIBRETRO
		const vk::Extent2D size = curTexture->getSize();
		performance_overlay::recordRenderedResolution(size.width, size.height, size.width, size.height);
#endif
	} catch (const vk::OutOfDeviceMemoryError& e) {
		ERROR_LOG(RENDERER, "Vulkan out of device memory: %s", e.what());
		throw RendererException("Out of device memory");
	} catch (const vk::SystemError& e) {
		// Recovery discards failed command buffers and their queries together.
		// Do not synthesize an end timestamp while unwinding a failed upload.
		ERROR_LOG(RENDERER, "Vulkan system error %s", e.what());
		throw RendererException("Vulkan system error");
	}
}

void BaseVulkanRenderer::RenderVideoRouting()
{
#if defined(VIDEO_ROUTING) && defined(TARGET_MAC)
	if (config::VideoRouting)
	{
		auto device = GetContext()->GetDevice();
		auto srcImage = device.getSwapchainImagesKHR(GetContext()->GetSwapChain())[GetContext()->GetCurrentImageIndex()];
		auto graphicsQueue = device.getQueue(GetContext()->GetGraphicsQueueFamilyIndex(), 0);

		int targetWidth = (config::VideoRoutingScale ? config::VideoRoutingVRes * settings.display.width / settings.display.height : settings.display.width);
		int targetHeight = (config::VideoRoutingScale ? config::VideoRoutingVRes : settings.display.height);

		extern void os_VideoRoutingPublishFrameTexture(const vk::Device& device, const vk::Image& image, const vk::Queue& queue, float x, float y, float w, float h);
		os_VideoRoutingPublishFrameTexture(device, srcImage, graphicsQueue, 0, 0, targetWidth, targetHeight);
	}
	else
	{
		os_VideoRoutingTermVk();
	}
#endif
}

void BaseVulkanRenderer::CheckFogTexture()
{
	if (!fogTexture)
	{
		fogTexture = std::make_unique<Texture>();
		fogTexture->tex_type = TextureType::_8;
		updateFogTable = true;
	}
	if (!updateFogTable || !config::Fog)
		return;
	updateFogTable = false;
	u8 texData[256];
	MakeFogTexture(texData);

	fogTexture->SetCommandBuffer(texCommandBuffer);
	fogTexture->UploadToGPU(128, 2, texData, false);
	fogTexture->SetCommandBuffer(nullptr);
}

void BaseVulkanRenderer::CheckPaletteTexture()
{
	if (!paletteTexture) {
		paletteTexture = std::make_unique<Texture>();
		paletteTexture->tex_type = TextureType::_8888;
	}
	else if (!updatePalette) {
		return;
	}
	updatePalette = false;

	paletteTexture->SetCommandBuffer(texCommandBuffer);
	paletteTexture->UploadToGPU(1024, 1, (u8 *)palette32_ram, false);
	paletteTexture->SetCommandBuffer(nullptr);
}

bool BaseVulkanRenderer::presentFramebuffer()
{
	if (framebufferTexIndex >= (int)framebufferTextures.size())
		return false;
	Texture *fbTexture = framebufferTextures[framebufferTexIndex].get();
	if (fbTexture == nullptr)
		return false;
	GetContext()->PresentFrame(fbTexture->GetImage(), fbTexture->GetImageView(), fbTexture->getSize(),
			getDCFramebufferAspectRatio()
#ifndef LIBRETRO
			, {}, {}, false, vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil,
			VulkanContext::StereoSource::Framebuffer
#endif
	);
	framebufferRendered = false;
	return true;
}

class VulkanRenderer final : public BaseVulkanRenderer
{
public:
	bool Init() override
	{
		NOTICE_LOG(RENDERER, "VulkanRenderer::Init");
		try {
			textureDrawer.Init(&samplerManager, &shaderManager, &textureCache);
			textureDrawer.SetCommandPool(&texCommandPool);

			screenDrawer->Init(&samplerManager, &shaderManager, viewport);
			screenDrawer->SetCommandPool(&texCommandPool);
			BaseInit(screenDrawer->GetRenderPass());
			emulateFramebuffer = config::EmulateFramebuffer;

			return true;
		} catch (const vk::SystemError& e) {
			ERROR_LOG(RENDERER, "Vulkan system error %s", e.what());
			return false;
		}
	}

	void Term() override
	{
		try {
			DEBUG_LOG(RENDERER, "VulkanRenderer::Term");
			GetContext()->WaitIdle();
			texCommandPool.Term(); // make sure all in-flight buffers are returned
			previousScreenDrawer.reset();
			screenDrawer->Term();
			stereo = false;
#ifdef HOLLYCAST_HAVE_STEREO_SBS
			stereoAllocationFailed = false;
			GetContext()->SetStereoAllocationFailed(false);
#endif
			textureDrawer.Term();
			samplerManager.term();
			BaseVulkanRenderer::Term();
		} catch (const vk::SystemError& e) {
			ERROR_LOG(RENDERER, "Vulkan system error %s", e.what());
		}
	}

	void Process(TA_context* ctx) override
	{
		try {
			if (emulateFramebuffer != config::EmulateFramebuffer)
			{
				screenDrawer->EndRenderPass();
				GetContext()->WaitIdle();
				if (stereo || previousScreenDrawer)
					GetContext()->PresentFrame(nullptr, nullptr, {}, 0);
				previousScreenDrawer.reset();
				stereo = false;
				screenDrawer->Term();
				screenDrawer->Init(&samplerManager, &shaderManager, viewport);
				BaseInit(screenDrawer->GetRenderPass());
				emulateFramebuffer = config::EmulateFramebuffer;
			}
			else if (ctx->rend.isRTT || resetTextureCache) {
				screenDrawer->EndRenderPass();
			}
			if (!ctx->rend.isRTT)
			{
				unscaledExtent = vk::Extent2D(ctx->rend.framebufferWidth, ctx->rend.framebufferHeight);
				auto extent = unscaledExtent;
#ifndef LIBRETRO
				bool adaptiveEnabled = config::AdaptiveResolution && !config::EmulateFramebuffer
						&& !config::StereoSbs && !config::Rotate90 && !config::SelectiveSupersampling
						&& !config::IntegerScale && !graphics_compare::active()
						&& !graphics_compare::ownsConfig() && !graphics_compare::needsImage()
						&& !postprocess::hasConfiguredShaderSelection() && !SettingsNew::shaderLiveTuneActive();
#ifdef HOLLYCAST_HAVE_FG
				// Compare the same internal resolution on both sides of the live test.
				adaptiveEnabled = adaptiveEnabled && !config::FrameGeneration && framegen::preview() < 0;
#endif
				const float targetMs = adaptiveEnabled
						? adaptive_resolution::sceneBudgetMs(ctx->rend.palVideoMode, ctx->rend.swapInterval,
								config::fastSelected(), config::MixedResolution && !config::RenderToTextureBuffer)
						: 0.f;
				adaptiveEnabled = GetContext()->ConfigureAdaptiveResolution(adaptiveEnabled, targetMs,
						config::AdaptiveMinPercent.get());
				if (adaptiveEnabled)
				{
#ifdef __ANDROID__
					GetContext()->SetAdaptivePressure(adaptive_resolution::androidAdaptivePressure());
#endif
					const int percent = GetContext()->AdaptiveResolutionPercent();
					extent.width = std::max(1u, static_cast<u32>((static_cast<u64>(extent.width) * percent + 50) / 100));
					extent.height = std::max(1u, static_cast<u32>((static_cast<u64>(extent.height) * percent + 50) / 100));
				}
				if (performance_overlay::isResolutionRequested()
						&& (ctx->rend.framebufferWidth != extent.width || ctx->rend.framebufferHeight != extent.height))
				{
					int rawWidth, rawHeight;
					getPvrFramebufferSize(ctx->rend, rawWidth, rawHeight);
					performance_overlay::recordRenderedResolution(rawWidth, rawHeight, extent.width, extent.height);
				}
				ctx->rend.framebufferWidth = extent.width;
				ctx->rend.framebufferHeight = extent.height;
#endif
				updateScreenDrawer(extent);
#ifndef LIBRETRO
				const bool reduced = adaptiveEnabled && viewport != unscaledExtent;
				if (reduced && (!adaptiveResolutionReduced || viewport != lastAdaptiveExtent))
					NOTICE_LOG(RENDERER, "Adaptive Vulkan resolution: %ux%u at %d%% of %ux%u",
							viewport.width, viewport.height, GetContext()->AdaptiveResolutionPercent(),
							unscaledExtent.width, unscaledExtent.height);
				else if (!reduced && adaptiveResolutionReduced)
					NOTICE_LOG(RENDERER, "Adaptive Vulkan resolution restored: %ux%u", viewport.width, viewport.height);
				adaptiveResolutionReduced = reduced;
				lastAdaptiveExtent = viewport;
#endif
			}
			BaseVulkanRenderer::Process(ctx);
		} catch (const vk::OutOfDeviceMemoryError& e) {
			ERROR_LOG(RENDERER, "Vulkan out of device memory: %s", e.what());
			throw RendererException("Out of device memory");
		} catch (const vk::SystemError& e) {
			ERROR_LOG(RENDERER, "Vulkan system error %s", e.what());
			throw RendererException("Vulkan system error");
		}
	}

	bool Render() override
	{
		try {
			Drawer *drawer = rendContext->isRTT ? static_cast<Drawer *>(&textureDrawer) : screenDrawer.get();
			drawer->setRendContext(rendContext);
			drawer->Draw(fogTexture.get(), paletteTexture.get(), stereo && !rendContext->isRTT);
			if (config::EmulateFramebuffer || rendContext->isRTT)
				// delay ending the render pass in case of multi render
				drawer->EndRenderPass();

			return !rendContext->isRTT;
		} catch (const vk::OutOfDeviceMemoryError& e) {
			ERROR_LOG(RENDERER, "Vulkan out of device memory: %s", e.what());
			throw RendererException("Out of device memory");
		} catch (const vk::SystemError& e) {
			// Sometimes happens when resizing the window
			ERROR_LOG(RENDERER, "Vulkan system error %s", e.what());
			throw RendererException("Vulkan system error");
		}
	}

	bool Present() override
	{
		if (clearLastFrame)
			return false;
		try {
			if (config::EmulateFramebuffer || framebufferRendered)
				return presentFramebuffer();
			if (!screenDrawer->PresentFrame(unscaledExtent))
				return false;
			if (previousScreenDrawer)
				texCommandPool.addToFlight(new Deleter(std::move(previousScreenDrawer)));
			return true;
		} catch (const vk::SystemError& e) {
			ERROR_LOG(RENDERER, "Vulkan system error %s", e.what());
			throw RendererException("Vulkan system error");
		}
	}

protected:
	void clearTextureCache() override {
		screenDrawer->EndRenderPass();
		BaseVulkanRenderer::clearTextureCache();
	}

private:
#ifdef HOLLYCAST_HAVE_STEREO_SBS
	bool tryReplaceScreenDrawer(const vk::Extent2D& extent, bool enableStereo)
	{
		try {
			// Allocate all extent-dependent resources before changing the active drawer.
			auto next = std::make_unique<ScreenDrawer>();
			next->SetCommandPool(&texCommandPool);
			next->Init(&samplerManager, &shaderManager, extent, enableStereo);
			next->PrepareAttachments();
			next->RetainColorFrom(*screenDrawer);
			if (previousScreenDrawer)
				GetContext()->PresentFrame(nullptr, nullptr, {}, 0);
			previousScreenDrawer = std::move(screenDrawer);
			screenDrawer = std::move(next);
			stereo = enableStereo;
			viewport = extent;
			return true;
		} catch (const vk::SystemError& e) {
			const auto result = static_cast<vk::Result>(e.code().value());
			if (result != vk::Result::eErrorOutOfDeviceMemory && result != vk::Result::eErrorOutOfHostMemory)
				throw;
			if (enableStereo)
				WARN_LOG(RENDERER, "Vulkan stereo framebuffer allocation failed, using mono: %s", e.what());
			return false;
		}
	}
#endif

	void updateScreenDrawer(const vk::Extent2D& extent)
	{
		bool enableStereo = false;
#ifdef HOLLYCAST_HAVE_STEREO_SBS
		GetContext()->SetStereoSceneWidth(extent.width);
		const bool canRenderStereo = GetContext()->CanRenderStereoSbs();
		const auto displayExtent = GetContext()->GetViewPort();
		if (!canRenderStereo || extent != viewport || displayExtent != stereoDisplayExtent)
		{
			stereoAllocationFailed = false;
			GetContext()->SetStereoAllocationFailed(false);
		}
		stereoDisplayExtent = displayExtent;
		enableStereo = canRenderStereo && !stereoAllocationFailed;
#endif
		if (extent == viewport && stereo == enableStereo)
			return;
		screenDrawer->EndRenderPass();
		GetContext()->WaitIdle();
#ifdef HOLLYCAST_HAVE_STEREO_SBS
		if (enableStereo)
		{
			if (tryReplaceScreenDrawer(extent, true))
				return;
			stereoAllocationFailed = true;
			GetContext()->SetStereoAllocationFailed(true);
			if (!stereo && extent == viewport)
				return;
		}
		if (stereo)
		{
			if (tryReplaceScreenDrawer(extent, false))
				return;
			// If both modes cannot coexist, release the packed targets before allocating mono.
			GetContext()->PresentFrame(nullptr, nullptr, {}, 0);
			previousScreenDrawer.reset();
			screenDrawer->Term();
		}
#endif
		viewport = extent;
		stereo = false;
		screenDrawer->Init(&samplerManager, &shaderManager, viewport);
	}

	SamplerManager samplerManager;
	std::unique_ptr<ScreenDrawer> screenDrawer = std::make_unique<ScreenDrawer>();
	std::unique_ptr<ScreenDrawer> previousScreenDrawer;
	TextureDrawer textureDrawer;
	vk::Extent2D unscaledExtent;
	bool stereo = false;
	bool emulateFramebuffer = false;
#ifndef LIBRETRO
	bool adaptiveResolutionReduced = false;
	vk::Extent2D lastAdaptiveExtent;
#endif
#ifdef HOLLYCAST_HAVE_STEREO_SBS
	bool stereoAllocationFailed = false;
	vk::Extent2D stereoDisplayExtent;
#endif
};

Renderer* rend_Vulkan()
{
	return new VulkanRenderer();
}

void ReInitOSD()
{
	if (renderer != nullptr) {
		BaseVulkanRenderer *vkrenderer = dynamic_cast<BaseVulkanRenderer*>(renderer);
		if (vkrenderer != nullptr)
			vkrenderer->ReInitOSD();
	}
}
