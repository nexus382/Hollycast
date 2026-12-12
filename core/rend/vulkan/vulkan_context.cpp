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
#include "vulkan_context.h"
#include "vulkan_shader_chain.h"
#include "vulkan_renderer.h"
#include "imgui.h"
#include "imgui_impl_vulkan.h"
#include "ui/gui.h"
#ifdef HOLLYCAST_HAVE_REMOTE_PLAY
#include "ui/remoteplay/remote_play.h"
#if defined(__ANDROID__) && defined(HOLLYCAST_HAVE_WEBRTC)
#include "encoder_surface.h"
#endif
#endif
#ifndef LIBRETRO
#include "ui/mainui.h"
#include "ui/performance_overlay.h"
#include "ui/settings_new.h"
#include "ui/shader_preview_layout.h"
#endif
#ifdef USE_SDL
#include <sdl/sdl.h>
#include <SDL_vulkan.h>
#endif
#include "compiler.h"
#include "utils.h"
#include "emulator.h"
#include "oslib/oslib.h"
#include "oslib/directory.h"
#include "vulkan_driver.h"
#include "rend/transform_matrix.h"
#include "rend/stereo_sbs.h"
#ifdef HOLLYCAST_HAVE_STEREO_SBS
#include "input/mouse.h"
#endif
#include "rend/osd.h"
#include "swappyvk.h"
#if defined(__ANDROID__) && HOST_CPU == CPU_ARM64
#include "adreno.h"
#endif

#if VULKAN_HPP_DISPATCH_LOADER_DYNAMIC == 1
VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE
#endif

#include <memory>
#include <set>
#include <vulkan/vulkan_format_traits.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>

void ReInitOSD();

#ifdef VK_DEBUG
#ifndef __ANDROID__
static vk::Bool32 debugUtilsMessengerCallback(vk::DebugUtilsMessageSeverityFlagBitsEXT messageSeverity, vk::DebugUtilsMessageTypeFlagsEXT messageTypes,
									 vk::DebugUtilsMessengerCallbackDataEXT const *pCallbackData, void * /*pUserData*/)
{
	std::string msg = vk::to_string(static_cast<vk::DebugUtilsMessageSeverityFlagBitsEXT>(messageSeverity)) + ": "
			+ vk::to_string(static_cast<vk::DebugUtilsMessageTypeFlagsEXT>(messageTypes)) + ": ";
	if (pCallbackData->pMessageIdName)
		msg += std::string("messageIDName=") + pCallbackData->pMessageIdName + " ";
//	msg += std::string("messageIdNumber=") + pCallbackData->messageIdNumber + " ";
	if (pCallbackData->pMessage)
		msg += pCallbackData->pMessage;
	/* TODO
	if (0 < pCallbackData->queueLabelCount)
	{
		std::cerr << "\t" << "Queue Labels:\n";
		for (uint8_t i = 0; i < pCallbackData->queueLabelCount; i++)
		{
			std::cerr << "\t\t" << "lableName = <" << pCallbackData->pQueueLabels[i].pLabelName << ">\n";
		}
	}
	if (0 < pCallbackData->cmdBufLabelCount)
	{
		std::cerr << "\t" << "CommandBuffer Labels:\n";
		for (uint8_t i = 0; i < pCallbackData->cmdBufLabelCount; i++)
		{
			std::cerr << "\t\t" << "labelName = <" << pCallbackData->pCmdBufLabels[i].pLabelName << ">\n";
		}
	}
	if (0 < pCallbackData->objectCount)
	{
		std::cerr << "\t" << "Objects:\n";
		for (uint8_t i = 0; i < pCallbackData->objectCount; i++)
		{
			std::cerr << "\t\t" << "Object " << i << "\n";
			std::cerr << "\t\t\t" << "objectType   = " << vk::to_string(static_cast<vk::ObjectType>(pCallbackData->pObjects[i].objectType)) << "\n";
			std::cerr << "\t\t\t" << "objectHandle = " << pCallbackData->pObjects[i].objectHandle << "\n";
			if (pCallbackData->pObjects[i].pObjectName)
			{
				std::cerr << "\t\t\t" << "objectName   = <" << pCallbackData->pObjects[i].pObjectName << ">\n";
			}
		}
	}
	*/
	switch (static_cast<vk::DebugUtilsMessageSeverityFlagBitsEXT>(messageSeverity))
	{
	case vk::DebugUtilsMessageSeverityFlagBitsEXT::eVerbose:
		DEBUG_LOG(RENDERER, "%s", msg.c_str());
		break;
	case vk::DebugUtilsMessageSeverityFlagBitsEXT::eInfo:
		INFO_LOG(RENDERER, "%s", msg.c_str());
		break;
	case vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning:
		WARN_LOG(RENDERER, "%s", msg.c_str());
		break;
	case vk::DebugUtilsMessageSeverityFlagBitsEXT::eError:
	default:
		ERROR_LOG(RENDERER, "%s", msg.c_str());
		break;
	}
	return VK_FALSE;
}
#else
#if HOST_CPU == CPU_ARM
__attribute__((pcs("aapcs-vfp")))
#endif
static VkBool32 debugReportCallback(VkDebugReportFlagsEXT flags, VkDebugReportObjectTypeEXT objectType, uint64_t object, size_t location, int32_t messageCode,
		const char* pLayerPrefix, const char* pMessage, void* /*pUserData*/)
{
	std::string msg = pMessage;
	if (flags & VK_DEBUG_REPORT_ERROR_BIT_EXT)
		ERROR_LOG(RENDERER, "%s", msg.c_str());
	else if (flags & VK_DEBUG_REPORT_WARNING_BIT_EXT)
		WARN_LOG(RENDERER, "%s", msg.c_str());
	else if (flags & (VK_DEBUG_REPORT_PERFORMANCE_WARNING_BIT_EXT | VK_DEBUG_REPORT_INFORMATION_BIT_EXT))
		NOTICE_LOG(RENDERER, "%s", msg.c_str());
	else
		NOTICE_LOG(RENDERER, "(d) %s", msg.c_str());

	return VK_FALSE;
}
#endif

static void CheckImGuiResult(VkResult err)
{
	if (err != VK_SUCCESS)
		WARN_LOG(RENDERER, "ImGui Vulkan error %d", err);
}
#endif

bool VulkanContext::InitInstance(const char** extensions, uint32_t extensions_count)
{
	try
	{
#if VULKAN_HPP_DISPATCH_LOADER_DYNAMIC == 1
		PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;
#if defined(__ANDROID__) && HOST_CPU == CPU_ARM64
		vkGetInstanceProcAddr = loadVulkanDriver();
#elif defined(__APPLE__) && defined(USE_SDL)
		vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr());
#else
		static vk::detail::DynamicLoader dl;
		vkGetInstanceProcAddr = dl.getProcAddress<PFN_vkGetInstanceProcAddr>("vkGetInstanceProcAddr");
#endif
		if (vkGetInstanceProcAddr == nullptr) {
			ERROR_LOG(RENDERER, "Vulkan entry point vkGetInstanceProcAddr not found");
			return false;
		}
		VULKAN_HPP_DEFAULT_DISPATCHER.init(vkGetInstanceProcAddr);
#endif
		bool vulkan11 = false;
		if (VULKAN_HPP_DEFAULT_DISPATCHER.vkEnumerateInstanceVersion != nullptr)
		{
			const u32 apiVersion = vk::enumerateInstanceVersion();

			vulkan11 = (apiVersion >= VK_API_VERSION_1_1);
		}

		vk::ApplicationInfo applicationInfo("Flycast", 1, "Flycast", 1, vulkan11 ? VK_API_VERSION_1_1 : VK_API_VERSION_1_0);
		std::vector<const char *> vext;
		for (uint32_t i = 0; i < extensions_count; i++)
			vext.push_back(extensions[i]);

#if defined(__ANDROID__) && defined(HOLLYCAST_HAVE_REMOTE_PLAY) && defined(HOLLYCAST_HAVE_WEBRTC)
		if (vulkan11)
		{
			const auto available = vk::enumerateInstanceExtensionProperties();
			const auto enable = [&](const char *name) {
				if (std::none_of(available.begin(), available.end(),
						[&](const auto& ext) { return strcmp(ext.extensionName, name) == 0; }))
					return false;
				if (std::none_of(vext.begin(), vext.end(), [&](const char *ext) { return strcmp(ext, name) == 0; }))
					vext.push_back(name);
				return true;
			};
			if (enable(vk::KHRGetSurfaceCapabilities2ExtensionName))
			{
				surfaceMaintenanceKHR = enable(vk::KHRSurfaceMaintenance1ExtensionName);
				surfaceMaintenanceEXT = enable(vk::EXTSurfaceMaintenance1ExtensionName);
			}
		}
#endif
		std::vector<const char *> layer_names;
		//layer_names.push_back("VK_LAYER_ARM_AGA");
#ifdef VK_DEBUG
#ifndef __ANDROID__
		vext.push_back(vk::EXTDebugUtilsExtensionName);
		layer_names.push_back("VK_LAYER_KHRONOS_validation");
#else
		vext.push_back(vk::EXTDebugReportExtensionName);	// NDK <= 19?
		layer_names.push_back("VK_LAYER_GOOGLE_threading");
		layer_names.push_back("VK_LAYER_LUNARG_parameter_validation");
		layer_names.push_back("VK_LAYER_LUNARG_core_validation");
		layer_names.push_back("VK_LAYER_GOOGLE_unique_objects");
#endif
#endif
		vk::InstanceCreateFlags instanceFlags{};
#if defined(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME) \
	&& (defined(VK_USE_PLATFORM_METAL_EXT) || defined(__APPLE__))
		// MoltenVK is a portability driver. Vulkan loaders >= 1.3.216
		// will not enumerate portability ICDs unless the application
		// opts in via VK_KHR_portability_enumeration. Without this,
		// instance creation fails with VK_ERROR_INCOMPATIBLE_DRIVER on
		// macOS / iOS where MoltenVK is the only available ICD.
		// Only opt in if the loader actually advertises the extension:
		// older loaders that predate it would otherwise reject the
		// instance with VK_ERROR_EXTENSION_NOT_PRESENT.
		{
			bool portabilityEnumSupported = false;
			for (const auto& ext : vk::enumerateInstanceExtensionProperties())
				if (strcmp(ext.extensionName, vk::KHRPortabilityEnumerationExtensionName) == 0) {
					portabilityEnumSupported = true;
					break;
				}
			if (portabilityEnumSupported) {
				const bool alreadyRequested = std::any_of(vext.begin(), vext.end(),
					[](const char *name) {
						return strcmp(name, vk::KHRPortabilityEnumerationExtensionName) == 0;
					});
				if (!alreadyRequested)
					vext.push_back(vk::KHRPortabilityEnumerationExtensionName);
				instanceFlags |= vk::InstanceCreateFlagBits::eEnumeratePortabilityKHR;
			}
		}
#endif
		vk::InstanceCreateInfo instanceCreateInfo(instanceFlags, &applicationInfo, layer_names, vext);
		// create a UniqueInstance
		instance = vk::createInstanceUnique(instanceCreateInfo);

#if VULKAN_HPP_DISPATCH_LOADER_DYNAMIC == 1
		VULKAN_HPP_DEFAULT_DISPATCHER.init(*instance);
#endif

#ifdef VK_DEBUG
#ifndef __ANDROID__
		vk::DebugUtilsMessageSeverityFlagsEXT severityFlags(vk::DebugUtilsMessageSeverityFlagBitsEXT::eInfo
				| vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning | vk::DebugUtilsMessageSeverityFlagBitsEXT::eError);
		vk::DebugUtilsMessageTypeFlagsEXT messageTypeFlags(vk::DebugUtilsMessageTypeFlagBitsEXT::eGeneral
				| vk::DebugUtilsMessageTypeFlagBitsEXT::ePerformance | vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation);
		debugUtilsMessenger = instance->createDebugUtilsMessengerEXTUnique(vk::DebugUtilsMessengerCreateInfoEXT({}, severityFlags, messageTypeFlags, debugUtilsMessengerCallback));
#else
		vk::DebugReportCallbackCreateInfoEXT createInfo(vk::DebugReportFlagBitsEXT::eDebug | vk::DebugReportFlagBitsEXT::eInformation
				| vk::DebugReportFlagBitsEXT::ePerformanceWarning | vk::DebugReportFlagBitsEXT::eWarning
				| vk::DebugReportFlagBitsEXT::eError, &::debugReportCallback);
		debugReportCallback = instance->createDebugReportCallbackEXTUnique(createInfo);
#endif
#endif

		auto devices = instance->enumeratePhysicalDevices();
		if (devices.empty())
		{
			ERROR_LOG(RENDERER, "Vulkan error: no physical devices found");
			return false;
		}

		// The order of physical-devices provided by the driver should be somewhat preserved with stable-partitions/stable-sorts

		// Prefer GPUs that support optimal R5G5B5/R5G6B5A1/R4G4B4A4
		const auto supportsOptimalFormat = [](vk::Format format)
			{
				return [format](const vk::PhysicalDevice& physicalDevice) -> bool
					{
						const vk::FormatProperties formatProperties = physicalDevice.getFormatProperties(format);
						return (formatProperties.optimalTilingFeatures & vk::FormatFeatureFlagBits::eSampledImage)
							&& (formatProperties.optimalTilingFeatures & vk::FormatFeatureFlagBits::eBlitDst)
							&& (formatProperties.optimalTilingFeatures & vk::FormatFeatureFlagBits::eBlitSrc);
					};
			};
		std::stable_partition(devices.begin(), devices.end(), supportsOptimalFormat(vk::Format::eR5G6B5UnormPack16));
		std::stable_partition(devices.begin(), devices.end(), supportsOptimalFormat(vk::Format::eR5G5B5A1UnormPack16));
		std::stable_partition(devices.begin(), devices.end(), supportsOptimalFormat(vk::Format::eR4G4B4A4UnormPack16));

		// Prefer GPUs that support fragmentStoresAndAtomics
		std::stable_partition(
			devices.begin(), devices.end(),
			[](const vk::PhysicalDevice& physicalDevice) -> bool
			{
				return !!physicalDevice.getFeatures().fragmentStoresAndAtomics;
			}
		);

		// Finally, prefer Discrete GPUs
		std::stable_partition(
			devices.begin(), devices.end(),
			[](const vk::PhysicalDevice& physicalDevice) -> bool
			{
				return physicalDevice.getProperties().deviceType == vk::PhysicalDeviceType::eDiscreteGpu;
			}
		);

		// Top of the device-list is the _most_ qualified GPU
		physicalDevice = devices.front();

		vk::PhysicalDeviceProperties properties = physicalDevice.getProperties();
		if (vulkan11 && properties.apiVersion >= VK_API_VERSION_1_1)
		{
			const auto properties2 = physicalDevice.getProperties2<vk::PhysicalDeviceProperties2, vk::PhysicalDeviceMaintenance3Properties>();
			properties = properties2.get<vk::PhysicalDeviceProperties2>().properties;
			maxMemoryAllocationSize = properties2.get<vk::PhysicalDeviceMaintenance3Properties>().maxMemoryAllocationSize;
			if (maxMemoryAllocationSize == 0)
				// Happens on Windows 7 with NVidia 376.33, ok on 441.66
				maxMemoryAllocationSize = 0xFFFFFFFFu;
		}

		uniformBufferAlignment = properties.limits.minUniformBufferOffsetAlignment;
		storageBufferAlignment = properties.limits.minStorageBufferOffsetAlignment;
		maxStorageBufferRange = properties.limits.maxStorageBufferRange;
		maxSamplerAnisotropy =  properties.limits.maxSamplerAnisotropy;
		vendorID = properties.vendorID;
		NOTICE_LOG(RENDERER, "Vulkan API %s. Device %s", vulkan11 ? "1.1" : "1.0", properties.deviceName.data());

		vk::FormatProperties formatProperties = physicalDevice.getFormatProperties(vk::Format::eR5G5B5A1UnormPack16);
		if ((formatProperties.optimalTilingFeatures & vk::FormatFeatureFlagBits::eSampledImage)
				&& (formatProperties.optimalTilingFeatures & vk::FormatFeatureFlagBits::eBlitDst)
				&& (formatProperties.optimalTilingFeatures & vk::FormatFeatureFlagBits::eBlitSrc))
			optimalTilingSupported1555 = true;
		else
			NOTICE_LOG(RENDERER, "eR5G5B5A1UnormPack16 not supported for optimal tiling");
		formatProperties = physicalDevice.getFormatProperties(vk::Format::eR5G6B5UnormPack16);
		if ((formatProperties.optimalTilingFeatures & vk::FormatFeatureFlagBits::eSampledImage)
				&& (formatProperties.optimalTilingFeatures & vk::FormatFeatureFlagBits::eBlitDst)
				&& (formatProperties.optimalTilingFeatures & vk::FormatFeatureFlagBits::eBlitSrc))
			optimalTilingSupported565 = true;
		else
			NOTICE_LOG(RENDERER, "eR5G6B5UnormPack16 not supported for optimal tiling");
		formatProperties = physicalDevice.getFormatProperties(vk::Format::eR4G4B4A4UnormPack16);
		if ((formatProperties.optimalTilingFeatures & vk::FormatFeatureFlagBits::eSampledImage)
				&& (formatProperties.optimalTilingFeatures & vk::FormatFeatureFlagBits::eBlitDst)
				&& (formatProperties.optimalTilingFeatures & vk::FormatFeatureFlagBits::eBlitSrc))
			optimalTilingSupported4444 = true;
		else
			NOTICE_LOG(RENDERER, "eR4G4B4A4UnormPack16 not supported for optimal tiling");

		ShaderCompiler::Init();

		return true;
	}
	catch (const vk::SystemError& err)
	{
		ERROR_LOG(RENDERER, "Vulkan error: %s", err.what());
	}
	catch (const std::exception& err)
	{
		ERROR_LOG(RENDERER, "Vulkan instance init failed: %s", err.what());
	}
	catch (...)
	{
		ERROR_LOG(RENDERER, "Unknown error");
	}
	return false;
}

void VulkanContext::InitImgui()
{
	VulkanDriver *vkDriver = dynamic_cast<VulkanDriver *>(imguiDriver.get());
	if (vkDriver == nullptr) {
		imguiDriver.reset();
		imguiDriver = std::unique_ptr<ImGuiDriver>(new VulkanDriver());
	}
	else {
		vkDriver->reset();
	}
	ImGui_ImplVulkan_InitInfo initInfo{};
	initInfo.Instance = (VkInstance)*instance;
	initInfo.PhysicalDevice = (VkPhysicalDevice)physicalDevice;
	initInfo.Device = (VkDevice)*device;
	initInfo.QueueFamily = graphicsQueueIndex;
	initInfo.Queue = (VkQueue)graphicsQueue;
	initInfo.PipelineCache = (VkPipelineCache)*pipelineCache;
	initInfo.DescriptorPool = (VkDescriptorPool)*descriptorPool;
	initInfo.PipelineInfoMain.RenderPass = (VkRenderPass)*renderPass;
	initInfo.MinImageCount = 2;
	initInfo.ImageCount = GetSwapChainSize();
#ifdef VK_DEBUG
	initInfo.CheckVkResultFn = &CheckImGuiResult;
#endif

#if VULKAN_HPP_DISPATCH_LOADER_DYNAMIC == 1
	ImGui_ImplVulkan_LoadFunctions(0, [](const char *function_name, void *) {
		return VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr((VkInstance) *Instance()->instance, function_name);
	});
#endif

	if (!ImGui_ImplVulkan_Init(&initInfo))
		throw FlycastException("Vulkan ImGui initialization failed");
}

bool VulkanContext::InitDevice()
{
	if (!instance)
		return false;
	try
	{
		const vk::PhysicalDeviceProperties physicalDeviceProperties = physicalDevice.getProperties();

		std::vector<vk::QueueFamilyProperties> queueFamilyProperties = physicalDevice.getQueueFamilyProperties();
#ifdef VK_DEBUG
		std::for_each(queueFamilyProperties.begin(), queueFamilyProperties.end(),
				[](vk::QueueFamilyProperties const& qfp) { INFO_LOG(RENDERER, "Queue Family: count %d flags %s minImgGranularity %d x %d x %d",
						qfp.queueCount, vk::to_string(qfp.queueFlags).c_str(), qfp.minImageTransferGranularity.width, qfp.minImageTransferGranularity.height,
						qfp.minImageTransferGranularity.depth); });
#endif
		// get the first index into queueFamiliyProperties which supports graphics
		graphicsQueueIndex = (u32)std::distance(queueFamilyProperties.begin(),
				std::find_if(queueFamilyProperties.begin(), queueFamilyProperties.end(),
						[](vk::QueueFamilyProperties const& qfp) { return qfp.queueFlags & vk::QueueFlagBits::eGraphics; }));

		// determine a queueFamilyIndex that supports present
		// first check if the graphicsQueueFamilyIndex is good enough
		presentQueueIndex = physicalDevice.getSurfaceSupportKHR(graphicsQueueIndex, GetSurface()) ? graphicsQueueIndex : queueFamilyProperties.size();
		if (presentQueueIndex == queueFamilyProperties.size())
		{
			// the graphicsQueueFamilyIndex doesn't support present -> look for an other family index that supports both graphics and present
			for (size_t i = 0; i < queueFamilyProperties.size(); i++)
			{
				if ((queueFamilyProperties[i].queueFlags & vk::QueueFlagBits::eGraphics) && physicalDevice.getSurfaceSupportKHR((u32)i, GetSurface()))
				{
					graphicsQueueIndex = (u32)i;
					presentQueueIndex = (u32)i;
					break;
				}
			}
			if (presentQueueIndex == queueFamilyProperties.size())
			{
				// there's nothing like a single family index that supports both graphics and present -> look for an other family index that supports present
				DEBUG_LOG(RENDERER, "Using separate Graphics and Present queue families");
				for (size_t i = 0; i < queueFamilyProperties.size(); i++)
				{
					if (physicalDevice.getSurfaceSupportKHR((u32)i, GetSurface()))
					{
						presentQueueIndex = (u32)i;
						break;
					}
				}
			}
		}
		if (graphicsQueueIndex == queueFamilyProperties.size() || presentQueueIndex == queueFamilyProperties.size()) {
			ERROR_LOG(RENDERER, "Could not find a queue for graphics or present");
			return false;
		}

		graphicsComputeSupported = static_cast<bool>(queueFamilyProperties[graphicsQueueIndex].queueFlags & vk::QueueFlagBits::eCompute);
		if (graphicsQueueIndex == presentQueueIndex)
			DEBUG_LOG(RENDERER, "Using Graphics+Present queue family");
		else
			DEBUG_LOG(RENDERER, "Using distinct Graphics and Present queue families");


		std::set<std::string> supportedExtensions;

		const auto deviceExtensionProperties = physicalDevice.enumerateDeviceExtensionProperties();
		for (const auto& property : deviceExtensionProperties)
		{
			supportedExtensions.insert(property.extensionName);
		}

		std::vector<const char*> enabledExtensions;

		const auto tryAddDeviceExtension = [&supportedExtensions = std::as_const(supportedExtensions), &enabledExtensions]
		(std::string_view extensionName) -> bool
		{
			if (supportedExtensions.count(extensionName.data()))
			{
				enabledExtensions.push_back(extensionName.data());
				NOTICE_LOG(RENDERER, "Device extension enabled: %s", extensionName.data());
				return true;
			}
			NOTICE_LOG(RENDERER, "Device extension unavailable: %s", extensionName.data());
			return false;
		};

		// Required swapchain extension
		tryAddDeviceExtension(vk::KHRSwapchainExtensionName);

#ifdef VK_ENABLE_BETA_EXTENSIONS
		tryAddDeviceExtension(vk::KHRPortabilitySubsetExtensionName);
#endif
#ifdef VK_USE_PLATFORM_METAL_EXT
		tryAddDeviceExtension(vk::EXTMetalObjectsExtensionName);
#endif
#ifdef VK_DEBUG
		tryAddDeviceExtension(vk::EXTDebugMarkerExtensionName);
#endif

		// Enable VK_KHR_dedicated_allocation if available
		if (physicalDeviceProperties.apiVersion >= VK_API_VERSION_1_1)
		{
			// Core in Vulkan 1.1
			dedicatedAllocationSupported = true;
		}
		else
		{
			const bool getMemReq2Supported = tryAddDeviceExtension(vk::KHRGetMemoryRequirements2ExtensionName);
			if (getMemReq2Supported)
			{
				dedicatedAllocationSupported = tryAddDeviceExtension(vk::KHRDedicatedAllocationExtensionName);
			}
		}

		// Check for VK_KHR_get_physical_device_properties2
		// Core as of Vulkan 1.1
		const bool getPhysicalDeviceProperties2Supported =
			(physicalDeviceProperties.apiVersion >= VK_API_VERSION_1_1)
			? true : tryAddDeviceExtension(vk::KHRGetPhysicalDeviceProperties2ExtensionName);

		if (getPhysicalDeviceProperties2Supported)
		{
			// Enable VK_EXT_provoking_vertex if available
			provokingVertexSupported = tryAddDeviceExtension(vk::EXTProvokingVertexExtensionName);
			bufferDeviceAddressSupported = tryAddDeviceExtension(vk::KHRBufferDeviceAddressExtensionName);
		}
		bool googleTimingSupported = false;
#if defined(SWAPPY)
		googleTimingSupported = tryAddDeviceExtension(vk::GOOGLEDisplayTimingExtensionName);
		if (googleTimingSupported)
			NOTICE_LOG(RENDERER, "VK_GOOGLE_display_timing supported");
#endif

		dynamicLocalReadSupported = tryAddDeviceExtension(vk::KHRCreateRenderpass2ExtensionName)
				&& tryAddDeviceExtension(vk::KHRDepthStencilResolveExtensionName)
				&& tryAddDeviceExtension(vk::KHRDynamicRenderingExtensionName)
				&& tryAddDeviceExtension(vk::KHRDynamicRenderingLocalReadExtensionName);

		// Get device features

		vk::StructureChain<
			vk::PhysicalDeviceFeatures2,
#if defined(__ANDROID__) && defined(HOLLYCAST_HAVE_REMOTE_PLAY) && defined(HOLLYCAST_HAVE_WEBRTC)
			vk::PhysicalDeviceSwapchainMaintenance1FeaturesKHR,
#endif
			vk::PhysicalDeviceProvokingVertexFeaturesEXT,
			vk::PhysicalDeviceBufferDeviceAddressFeaturesKHR,
			vk::PhysicalDeviceDynamicRenderingFeaturesKHR,
			vk::PhysicalDeviceDynamicRenderingLocalReadFeaturesKHR
		> featuresChainHelper;

		vk::PhysicalDeviceFeatures2& featuresChain = featuresChainHelper.get();
		vk::PhysicalDeviceFeatures& features = featuresChain.features;

#if defined(__ANDROID__) && defined(HOLLYCAST_HAVE_REMOTE_PLAY) && defined(HOLLYCAST_HAVE_WEBRTC)
		const bool swapchainMaintenance = physicalDeviceProperties.apiVersion >= VK_API_VERSION_1_1
				&& ((surfaceMaintenanceKHR && tryAddDeviceExtension(vk::KHRSwapchainMaintenance1ExtensionName))
					|| (surfaceMaintenanceEXT && tryAddDeviceExtension(vk::EXTSwapchainMaintenance1ExtensionName)));
		if (!swapchainMaintenance)
			featuresChainHelper.unlink<vk::PhysicalDeviceSwapchainMaintenance1FeaturesKHR>();
#endif
		auto& provokingVertexFeatures = featuresChainHelper.get<vk::PhysicalDeviceProvokingVertexFeaturesEXT>();
		if (!provokingVertexSupported)
		{
			featuresChainHelper.unlink<vk::PhysicalDeviceProvokingVertexFeaturesEXT>();
		}

		auto& bufferDeviceAddressFeatures = featuresChainHelper.get<vk::PhysicalDeviceBufferDeviceAddressFeaturesKHR>();
		if (!bufferDeviceAddressSupported)
		{
			featuresChainHelper.unlink<vk::PhysicalDeviceBufferDeviceAddressFeaturesKHR>();
		}

		auto& dynaRenderLocalReadFeatures = featuresChainHelper.get<vk::PhysicalDeviceDynamicRenderingLocalReadFeaturesKHR>();
		if (!dynamicLocalReadSupported) {
			featuresChainHelper.unlink<vk::PhysicalDeviceDynamicRenderingFeaturesKHR>();
			featuresChainHelper.unlink<vk::PhysicalDeviceDynamicRenderingLocalReadFeaturesKHR>();
		}

		// Get the physical device's features
		if (getPhysicalDeviceProperties2Supported && featuresChain.pNext)
		{
			physicalDevice.getFeatures2(&featuresChain);
		}
		else
		{
			physicalDevice.getFeatures(&features);
		}

		if (provokingVertexSupported)
		{
			provokingVertexSupported &= provokingVertexFeatures.provokingVertexLast;
			NOTICE_LOG(RENDERER, "provokingVertexSupported %d", provokingVertexSupported);
		}
#if defined(__ANDROID__) && defined(HOLLYCAST_HAVE_REMOTE_PLAY) && defined(HOLLYCAST_HAVE_WEBRTC)
		encoderPresentFenceSupported = swapchainMaintenance
				&& featuresChainHelper.get<vk::PhysicalDeviceSwapchainMaintenance1FeaturesKHR>().swapchainMaintenance1;
#endif

		if (bufferDeviceAddressSupported)
		{
			bufferDeviceAddressSupported &= bufferDeviceAddressFeatures.bufferDeviceAddress;
			NOTICE_LOG(RENDERER, "bufferDeviceAddressSupported %d", bufferDeviceAddressSupported);
		}
		if (dynamicLocalReadSupported)
		{
			if (!dynaRenderLocalReadFeatures || !dynaRenderLocalReadFeatures.dynamicRenderingLocalRead)
				dynamicLocalReadSupported = false;
			else
				NOTICE_LOG(RENDERER, "dynamicLocalReadSupported");
		}

		samplerAnisotropy = features.samplerAnisotropy;
		fragmentStoresAndAtomics = features.fragmentStoresAndAtomics;
		if (!fragmentStoresAndAtomics)
			NOTICE_LOG(RENDERER, "Fragment stores & atomic not supported: no per-pixel sorting");

		// create a UniqueDevice
		float queuePriority = 1.0f;
		vk::DeviceQueueCreateInfo deviceQueueCreateInfo(vk::DeviceQueueCreateFlags(), graphicsQueueIndex, 1, &queuePriority);

		if (getPhysicalDeviceProperties2Supported)
		{
			vk::DeviceCreateInfo deviceCreateInfo(vk::DeviceCreateFlags(), deviceQueueCreateInfo,
				nullptr, enabledExtensions);
			deviceCreateInfo.pNext = &featuresChain;
			device = physicalDevice.createDeviceUnique(deviceCreateInfo);
		}
		else
		{
			device = physicalDevice.createDeviceUnique(vk::DeviceCreateInfo(vk::DeviceCreateFlags(), deviceQueueCreateInfo,
				nullptr, enabledExtensions, &features));
		}

#if VULKAN_HPP_DISPATCH_LOADER_DYNAMIC == 1
		VULKAN_HPP_DEFAULT_DISPATCHER.init(*device);
#endif

	    // Queues
	    graphicsQueue = device->getQueue(graphicsQueueIndex, 0);
	    presentQueue = device->getQueue(presentQueueIndex, 0);
	    swappyvk::setQueueFamilyIndex(googleTimingSupported, device.get(), presentQueue, presentQueueIndex);

		const u32 timestampValidBits = queueFamilyProperties[graphicsQueueIndex].timestampValidBits;
		gpuTimingAvailable = timestampValidBits != 0
			&& physicalDeviceProperties.limits.timestampPeriod > 0.f;
		gpuTimestampPeriod = gpuTimingAvailable ? physicalDeviceProperties.limits.timestampPeriod : 0.0;
		gpuTimestampMask = timestampValidBits >= 64 ? ~u64{0} : (u64{1} << timestampValidBits) - 1;
		if (gpuTimingAvailable)
		{
			vk::QueryPoolCreateInfo queryPoolInfo {};
			queryPoolInfo.queryType = vk::QueryType::eTimestamp;
			queryPoolInfo.queryCount = static_cast<u32>(GpuTimingQueryCount * 2);
			try {
				gpuTimingQueryPool = device->createQueryPoolUnique(queryPoolInfo);
			} catch (const vk::SystemError& error) {
				// Timestamp storage is optional. Its allocation must not prevent
				// rendering, but a lost device still needs the normal recovery path.
				if (error.code().value() == static_cast<int>(vk::Result::eErrorDeviceLost))
					throw;
				gpuTimingAvailable = false;
				gpuTimingQueryPool.reset();
				WARN_LOG(RENDERER, "GPU timing unavailable: %s", error.what());
			}
		}

	    // Descriptor pool
        std::array<vk::DescriptorPoolSize, 11> pool_sizes =
        {
            vk::DescriptorPoolSize(vk::DescriptorType::eSampler, 2),
            vk::DescriptorPoolSize(vk::DescriptorType::eCombinedImageSampler, 40000),
            vk::DescriptorPoolSize(vk::DescriptorType::eSampledImage, 2),
            vk::DescriptorPoolSize(vk::DescriptorType::eStorageImage, 4096),
            vk::DescriptorPoolSize(vk::DescriptorType::eUniformTexelBuffer, 2),
			vk::DescriptorPoolSize(vk::DescriptorType::eStorageTexelBuffer, 2),
            vk::DescriptorPoolSize(vk::DescriptorType::eUniformBuffer, 80000),
            vk::DescriptorPoolSize(vk::DescriptorType::eStorageBuffer, 100),
            vk::DescriptorPoolSize(vk::DescriptorType::eUniformBufferDynamic, 2),
            vk::DescriptorPoolSize(vk::DescriptorType::eStorageBufferDynamic, 2),
            vk::DescriptorPoolSize(vk::DescriptorType::eInputAttachment, 100)
        };
	    descriptorPool = device->createDescriptorPoolUnique(vk::DescriptorPoolCreateInfo(vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet,
	    		40000, pool_sizes));

	    constexpr const char *PipelineSection = "validate";
	    constexpr const char *PipelineKey = "vkPipelineCache";

	    std::string cachePath = hostfs::getShaderCachePath("vulkan_pipeline.cache");
	    bool pipelineCacheCorrupted = config::loadBool(PipelineSection, PipelineKey, false);
	    if (pipelineCacheCorrupted) {
	    	flycast::unlink(cachePath.c_str());
	    	config::saveBool(PipelineSection, PipelineKey, false);
	    }
	    FILE *f = nowide::fopen(cachePath.c_str(), "rb");
	    if (f == nullptr)
	    	pipelineCache = device->createPipelineCacheUnique(vk::PipelineCacheCreateInfo());
	    else
	    {
	    	std::fseek(f, 0, SEEK_END);
	    	size_t cacheSize = std::ftell(f);
	    	std::fseek(f, 0, SEEK_SET);
	    	u8 *cacheData = new u8[cacheSize];
	    	if (std::fread(cacheData, 1, cacheSize, f) != cacheSize)
	    		cacheSize = 0;
	    	std::fclose(f);
    		// if this is still true in the next init, it means the cache file is corrupted
    		config::saveBool(PipelineSection, PipelineKey, true);
	    	try {
	    		pipelineCache = device->createPipelineCacheUnique(vk::PipelineCacheCreateInfo(vk::PipelineCacheCreateFlags(), cacheSize, cacheData));
	    		INFO_LOG(RENDERER, "Vulkan pipeline cache loaded from %s: %zd bytes", cachePath.c_str(), cacheSize);
	    	}
	    	catch (const vk::SystemError& err) {
	    		WARN_LOG(RENDERER, "Error loading pipeline cache: %s", err.what());
	    		pipelineCache = device->createPipelineCacheUnique(vk::PipelineCacheCreateInfo());
	    		flycast::unlink(cachePath.c_str());
	    	}
    		delete [] cacheData;
    		config::saveBool(PipelineSection, PipelineKey, false);
	    }
	    allocator.Init(physicalDevice, *device, *instance);

	    shaderManager = std::make_unique<ShaderManager>();
	    quadPipeline = std::make_unique<QuadPipeline>(true, false);
	    quadPipelineWithAlpha = std::make_unique<QuadPipeline>(false, false);
	    quadDrawer = std::make_unique<QuadDrawer>();
	    quadRotatePipeline = std::make_unique<QuadPipeline>(true, true);
	    quadRotateDrawer = std::make_unique<QuadDrawer>();
	    shaderChain = std::make_unique<VulkanShaderChain>();

		vk::PhysicalDeviceProperties props = physicalDevice.getProperties();
		driverName = (const char *)props.deviceName;
#ifdef __APPLE__
		driverVersion = std::to_string(VK_API_VERSION_MAJOR(props.apiVersion)) + "."
				+ std::to_string(VK_API_VERSION_MINOR(props.apiVersion)) + "."
				+ std::to_string(VK_API_VERSION_PATCH(props.apiVersion)) + " MoltenVK-"
				// driverVersion = MoltenVK version, not using Vulkan apiVersion encoding
				+ std::to_string(props.driverVersion / 10000) + "."
				+ std::to_string((props.driverVersion % 10000) / 100) + "."
				+ std::to_string(props.driverVersion % 100);
#else
		driverVersion = std::to_string(VK_API_VERSION_MAJOR(props.driverVersion)) + "."
				+ std::to_string(VK_API_VERSION_MINOR(props.driverVersion)) + "."
				+ std::to_string(VK_API_VERSION_PATCH(props.driverVersion));
#endif

		CreateSwapChain();

		return true;
	}
	catch (const vk::SystemError& err)
	{
		ERROR_LOG(RENDERER, "Vulkan error: %s", err.what());
	}
	catch (const InvalidVulkanContext&)
	{
	}
	catch (...)
	{
		ERROR_LOG(RENDERER, "Unknown error");
	}
	return false;
}

void VulkanContext::CreateSwapChain()
{
	try
	{
		device->waitIdle();
#ifdef HOLLYCAST_HAVE_REMOTE_PLAY
		ResetRemotePlayCapture();
#endif

		if (!drawFences.empty())
		{
			std::vector<vk::Fence> allFences = vk::uniqueToRaw(drawFences);
			vk::Result res = device->waitForFences(allFences, true, UINT64_MAX);
			if (res != vk::Result::eSuccess)
				WARN_LOG(RENDERER, "VulkanContext::CreateSwapChain: waitForFences failed %d", (int)res);
		}
		inFlightObjects.clear();
		ResetGpuTiming();
		overlay->Term();
		framebuffers.clear();
		drawFences.clear();
		imageAcquiredSemaphores.clear();
		renderCompleteSemaphores.clear();
		commandBuffers.clear();
		commandPools.clear();
		for (auto& img : imageViews)
			img.reset();
		rendering = false;
		renderDone = false;

		// Determine surface format and color-space
		std::vector<vk::SurfaceFormatKHR> surfaceFormats = physicalDevice.getSurfaceFormatsKHR(GetSurface());

		// Prefer a non-sRGB image format
		std::stable_partition(surfaceFormats.begin(), surfaceFormats.end(),
			[](const vk::SurfaceFormatKHR& surfaceFormat) -> bool
			{
				return std::string_view("SRGB").compare(vk::componentNumericFormat(surfaceFormat.format, 0)) != 0;
			}
		);

		// Prefer an sRGB presentation color-space
		std::stable_partition(surfaceFormats.begin(), surfaceFormats.end(),
			[](const vk::SurfaceFormatKHR& surfaceFormat) -> bool
			{
				return surfaceFormat.colorSpace == vk::ColorSpaceKHR::eSrgbNonlinear;
			}
		);

		// Top of the list is the best candidate surface format/color-space
		const vk::SurfaceFormatKHR& targetSurfaceFormat = surfaceFormats[0];
		presentFormat = targetSurfaceFormat.format;

		int tries = 0;
		do {
			vk::SurfaceCapabilitiesKHR surfaceCapabilities = physicalDevice.getSurfaceCapabilitiesKHR(GetSurface());
			DEBUG_LOG(RENDERER, "Surface capabilities: %d x %d, %s, image count: %d - %d", surfaceCapabilities.currentExtent.width, surfaceCapabilities.currentExtent.height,
					vk::to_string(surfaceCapabilities.currentTransform).c_str(), surfaceCapabilities.minImageCount, surfaceCapabilities.maxImageCount);
			vk::Extent2D swapchainExtent;
			if (surfaceCapabilities.currentExtent.width == std::numeric_limits<uint32_t>::max())
			{
				// If the surface size is undefined, use the current display size
				swapchainExtent.width = std::min(std::max((u32)settings.display.width, surfaceCapabilities.minImageExtent.width), surfaceCapabilities.maxImageExtent.width);
				swapchainExtent.height = std::min(std::max((u32)settings.display.height, surfaceCapabilities.minImageExtent.height), surfaceCapabilities.maxImageExtent.height);
			}
			else
			{
				// If the surface size is defined, the swap chain size must match
				swapchainExtent = surfaceCapabilities.currentExtent;
			}
			SetWindowSize(swapchainExtent.width, swapchainExtent.height);
			resized = false;
			// Cache the requested mode even while minimized so Present does not retry every frame.
			variableRefresh = !settings.input.fastForwardMode && config::VariableRefreshRate;
			swapOnVSync = !settings.input.fastForwardMode && (config::VSync || variableRefresh);
			if (!IsValid())
				throw InvalidVulkanContext();

			// FIFO lets the presentation engine handle display timing, including VRR when available.
			vk::PresentModeKHR swapchainPresentMode = vk::PresentModeKHR::eFifo;
			// Use FIFO if VSync is enabled, otherwise use Immediate, or Mailbox if Immediate not available
			if (!swapOnVSync)
			{
				bool mailboxSupported = false;
				for (auto& presentMode : physicalDevice.getSurfacePresentModesKHR(GetSurface()))
				{
					if (presentMode == vk::PresentModeKHR::eMailbox)
						mailboxSupported = true;
					if (presentMode == vk::PresentModeKHR::eImmediate)
					{
						INFO_LOG(RENDERER, "Using immediate present mode");
						swapchainPresentMode = vk::PresentModeKHR::eImmediate;
						break;
					}
				}
				if (swapchainPresentMode == vk::PresentModeKHR::eFifo && mailboxSupported)
				{
					// prefer mailbox over FIFO if immediate isn't available
					INFO_LOG(RENDERER, "Using mailbox present mode");
					swapchainPresentMode = vk::PresentModeKHR::eMailbox;
				}
			}
#ifndef SWAPPY
			if (swapOnVSync && !variableRefresh && config::DupeFrames && settings.display.refreshRate > 60.f)
				swapInterval = settings.display.refreshRate / 60.f;
			else
#endif
				swapInterval = 1;

			vk::SurfaceTransformFlagBitsKHR preTransform = (surfaceCapabilities.supportedTransforms & vk::SurfaceTransformFlagBitsKHR::eIdentity) ? vk::SurfaceTransformFlagBitsKHR::eIdentity : surfaceCapabilities.currentTransform;
			INFO_LOG(RENDERER, "Surface capabilities: minImageCount %d maxImageCount %d swapInterval %d", surfaceCapabilities.minImageCount, surfaceCapabilities.maxImageCount, swapInterval);
#ifdef SWAPPY
			// No need to dupe frames
			u32 imageCount = 3;
#else
			u32 imageCount = 4;
#endif
			imageCount = std::max(imageCount * swapInterval, surfaceCapabilities.minImageCount);
			if (surfaceCapabilities.maxImageCount != 0)
				imageCount = std::min(imageCount, surfaceCapabilities.maxImageCount);
			vk::ImageUsageFlags usage = vk::ImageUsageFlagBits::eColorAttachment;
#ifdef HOLLYCAST_TEST_HARNESS
			// Read the composited image without depending on desktop capture.
			harnessCanCapture = static_cast<bool>(surfaceCapabilities.supportedUsageFlags & vk::ImageUsageFlagBits::eTransferSrc);
			if (harnessCanCapture)
				usage |= vk::ImageUsageFlagBits::eTransferSrc;
#endif
#if defined(TEST_AUTOMATION) || (defined(VIDEO_ROUTING) && defined(TARGET_MAC))
			// for final screenshot or Syphon
			usage |= vk::ImageUsageFlagBits::eTransferSrc;
#endif
			vk::SwapchainCreateInfoKHR swapChainCreateInfo(vk::SwapchainCreateFlagsKHR(), GetSurface(), imageCount, targetSurfaceFormat.format, targetSurfaceFormat.colorSpace,
					swapchainExtent, 1, usage, vk::SharingMode::eExclusive, 0, nullptr, preTransform, vk::CompositeAlphaFlagBitsKHR::eOpaque, swapchainPresentMode, true, nullptr);

			u32 queueFamilyIndices[2] = { graphicsQueueIndex, presentQueueIndex };
			if (graphicsQueueIndex != presentQueueIndex)
			{
				// If the graphics and present queues are from different queue families, we either have to explicitly transfer ownership of images between
				// the queues, or we have to create the swapchain with imageSharingMode as VK_SHARING_MODE_CONCURRENT
				swapChainCreateInfo.imageSharingMode = vk::SharingMode::eConcurrent;
				swapChainCreateInfo.queueFamilyIndexCount = 2;
				swapChainCreateInfo.pQueueFamilyIndices = queueFamilyIndices;
			}

			swappyvk::detachSwapchain();
			swapChain.reset();
			try {
				swapChain = device->createSwapchainKHRUnique(swapChainCreateInfo);
			}
			catch (const vk::SystemError& err)
			{
				DEBUG_LOG(RENDERER, "createSwapchainKHRUnique failed: %s", err.what());
				if (++tries > 10)
					throw InvalidVulkanContext();
			}
		}
		while (!swapChain);

		swappyvk::init(physicalDevice, *device, *swapChain);

		std::vector<vk::Image> swapChainImages = device->getSwapchainImagesKHR(*swapChain);

		imageViews.resize(swapChainImages.size());
		commandPools.reserve(swapChainImages.size());
		commandBuffers.reserve(swapChainImages.size());
		vk::ComponentMapping componentMapping(vk::ComponentSwizzle::eR, vk::ComponentSwizzle::eG, vk::ComponentSwizzle::eB, vk::ComponentSwizzle::eA);
		vk::ImageSubresourceRange subResourceRange(vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1);
		u32 imageIdx = 0;
		for (auto image : swapChainImages)
		{
			vk::ImageViewCreateInfo imageViewCreateInfo(vk::ImageViewCreateFlags(), image, vk::ImageViewType::e2D, presentFormat, componentMapping, subResourceRange);
			imageViews[imageIdx++] = device->createImageViewUnique(imageViewCreateInfo);

			// create a UniqueCommandPool to allocate a CommandBuffer from
			commandPools.push_back(device->createCommandPoolUnique(vk::CommandPoolCreateInfo(vk::CommandPoolCreateFlagBits::eTransient, graphicsQueueIndex)));

		    // allocate a CommandBuffer from the CommandPool
		    commandBuffers.push_back(std::move(device->allocateCommandBuffersUnique(vk::CommandBufferAllocateInfo(*commandPools.back(), vk::CommandBufferLevel::ePrimary, 1)).front()));
		}

	    depthFormat = findDepthFormat(physicalDevice);
		if (depthFormat == vk::Format::eUndefined) {
			SetWindowSize(0, 0);
			throw InvalidVulkanContext();
		}

		depthSamplingSupported = static_cast<bool>(physicalDevice.getFormatProperties(depthFormat).optimalTilingFeatures
				& vk::FormatFeatureFlagBits::eSampledImage);

	    // Render pass
	    vk::AttachmentDescription attachmentDescription = vk::AttachmentDescription(vk::AttachmentDescriptionFlags(), presentFormat, vk::SampleCountFlagBits::e1,
	    		vk::AttachmentLoadOp::eClear, vk::AttachmentStoreOp::eStore, vk::AttachmentLoadOp::eDontCare, vk::AttachmentStoreOp::eDontCare,
				vk::ImageLayout::eUndefined, vk::ImageLayout::ePresentSrcKHR);

	    vk::AttachmentReference colorReference(0, vk::ImageLayout::eColorAttachmentOptimal);
	    vk::SubpassDescription subpass(vk::SubpassDescriptionFlags(), vk::PipelineBindPoint::eGraphics, nullptr, colorReference,
	    		nullptr, nullptr);

	    renderPass = device->createRenderPassUnique(vk::RenderPassCreateInfo(vk::RenderPassCreateFlags(),
	    		attachmentDescription,	subpass));

	    // Framebuffers, fences, semaphores

	    framebuffers.reserve(imageViews.size());
	    drawFences.reserve(imageViews.size());
	    for (auto const& view : imageViews)
	    {
	    	framebuffers.push_back(device->createFramebufferUnique(vk::FramebufferCreateInfo(vk::FramebufferCreateFlags(), *renderPass,
	    			view.get(), width, height, 1)));
	    	drawFences.push_back(device->createFenceUnique(vk::FenceCreateInfo(vk::FenceCreateFlagBits::eSignaled)));
	    }
	    // Reacquiring an image proves presentation has consumed its semaphore.
	    renderCompleteSemaphores.reserve(imageViews.size());
	    for (unsigned i = 0; i < imageViews.size(); i++)
		renderCompleteSemaphores.push_back(device->createSemaphoreUnique(vk::SemaphoreCreateInfo()));
	    imageAcquiredSemaphores.reserve(imageViews.size() + 1);
	    for (unsigned i = 0; i < imageViews.size() + 1; i++)
	    	imageAcquiredSemaphores.push_back(device->createSemaphoreUnique(vk::SemaphoreCreateInfo()));
	    inFlightObjects.resize(imageViews.size());
	    currentSemaphore = 0;
	    quadPipeline->Init(shaderManager.get(), *renderPass, 0);
	    quadPipelineWithAlpha->Init(shaderManager.get(), *renderPass, 0);
	    stereoRightDrawer.reset();
	    quadDrawer->Init(quadPipeline.get(), true);
	    for (unsigned image = 0; image < GetSwapChainSize(); ++image)
	        quadDrawer->PrepareFrame(image);
#ifdef HOLLYCAST_HAVE_STEREO_SBS
	    stereoPresentationFailed = false;
#endif
	    quadRotatePipeline->Init(shaderManager.get(), *renderPass, 0);
	    quadRotateDrawer->Init(quadRotatePipeline.get());
	    overlay->Init(quadPipelineWithAlpha.get());

	    InitImgui();

	    currentImage = GetSwapChainSize() - 1;
	    ReInitOSD();

	    INFO_LOG(RENDERER, "Vulkan swap chain created: %d x %d, swap chain size %d", width, height, (int)imageViews.size());
	}
	catch (const vk::SystemError& err)
	{
		ERROR_LOG(RENDERER, "Vulkan error: %s", err.what());
		SetWindowSize(0, 0);
		throw InvalidVulkanContext();
	}
}

bool VulkanContext::init()
{
	std::vector<const char *> extensions;
	extensions.push_back(vk::KHRSurfaceExtensionName);
#if defined(USE_SDL)
	if (!sdl_recreate_window(SDL_WINDOW_VULKAN))
		return false;
    uint32_t extensionsCount = 0;
    SDL_Vulkan_GetInstanceExtensions((SDL_Window *)window, &extensionsCount, NULL);
    extensions.resize(extensionsCount + extensions.size());
    SDL_Vulkan_GetInstanceExtensions((SDL_Window *)window, &extensionsCount, &extensions[extensions.size() - extensionsCount]);
#elif defined(VK_USE_PLATFORM_WIN32_KHR)
    extern void CreateMainWindow();
    CreateMainWindow();
	extensions.push_back(vk::KHRWin32SurfaceExtensionName);
#elif defined(VK_USE_PLATFORM_METAL_EXT)
	extensions.push_back(vk::EXTMetalSurfaceExtensionName);
#elif defined(VK_USE_PLATFORM_XLIB_KHR)
	extensions.push_back(vk::KHRXlibSurfaceExtensionName);
#elif defined(VK_USE_PLATFORM_ANDROID_KHR)
	extensions.push_back(vk::KHRAndroidSurfaceExtensionName);
#endif
	if (!InitInstance(&extensions[0], extensions.size())) {
		term();
		return false;
	}

#if defined(USE_SDL)
    VkSurfaceKHR surface;
    if (SDL_Vulkan_CreateSurface((SDL_Window *)window, (VkInstance)*instance, &surface) == 0) {
		term();
    	return false;
    }
    this->surface.reset(vk::SurfaceKHR(surface));
	SDL_Window *sdlWin = (SDL_Window *)window;
	sdl_update_display_metrics(sdlWin, SDL_WINDOW_VULKAN);
#elif defined(VK_USE_PLATFORM_WIN32_KHR)
	vk::Win32SurfaceCreateInfoKHR createInfo(vk::Win32SurfaceCreateFlagsKHR(), GetModuleHandle(NULL), (HWND)window);
	surface = instance->createWin32SurfaceKHRUnique(createInfo);
#elif defined(VK_USE_PLATFORM_XLIB_KHR)
	vk::XlibSurfaceCreateInfoKHR createInfo(vk::XlibSurfaceCreateFlagsKHR(), (Display*)display, (Window)window);
	surface = instance->createXlibSurfaceKHRUnique(createInfo);
#elif defined(VK_USE_PLATFORM_ANDROID_KHR)
	vk::AndroidSurfaceCreateInfoKHR createInfo(vk::AndroidSurfaceCreateFlagsKHR(), (struct ANativeWindow*)window);
	surface = instance->createAndroidSurfaceKHRUnique(createInfo);
#elif defined(VK_USE_PLATFORM_METAL_EXT)
	vk::MetalSurfaceCreateInfoEXT createInfo(vk::MetalSurfaceCreateFlagsEXT(), window);
	surface = instance->createMetalSurfaceEXTUnique(createInfo);
#else
#error "Unknown Vulkan platform"
#endif
	overlay = std::make_unique<VulkanOverlay>();

	if (!InitDevice()) {
		term();
		return false;
	}

	return true;
}

bool VulkanContext::recreateSwapChainIfNeeded()
{
	if (resized || HasSurfaceDimensionChanged())
	{
		CreateSwapChain();
		lastFrameView = vk::ImageView();
		return true;
	}
	else
		return false;
}

void VulkanContext::NewFrame()
{
	recreateSwapChainIfNeeded();
	if (!IsValid())
		throw InvalidVulkanContext();
	vk::Result res = device->acquireNextImageKHR(*swapChain, UINT64_MAX, *imageAcquiredSemaphores[currentSemaphore], nullptr, &currentImage);
	if (res != vk::Result::eSuccess)
		throw InvalidVulkanContext();
	try {
		res = device->waitForFences(*drawFences[currentImage], true, UINT64_MAX);
		if (res != vk::Result::eSuccess)
			throw InvalidVulkanContext();
	} catch (const vk::SystemError& e) {
		WARN_LOG(RENDERER, "vk:SystemError: %s", e.what());
		throw FlycastException("Vulkan system error");
	}
	pollGpuTiming();
	device->resetCommandPool(*commandPools[currentImage], vk::CommandPoolResetFlagBits::eReleaseResources);
	inFlightObjects[currentImage].clear();
	vk::CommandBuffer commandBuffer = *commandBuffers[currentImage];
	commandBuffer.begin(vk::CommandBufferBeginInfo(vk::CommandBufferUsageFlagBits::eOneTimeSubmit));
	assert(!rendering);
	rendering = true;
}

void VulkanContext::BeginRenderPass()
{
	if (!IsValid())
		return;
	const std::array<vk::ClearValue, 2> clear_colors = { getBorderColor(), vk::ClearDepthStencilValue{ 0.f, 0 } };
	vk::CommandBuffer commandBuffer = *commandBuffers[currentImage];
	commandBuffer.beginRenderPass(vk::RenderPassBeginInfo(*renderPass, *framebuffers[currentImage], vk::Rect2D({0, 0}, {width, height}), clear_colors),
			vk::SubpassContents::eInline);
}

void VulkanContext::EndFrame(vk::CommandBuffer overlayCmdBuffer)
{
	if (!IsValid())
		return;
	vk::CommandBuffer commandBuffer = *commandBuffers[currentImage];
	commandBuffer.endRenderPass();
	commandBuffer.end();
	vk::PipelineStageFlags wait_stage(vk::PipelineStageFlagBits::eColorAttachmentOutput);
	std::vector<vk::CommandBuffer> allCmdBuffers;
	if (overlayCmdBuffer)
		allCmdBuffers.push_back(overlayCmdBuffer);
	allCmdBuffers.push_back(commandBuffer);
	vk::SubmitInfo submitInfo(*imageAcquiredSemaphores[currentSemaphore], wait_stage, allCmdBuffers, *renderCompleteSemaphores[currentImage]);
	device->resetFences(*drawFences[currentImage]);
#ifdef HOLLYCAST_HAVE_REMOTE_PLAY
#if defined(__ANDROID__) && defined(HOLLYCAST_HAVE_WEBRTC)
	if (encoderSurface && encoderSurface->expired())
	{
		graphicsQueue.waitIdle();
		encoderSurface.reset();
	}
#endif
	if (lastFrameView && remoteplay::capturePresentedFrame([&] { graphicsQueue.submit(submitInfo, vk::Fence{}); }))
		graphicsQueue.submit({}, *drawFences[currentImage]);
	else
#endif
		graphicsQueue.submit(submitInfo, *drawFences[currentImage]);
	currentSemaphore = (currentSemaphore + 1) % imageAcquiredSemaphores.size();
	// Both timestamps were written by earlier renderer submissions on this
	// queue. This later fence proves those writes completed without extending
	// the measured interval through presentation or unrelated RTT work.
	for (std::size_t i = 0; i < gpuTimingWaitingCount; ++i)
	{
		const std::size_t slot = (gpuTimingReadIndex + i) % GpuTimingQueryCount;
		if (gpuTimingFenceIndices[slot] < 0)
			gpuTimingFenceIndices[slot] = static_cast<int>(currentImage);
	}
	assert(rendering);
	rendering = false;
	renderDone = true;
}

void VulkanContext::pollGpuTiming()
{
#ifndef LIBRETRO
	if (!gpuTimingAvailable || !gpuTimingQueryPool)
		return;

	while (gpuTimingWaitingCount != 0)
	{
		const int fenceIndex = gpuTimingFenceIndices[gpuTimingReadIndex];
		if (fenceIndex < 0 || device->getFenceStatus(*drawFences[fenceIndex]) != vk::Result::eSuccess)
			break;

		std::array<std::uint64_t, 2> timestamps {};
		const vk::Result result = device->getQueryPoolResults(*gpuTimingQueryPool,
			static_cast<std::uint32_t>(gpuTimingReadIndex * 2), 2, sizeof(timestamps), timestamps.data(), sizeof(std::uint64_t),
			vk::QueryResultFlagBits::e64);
		if (result == vk::Result::eNotReady)
		{
			// Keep the slot until its timestamps are available. Retiring it
			// here would discard the sample and allow premature query reuse.
			break;
		}
		if (result == vk::Result::eSuccess)
		{
			// Timestamp counters wrap at the queue's valid bit width, which may
			// be narrower than the 64-bit query result even on a 64-bit host.
			const u64 ticks = (timestamps[1] - timestamps[0]) & gpuTimestampMask;
			const double nanoseconds = static_cast<double>(ticks) * gpuTimestampPeriod;
			performance_overlay::recordGpuTimingSample(
				static_cast<std::uint64_t>(nanoseconds), gpuTimingEpochs[gpuTimingReadIndex]);
		}
		else
		{
			gpuTimingAvailable = false;
			performance_overlay::setGpuTimingSupported(false);
		}
		gpuTimingFenceIndices[gpuTimingReadIndex] = -1;
		gpuTimingReadIndex = (gpuTimingReadIndex + 1) % GpuTimingQueryCount;
		--gpuTimingWaitingCount;
	}
#endif
}

void VulkanContext::BeginGpuTiming(vk::CommandBuffer commandBuffer)
{
#ifndef LIBRETRO
	if (!performance_overlay::isGpuTimingRequested())
		return;
	performance_overlay::setGpuTimingSupported(gpuTimingAvailable);
	// An unfinished pair still belongs to its recorded command buffer.
	// Renderer-error recovery discards it via ResetGpuTiming after WaitIdle;
	// a later begin must not reset queries that those commands still reference.
	if (!gpuTimingAvailable || !gpuTimingQueryPool || gpuTimingCommandBuffer || gpuTimingWaitingCount == GpuTimingQueryCount)
		return;

	const std::uint32_t firstQuery = static_cast<std::uint32_t>(gpuTimingWriteIndex * 2);
	gpuTimingEpochs[gpuTimingWriteIndex] = performance_overlay::getGpuTimingEpoch();
	commandBuffer.resetQueryPool(*gpuTimingQueryPool, firstQuery, 2);
	commandBuffer.writeTimestamp(vk::PipelineStageFlagBits::eTopOfPipe, *gpuTimingQueryPool, firstQuery);
	gpuTimingCommandBuffer = commandBuffer;
#endif
}

void VulkanContext::EndGpuTiming(vk::CommandBuffer commandBuffer)
{
#ifndef LIBRETRO
	// Direct framebuffer uploads use a different command pool. A skipped
	// begin there must not end a pair still owned by a screen render pass.
	if (!gpuTimingCommandBuffer || gpuTimingCommandBuffer != commandBuffer || !gpuTimingQueryPool)
		return;

	const std::uint32_t firstQuery = static_cast<std::uint32_t>(gpuTimingWriteIndex * 2);
	commandBuffer.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe, *gpuTimingQueryPool, firstQuery + 1);
	// The presentation fence is assigned only after the renderer command
	// buffer has been submitted. Never poll an old, still-signaled fence.
	gpuTimingFenceIndices[gpuTimingWriteIndex] = -1;
	gpuTimingWriteIndex = (gpuTimingWriteIndex + 1) % GpuTimingQueryCount;
	++gpuTimingWaitingCount;
	gpuTimingCommandBuffer = nullptr;
#endif
}

void VulkanContext::ResetGpuTiming()
{
	gpuTimingFenceIndices.fill(-1);
	gpuTimingEpochs.fill(0);
	gpuTimingReadIndex = 0;
	gpuTimingWriteIndex = 0;
	gpuTimingWaitingCount = 0;
	gpuTimingCommandBuffer = nullptr;
	performance_overlay::setGpuTimingSupported(false);
}

void VulkanContext::Present() noexcept
{
	if (renderDone)
	{
		try {
			DoSwapAutomation();
			mainui_wait_for_frame();
			vk::Result res = swappyvk::present(presentQueue, vk::PresentInfoKHR(1, &(*renderCompleteSemaphores[currentImage]), 1, &(*swapChain), &currentImage));
			if (res == vk::Result::eSuccess || res == vk::Result::eSuboptimalKHR)
				performance_overlay::recordPresentedFrame();
#if defined(VK_USE_PLATFORM_METAL_EXT) || defined(__APPLE__)
			// presentKHR lists eSuboptimalKHR as a success code so it is
			// returned rather than thrown. Treat it as a request to
			// recreate the swapchain on the next frame; otherwise the
			// surface can stay stuck in a sub-optimal configuration
			// (notably across DPI / window-resize / display-mode changes
			// and with MoltenVK on Apple platforms).
			// Restricted to Apple platforms since this is common on Android unless we use the identity
			// resolution of the screen (which is often vertical so we don't).
			if (res == vk::Result::eSuboptimalKHR)
				resized = true;
#endif
#ifndef SWAPPY
			if (lastFrameView && IsValid() && !gui_is_open() && !mainui_frame_pacing_active()
					&& swapOnVSync && !variableRefresh && config::DupeFrames)
			{
				const int interval = swapInterval * gameSwapInterval;
				for (int i = 1; i < interval && !resized; i++)
				{
					renderDone = false;
					PresentFrame(vk::Image(), lastFrameView, lastFrameSourceExtent, lastFrameSourceAR);
					// Acquisition can fail during resize, leaving no completion semaphore to wait on.
					if (!renderDone)
						break;
					res = presentQueue.presentKHR(vk::PresentInfoKHR(1, &(*renderCompleteSemaphores[currentImage]), 1, &(*swapChain), &currentImage));
					if (res == vk::Result::eSuccess || res == vk::Result::eSuboptimalKHR)
						performance_overlay::recordPresentedFrame();
					if (res == vk::Result::eSuboptimalKHR)
					{
						// Stop queuing additional dupe presents into a swap
						// chain that we are about to tear down: the extra
						// in-flight semaphores would just delay waitIdle().
						resized = true;
						break;
					}
				}
			}
#endif
		} catch (const vk::SystemError& e) {
			// Happens when resizing the window
			INFO_LOG(RENDERER, "vk::SystemError %s", e.what());
			resized = true;
			width = height = 0;
		}
		renderDone = false;
	}
	const bool useVariableRefresh = !settings.input.fastForwardMode && config::VariableRefreshRate;
	const bool useVSync = !settings.input.fastForwardMode && (config::VSync || useVariableRefresh);
	if (swapOnVSync != useVSync || variableRefresh != useVariableRefresh)
		resized = true;
	if (resized)
		try {
			CreateSwapChain();
			lastFrameView = vk::ImageView();
		} catch (const InvalidVulkanContext&) {
		}
}

static vk::Rect2D getPresentRect(int outputWidth, int outputHeight, float aspectRatio, bool includeBorders = false)
{
	const int topInset = std::clamp(getScaledTopInset(), 0, outputHeight);
	int drawableWidth = outputWidth;
	int drawableHeight = outputHeight - topInset;
	if (SettingsNew::shaderLiveTuneActive()) {
		const auto layout = SettingsNew::shaderPreviewLayout(outputWidth, outputHeight, topInset);
		drawableWidth = layout.gameWidth;
		drawableHeight = layout.gameHeight;
	}
	int dx = 0;
	int dy = 0;
	if (!includeBorders)
		getWindowboxDimensions(drawableWidth, drawableHeight, aspectRatio, dx, dy, config::Rotate90);
	return vk::Rect2D(vk::Offset2D(dx, dy + topInset),
			vk::Extent2D(drawableWidth - dx * 2, drawableHeight - dy * 2));
}

static std::array<float, 2> stereoEyeClamp(u32 packedWidth, unsigned eye)
{
	// Clamp only samples that would reach the other eye. Keep the quad's UVs unchanged.
	const float halfTexel = 0.5f / packedWidth;
	return { eye * 0.5f + halfTexel, (eye + 1) * 0.5f - halfTexel };
}

void VulkanContext::DrawFrame(vk::ImageView imageView, const vk::Extent2D& extent, float aspectRatio,
		bool presentationTransformApplied, bool fullPresentation, bool precomposed)
{
	const bool packed = lastFrameStereoSource == StereoSource::Packed;
#ifdef HOLLYCAST_HAVE_STEREO_SBS
	PrepareStereoPresentation();
	if (LastFrameIsStereoSbs())
	{
		DrawStereoFrame(imageView, extent, aspectRatio, packed);
		return;
	}
#endif
#ifdef HOLLYCAST_HAVE_STEREO_SBS
	ClearMouseStereoViewport();
#endif
	const vk::Rect2D contentRect = getPresentRect(width, height, aspectRatio);
	const vk::Rect2D presentRect = fullPresentation ? getPresentRect(width, height, aspectRatio, true) : contentRect;
	const u32 sourceWidth = packed ? extent.width / 2 : extent.width;
	if (sourceWidth == 0 || extent.height == 0 || presentRect.extent.width == 0 || presentRect.extent.height == 0)
		return;
	const float u1 = packed ? 0.5f : 1.f;
	QuadVertex vtx[4] {
		{ -1, -1, 0, 0, 0 },
		{  1, -1, 0, u1, 0 },
		{ -1,  1, 0, 0, 1 },
		{  1,  1, 0, u1, 1 },
	};
	if (!precomposed) {
		float shiftX, shiftY;
		getVideoShift(shiftX, shiftY);
		// The guest shift is relative to the source image and follows its rotation.
		shiftX /= sourceWidth;
		shiftY /= extent.height;
		if (presentationTransformApplied && config::Rotate90) {
			const float sourceShiftX = shiftX;
			shiftX = shiftY;
			shiftY = -sourceShiftX;
		}
		if (fullPresentation) {
			shiftX *= static_cast<float>(contentRect.extent.width) / presentRect.extent.width;
			shiftY *= static_cast<float>(contentRect.extent.height) / presentRect.extent.height;
		}
		vtx[0].x = vtx[2].x = -1.f + shiftX * 2.f;
		vtx[1].x = vtx[3].x = vtx[0].x + 2;
		vtx[0].y = vtx[1].y = -1.f + shiftY * 2.f;
		vtx[2].y = vtx[3].y = vtx[0].y + 2;
	}

	vk::CommandBuffer commandBuffer = GetCurrentCommandBuffer();

	static const float scopeColor[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	CommandBufferDebugScope _(commandBuffer, "DrawFrame", scopeColor);

	const bool rotate = precomposed ? lastFramePrecomposedRotation : config::Rotate90.get();
	const bool rotateAtPresentation = rotate && !presentationTransformApplied;
	if (rotateAtPresentation)
		quadRotatePipeline->BindPipeline(commandBuffer);
	else
		quadPipeline->BindPipeline(commandBuffer);

#ifndef LIBRETRO
	performance_overlay::recordOutputViewport(presentRect.extent.width, presentRect.extent.height);
#endif
	vk::Viewport viewport(static_cast<float>(presentRect.offset.x), static_cast<float>(presentRect.offset.y),
			static_cast<float>(presentRect.extent.width), static_cast<float>(presentRect.extent.height));
	commandBuffer.setViewport(0, viewport);
	commandBuffer.setScissor(0, presentRect);
	const bool nearest = !config::LinearInterpolation;
	const auto uClamp = packed && !nearest ? stereoEyeClamp(extent.width, 0) : QuadDrawer::UnclampedU;
	(rotateAtPresentation ? *quadRotateDrawer : *quadDrawer).Draw(commandBuffer, imageView, vtx, nearest, nullptr, uClamp);
}

#ifdef HOLLYCAST_HAVE_STEREO_SBS
bool VulkanContext::CanPresentStereoSbs() const
{
	return !stereoAllocationFailed && CanRenderStereoSbs();
}

void VulkanContext::PrepareStereoPresentation()
{
	if (!config::StereoSbs)
	{
		stereoPresentationFailed = false;
		return;
	}
	if (stereoRightDrawer || !IsValid() || !LastFrameIsStereoSbs())
		return;

	try
	{
		// Finish all optional allocations before recording either eye. Keep the
		// always-available left drawer intact so the current image can fall back.
		auto right = std::make_unique<QuadDrawer>();
		right->Init(quadPipeline.get(), true);
		for (unsigned image = 0; image < GetSwapChainSize(); ++image)
			right->PrepareFrame(image);
		stereoRightDrawer = std::move(right);
	}
	catch (const vk::SystemError& e)
	{
		const auto result = static_cast<vk::Result>(e.code().value());
		if (result != vk::Result::eErrorOutOfDeviceMemory && result != vk::Result::eErrorOutOfHostMemory
				&& result != vk::Result::eErrorOutOfPoolMemory && result != vk::Result::eErrorFragmentedPool)
			throw;
		stereoPresentationFailed = true;
		WARN_LOG(RENDERER, "Vulkan stereo presentation allocation failed, using mono: %s", e.what());
	}
	catch (const std::bad_alloc&)
	{
		stereoPresentationFailed = true;
		WARN_LOG(RENDERER, "Vulkan stereo presentation allocation failed, using mono");
	}
}

bool VulkanContext::CanRenderStereoSbs() const
{
	if (stereoPresentationFailed || config::RendererType.get() != RenderType::Vulkan
			|| !stereo_sbs::requested(RenderType::Vulkan) || postprocess::hasConfiguredShaderSelection()
			|| SettingsNew::shaderLiveTuneActive())
		return false;
	const auto limits = physicalDevice.getProperties().limits;
	return stereoSceneWidth <= std::min(limits.maxFramebufferWidth, limits.maxImageDimension2D) / 2;
}
#endif

bool VulkanContext::LastFrameIsStereoSbs() const
{
#ifdef HOLLYCAST_HAVE_STEREO_SBS
	return lastFrameStereoSource != StereoSource::None && CanPresentStereoSbs();
#else
	return false;
#endif
}

void VulkanContext::DrawStereoFrame(vk::ImageView imageView, const vk::Extent2D& extent, float aspectRatio, bool packed)
{
	const u32 sourceWidth = packed ? extent.width / 2 : extent.width;
	if (sourceWidth == 0 || extent.height == 0)
		return;
	const int topInset = getScaledTopInset();
	const float displayAspect = stereo_sbs::nativeFullEyeAspect(true, width, height, topInset);
	const float gameAspect = displayAspect <= 0.f ? aspectRatio
			: packed ? getOutputFramebufferAspectRatio(displayAspect) : getDCFramebufferAspectRatio(displayAspect);
	const Rect eyeRect = stereo_sbs::eyeRectangle(0, width, height, topInset, gameAspect);
	if (eyeRect.size.x <= 0 || eyeRect.size.y <= 0)
		return;
	vk::Rect2D rect(vk::Offset2D(eyeRect.origin.x, eyeRect.origin.y),
			vk::Extent2D(eyeRect.size.x, eyeRect.size.y));

	float shiftX, shiftY;
	stereo_sbs::getVideoShift(shiftX, shiftY, displayAspect, packed);
	shiftX *= 2.f / sourceWidth;
	shiftY *= 2.f / extent.height;
	const bool nearest = !config::LinearInterpolation;

	vk::CommandBuffer commandBuffer = GetCurrentCommandBuffer();
	quadPipeline->BindPipeline(commandBuffer);
#ifndef LIBRETRO
	performance_overlay::recordOutputViewport(width / 2 * 2, rect.extent.height);
#endif
	const bool swapEyes = config::StereoSwapEyes;
	for (unsigned eye = 0; eye < 2; ++eye)
	{
		const unsigned sourceEye = swapEyes ? 1 - eye : eye;
		const float u0 = packed ? sourceEye * 0.5f : 0.f;
		const float u1 = packed ? (sourceEye + 1) * 0.5f : 1.f;
		const auto uClamp = packed && !nearest ? stereoEyeClamp(extent.width, sourceEye) : QuadDrawer::UnclampedU;
		QuadVertex vertices[4] {
			{ -1.f + shiftX, -1.f + shiftY, 0.f, u0, 0.f },
			{  1.f + shiftX, -1.f + shiftY, 0.f, u1, 0.f },
			{ -1.f + shiftX,  1.f + shiftY, 0.f, u0, 1.f },
			{  1.f + shiftX,  1.f + shiftY, 0.f, u1, 1.f },
		};
		commandBuffer.setViewport(0, vk::Viewport(static_cast<float>(rect.offset.x), static_cast<float>(rect.offset.y),
				static_cast<float>(rect.extent.width), static_cast<float>(rect.extent.height)));
		commandBuffer.setScissor(0, rect);
		(eye == 0 ? *quadDrawer : *stereoRightDrawer).Draw(commandBuffer, imageView, vertices, nearest, nullptr, uClamp);
		rect.offset.x += width / 2;
	}
#ifdef HOLLYCAST_HAVE_STEREO_SBS
	const Rect rightEyeRect {eyeRect.origin + glm::ivec2(width / 2, 0), eyeRect.size};
	SetMouseStereoViewport(width, height, eyeRect, rightEyeRect, shiftX * 0.5f, shiftY * 0.5f, packed, displayAspect);
#endif
}

void VulkanContext::WaitIdle() const
{
	try {
		graphicsQueue.waitIdle();
	} catch (const vk::Error &err) {
		WARN_LOG(RENDERER, "WaitIdle: %s", err.what());
	}
}

vk::CommandBuffer VulkanContext::PrepareOverlay(bool vmu, bool crosshair)
{
	return overlay->Prepare(*commandPools[GetCurrentImageIndex()], vmu, crosshair);
}

void VulkanContext::DrawOverlay(float scaling, bool vmu, bool crosshair)
{
	if (!IsValid())
		return;

	const vk::Extent2D extent(width, height);
	const vk::CommandBuffer commandBuffer = GetCurrentCommandBuffer();
	if (LastFrameIsStereoSbs())
	{
		// Both eyes use the same overlay textures and quad vertices. Update each
		// Vulkan descriptor only once before either draw is submitted.
		for (unsigned eye = 0; eye < 2; ++eye)
			if (const auto layout = getStereoOverlayLayout(eye, width, height))
				overlay->Draw(commandBuffer, extent, scaling, vmu, crosshair, &*layout, eye == 0);
	}
	else
		overlay->Draw(commandBuffer, extent, scaling, vmu, crosshair);
}

extern Renderer *renderer;

bool VulkanContext::ShouldPreserveSceneDepth() const
{
	return shaderChain && CanSampleDepth() && !config::EmulateFramebuffer
			&& postprocess::hasConfiguredShaderSelection();
}

bool VulkanContext::HikaruShaderNeedsSceneDepth() const
{
	return shaderChain && shaderChain->needsSceneDepth();
}

void VulkanContext::PresentFrame(vk::Image image, vk::ImageView imageView, const vk::Extent2D& extent, float aspectRatio,
		vk::Image depthImage, vk::ImageView depthView, bool hikaru, vk::ImageAspectFlags depthAspects, StereoSource stereoSource) noexcept
{
	lastFrameView = imageView;
	lastFrameSourceExtent = extent;
	lastFrameSourceAR = aspectRatio;
	if (image || !imageView)
		lastFrameStereoSource = stereoSource;
	bool presentationTransformApplied = image ? false : lastFramePresentationTransformApplied;
	bool fullPresentation = image ? false : lastFrameFullPresentation;
	// With shaders or preview active, Hikaru has already composed the display canvas.
	const bool precomposed = image
			? hikaru && (postprocess::hasConfiguredShaderSelection() || SettingsNew::shaderLiveTuneActive())
			: lastFramePrecomposed;
	const bool rotate = !image && precomposed ? lastFramePrecomposedRotation : config::Rotate90.get();
	const float displayAspectRatio = rotate ? 1.f / aspectRatio : aspectRatio;

	if (imageView && IsValid())
	{
		try {
			NewFrame();
#ifdef HOLLYCAST_HAVE_STEREO_SBS
			PrepareStereoPresentation();
#endif
			bool processed = false;
			vk::Extent2D drawExtent = image ? extent : lastFrameExtent;
			if (image && shaderChain && stereoSource != StereoSource::Packed && !LastFrameIsStereoSbs()) {
				vk::ImageView processedView;
				const vk::Rect2D presentRect = getPresentRect(width, height, aspectRatio);
				const vk::Rect2D fullRect = getPresentRect(width, height, aspectRatio, true);
				postprocess::ShaderFrameInfo shaderFrame { static_cast<int>(extent.width), static_cast<int>(extent.height),
						static_cast<int>(presentRect.extent.width), static_cast<int>(presentRect.extent.height),
						static_cast<uint32_t>(FrameCount), rotate, displayAspectRatio };
				shaderFrame.presentation = { static_cast<int>(fullRect.extent.width), static_cast<int>(fullRect.extent.height),
						presentRect.offset.x - fullRect.offset.x, presentRect.offset.y - fullRect.offset.y,
						shaderFrame.viewportWidth, shaderFrame.viewportHeight,
						{ VO_BORDER_COL.red(), VO_BORDER_COL.green(), VO_BORDER_COL.blue(), 1.f } };
				processed = shaderChain->render(image, imageView, extent,
						shaderFrame, processedView,
						presentationTransformApplied, depthImage, depthView, depthAspects);
				fullPresentation = processed && shaderChain->startsInDisplaySpace() && shaderFrame.presentation.hasBorders();
				if (processed)
				{
					imageView = processedView;
					lastFrameStereoSource = StereoSource::None;
				}
				if (processed && presentationTransformApplied)
					drawExtent = fullPresentation ? fullRect.extent : presentRect.extent;
			}
			lastFrameView = imageView;
			lastFrameExtent = drawExtent;
			lastFrameAR = presentationTransformApplied
					? static_cast<float>(drawExtent.width) / drawExtent.height
					: precomposed ? displayAspectRatio : aspectRatio;
			lastFramePresentationTransformApplied = presentationTransformApplied;
			lastFrameFullPresentation = fullPresentation;
			lastFramePrecomposed = precomposed;
			lastFramePrecomposedRotation = precomposed && rotate;
			auto overlayCmdBuffer = PrepareOverlay(config::FloatVMUs, true);
			gui_draw_osd();
			if (GetVendorID() == VulkanContext::VENDOR_NVIDIA && image && !processed)
			{
				vk::ImageMemoryBarrier barrier(
						vk::AccessFlagBits::eColorAttachmentWrite,
				        vk::AccessFlagBits::eShaderRead,
				        vk::ImageLayout::eShaderReadOnlyOptimal,
				        vk::ImageLayout::eShaderReadOnlyOptimal,
				        vk::QueueFamilyIgnored,
				        vk::QueueFamilyIgnored,
				        image,
				        vk::ImageSubresourceRange(vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1));
				GetCurrentCommandBuffer().pipelineBarrier(
						vk::PipelineStageFlagBits::eColorAttachmentOutput,
						vk::PipelineStageFlagBits::eFragmentShader,
						{},
						nullptr, nullptr,
						barrier
				);
			}
			BeginRenderPass();

			if (lastFrameView) // Might have been nullified if swap chain recreated
				DrawFrame(imageView, extent, aspectRatio, presentationTransformApplied, fullPresentation, precomposed);

			DrawOverlay(settings.display.uiScale, config::FloatVMUs, true);
			imguiDriver->renderDrawData(ImGui::GetDrawData(), false);
			EndFrame(overlayCmdBuffer);
			static_cast<BaseVulkanRenderer*>(renderer)->RenderVideoRouting();

		} catch (const InvalidVulkanContext&) {
			// Re-create swap chain
			resized = true;
		}
	}
}

void VulkanContext::PresentLastFrame()
{
	if (lastFrameView && IsValid())
		DrawFrame(lastFrameView, lastFrameSourceExtent, lastFrameSourceAR,
				lastFramePresentationTransformApplied, lastFrameFullPresentation, lastFramePrecomposed);
}

void VulkanContext::term()
{
	lastFrameView = nullptr;
	if (device && graphicsQueue)
		WaitIdle();
#ifdef SWAPPY
	// Swappy's present semaphores belong to the present queue, which can be separate.
	if (device && presentQueue && presentQueue != graphicsQueue)
	{
		try {
			presentQueue.waitIdle();
		} catch (const vk::Error& err) {
			WARN_LOG(RENDERER, "VulkanContext::term: present queue waitIdle failed: %s", err.what());
		}
	}
#endif
#ifdef HOLLYCAST_HAVE_REMOTE_PLAY
	ResetRemotePlayCapture();
#endif
	if (device && !drawFences.empty())
	{
		std::vector<vk::Fence> allFences = vk::uniqueToRaw(drawFences);
		try {
			vk::Result res = device->waitForFences(allFences, true, UINT64_MAX);
			if (res != vk::Result::eSuccess)
				INFO_LOG(RENDERER, "VulkanContext::term: waitForFences failed %d", (int)res);
		} catch (const vk::SystemError& e) {
		}
	}
	inFlightObjects.clear();
	imguiDriver.reset();
	if (device && pipelineCache)
	{
		std::vector<u8> cacheData = device->getPipelineCacheData(*pipelineCache);
		if (!cacheData.empty())
		{
			std::string cachePath = hostfs::getShaderCachePath("vulkan_pipeline.cache");
			FILE *f = nowide::fopen(cachePath.c_str(), "wb");
			if (f != nullptr)
			{
				(void)std::fwrite(&cacheData[0], 1, cacheData.size(), f);
				std::fclose(f);
			}
		}
	}
	overlay.reset();
	gpuTimingQueryPool.reset();
	ResetGpuTiming();
	gpuTimingAvailable = false;
	ShaderCompiler::Term();
	swappyvk::detachSwapchain();
	swapChain.reset();
	imageViews.clear();
	framebuffers.clear();
	renderPass.reset();
	quadDrawer.reset();
	stereoRightDrawer.reset();
	quadPipeline.reset();
	quadPipelineWithAlpha.reset();
	quadRotateDrawer.reset();
	quadRotatePipeline.reset();
	shaderChain.reset();
	shaderManager.reset();
	descriptorPool.reset();
	commandBuffers.clear();
	commandPools.clear();
	imageAcquiredSemaphores.clear();
	renderCompleteSemaphores.clear();
	drawFences.clear();
	allocator.Term();
#ifndef USE_SDL
	surface.reset();
#else
	if (instance && surface)
		instance->destroySurfaceKHR(surface.release());
#endif
	pipelineCache.reset();
	swappyvk::detachDevice();
	device.reset();
#ifdef VK_DEBUG
#ifndef __ANDROID__
	debugUtilsMessenger.reset();
#else
	debugReportCallback.reset();
#endif
#endif
	instance.reset();
#if defined(__ANDROID__) && HOST_CPU == CPU_ARM64
	unloadVulkanDriver();
#endif
}

void VulkanContext::DoSwapAutomation()
{
#ifdef TEST_AUTOMATION
	extern bool do_screenshot;

	if (do_screenshot)
	{
		bool supportsBlit = true;
		vk::FormatProperties properties;
		physicalDevice.getFormatProperties(presentFormat, &properties);
		if (!(properties.optimalTilingFeatures & vk::FormatFeatureFlagBits::eBlitSrc))
			supportsBlit = false;
		physicalDevice.getFormatProperties(vk::Format::eR8G8B8A8Unorm, &properties);
		if (!(properties.linearTilingFeatures & vk::FormatFeatureFlagBits::eBlitDst))
			supportsBlit = false;

		{
			vk::Image srcImage = device->getSwapchainImagesKHR(*swapChain)[currentImage];

			vk::ImageCreateInfo imageCreateInfo(vk::ImageCreateFlags(), vk::ImageType::e2D, vk::Format::eR8G8B8A8Unorm,
					vk::Extent3D(width, height, 1), 1, 1,
					vk::SampleCountFlagBits::e1, vk::ImageTiling::eLinear, vk::ImageUsageFlagBits::eTransferDst,
					vk::SharingMode::eExclusive, nullptr, vk::ImageLayout::eUndefined);
			vk::UniqueImage dstImage = device->createImageUnique(imageCreateInfo);

			vk::MemoryRequirements memReq = device->getImageMemoryRequirements(*dstImage);
			u32 memoryType = findMemoryType(physicalDevice.getMemoryProperties(), memReq.memoryTypeBits,
					vk::MemoryPropertyFlagBits::eHostCoherent | vk::MemoryPropertyFlagBits::eHostVisible);
			vk::UniqueDeviceMemory deviceMemory = device->allocateMemoryUnique(vk::MemoryAllocateInfo(memReq.size, memoryType));
			device->bindImageMemory(dstImage.get(), *deviceMemory, 0);

			vk::UniqueCommandBuffer cmdBuffer = std::move(device->allocateCommandBuffersUnique(
					vk::CommandBufferAllocateInfo(*commandPools.back(), vk::CommandBufferLevel::ePrimary, 1)).front());
			cmdBuffer->begin(vk::CommandBufferBeginInfo(vk::CommandBufferUsageFlagBits::eOneTimeSubmit));

			// Transition destination image to transfer destination layout
			vk::ImageMemoryBarrier barrier(vk::AccessFlags(), vk::AccessFlagBits::eTransferWrite,
					vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferDstOptimal,
					vk::QueueFamilyIgnored, vk::QueueFamilyIgnored,
					*dstImage, vk::ImageSubresourceRange(vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1));
			cmdBuffer->pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eTransfer,
					vk::DependencyFlags(), nullptr, nullptr, barrier);
			// Transition swapchain image from present to transfer source layout
			barrier = vk::ImageMemoryBarrier(vk::AccessFlagBits::eMemoryRead, vk::AccessFlagBits::eTransferRead,
								vk::ImageLayout::ePresentSrcKHR, vk::ImageLayout::eTransferSrcOptimal,
								vk::QueueFamilyIgnored, vk::QueueFamilyIgnored,
								srcImage, vk::ImageSubresourceRange(vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1));
			cmdBuffer->pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eTransfer,
								vk::DependencyFlags(), nullptr, nullptr, barrier);

			if (supportsBlit)
			{
				vk::Offset3D blitSize(width, height, 1);
				vk::ImageBlit imageBlit(
						vk::ImageSubresourceLayers(vk::ImageAspectFlagBits::eColor, 0, 0, 1), { vk::Offset3D(), blitSize },
						vk::ImageSubresourceLayers(vk::ImageAspectFlagBits::eColor, 0, 0, 1), { vk::Offset3D(), blitSize });
				cmdBuffer->blitImage(srcImage, vk::ImageLayout::eTransferSrcOptimal, *dstImage, vk::ImageLayout::eTransferDstOptimal,
						imageBlit, vk::Filter::eNearest);
			}
			else
			{
				vk::ImageCopy imageCopy(vk::ImageSubresourceLayers(vk::ImageAspectFlagBits::eColor, 0, 0, 1), vk::Offset3D(),
						vk::ImageSubresourceLayers(vk::ImageAspectFlagBits::eColor, 0, 0, 1), vk::Offset3D(), { width, height, 1 });
				cmdBuffer->copyImage(srcImage, vk::ImageLayout::eTransferSrcOptimal, *dstImage, vk::ImageLayout::eTransferDstOptimal,
										imageCopy);
			}
			// Transition destination image to general layout, which is the required layout for mapping the image memory later on
			barrier = vk::ImageMemoryBarrier(vk::AccessFlagBits::eTransferWrite, vk::AccessFlagBits::eMemoryRead,
											vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eGeneral,
											vk::QueueFamilyIgnored, vk::QueueFamilyIgnored,
											*dstImage, vk::ImageSubresourceRange(vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1));
			cmdBuffer->pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eTransfer,
					vk::DependencyFlags(), nullptr, nullptr, barrier);
			// Transition back the swap chain image after the blit is done
			barrier = vk::ImageMemoryBarrier(vk::AccessFlagBits::eTransferRead, vk::AccessFlagBits::eMemoryRead,
											vk::ImageLayout::eTransferSrcOptimal, vk::ImageLayout::ePresentSrcKHR,
											vk::QueueFamilyIgnored, vk::QueueFamilyIgnored,
											srcImage, vk::ImageSubresourceRange(vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1));
			cmdBuffer->pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eTransfer,
					vk::DependencyFlags(), nullptr, nullptr, barrier);
			cmdBuffer->end();
			vk::PipelineStageFlags wait_stage = vk::PipelineStageFlagBits::eColorAttachmentOutput;
			vk::SubmitInfo submitInfo(nullptr, nullptr, cmdBuffer.get(), nullptr);
			graphicsQueue.submit(submitInfo, nullptr);
			graphicsQueue.waitIdle();

			vk::ImageSubresource subresource(vk::ImageAspectFlagBits::eColor, 0, 0);
			vk::SubresourceLayout subresourceLayout;
			device->getImageSubresourceLayout(*dstImage, &subresource, &subresourceLayout);

			u8* img = (u8*)device->mapMemory(*deviceMemory, 0, vk::WholeSize);
			img += subresourceLayout.offset;

			u8 *end = img + settings.display.width * settings.display.height * 4;
			if (!supportsBlit && presentFormat == vk::Format::eB8G8R8A8Unorm)
			{
				for (u8 *p = img; p < end; p += 4)
				{
					u8 b = p[0];
					p[0] = p[2];
					p[2] = b;
					p[3] = 0xff;
				}
			}
			else
			{
				for (u8 *p = img; p < end; p += 4)
					p[3] = 0xff;
			}
			dump_screenshot(img, settings.display.width, settings.display.height, true, subresourceLayout.rowPitch, false);

			device->unmapMemory(*deviceMemory);
		}
		rend_term_renderer();
		dc_exit();
		flycast_term();
		exit(0);
	}
#endif
}

bool VulkanContext::HasSurfaceDimensionChanged() const
{
	vk::SurfaceCapabilitiesKHR surfaceCapabilities =
			physicalDevice.getSurfaceCapabilitiesKHR(GetSurface());
	vk::Extent2D swapchainExtent;
	if (surfaceCapabilities.currentExtent.width == std::numeric_limits<uint32_t>::max())
	{
		// If the surface size is undefined, the size is set to the size of the images requested.
		swapchainExtent.width = std::min(
				std::max(width, surfaceCapabilities.minImageExtent.width),
				surfaceCapabilities.maxImageExtent.width);
		swapchainExtent.height = std::min(
				std::max(height, surfaceCapabilities.minImageExtent.height),
				surfaceCapabilities.maxImageExtent.height);
	}
	else
	{
		// If the surface size is defined, the swap chain size must match
		swapchainExtent = surfaceCapabilities.currentExtent;
	}
	return width != swapchainExtent.width || height != swapchainExtent.height;
}

void VulkanContext::SetWindowSize(u32 width, u32 height)
{
	if (width != this->width || height != this->height)
	{
		this->width = width;
		this->height = height;
		// When the window is minimized, it can happen that the max surface dimension is 0,0
		// In this case, the context becomes invalid but we keep the previous
		// dimensions to not confuse the renderer and imgui
		if (width != 0)
			settings.display.width = width;

		if (height != 0)
			settings.display.height = height;

		resize();
	}
}

void VulkanContext::Create(void *window, void *display) {
	new VulkanContext(window, display);
}

// Own everything referenced by the readback submission until its fence signals.
struct VulkanContext::FrameReadback
{
	FrameReadback(VulkanContext& context, int width, int height, vk::Format imageFormat, bool rotate)
		: width(width), height(height), rotate(rotate), nativeRgb8(imageFormat == vk::Format::eR8G8B8Unorm),
		  attachment(context.physicalDevice, *context.device), pipeline(true, rotate)
	{
		const auto& device = context.device;
		const auto usage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferSrc;
		attachment.Init(width, height, imageFormat, usage, "frame readback");
		// render pass
		vk::AttachmentDescription attachmentDescription = vk::AttachmentDescription(vk::AttachmentDescriptionFlags(), imageFormat, vk::SampleCountFlagBits::e1,
				vk::AttachmentLoadOp::eClear, vk::AttachmentStoreOp::eStore, vk::AttachmentLoadOp::eDontCare, vk::AttachmentStoreOp::eDontCare,
				vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferSrcOptimal);
		vk::AttachmentReference colorReference(0, vk::ImageLayout::eColorAttachmentOptimal);
		vk::SubpassDescription subpass(vk::SubpassDescriptionFlags(), vk::PipelineBindPoint::eGraphics, nullptr, colorReference,
				nullptr, nullptr);
		const vk::SubpassDependency copyDependency(0, VK_SUBPASS_EXTERNAL,
				vk::PipelineStageFlagBits::eColorAttachmentOutput, vk::PipelineStageFlagBits::eTransfer,
				vk::AccessFlagBits::eColorAttachmentWrite, vk::AccessFlagBits::eTransferRead);
		renderPass = device->createRenderPassUnique(vk::RenderPassCreateInfo({},
				attachmentDescription, subpass, copyDependency));
		const vk::ImageView view = attachment.GetImageView();
		framebuffer = device->createFramebufferUnique(vk::FramebufferCreateInfo({}, *renderPass, view, width, height, 1));
		pipeline.Init(context.shaderManager.get(), *renderPass, 0);
		drawer.Init(&pipeline);
		pool = device->createCommandPoolUnique(vk::CommandPoolCreateInfo(
				vk::CommandPoolCreateFlagBits::eTransient | vk::CommandPoolCreateFlagBits::eResetCommandBuffer,
				context.graphicsQueueIndex));
		commandBuffer = std::move(device->allocateCommandBuffersUnique(
				vk::CommandBufferAllocateInfo(*pool, vk::CommandBufferLevel::ePrimary, 1)).front());
		fence = device->createFenceUnique(vk::FenceCreateInfo());
	}

	void record(VulkanContext& context, vk::ImageView source, float u1 = 1.f,
			const std::array<float, 2>& uClamp = QuadDrawer::UnclampedU)
	{
		context.device->resetFences(*fence);
		commandBuffer->reset();
		commandBuffer->begin(vk::CommandBufferBeginInfo(vk::CommandBufferUsageFlagBits::eOneTimeSubmit));
		const vk::MemoryBarrier sourceReady(vk::AccessFlagBits::eMemoryWrite, vk::AccessFlagBits::eShaderRead);
		commandBuffer->pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
				vk::PipelineStageFlagBits::eFragmentShader, {}, sourceReady, nullptr, nullptr);
		vk::ClearValue clearValue{};
		commandBuffer->beginRenderPass(vk::RenderPassBeginInfo(*renderPass, *framebuffer, vk::Rect2D({0, 0}, {(u32)width, (u32)height}), clearValue),
				vk::SubpassContents::eInline);

		pipeline.BindPipeline(*commandBuffer);

		// Draw
		QuadVertex vtx[4] {
			{ -1, -1, 0, 0, 0 },
			{  1, -1, 0, u1, 0 },
			{ -1,  1, 0, 0, 1 },
			{  1,  1, 0, u1, 1 },
		};

		vk::Viewport viewport(0, 0, width, height);
		commandBuffer->setViewport(0, viewport);
		commandBuffer->setScissor(0, vk::Rect2D(vk::Offset2D(0, 0), vk::Extent2D(width, height)));
		drawer.Draw(*commandBuffer, source, vtx, false, nullptr, uClamp);
		commandBuffer->endRenderPass();

		// Copy back
		vk::BufferImageCopy copyRegion(0, width, height, vk::ImageSubresourceLayers(vk::ImageAspectFlagBits::eColor, 0, 0, 1), vk::Offset3D(0, 0, 0),
				vk::Extent3D(width, height, 1));
		commandBuffer->copyImageToBuffer(attachment.GetImage(), vk::ImageLayout::eTransferSrcOptimal,
				*attachment.GetBufferData()->buffer, copyRegion);

		vk::BufferMemoryBarrier bufferMemoryBarrier(
				vk::AccessFlagBits::eTransferWrite,
				vk::AccessFlagBits::eHostRead,
				vk::QueueFamilyIgnored,
				vk::QueueFamilyIgnored,
				*attachment.GetBufferData()->buffer,
				0,
				vk::WholeSize);
		commandBuffer->pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
						vk::PipelineStageFlagBits::eHost, {}, nullptr, bufferMemoryBarrier, nullptr);
		// Later graphics submissions can recycle the source after this shader read.
		commandBuffer->pipelineBarrier(vk::PipelineStageFlagBits::eFragmentShader,
				vk::PipelineStageFlagBits::eAllCommands, {}, nullptr, nullptr, nullptr);
		commandBuffer->end();
	}

	void submit(VulkanContext& context)
	{
		const vk::SubmitInfo info(nullptr, nullptr, commandBuffer.get(), nullptr);
		context.graphicsQueue.submit(info, *fence);
		pending = true;
	}

	void read(std::vector<u8>& data) const
	{
		data.resize(static_cast<size_t>(width) * height * 3);
		const auto *img = static_cast<const u8 *>(attachment.GetBufferData()->MapMemory());
		if (nativeRgb8)
		{
			// Format is already RGB, can be directly copied
			std::memcpy(data.data(), img, width * height * 3);
		}
		else
		{
			for (size_t i = 0; i < data.size(); i += 3, img += 4)
			{
				data[i] = img[0];
				data[i + 1] = img[1];
				data[i + 2] = img[2];
			}
		}
		attachment.GetBufferData()->UnmapMemory();

	}

	const int width, height;
	const bool rotate, nativeRgb8;
	bool pending = false;
	FramebufferAttachment attachment;
	vk::UniqueRenderPass renderPass;
	vk::UniqueFramebuffer framebuffer;
	QuadPipeline pipeline;
	QuadDrawer drawer;
	vk::UniqueCommandPool pool;
	vk::UniqueCommandBuffer commandBuffer;
	vk::UniqueFence fence;
};

VulkanContext::VulkanContext(void *window, void *display)
	: GraphicsContext(window, display)
{
	if (!init())
		throw FlycastException("Vulkan initialization failed");
}

VulkanContext::~VulkanContext() {
	term();
}

#ifdef HOLLYCAST_HAVE_REMOTE_PLAY
void VulkanContext::ResetRemotePlayCapture()
{
#if defined(__ANDROID__) && defined(HOLLYCAST_HAVE_WEBRTC)
	encoderSurface.reset();
#endif
	remotePlayReadback.reset();
}

vk::Extent2D VulkanContext::RemotePlayExtent(int width) const
{
	if (!lastFrameView || !(lastFrameAR > 0.f) || width <= 0)
		return {};
	const float height = width / lastFrameAR;
	if (!(height >= 1.f && height <= 4096.f))
		return {};
	return { static_cast<u32>(width), static_cast<u32>(std::lround(height)) };
}

bool VulkanContext::rotateRemotePlayFrame() const
{
	const bool rotate = lastFramePrecomposed ? lastFramePrecomposedRotation : config::Rotate90.get();
	return rotate && !lastFramePresentationTransformApplied;
}

#if defined(__ANDROID__) && defined(HOLLYCAST_HAVE_WEBRTC)
bool VulkanContext::DrawRemotePlaySurface(const std::shared_ptr<ANativeWindow>& window, vk::Extent2D extent)
{
	if (!window)
		return false;
	const bool rotate = rotateRemotePlayFrame();
	try {
		if (encoderSurface && !encoderSurface->matches(window, extent, rotate))
		{
			graphicsQueue.waitIdle();
			encoderSurface.reset();
		}
		if (!encoderSurface)
			encoderSurface = std::make_unique<VulkanEncoderSurface>(*this, *instance, graphicsQueueIndex, window,
					extent, rotate, encoderPresentFenceSupported);
		return encoderSurface->draw(graphicsQueue, lastFrameView);
	} catch (const std::exception& e) {
		WARN_LOG(RENDERER, "Vulkan encoder surface unavailable, using readback: %s", e.what());
		graphicsQueue.waitIdle();
		encoderSurface.reset();
		return false;
	}
}
#endif

bool VulkanContext::GetLastFrameForRemotePlay(std::vector<u8>& data, int& width, int& height)
{
	const auto extent = RemotePlayExtent(width);
	if (!extent.height)
		return false;
	height = extent.height;
	const bool rotateAtCapture = rotateRemotePlayFrame();

	bool captured = false;
	if (remotePlayReadback && remotePlayReadback->pending)
	{
		if (device->getFenceStatus(*remotePlayReadback->fence) != vk::Result::eSuccess)
			return false;
		remotePlayReadback->pending = false;
		if (remotePlayReadback->width == width && remotePlayReadback->height == height
				&& remotePlayReadback->rotate == rotateAtCapture)
		{
			remotePlayReadback->read(data);
			captured = true;
		}
	}
	if (!remotePlayReadback || remotePlayReadback->width != width || remotePlayReadback->height != height
			|| remotePlayReadback->rotate != rotateAtCapture)
		remotePlayReadback = std::make_unique<FrameReadback>(*this, width, height, vk::Format::eR8G8B8A8Unorm,
				rotateAtCapture);
	remotePlayReadback->record(*this, lastFrameView);
	remotePlayReadback->submit(*this);
	return captured;
}
#endif

bool VulkanContext::GetLastFrame(std::vector<u8>& data, int& width, int& height)
{
	if (!lastFrameView)
		return false;
	// Both screenshots and save-state thumbnails use the uncompressed left eye.
	const bool packed = lastFrameStereoSource == StereoSource::Packed;
	// The retained shader output may already include the display rotation.
	const bool rotate = lastFramePrecomposed ? lastFramePrecomposedRotation : config::Rotate90.get();
	const bool rotateAtCapture = rotate && !lastFramePresentationTransformApplied;

	if (width != 0) {
		height = width / lastFrameAR;
	}
	else if (height != 0) {
		width = lastFrameAR * height;
	}
	else
	{
		width = packed ? lastFrameExtent.width / 2 : lastFrameExtent.width;
		height = lastFrameExtent.height;
		if (rotateAtCapture)
			std::swap(width, height);
		// We need square pixels for PNG
		int w = lastFrameAR * height;
		if (width > w)
			height = width / lastFrameAR;
		else
			width = w;
	}

	vk::Format imageFormat = vk::Format::eR8G8B8A8Unorm;
	const vk::ImageUsageFlags imageUsage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferSrc;

	// Test if RGB8 is natively supported to avoid having to do a format conversion
	vk::ImageFormatProperties rgb8Properties{};
	if (physicalDevice.getImageFormatProperties(vk::Format::eR8G8B8Unorm, vk::ImageType::e2D, vk::ImageTiling::eOptimal, imageUsage, {}, &rgb8Properties) == vk::Result::eSuccess)
	{
		imageFormat = vk::Format::eR8G8B8Unorm;
	}

	FrameReadback readback(*this, width, height, imageFormat, rotateAtCapture);
	const auto uClamp = packed ? stereoEyeClamp(lastFrameExtent.width, 0) : QuadDrawer::UnclampedU;
	readback.record(*this, lastFrameView, packed ? 0.5f : 1.f, uClamp);
	readback.submit(*this);
	const auto result = device->waitForFences(*readback.fence, true, UINT64_MAX);
	if (result != vk::Result::eSuccess)
	{
		WARN_LOG(RENDERER, "VulkanContext::GetLastFrame: waitForFences failed %d", (int)result);
		return false;
	}
	readback.read(data);
	return true;
}

void VulkanContext::setSwapInterval(int interval)
{
	interval = std::min(interval, 2);
	if (gameSwapInterval != interval) {
		NOTICE_LOG(RENDERER, "Swap interval changed to %d", swapOnVSync ? swapInterval * interval : 0);
		swappyvk::setSwapInterval(interval);
	}
	gameSwapInterval = interval;
}
