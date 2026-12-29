/*
	Copyright 2026 flyinghead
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
#include "rend/vulkan/swappyvk.h"
#include "jni_util.h"
#include "swappy_display_mode.h"
#include "wsi/context.h"
#include "cfg/option.h"
#include "ui/mainui.h"
#include <swappy/swappyVk.h>

#ifdef SWAPPY

extern jobject g_activity;

namespace swappyvk
{
static bool googleTimingSupported;
static vk::PhysicalDevice phyDevice;
static vk::Device device;
static vk::SwapchainKHR swapchain;
static ANativeWindow *swappyWindow;
static bool swappyInitAttempted;
static bool swappyAvailable;
static bool swappyActive;
static int gameSwapInterval = 1;
static u64 refreshDuration;
static u64 pairedInterval;

void setQueueFamilyIndex(bool googleTimingSupported, vk::Device device, vk::Queue queue, u32 queueFamilyIndex)
{
	swappyvk::googleTimingSupported = googleTimingSupported;
	swappyvk::device = device;
	if (googleTimingSupported)
		SwappyVk_setQueueFamilyIndex((VkDevice)device, (VkQueue)queue, queueFamilyIndex);
}

static void initSwappy()
{
	if (swappyInitAttempted || !googleTimingSupported || g_activity == nullptr)
		return;
	swappyInitAttempted = true;

	// Tell Swappy to use the display-timing extension already enabled on the device.
	VkExtensionProperties prop { { VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME } };
	u32 requiredExtensionCount = 1;
	char extension[VK_MAX_EXTENSION_NAME_SIZE];
	char *requiredExtension = extension;
	SwappyVk_determineDeviceExtensions((VkPhysicalDevice)phyDevice, 1, &prop, &requiredExtensionCount, &requiredExtension);

	if (SwappyVk_initAndGetRefreshCycleDuration(jni::env(), g_activity, (VkPhysicalDevice)phyDevice, (VkDevice)device,
			(VkSwapchainKHR)swapchain, &refreshDuration))
		SwappyVk_isEnabled((VkSwapchainKHR)swapchain, &swappyAvailable);
	NOTICE_LOG(RENDERER, "SwappyVk status: %s", swappyAvailable ? "enabled" : "disabled");
	if (!swappyAvailable)
	{
		SwappyVk_destroySwapchain((VkDevice)device, (VkSwapchainKHR)swapchain);
		return;
	}
	SwappyVk_setAutoSwapInterval(false);
	SwappyVk_setAutoPipelineMode(false);
}

void init(vk::PhysicalDevice phyDevice, vk::Device device, vk::SwapchainKHR swapchain)
{
	swappyvk::phyDevice = phyDevice;
	swappyvk::device = device;
	swappyvk::swapchain = swapchain;
}

static bool nativePacing()
{
	return config::FramePacing && config::VSync && !config::VariableRefreshRate
			&& !settings.input.fastForwardMode && !mainui_frame_pacing_active();
}

double frameGenerationRefreshRate()
{
	if (!swapchain || !nativePacing())
		return 0;
	initSwappy();
	if (!swappyAvailable)
		return 0;

	// A surface vote may have changed the refresh rate since initialization.
	vk::RefreshCycleDurationGOOGLE cycle;
	if (device.getRefreshCycleDurationGOOGLE(swapchain, &cycle) == vk::Result::eSuccess && cycle.refreshDuration)
		refreshDuration = cycle.refreshDuration;
	return refreshDuration ? 1e9 / refreshDuration : 0;
}

static void applyInterval(u64 outputIntervalNs)
{
	pairedInterval = outputIntervalNs;
	SwappyVk_setSwapIntervalNS((VkDevice)device, (VkSwapchainKHR)swapchain,
			pairedInterval ? pairedInterval : SWAPPY_SWAP_60FPS * gameSwapInterval);
}

void setSwapInterval(int interval)
{
	gameSwapInterval = interval;
	if (swappyActive && !pairedInterval)
		applyInterval(0);
}

static void detachWindow(SwappyDisplayMode mode)
{
	if (pairedInterval)
		applyInterval(0);
	updateSwappyDisplayMode(swappyWindow, mode);
	SwappyVk_setWindow((VkDevice)device, (VkSwapchainKHR)swapchain, nullptr);
	swappyWindow = nullptr;
}

vk::Result present(vk::Queue queue, const vk::PresentInfoKHR& presentInfo, u64 outputIntervalNs)
{
	const bool requested = nativePacing();
	if (requested)
		initSwappy();

	const bool useSwappy = requested && swappyAvailable;
	const bool activating = useSwappy && !swappyActive;
	if (swappyActive != useSwappy)
	{
		swappyActive = useSwappy;
		if (useSwappy)
		{
			if (const auto* context = GraphicsContext::Instance())
			{
				void *window, *display;
				context->getWindow(&window, &display);
				swappyWindow = static_cast<ANativeWindow *>(window);
				SwappyVk_setWindow((VkDevice)device, (VkSwapchainKHR)swapchain, swappyWindow);
			}
			updateSwappyDisplayMode(nullptr, SwappyDisplayMode::Active);
		}
		else
		{
			// Preserve Swappy's present resources until the swapchain is idle.
			detachWindow(SwappyDisplayMode::Suspended);
			SwappyVk_resetFramePacing((VkSwapchainKHR)swapchain);
		}
	}

	if (!useSwappy)
		return queue.presentKHR(presentInfo);

	// Snap compatible fractional NTSC periods to the surface. Even a small
	// excess can make Swappy wait a whole extra refresh on each present.
	if (outputIntervalNs && refreshDuration)
		outputIntervalNs = ((outputIntervalNs + refreshDuration / 2) / refreshDuration) * refreshDuration;
	if (activating || pairedInterval != outputIntervalNs)
		applyInterval(outputIntervalNs);

	const auto result = static_cast<vk::Result>(SwappyVk_queuePresent((VkQueue)queue, (const VkPresentInfoKHR *)&presentInfo));
	vk::detail::resultCheck(result, "SwappyVk_queuePresent", { vk::Result::eSuccess, vk::Result::eSuboptimalKHR });
	return result;
}

void detachSwapchain()
{
	if (swappyAvailable)
	{
		detachWindow(SwappyDisplayMode::Released);
		SwappyVk_destroySwapchain((VkDevice)device, (VkSwapchainKHR)swapchain);
	}
	swapchain = nullptr;
	swappyInitAttempted = false;
	swappyAvailable = false;
	swappyActive = false;
	refreshDuration = 0;
}

void detachDevice()
{
	detachSwapchain();
	if (device && googleTimingSupported)
		SwappyVk_destroyDevice((VkDevice)device);
	phyDevice = nullptr;
	device = nullptr;
	googleTimingSupported = false;
	gameSwapInterval = 1;
}

}	// namespace swappyvk
#endif // SWAPPY
