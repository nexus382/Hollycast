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
#include <array>
#include <cfloat>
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
		justStarted = true;
	}

	~VulkanDriver() {
		reset();
	}

	void newFrame() override {
		ImGui_ImplVulkan_NewFrame();
		stereoMenuRects = {};
#ifdef HOLLYCAST_HAVE_STEREO_SBS
		if (gui_is_open() && getContext()->CanPresentStereoSbs())
		{
			const u32 eyeWidth = settings.display.width / 2;
			const u32 height = settings.display.height;
			// Full SBS uses the same center strip as the stereo game picture.
			const u32 eyeHeight = config::StereoFullSbs ? height / 2 : height;
			const int top = (height - eyeHeight) / 2;
			if (eyeWidth != 0 && eyeHeight != 0)
				stereoMenuRects = { VkRect2D{{0, top}, {eyeWidth, eyeHeight}},
						VkRect2D{{static_cast<int>(eyeWidth), top}, {eyeWidth, eyeHeight}} };
		}
#endif
	}

	ImVec2 mapPointerPosition(ImVec2 position) const override
	{
		if (stereoMenuRects[0].extent.width == 0)
			return position;
		// Either eye is a view of the same menu. Map desktop pixels back to
		// ImGui's original coordinates before it handles hover, drag or click.
		for (const VkRect2D& rect : stereoMenuRects)
		{
			const float x = position.x - rect.offset.x;
			const float y = position.y - rect.offset.y;
			if (x >= 0.f && x < rect.extent.width && y >= 0.f && y < rect.extent.height)
				return {x * settings.display.width / rect.extent.width, y * settings.display.height / rect.extent.height};
		}
		return {-FLT_MAX, -FLT_MAX};
	}

	void renderDrawData(ImDrawData *drawData, bool gui_open) override
	{
		VulkanContext *context = getContext();
		if (!context->IsValid())
			return;
		const bool stereoMenu = gui_open && stereoMenuRects[0].extent.width != 0;
		try {
			bool rendering = context->IsRendering();
			if (!rendering)
				context->NewFrame(); // may reset this driver
			if (!rendering || newFrameStarted)
			{
				context->BeginRenderPass();
				if (renderer->RenderLastFrame() && (!gui_open || context->LastFrameIsStereoSbs() == stereoMenu))
					context->PresentLastFrame();
			}
			if (!justStarted)
			{
				const vk::CommandBuffer targetCommandBuffer = getCommandBuffer();
				static const float scopeColor[4] = {0.26f, 0.59f, 0.98f, 0.31f};
				CommandBufferDebugScope _(targetCommandBuffer, "ImGui", scopeColor);
				// Record Imgui Draw Data and draw funcs into command buffer
				if (stereoMenu)
					ImGui_ImplVulkan_RenderDrawData(drawData, (VkCommandBuffer)targetCommandBuffer, VK_NULL_HANDLE,
							stereoMenuRects.data(), stereoMenuRects.size());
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
		if (it != textures.end())
			return it->second.textureId;
		else
			return ImTextureID{};
	}

	ImTextureID updateTexture(const std::string& name, const u8 *data, int width, int height, bool nearestSampling) override
	{
		if (justStarted)
			// give it some more time
			return {};
		try {
			VkTexture vkTex(std::make_unique<Texture>());
			vkTex.texture->tex_type = TextureType::_8888;
			vkTex.texture->SetCommandBuffer(getCommandBuffer());
			vkTex.texture->UploadToGPU(width, height, data, false);
			vkTex.texture->SetCommandBuffer(nullptr);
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
			ImTextureID texId = vkTex.textureId = (ImTextureID)ImGui_ImplVulkan_AddTexture(sampler, (VkImageView)vkTex.texture->GetImageView(),
					VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
			// Keep the old image and descriptor alive until in-flight draws finish.
			deleteTexture(name);
			textures[name] = std::move(vkTex);

			return texId;
		} catch (const vk::SystemError& e) {
			ERROR_LOG(RENDERER, "Vulkan system error: %s", e.what());
			throw FlycastException("Vulkan system error");
		}
	}

	void deleteTexture(const std::string& name) override
	{
		auto it = textures.find(name);
		if (it != textures.end())
		{
			class DescSetDeleter : public Deletable
			{
			public:
				DescSetDeleter(VkDescriptorSet descSet) : descSet(descSet) {}
				~DescSetDeleter() {
					ImGui_ImplVulkan_RemoveTexture(descSet);
				}
				VkDescriptorSet descSet;
			};
			getContext()->addToFlight(new DescSetDeleter((VkDescriptorSet)it->second.textureId));
			if (it->second.texture != nullptr)
				it->second.texture->deferDeleteResource(getContext());
			textures.erase(it);
		}
	}

private:
	struct VkTexture {
		VkTexture() = default;
		VkTexture(std::unique_ptr<Texture>&& texture, ImTextureID textureId = ImTextureID())
			: texture(std::move(texture)), textureId(textureId) {}

		std::unique_ptr<Texture> texture;
		ImTextureID textureId{};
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

	std::array<VkRect2D, 2> stereoMenuRects{};
	std::unordered_map<std::string, VkTexture> textures;
	vk::UniqueSampler linearSampler;
	vk::UniqueSampler pointSampler;
	bool newFrameStarted = false;
	bool justStarted = true;
};
