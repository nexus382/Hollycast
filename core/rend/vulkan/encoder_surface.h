// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include "quad.h"
#include <chrono>

// The render thread owns this second swapchain. Its consumer is MediaCodec.
class VulkanEncoderSurface
{
public:
	VulkanEncoderSurface(VulkanContext& context, vk::Instance instance, u32 queueFamily,
			const std::shared_ptr<ANativeWindow>& window, vk::Extent2D extent, bool rotate, bool usePresentFence);
	~VulkanEncoderSurface();
	bool expired() const { return window.expired(); }
	bool matches(const std::shared_ptr<ANativeWindow>& nextWindow, vk::Extent2D nextExtent, bool nextRotate) const {
		return window.lock() == nextWindow && extent == nextExtent && rotate == nextRotate;
	}
	bool draw(vk::Queue queue, vk::ImageView source);

private:
	bool skipBusyFrame();
	vk::Device device;
	std::weak_ptr<ANativeWindow> window;
	vk::Extent2D extent;
	bool rotate;
	std::chrono::steady_clock::time_point busySince {};
	vk::UniqueSurfaceKHR surface;
	vk::UniqueSwapchainKHR swapchain;
	vk::UniqueRenderPass renderPass;
	QuadPipeline pipeline;
	QuadDrawer drawer;
	struct Image {
		vk::UniqueImageView view;
		vk::UniqueFramebuffer framebuffer;
		vk::UniqueSemaphore ready;
	};
	std::vector<Image> images;
	vk::UniqueCommandPool pool;
	vk::UniqueCommandBuffer commands;
	vk::UniqueSemaphore acquired;
	vk::UniqueFence fence;
	std::vector<vk::UniqueFence> presentFences;
	size_t nextPresentFence = 0;
	vk::Fence lastPresentFence;
};
