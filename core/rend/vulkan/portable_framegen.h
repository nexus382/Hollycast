// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include "vulkan.h"
#include <atomic>
#include <memory>

class VulkanContext;

class PortableFrameGen
{
public:
	PortableFrameGen();
	~PortableFrameGen();

	// Once per real scene after NewFrame, before the presentation render pass.
	// The pair may sample this view in both presentations. Finish recording
	// them before the next execute() or release(). Depth is optional.
	vk::ImageView execute(VulkanContext& ctx, vk::Image image, vk::ImageView view, vk::Extent2D size,
			vk::Image depth, vk::ImageView depthView, vk::ImageAspectFlags depthAspects, float frameTimeMs) noexcept;
	bool available() const noexcept { return !failed; }
	void setBudgetLimited(bool limited) noexcept { budgetLimited.store(limited, std::memory_order_relaxed); }
	bool isBudgetLimited() const noexcept { return budgetLimited.load(std::memory_order_relaxed); }
	void resetHistory() noexcept;
	void release(VulkanContext& ctx) noexcept;
	static const char *status() noexcept;
	static void unavailable(const char *reason) noexcept;

private:
	struct Frames;
	std::unique_ptr<Frames> frames;
	std::atomic_bool invalidated { true };
	std::atomic_bool budgetLimited { false };
	bool failed = false;
};
