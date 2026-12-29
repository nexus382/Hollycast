/*
    Created on: Nov 29, 2019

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
#pragma once

#ifdef USE_VULKAN
#include "vulkan.h"
#include "cfg/frame_generation.h"

#include <array>
#include <stdexcept>

class InvalidVulkanContext : public std::runtime_error {
public:
	InvalidVulkanContext() : std::runtime_error("Invalid Vulkan context") {}
};

// RAII utility-object for adding debug-scopes to command buffers
#ifdef VK_DEBUG
class CommandBufferDebugScope {
private:
	const vk::CommandBuffer commandBuffer;

public:
	CommandBufferDebugScope(
		vk::CommandBuffer targetCommandBuffer,
		std::string_view scopeName, const float scopeColor[4]
	) : commandBuffer(targetCommandBuffer)
	{
		vk::DebugUtilsLabelEXT label{};
		label.pLabelName = scopeName.data();
		std::copy_n(scopeColor, 4, label.color.data());
		commandBuffer.beginDebugUtilsLabelEXT(label);
	}

	void operator()(std::string_view scopeName, const float scopeColor[4]) const
	{
		vk::DebugUtilsLabelEXT label{};
		label.pLabelName = scopeName.data();
		std::copy_n(scopeColor, 4, label.color.data());
		commandBuffer.insertDebugUtilsLabelEXT(label);
	}

	~CommandBufferDebugScope()
	{
		commandBuffer.endDebugUtilsLabelEXT();
	}
};
#else
class CommandBufferDebugScope {
public:
	CommandBufferDebugScope(
		vk::CommandBuffer targetCommandBuffer,
		std::string_view scopeName, const float scopeColor[4]
	)
	{
	}

	void operator()(std::string_view scopeName, const float scopeColor[4]) const
	{
	}

	~CommandBufferDebugScope()
	{
	}
};
#endif

#ifdef LIBRETRO
#include "vk_context_lr.h"
#else

#include "vmallocator.h"
#include "quad.h"
#include "adaptive_resolution.h"
#include "fsr_status.h"
#include "rend/texconv.h"
#include "overlay.h"
#include "wsi/context.h"
#include <optional>
#include <vector>

struct ImDrawData;
class VulkanShaderChain;

class VulkanContext : public GraphicsContext, public FlightManager
{
public:
	static void Create(void *window, void *display);
	~VulkanContext() override;

	VkInstance GetInstance() const { return static_cast<VkInstance>(instance.get()); }
	u32 GetGraphicsQueueFamilyIndex() const { return graphicsQueueIndex; }
	bool SupportsGraphicsCompute() const { return graphicsComputeSupported; }
#ifdef HOLLYCAST_HAVE_FG
	void SetFrameGenerationTime(float milliseconds);
	std::array<u32, 20>& GetFrameGenHud() { return frameGenHud; }
	std::array<u32, 4>& GetFrameGenGeometry() { return frameGenGeometry; }
	bool WantsFrameGenGeometry() const;
#endif
	void resize() override { resized = true; }
	bool IsValid() { return width != 0 && height != 0; }
	void NewFrame(bool completingPair = false);
	void BeginRenderPass();
	void EndFrame(vk::CommandBuffer cmdBuffer = vk::CommandBuffer());
	void BeginGpuTiming(vk::CommandBuffer commandBuffer);
	void EndGpuTiming(vk::CommandBuffer commandBuffer);
	bool ConfigureAdaptiveResolution(bool enabled, float targetMs, int minimumPercent);
	int AdaptiveResolutionPercent() const { return adaptiveResolution.scalePercent(); }
	void SetAdaptivePressure(int pressure) { adaptiveResolution.setPressure(pressure); }
	bool FastUpscales(vk::Extent2D input, float aspectRatio) const;
	// Call only after the graphics queue is idle, before discarding renderer work.
	void ResetGpuTiming();
	void Present() noexcept;
	enum class StereoSource { None, Packed, Framebuffer };
	void PresentFrame(vk::Image image, vk::ImageView imageView, const vk::Extent2D& extent, float aspectRatio,
			vk::Image depthImage = {}, vk::ImageView depthView = {}, bool hikaru = false,
			vk::ImageAspectFlags depthAspects = vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil,
			StereoSource stereoSource = StereoSource::None, vk::Extent2D unscaledExtent = {}) noexcept;
	bool HikaruShaderNeedsSceneDepth() const;
	void PresentLastFrame();
	bool LastFrameIsStereoSbs() const;
#ifdef HOLLYCAST_HAVE_STEREO_SBS
	bool CanPresentStereoSbs() const;
	bool CanRenderStereoSbs() const;
	void PrepareStereoPresentation();
	void SetStereoSceneWidth(u32 width) { stereoSceneWidth = width; }
	void SetStereoAllocationFailed(bool failed) { stereoAllocationFailed = failed; }
#endif
	uint64_t RetainedOutputId() const;
	bool GetLastFrame(std::vector<u8>& data, int& width, int& height, uint64_t retainedId = 0);
#ifdef HOLLYCAST_HAVE_REMOTE_PLAY
	bool GetLastFrameForRemotePlay(std::vector<u8>& data, int& width, int& height);
	vk::Extent2D RemotePlayExtent(int width) const;
#if defined(__ANDROID__) && defined(HOLLYCAST_HAVE_WEBRTC)
	bool DrawRemotePlaySurface(const std::shared_ptr<ANativeWindow>& window, vk::Extent2D extent);
#endif
	// Called after queued rendering and capture work has finished.
	void ResetRemotePlayCapture();
#endif

	vk::PhysicalDevice GetPhysicalDevice() const { return physicalDevice; }
	vk::Device GetDevice() const { return *device; }
	vk::PipelineCache GetPipelineCache() const { return *pipelineCache; }
	vk::RenderPass GetRenderPass() const { return *renderPass; }
	vk::CommandBuffer GetCurrentCommandBuffer() const { return *commandBuffers[GetCurrentImageIndex()]; }
	vk::DescriptorPool GetDescriptorPool() const { return *descriptorPool; }
	vk::Extent2D GetViewPort() const { return { (u32)settings.display.width, (u32)settings.display.height }; }
	vk::SwapchainKHR GetSwapChain() const { return *swapChain; }
	u32 GetSwapChainSize() const { return (u32)imageViews.size(); }
	int GetCurrentImageIndex() const { return currentImage; }
#ifdef HOLLYCAST_TEST_HARNESS
	bool CanCaptureOutput() const { return harnessCanCapture; }
	vk::Format GetPresentFormat() const { return presentFormat; }
#endif
	void WaitIdle() const;
	bool IsRendering() const { return rendering; }
	vk::DeviceSize GetUniformBufferAlignment() const { return uniformBufferAlignment; }
	vk::DeviceSize GetStorageBufferAlignment() const { return storageBufferAlignment; }
	bool IsFormatSupported(TextureType textureType)
	{
		switch (textureType)
		{
		case TextureType::_4444:
			return optimalTilingSupported4444;
		case TextureType::_565:
			return optimalTilingSupported565;
		case TextureType::_5551:
			return optimalTilingSupported1555;
		default:
			return true;
		}
	}
	std::string getDriverName() override {
		return driverName;
	}
	std::string getDriverVersion() override {
		return driverVersion;
	}
	bool isAMD() override {
		return vendorID == VENDOR_ATI || vendorID == VENDOR_AMD;
	}
	void setSwapInterval(int interval) override;
	vk::Format GetDepthFormat() const { return depthFormat; }
	bool CanSampleDepth() const { return depthSamplingSupported; }
	bool ShouldPreserveSceneDepth() const;
	ShaderManager *GetShaderManager() const { return shaderManager.get(); }
	static VulkanContext *Instance() { return static_cast<VulkanContext *>(GraphicsContext::Instance()); }
	bool SupportsSamplerAnisotropy() const { return samplerAnisotropy; }
	float GetMaxSamplerAnisotropy() const { return samplerAnisotropy ? maxSamplerAnisotropy : 1.f; }
	float GetMaxSamplerLodBias() const { return maxSamplerLodBias; }
	bool SupportsDedicatedAllocation() const { return dedicatedAllocationSupported; }
	bool SupportsBufferDeviceAddress() const { return bufferDeviceAddressSupported; }
	bool supportsDynamicLocalRead() const { return dynamicLocalReadSupported; }
	bool supportsBarycentrics() const { return barycentricsSupported; }
	const VMAllocator& GetAllocator() const { return allocator; }
	vk::DeviceSize GetMaxMemoryAllocationSize() const { return maxMemoryAllocationSize; }
	u32 GetMaxStorageBufferRange() const { return maxStorageBufferRange; }
	u32 GetVendorID() const { return vendorID; }
	vk::CommandBuffer PrepareOverlay(bool vmu, bool crosshair);
	void DrawOverlay(float scaling, bool vmu, bool crosshair);
	void SubmitCommandBuffers(const std::vector<vk::CommandBuffer> &buffers, vk::Fence fence) {
		graphicsQueue.submit(
				vk::SubmitInfo(nullptr, nullptr, buffers), fence);
	}
	bool hasPerPixel() override { return fragmentStoresAndAtomics; }
	bool hasProvokingVertex() { return provokingVertexSupported; }
	bool recreateSwapChainIfNeeded();
	void addToFlight(Deletable *object) override {
		inFlightObjects[GetCurrentImageIndex()].emplace_back(object);
	}

#ifdef VK_DEBUG
	template<typename HandleType, typename = std::enable_if_t<vk::isVulkanHandleType<HandleType>::value>>
	void setObjectName(const HandleType& object, const std::string& name)
	{
		vk::DebugUtilsObjectNameInfoEXT nameInfo {};
		nameInfo.objectType = HandleType::objectType;
		nameInfo.objectHandle = reinterpret_cast<uint64_t>(static_cast<typename HandleType::NativeType>(object));
		nameInfo.pObjectName = name.c_str();
		if (device) {
			vk::Result e = device->setDebugUtilsObjectNameEXT(&nameInfo);
			(void)e;
		}
	}
#endif
	constexpr static int VENDOR_AMD = 0x1022;
	// AMD GPU products use the ATI vendor Id
	constexpr static int VENDOR_ATI = 0x1002;
	constexpr static int VENDOR_ARM = 0x13B5;
	constexpr static int VENDOR_INTEL = 0x8086;
	constexpr static int VENDOR_NVIDIA = 0x10DE;
	constexpr static int VENDOR_QUALCOMM = 0x5143;
	constexpr static int VENDOR_MESA = 0x10005;

private:
	VulkanContext(void *window, void *display);
	bool init();
	void term();
	void CreateSwapChain();
	bool InitDevice();
	bool InitInstance(const char** extensions, uint32_t extensions_count);
	void InitImgui();
	void DoSwapAutomation();
	void PrepareUpscale();
	void DrawFrame(vk::ImageView imageView, const vk::Extent2D& extent, float aspectRatio,
			bool presentationTransformApplied, bool fullPresentation, bool precomposed);
	void DrawStereoFrame(vk::ImageView imageView, const vk::Extent2D& extent, float aspectRatio, bool packed);
	void pollGpuTiming();
	vk::SurfaceKHR GetSurface() const { return *surface; }

	bool HasSurfaceDimensionChanged() const;
	void SetWindowSize(u32 width, u32 height);

	VMAllocator allocator;
	bool rendering = false;
	bool renderDone = false;
	u32 width = 0;
	u32 height = 0;
	bool resized = false;
	bool swapOnVSync = true;
	bool fifoPresent = true;
	bool variableRefresh = false;
	vk::UniqueInstance instance;
	vk::PhysicalDevice physicalDevice;

	u32 graphicsQueueIndex = 0;
	bool graphicsComputeSupported = false;
	u32 presentQueueIndex = 0;
	vk::DeviceSize uniformBufferAlignment = 0;
	vk::DeviceSize storageBufferAlignment = 0;
	vk::DeviceSize maxMemoryAllocationSize = 0xFFFFFFFFu;
	u32 maxStorageBufferRange = 0xFFFFFFFFu;
	bool optimalTilingSupported565 = false;
	bool optimalTilingSupported1555 = false;
	bool optimalTilingSupported4444 = false;
	bool fragmentStoresAndAtomics = false;
	bool samplerAnisotropy = false;
	float maxSamplerAnisotropy = 0.f;
	float maxSamplerLodBias = 0.f;
	bool dedicatedAllocationSupported = false;
	bool provokingVertexSupported = false;
	bool bufferDeviceAddressSupported = false;
	bool dynamicLocalReadSupported = false;
	bool barycentricsSupported = false;
	u32 vendorID = 0;
	int swapInterval = 1;
	vk::UniqueDevice device;

	vk::UniqueSurfaceKHR surface;

	vk::UniqueSwapchainKHR swapChain;
	std::vector<vk::UniqueImageView> imageViews;
	u32 currentImage = 0;
	vk::Format presentFormat = vk::Format::eUndefined;
#ifdef HOLLYCAST_TEST_HARNESS
	bool harnessCanCapture = false;
#endif

	vk::Queue graphicsQueue;
	vk::Queue presentQueue;

	vk::UniqueDescriptorPool descriptorPool;
	vk::UniqueRenderPass renderPass;

	vk::Format depthFormat = vk::Format::eUndefined;
	bool depthSamplingSupported = false;

	std::vector<vk::UniqueCommandPool> commandPools;
	std::vector<vk::UniqueCommandBuffer> commandBuffers;

	std::vector<vk::UniqueFramebuffer> framebuffers;

	std::vector<vk::UniqueFence> drawFences;
	std::vector<vk::UniqueSemaphore> renderCompleteSemaphores;
	std::vector<vk::UniqueSemaphore> imageAcquiredSemaphores;
	u32 currentSemaphore = 0;

	vk::UniquePipelineCache pipelineCache;

	static constexpr std::size_t GpuTimingQueryCount = 4;
	vk::UniqueQueryPool gpuTimingQueryPool;
	std::array<int, GpuTimingQueryCount> gpuTimingFenceIndices { -1, -1, -1, -1 };
	std::array<u32, GpuTimingQueryCount> gpuTimingEpochs {};
	std::array<float, GpuTimingQueryCount> gpuTimingTargetsMs {};
	std::size_t gpuTimingReadIndex = 0;
	std::size_t gpuTimingWriteIndex = 0;
	std::size_t gpuTimingWaitingCount = 0;
	bool gpuTimingAvailable = false;
	bool adaptiveResolutionEnabled = false;
	float adaptiveResolutionTargetMs = 0.f;
	adaptive_resolution::Controller adaptiveResolution;
	vk::CommandBuffer gpuTimingCommandBuffer;
	double gpuTimestampPeriod = 0.0;
	u64 gpuTimestampMask = 0;

	std::unique_ptr<QuadPipeline> quadPipelineWithAlpha;
	std::unique_ptr<QuadPipeline> quadPipeline;
	std::unique_ptr<QuadPipeline> quadRotatePipeline;
	std::unique_ptr<QuadDrawer> quadDrawer;
	std::unique_ptr<QuadDrawer> stereoRightDrawer;
	std::unique_ptr<QuadDrawer> quadRotateDrawer;
	std::unique_ptr<ShaderManager> shaderManager;
	std::unique_ptr<VulkanShaderChain> shaderChain;
#ifdef HOLLYCAST_HAVE_FG
	struct FrameGeneration;
	std::unique_ptr<FrameGeneration> frameGeneration;
	std::array<u32, 20> frameGenHud {};
	std::array<u32, 4> frameGenGeometry {};
	float frameGenerationMs = 0.f;
	unsigned frameGenDepthHold = 0;
#endif

	// The stored image precedes the final quad. Retain its presentation state
	// for screenshots even if a different comparison profile has been selected.
	friend upscaling::FrameInfo upscaling::lastFrame();
	struct FramePresentation
	{
		void updateFilter(vk::Extent2D scene, vk::Extent2D texture);
		vk::Extent2D outputExtent() const { return rotate ? vk::Extent2D(extent.height, extent.width) : extent; }
		bool needsFit() const { return target.width && target != outputExtent(); }
		bool needsSharpen() const { return fsrState == fsr::FrameStatus::Active && filter.detail.sharpness > 0.f; }
		bool needsPass() const { return needsFit() || needsSharpen(); }
		const QuadFilter& finalFilter() const { return needsFit() ? QuadDrawer::Unfiltered : filter; }
		uint64_t id = 0;
		vk::Extent2D extent;
		vk::Extent2D shiftExtent;
		vk::Extent2D target;
		QuadFilter filter;
		fsr::FrameStatus fsrState = fsr::FrameStatus::Inactive;
		QuadVertex vertices[4];
		vk::ClearColorValue border;
		bool nearest = false;
		bool rotate = false;
	};
	struct UpscalePass;
	struct UpscaleTargets
	{
		vk::ImageView view(const FramePresentation& frame) const;
		vk::ImageView prepare(VulkanContext& context, vk::CommandBuffer cmd, vk::ImageView input, const FramePresentation& frame);
		void release(VulkanContext& context);
		std::unique_ptr<UpscalePass> scaled;
		std::unique_ptr<UpscalePass> sharpened;
	};
	UpscaleTargets upscale;
	std::optional<FramePresentation> lastPresentation;
	struct FrameReadback;
	std::unique_ptr<FrameReadback> comparisonReadback;
#ifdef HOLLYCAST_HAVE_REMOTE_PLAY
	std::unique_ptr<FrameReadback> remotePlayReadback;
	bool rotateRemotePlayFrame() const;
#if defined(__ANDROID__) && defined(HOLLYCAST_HAVE_WEBRTC)
	std::unique_ptr<class VulkanEncoderSurface> encoderSurface;
	bool surfaceMaintenanceKHR = false;
	bool surfaceMaintenanceEXT = false;
	bool encoderPresentFenceSupported = false;
#endif
#endif
	vk::ImageView lastFrameView;
	vk::Extent2D lastFrameExtent;
	vk::Extent2D lastFrameSourceExtent;
	float lastFrameSourceAR = 0.f;
	float lastFrameAR = 0.f;
	bool lastFramePresentationTransformApplied = false;
	bool lastFrameFullPresentation = false;
	bool lastFramePrecomposed = false;
	bool lastFramePrecomposedRotation = false;
	StereoSource lastFrameStereoSource = StereoSource::None;
#ifdef HOLLYCAST_HAVE_STEREO_SBS
	u32 stereoSceneWidth = 0;
	bool stereoAllocationFailed = false;
	bool stereoPresentationFailed = false;
#endif

	std::unique_ptr<VulkanOverlay> overlay;
	std::vector<std::vector<std::unique_ptr<Deletable>>> inFlightObjects;

	std::string driverName;
	std::string driverVersion;
	int gameSwapInterval = 1;
#ifdef VK_DEBUG
#ifndef __ANDROID__
	vk::UniqueDebugUtilsMessengerEXT debugUtilsMessenger;
#else
	vk::UniqueDebugReportCallbackEXT debugReportCallback;
#endif
#endif
};
#endif // !LIBRETRO

static inline vk::Format findDepthFormat(vk::PhysicalDevice physicalDevice)
{
	const vk::Format depthFormats[] = { vk::Format::eD32SfloatS8Uint, vk::Format::eD24UnormS8Uint, vk::Format::eD16UnormS8Uint };
	vk::ImageTiling tiling;
	vk::Format depthFormat = vk::Format::eUndefined;
	for (size_t i = 0; i < std::size(depthFormats); i++)
	{
		vk::FormatProperties formatProperties = physicalDevice.getFormatProperties(depthFormats[i]);

		if (formatProperties.optimalTilingFeatures & vk::FormatFeatureFlagBits::eDepthStencilAttachment)
		{
			tiling = vk::ImageTiling::eOptimal;
			depthFormat = depthFormats[i];
			break;
		}
	}
	if (depthFormat == vk::Format::eUndefined)
	{
		// Try to find a linear format
		for (size_t i = 0; i < std::size(depthFormats); i++)
		{
			vk::FormatProperties formatProperties = physicalDevice.getFormatProperties(depthFormats[i]);

			if (formatProperties.linearTilingFeatures & vk::FormatFeatureFlagBits::eDepthStencilAttachment)
			{
				tiling = vk::ImageTiling::eLinear;
				depthFormat = depthFormats[i];
				break;
			}
		}
		if (depthFormat == vk::Format::eUndefined) {
			ERROR_LOG(RENDERER, "No supported depth/stencil format found");
			return depthFormat;
		}
	}
	NOTICE_LOG(RENDERER, "Using depth format %s tiling %s", vk::to_string(depthFormat).c_str(), vk::to_string(tiling).c_str());

	return depthFormat;
}

#endif // USE_VULKAN
