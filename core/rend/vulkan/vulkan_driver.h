/*
	Copyright 2021 flyinghead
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
#include "ui/imgui_driver.h"
#include "imgui_impl_vulkan.h"
#include "vulkan_context.h"
#include "texture.h"
#include "rend/stereo_sbs.h"
#include <array>
#include <memory>
#include <unordered_map>

class VulkanDriver final : public ImGuiDriver
{
public:
	void reset() override
	{
		ImGuiDriver::reset();
		textures.clear();
		linearSampler.reset();
		pointSampler.reset();
		ImGui_ImplVulkan_Shutdown();
		newFrameStarted = false;
		justStarted = true;
	}

	~VulkanDriver() {
		reset();
	}

	void newFrame() override {
		ImGui_ImplVulkan_NewFrame();
		stereoUiRects = {};
#ifdef HOLLYCAST_HAVE_STEREO_SBS
		VulkanContext *context = getContext();
		if (gui_is_open())
			context->PrepareStereoPresentation();
		if (gui_is_open() ? context->CanPresentStereoSbs() : context->LastFrameIsStereoSbs())
		{
			for (unsigned eye = 0; eye < stereoUiRects.size(); ++eye)
			{
				const Rect rect = stereo_sbs::menuRectangle(eye, settings.display.width, settings.display.height);
				if (rect.size.x > 0 && rect.size.y > 0)
					stereoUiRects[eye] = {{rect.origin.x, rect.origin.y},
							{static_cast<u32>(rect.size.x), static_cast<u32>(rect.size.y)}};
			}
		}
#endif
		setStereoMenu(stereoUiRects[0].extent.width != 0);
	}

	void renderDrawData(ImDrawData *drawData, bool gui_open) override
	{
		VulkanContext *context = getContext();
		if (!context->IsValid())
			return;
		const bool stereoUi = stereoUiRects[0].extent.width != 0;
		try {
			bool rendering = context->IsRendering();
			if (!rendering)
				context->NewFrame(); // may reset this driver
			if (!rendering || newFrameStarted)
			{
				context->BeginRenderPass();
				if (renderer->RenderLastFrame() && (!gui_open || context->LastFrameIsStereoSbs() == stereoUi))
					context->PresentLastFrame();
			}
			if (!justStarted)
			{
				const vk::CommandBuffer targetCommandBuffer = getCommandBuffer();
				static const float scopeColor[4] = {0.26f, 0.59f, 0.98f, 0.31f};
				CommandBufferDebugScope _(targetCommandBuffer, "ImGui", scopeColor);
				// Record Imgui Draw Data and draw funcs into command buffer
				if (stereoUi)
					ImGui_ImplVulkan_RenderDrawData(drawData, (VkCommandBuffer)targetCommandBuffer, VK_NULL_HANDLE,
							stereoUiRects.data(), stereoUiRects.size());
				else
					ImGui_ImplVulkan_RenderDrawData(drawData, (VkCommandBuffer)targetCommandBuffer);
			}
			justStarted = false;
			if (!rendering || newFrameStarted)
				context->EndFrame();
			newFrameStarted = false;
		} catch (const InvalidVulkanContext&) {
			// Re-create swap chain
			context->resize();
		} catch (const vk::SystemError& e) {
			ERROR_LOG(RENDERER, "Vulkan system error: %s", e.what());
			throw FlycastException("Vulkan system error");
		}
	}

	void present() override {
		try {
			getContext()->Present(); // may reset this driver
		} catch (const vk::SystemError& e) {
			ERROR_LOG(RENDERER, "Vulkan system error: %s", e.what());
			throw FlycastException("Vulkan system error");
		}
	}

	ImTextureID getTexture(const std::string& name) override {
		auto it = textures.find(name);
		if (it != textures.end() && it->second && it->second->current)
			return it->second->current->textureId;
		else
			return ImTextureID{};
	}

	ImTextureID updateTexture(const std::string& name, const u8 *data, int width, int height, bool nearestSampling) override
	{
		return upload(name, data, width, height, nearestSampling, false);
	}

	ImTextureID updateStreamingTexture(const std::string& name, const u8 *data, int width, int height, bool nearestSampling) override
	{
		return upload(name, data, width, height, nearestSampling, true);
	}

private:
	ImTextureID upload(const std::string& name, const u8 *data, int width, int height, bool nearestSampling, bool streaming)
	{
		if (justStarted)
			// give it some more time
			return {};
		try {
			// Acquiring an image can reset the driver and retire completed uploads.
			const auto commandBuffer = getCommandBuffer();
			VkSampler sampler;
			if (nearestSampling)
			{
				if (!pointSampler)
				{
					pointSampler = getContext()->GetDevice().createSamplerUnique(
							vk::SamplerCreateInfo(vk::SamplerCreateFlags(),
									vk::Filter::eNearest, vk::Filter::eNearest,
									vk::SamplerMipmapMode::eNearest,
									vk::SamplerAddressMode::eClampToBorder,
									vk::SamplerAddressMode::eClampToBorder,
									vk::SamplerAddressMode::eClampToBorder, 0.0f, false,
									0.f, false, vk::CompareOp::eNever, 0.0f, vk::LodClampNone,
									vk::BorderColor::eFloatTransparentBlack));
				}
				sampler = (VkSampler)*pointSampler;
			}
			else
			{
				if (!linearSampler)
				{
					linearSampler = getContext()->GetDevice().createSamplerUnique(
							vk::SamplerCreateInfo(vk::SamplerCreateFlags(),
									vk::Filter::eLinear, vk::Filter::eLinear,
									vk::SamplerMipmapMode::eLinear,
									vk::SamplerAddressMode::eClampToBorder,
									vk::SamplerAddressMode::eClampToBorder,
									vk::SamplerAddressMode::eClampToBorder, 0.0f, false,
									0.f, false, vk::CompareOp::eNever, 0.0f, vk::LodClampNone,
									vk::BorderColor::eFloatTransparentBlack));
				}
				sampler = (VkSampler)*linearSampler;
			}
			auto& slot = textures[name];
			if (!slot)
				slot = std::make_shared<TextureSlot>();
			auto next = std::move(slot->spare);
			if (!next || !next->matches(sampler, vk::Extent2D(width, height)))
				next = std::make_unique<VkTexture>(sampler);
			next->texture.SetCommandBuffer(commandBuffer);
			next->texture.UploadToGPU(width, height, data, false);
			next->texture.SetCommandBuffer(nullptr);
			if (!next->textureId)
				next->textureId = (ImTextureID)ImGui_ImplVulkan_AddTexture(sampler, (VkImageView)next->texture.GetImageView(),
						VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
			if (slot->current)
			{
				if (streaming)
					getContext()->addToFlight(new RetiredTexture(slot));
				else
					getContext()->addToFlight(slot->current.release());
			}
			slot->current = std::move(next);
			return slot->current->textureId;
		} catch (const InvalidVulkanContext&) {
			return {};
		} catch (const vk::SystemError& e) {
			ERROR_LOG(RENDERER, "Vulkan system error: %s", e.what());
			throw FlycastException("Vulkan system error");
		}
	}

public:
	void deleteTexture(const std::string& name) override
	{
		auto it = textures.find(name);
		if (it != textures.end())
		{
			// An invalid swapchain has already drained the queue and cleared its flight lists.
			if (it->second && it->second->current && getContext()->IsValid())
				getContext()->addToFlight(it->second->current.release());
			textures.erase(it);
		}
	}

private:
	struct VkTexture final : Deletable {
		explicit VkTexture(VkSampler sampler) : sampler(sampler) {
			texture.tex_type = TextureType::_8888;
		}
		~VkTexture() override {
			if (textureId)
				ImGui_ImplVulkan_RemoveTexture((VkDescriptorSet)textureId);
		}
		bool matches(VkSampler sampling, vk::Extent2D extent) const {
			return sampler == sampling && texture.getSize() == extent;
		}

		Texture texture;
		VkSampler sampler;
		ImTextureID textureId{};
	};

	struct TextureSlot {
		std::unique_ptr<VkTexture> current;
		std::unique_ptr<VkTexture> spare;
	};

	// Reuse at most one completed image and its staging buffer per name. The
	// flight list releases this object only after its draw fence has signaled.
	struct RetiredTexture final : Deletable {
		explicit RetiredTexture(const std::shared_ptr<TextureSlot>& slot)
			: owner(slot), previous(std::move(slot->current)) {}
		~RetiredTexture() override {
			if (auto slot = owner.lock(); slot && slot->current
					&& slot->current->matches(previous->sampler, previous->texture.getSize()))
				slot->spare = std::move(previous);
		}

		std::weak_ptr<TextureSlot> owner;
		std::unique_ptr<VkTexture> previous;
	};

	VulkanContext *getContext() {
		return VulkanContext::Instance();
	}

	vk::CommandBuffer getCommandBuffer()
	{
		VulkanContext *context = getContext();
		if (!context->IsRendering())
		{
			if (context->recreateSwapChainIfNeeded())
				throw InvalidVulkanContext();
			context->NewFrame();
			newFrameStarted = true;
		}
		return context->GetCurrentCommandBuffer();
	}

	std::array<VkRect2D, 2> stereoUiRects{};
	std::unordered_map<std::string, std::shared_ptr<TextureSlot>> textures;
	vk::UniqueSampler linearSampler;
	vk::UniqueSampler pointSampler;
	bool newFrameStarted = false;
	bool justStarted = true;
};
