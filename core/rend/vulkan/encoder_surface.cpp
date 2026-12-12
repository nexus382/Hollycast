// Portions Copyright 2026 The Hollycast Authors
#if defined(HOLLYCAST_HAVE_REMOTE_PLAY) && defined(HOLLYCAST_HAVE_WEBRTC)
#include "vulkan_context.h"
#include "encoder_surface.h"
#include <algorithm>

VulkanEncoderSurface::VulkanEncoderSurface(VulkanContext& context, vk::Instance instance, u32 queueFamily,
		const std::shared_ptr<ANativeWindow>& window, vk::Extent2D extent, bool rotate, bool usePresentFence)
	: device(context.GetDevice()), window(window), extent(extent), rotate(rotate), pipeline(true, rotate)
{
	const auto gpu = context.GetPhysicalDevice();
	surface = instance.createAndroidSurfaceKHRUnique(vk::AndroidSurfaceCreateInfoKHR({}, window.get()));
	const auto caps = gpu.getSurfaceCapabilitiesKHR(*surface);
	if (!gpu.getSurfaceSupportKHR(queueFamily, *surface)
			|| !(caps.supportedUsageFlags & vk::ImageUsageFlagBits::eColorAttachment)
			|| !(caps.supportedTransforms & vk::SurfaceTransformFlagBitsKHR::eIdentity)
			|| extent.width < caps.minImageExtent.width || extent.height < caps.minImageExtent.height
			|| extent.width > caps.maxImageExtent.width || extent.height > caps.maxImageExtent.height)
		throw std::runtime_error("unsupported MediaCodec surface capabilities");

	const auto formats = gpu.getSurfaceFormatsKHR(*surface);
	auto format = std::find_if(formats.begin(), formats.end(), [](const auto& f) {
		return f.format == vk::Format::eR8G8B8A8Unorm || f.format == vk::Format::eB8G8R8A8Unorm;
	});
	if (format == formats.end())
		throw std::runtime_error("MediaCodec surface has no RGBA format");
	auto alpha = vk::CompositeAlphaFlagBitsKHR::eOpaque;
	if (!(caps.supportedCompositeAlpha & alpha))
		alpha = vk::CompositeAlphaFlagBitsKHR::eInherit;
	if (!(caps.supportedCompositeAlpha & alpha))
		throw std::runtime_error("unsupported MediaCodec surface alpha mode");

	swapchain = device.createSwapchainKHRUnique(vk::SwapchainCreateInfoKHR({}, *surface, caps.minImageCount,
			format->format, format->colorSpace, extent, 1, vk::ImageUsageFlagBits::eColorAttachment,
			vk::SharingMode::eExclusive, {}, vk::SurfaceTransformFlagBitsKHR::eIdentity,
			alpha, vk::PresentModeKHR::eFifo, true));
	const vk::AttachmentDescription color({}, format->format, vk::SampleCountFlagBits::e1,
			vk::AttachmentLoadOp::eDontCare, vk::AttachmentStoreOp::eStore,
			vk::AttachmentLoadOp::eDontCare, vk::AttachmentStoreOp::eDontCare,
			vk::ImageLayout::eUndefined, vk::ImageLayout::ePresentSrcKHR);
	const vk::AttachmentReference ref(0, vk::ImageLayout::eColorAttachmentOptimal);
	const vk::SubpassDescription pass({}, vk::PipelineBindPoint::eGraphics, nullptr, ref);
	// Order the automatic image layout transition after the image-acquire semaphore wait.
	const auto colorOutput = vk::PipelineStageFlagBits::eColorAttachmentOutput;
	const vk::SubpassDependency acquireDependency(VK_SUBPASS_EXTERNAL, 0, colorOutput, colorOutput,
			{}, vk::AccessFlagBits::eColorAttachmentWrite);
	renderPass = device.createRenderPassUnique(vk::RenderPassCreateInfo({}, color, pass, acquireDependency));
	pipeline.Init(context.GetShaderManager(), *renderPass, 0);
	drawer.Init(&pipeline);
	for (auto image : device.getSwapchainImagesKHR(*swapchain))
	{
		auto& target = images.emplace_back();
		target.view = device.createImageViewUnique(vk::ImageViewCreateInfo({}, image, vk::ImageViewType::e2D,
				format->format, {}, vk::ImageSubresourceRange(vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1)));
		target.framebuffer = device.createFramebufferUnique(vk::FramebufferCreateInfo({}, *renderPass,
				*target.view, extent.width, extent.height, 1));
		target.ready = device.createSemaphoreUnique({});
		if (usePresentFence)
			presentFences.push_back(device.createFenceUnique(vk::FenceCreateInfo(vk::FenceCreateFlagBits::eSignaled)));
	}
	pool = device.createCommandPoolUnique(vk::CommandPoolCreateInfo(vk::CommandPoolCreateFlagBits::eResetCommandBuffer, queueFamily));
	commands = std::move(device.allocateCommandBuffersUnique(vk::CommandBufferAllocateInfo(*pool, vk::CommandBufferLevel::ePrimary, 1)).front());
	acquired = device.createSemaphoreUnique({});
	fence = device.createFenceUnique(vk::FenceCreateInfo(vk::FenceCreateFlagBits::eSignaled));
}

VulkanEncoderSurface::~VulkanEncoderSurface()
{
	// Queue idle covers draw submissions. Presentation may still own the swapchain and its semaphores.
	// Fences for this swapchain on the same queue signal in presentation order.
	if (lastPresentFence)
		(void)device.waitForFences(1, &lastPresentFence, true, UINT64_MAX);
}

bool VulkanEncoderSurface::skipBusyFrame()
{
	const auto now = std::chrono::steady_clock::now();
	if (busySince == std::chrono::steady_clock::time_point{})
		busySince = now;
	// Drop individual late frames. Give a stalled encoder back to RGB capture.
	if (now - busySince > std::chrono::seconds(1))
		throw std::runtime_error("MediaCodec surface stalled");
	return true;
}

bool VulkanEncoderSurface::draw(vk::Queue queue, vk::ImageView source)
{
	if (device.getFenceStatus(*fence) != vk::Result::eSuccess)
		return skipBusyFrame();
	const vk::Fence presentFence = presentFences.empty() ? vk::Fence{} : *presentFences[nextPresentFence];
	if (presentFence && device.getFenceStatus(presentFence) != vk::Result::eSuccess)
		return skipBusyFrame();
	u32 index;
	const auto acquiredResult = device.acquireNextImageKHR(*swapchain, 0, *acquired, {}, &index);
	if (acquiredResult == vk::Result::eTimeout || acquiredResult == vk::Result::eNotReady)
		return skipBusyFrame();
	if (acquiredResult != vk::Result::eSuccess && acquiredResult != vk::Result::eSuboptimalKHR)
		throw std::runtime_error("could not acquire MediaCodec image");
	busySince = {};
	auto& target = images[index];
	commands->reset();
	commands->begin(vk::CommandBufferBeginInfo(vk::CommandBufferUsageFlagBits::eOneTimeSubmit));
	const vk::MemoryBarrier sourceReady(vk::AccessFlagBits::eMemoryWrite, vk::AccessFlagBits::eShaderRead);
	commands->pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands, vk::PipelineStageFlagBits::eFragmentShader,
			{}, sourceReady, nullptr, nullptr);
	const vk::Rect2D area({0, 0}, extent);
	commands->beginRenderPass(vk::RenderPassBeginInfo(*renderPass, *target.framebuffer, area), vk::SubpassContents::eInline);
	pipeline.BindPipeline(*commands);
	commands->setViewport(0, vk::Viewport(0, 0, extent.width, extent.height));
	commands->setScissor(0, area);
	drawer.Draw(*commands, source);
	commands->endRenderPass();
	commands->pipelineBarrier(vk::PipelineStageFlagBits::eFragmentShader, vk::PipelineStageFlagBits::eAllCommands,
			{}, nullptr, nullptr, nullptr);
	commands->end();
	device.resetFences(*fence);
	const vk::PipelineStageFlags waitStage = vk::PipelineStageFlagBits::eColorAttachmentOutput;
	queue.submit(vk::SubmitInfo(*acquired, waitStage, *commands, *target.ready), *fence);
	vk::PresentInfoKHR present(*target.ready, *swapchain, index);
	vk::SwapchainPresentFenceInfoKHR fenceInfo;
	if (presentFence)
	{
		if (lastPresentFence == presentFence)
			lastPresentFence = nullptr;
		device.resetFences(presentFence);
		fenceInfo.setFences(presentFence);
		present.pNext = &fenceInfo;
	}
	const auto result = queue.presentKHR(&present);
	// Out-of-date and lost-surface presents still enqueue their synchronization operations.
	if (presentFence && (result == vk::Result::eSuccess || result == vk::Result::eSuboptimalKHR
			|| result == vk::Result::eErrorOutOfDateKHR || result == vk::Result::eErrorSurfaceLostKHR))
	{
		lastPresentFence = presentFence;
		nextPresentFence = (nextPresentFence + 1) % presentFences.size();
	}
	return result == vk::Result::eSuccess || result == vk::Result::eSuboptimalKHR;
}
#endif
