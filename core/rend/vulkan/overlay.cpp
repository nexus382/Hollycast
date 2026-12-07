/*
    Created on: Dec 13, 2019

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
#include "overlay.h"
#include "texture.h"
#include "cfg/option.h"
#include "hw/maple/maple_cfg.h"
#include "rend/osd.h"
#ifdef LIBRETRO
#include "vmu_xhair.h"
#endif

#include <memory>

VulkanOverlay::~VulkanOverlay() = default;

void VulkanOverlay::Init(QuadPipeline *pipeline)
{
	this->pipeline = pipeline;
	for (auto& drawer : drawers)
	{
		drawer = std::make_unique<QuadDrawer>();
		drawer->Init(pipeline);
	}
	xhairDrawer = std::make_unique<QuadDrawer>();
	xhairDrawer->Init(pipeline);
	vmuLastChanged.fill({});
}

void VulkanOverlay::Term()
{
	commandBuffers.clear();
	for (auto& drawer : drawers)
		drawer.reset();
	xhairDrawer.reset();
	for (auto& tex : vmuTextures)
		tex.reset();
	xhairTexture.reset();
}

std::unique_ptr<Texture> VulkanOverlay::createTexture(vk::CommandBuffer commandBuffer, int width, int height, const u8 *data)
{
	auto texture = std::make_unique<Texture>();
	texture->tex_type = TextureType::_8888;
	texture->SetCommandBuffer(commandBuffer);
	texture->UploadToGPU(width, height, data, false);
	texture->SetCommandBuffer(nullptr);

	return texture;
}

void VulkanOverlay::Prepare(vk::CommandBuffer cmdBuffer, bool vmu, bool crosshair)
{
	if (vmu)
	{
		for (size_t i = 0; i < vmuTextures.size(); i++)
		{
			std::unique_ptr<Texture>& texture = vmuTextures[i];
			if (!vmu_lcd_status[i])
			{
				if (texture)
				{
					texture->deferDeleteResource(VulkanContext::Instance());
					texture.reset();
				}
				continue;
			}
			if (texture != nullptr && ::vmuLastChanged[i] == this->vmuLastChanged[i])
				continue;

			if (texture)
				texture->deferDeleteResource(VulkanContext::Instance());
			texture = createTexture(cmdBuffer, 48, 32, (u8*)vmu_lcd_data[i]);
#ifdef VK_DEBUG
			VulkanContext::Instance()->setObjectName(texture->GetImageView(), "VMU " + std::to_string(i));
#endif
			this->vmuLastChanged[i] = ::vmuLastChanged[i];
		}
	}
	if (crosshair && !xhairTexture)
	{
		const u32* texData = getCrosshairTextureData();
		xhairTexture = createTexture(cmdBuffer, 16, 16, (u8*)texData);
	}
}

vk::CommandBuffer VulkanOverlay::Prepare(vk::CommandPool commandPool, bool vmu, bool crosshair)
{
	VulkanContext *context = VulkanContext::Instance();
	commandBuffers.resize(context->GetSwapChainSize());
	commandBuffers[context->GetCurrentImageIndex()] = std::move(
			VulkanContext::Instance()->GetDevice().allocateCommandBuffersUnique(vk::CommandBufferAllocateInfo(commandPool, vk::CommandBufferLevel::ePrimary, 1))
			.front());
	vk::CommandBuffer cmdBuffer = *commandBuffers[context->GetCurrentImageIndex()];
	cmdBuffer.begin(vk::CommandBufferBeginInfo(vk::CommandBufferUsageFlagBits::eOneTimeSubmit));
	Prepare(cmdBuffer, vmu, crosshair);
	cmdBuffer.end();

	return cmdBuffer;
}

void VulkanOverlay::Draw(vk::CommandBuffer commandBuffer, vk::Extent2D viewport, float scaling, bool vmu, bool crosshair,
		const StereoOverlayLayout* stereo, bool updateDescriptors)
{
	vk::Rect2D eye{};
	float scaleX = 1.f;
	float scaleY = 1.f;
	if (stereo != nullptr)
	{
		viewport = vk::Extent2D(stereo->width, stereo->height);
		const Rect& rect = stereo->eye;
		eye = vk::Rect2D(vk::Offset2D(rect.origin.x, rect.origin.y), vk::Extent2D(rect.size.x, rect.size.y));
		scaleX = static_cast<float>(rect.size.x) / viewport.width;
		scaleY = static_cast<float>(rect.size.y) / viewport.height;
	}
	const auto setViewport = [&](float x, float y, float w, float h) {
		commandBuffer.setViewport(0, vk::Viewport(eye.offset.x + x * scaleX, eye.offset.y + y * scaleY,
				w * scaleX, h * scaleY));
		commandBuffer.setScissor(0, stereo != nullptr ? eye
				: vk::Rect2D(vk::Offset2D(std::max(0.f, x), std::max(0.f, y)), vk::Extent2D(w, h)));
	};
	QuadVertex vtx[] {
		{ -1.f, -1.f, 0.f, 0.f, 1.f },
		{  1.f, -1.f, 0.f, 1.f, 1.f },
		{ -1.f,  1.f, 0.f, 0.f, 0.f },
		{  1.f,  1.f, 0.f, 1.f, 0.f },
	};

	if (vmu)
	{
#ifndef LIBRETRO
		f32 vmu_padding = 8.f * scaling;
		f32 vmu_height = 32.f * scaling;
		f32 vmu_width = 48.f * scaling;
#else
		f32 vmu_padding_x = 8.f * viewport.width / 640.f;
		f32 vmu_padding_y = 8.f * viewport.height / 480.f;
		f32 vmu_width = 48.f * viewport.width / 640.f;
		f32 vmu_height = 32.f * viewport.height / 480.f;
		if (config::Widescreen)
		{
			vmu_padding_x = vmu_padding_x / 4.f * 3.f;
			vmu_width = vmu_width / 4.f * 3.f;
		}
#endif

		pipeline->BindPipeline(commandBuffer);
		const float *color = nullptr;
#ifndef LIBRETRO
		vmu_height *= 2.f;
		vmu_width *= 2.f;
		float blendConstants[4] = { 0.75f, 0.75f, 0.75f, 0.75f };
		color = blendConstants;
#else
		vmu_width /= config::ScreenStretching / 100.f;
#endif

		for (size_t i = 0; i < vmuTextures.size(); i++)
		{
			if (vmu_window::ownsScreen(int(i)))
				continue;
			if (!vmuTextures[i])
				continue;
			float x;
			float y;
			float w = vmu_width;
			float h = vmu_height;
#ifdef LIBRETRO
			if (i & 1)
				continue;
			w *= vmu_screen_params[i / 2].vmu_screen_size_mult;
			h *= vmu_screen_params[i / 2].vmu_screen_size_mult;
			switch (vmu_screen_params[i / 2].vmu_screen_position)
			{
			case UPPER_LEFT:
			default:
				x = vmu_padding_x;
				y = vmu_padding_y;
				break;
			case UPPER_RIGHT:
				x = viewport.width - vmu_padding_x - w;
				y = vmu_padding_y;
				break;
			case LOWER_LEFT:
				x = vmu_padding_x;
				y = viewport.height - vmu_padding_y - h;
				break;
			case LOWER_RIGHT:
				x = viewport.width - vmu_padding_x - w;
				y = viewport.height - vmu_padding_y - h;
				break;
			}
#else
			if (i & 2)
				x = viewport.width - vmu_padding - w;
			else
				x = vmu_padding;
			if (i & 4)
			{
				y = viewport.height - vmu_padding - h;
				if (i & 1)
					y -= vmu_padding + h;
			}
			else
			{
				y = vmu_padding + (stereo ? stereo->topInset : getScaledTopInset());
				if (i & 1)
					y += vmu_padding + h;
			}
#endif
			setViewport(x, y, w, h);
			drawers[i]->Draw(commandBuffer, updateDescriptors ? vmuTextures[i]->GetImageView() : vk::ImageView(), vtx, true, color);
		}
	}
	if (crosshair)
	{
		pipeline->BindPipeline(commandBuffer);
		bool imageViewBound = !updateDescriptors;
		for (size_t i = 0; i < config::CrosshairColor.size(); i++)
		{
			if (!crosshairNeeded(i))
				continue;

			const auto position = stereo ? stereo->crosshairPosition(i) : getCrosshairPosition(i);
			if (!position)
				continue;
			auto [x, y] = *position;
#ifdef LIBRETRO
			float w = lightgun_crosshair_size * scaling / config::ScreenStretching * 100.f;
			float h = lightgun_crosshair_size * scaling;
			x /= config::ScreenStretching / 100.f;
#else
			float w = config::CrosshairSize * scaling;
			float h = config::CrosshairSize * scaling;
#endif
			x -= w / 2;
			y -= h / 2;
			setViewport(x, y, w, h);
			u32 color = config::CrosshairColor[i];
			float xhairColor[4] {
				(color & 0xff) / 255.f,
				((color >> 8) & 0xff) / 255.f,
				((color >> 16) & 0xff) / 255.f,
				((color >> 24) & 0xff) / 255.f
			};
			xhairDrawer->Draw(commandBuffer, !imageViewBound ? xhairTexture->GetImageView() : vk::ImageView(), vtx, true, xhairColor);
			imageViewBound = true;
		}
	}
}
