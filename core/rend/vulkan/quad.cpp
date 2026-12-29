/*
    Created on: Nov 7, 2019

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
#include "quad.h"
#include "vulkan_context.h"
#include "cfg/final_scaling.h"

#include <algorithm>
#include <memory>

namespace {
	struct QuadPushConstants
	{
		float color[4];
		std::array<float, 2> uClamp;
	};
	// Match the GLSL push blocks, including vec2 alignment after the detail fields.
	static_assert(sizeof(QuadPushConstants) == 24 && sizeof(QuadFilter) == 32);
	static_assert(offsetof(QuadFilter, detail) == 8 && offsetof(QuadFilter, footprint) == 24);
	static_assert(offsetof(QuadFilter, detail) + offsetof(QuadDetail, sharpness) == 12);

	size_t hashQuadVertex(const QuadVertex& vertex)
	{
		size_t seed = 0;
		seed ^= std::hash<float>{}(vertex.x) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
		seed ^= std::hash<float>{}(vertex.y) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
		seed ^= std::hash<float>{}(vertex.z) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
		seed ^= std::hash<float>{}(vertex.u) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
		seed ^= std::hash<float>{}(vertex.v) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
		return seed;
	}
}

static VulkanContext *GetContext()
{
	return VulkanContext::Instance();
}

vk::PipelineVertexInputStateCreateInfo GetQuadInputStateCreateInfo(bool uv)
{
	// Vertex input state
	static const vk::VertexInputBindingDescription vertexBindingDescriptions[] =
	{
			{ 0, sizeof(QuadVertex) },
	};
	static const vk::VertexInputAttributeDescription vertexInputAttributeDescriptions[] =
	{
			vk::VertexInputAttributeDescription(0, 0, vk::Format::eR32G32B32Sfloat, offsetof(QuadVertex, x)),	// pos
			vk::VertexInputAttributeDescription(1, 0, vk::Format::eR32G32Sfloat, offsetof(QuadVertex, u)),		// tex coord
	};
	return vk::PipelineVertexInputStateCreateInfo(
			vk::PipelineVertexInputStateCreateFlags(),
			std::size(vertexBindingDescriptions),
			vertexBindingDescriptions,
			std::size(vertexInputAttributeDescriptions) - (uv ? 0 : 1),
			vertexInputAttributeDescriptions);
}

bool QuadPipeline::BindPipeline(vk::CommandBuffer commandBuffer, const QuadFilter& filter)
{
	// Keep the inexpensive original shader for overlays, stereo and ordinary
	// presentation. Each optional variant can fail independently.
	if (filter.enabled())
	{
		const bool fsr = filter.scaling == config::fsrFinalScaling;
		const bool fastEdge = filter.scaling == config::fastFinalScaling;
		const bool sharpen = filter.detail.sharpness > 0.f;
		FastPath path = FastPath::Cubic;
		if (fastEdge && filter.detail.sharpness <= 0.60f)
			path = filter.detail.edgeAA == 0.f ? FastPath::SingleTap : FastPath::EdgeAA;
		auto& variant = fsr ? (sharpen ? rcas : easu)
				: (fastEdge ? fast[static_cast<size_t>(path)] : filtered);
		if (!variant.pipeline && !variant.failed)
		{
			try {
				const auto fragment = fsr ? shaderManager->GetFSRFragmentShader(sharpen)
						: (fastEdge ? shaderManager->GetFastFragmentShader() : shaderManager->GetFinalFragmentShader());
				if (fragment)
				{
					// All filtered fragments output alpha 1. Keep blending for ordinary
					// quads, which also draw translucent overlays and tinted images.
					const vk::SpecializationMapEntry entry(0, 0, sizeof(path));
					const vk::SpecializationInfo spec(1, &entry, sizeof(path), &path);
					variant.pipeline = CreatePipeline(fragment, false, fastEdge ? &spec : nullptr);
				}
			} catch (const vk::SystemError& e) {
				WARN_LOG(RENDERER, "Vulkan final scaling unavailable: %s", e.what());
			}
			variant.failed = !variant.pipeline;
		}
		if (variant.pipeline)
		{
			commandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, *variant.pipeline);
			return true;
		}
	}
	if (!pipeline)
		pipeline = CreatePipeline(shaderManager->GetQuadFragmentShader(ignoreTexAlpha), true);
	commandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, *pipeline);
	return !filter.enabled();
}


vk::UniquePipeline QuadPipeline::CreatePipeline(vk::ShaderModule fragment, bool blend,
		const vk::SpecializationInfo *specialization)
{
	vk::PipelineVertexInputStateCreateInfo pipelineVertexInputStateCreateInfo = GetQuadInputStateCreateInfo(true);

	// Input assembly state
	vk::PipelineInputAssemblyStateCreateInfo pipelineInputAssemblyStateCreateInfo(vk::PipelineInputAssemblyStateCreateFlags(), vk::PrimitiveTopology::eTriangleStrip);

	// Viewport and scissor states
	vk::PipelineViewportStateCreateInfo pipelineViewportStateCreateInfo(vk::PipelineViewportStateCreateFlags(), 1, nullptr, 1, nullptr);

	// Rasterization and multisample states
	vk::PipelineRasterizationStateCreateInfo pipelineRasterizationStateCreateInfo;
	pipelineRasterizationStateCreateInfo.lineWidth = 1.0;
	vk::PipelineMultisampleStateCreateInfo pipelineMultisampleStateCreateInfo;

	// Depth and stencil
	vk::PipelineDepthStencilStateCreateInfo pipelineDepthStencilStateCreateInfo;

	// Color flags and blending
	vk::PipelineColorBlendAttachmentState pipelineColorBlendAttachmentState
	(
		blend,								// blendEnable
		vk::BlendFactor::eSrcAlpha,			// srcColorBlendFactor
		vk::BlendFactor::eOneMinusSrcAlpha, // dstColorBlendFactor
		vk::BlendOp::eAdd,					// colorBlendOp
		vk::BlendFactor::eOne,				// srcAlphaBlendFactor: keeps an opaque target opaque, for video routing
		vk::BlendFactor::eOneMinusSrcAlpha, // dstAlphaBlendFactor
		vk::BlendOp::eAdd,					// alphaBlendOp
		vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG
					| vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA
	);
	vk::PipelineColorBlendStateCreateInfo pipelineColorBlendStateCreateInfo
	(
	  vk::PipelineColorBlendStateCreateFlags(),   // flags
	  false,                                      // logicOpEnable
	  vk::LogicOp::eNoOp,                         // logicOp
	  pipelineColorBlendAttachmentState,         // attachments
	  { { 1.0f, 1.0f, 1.0f, 1.0f } }              // blendConstants
	);

	std::array<vk::DynamicState, 2> dynamicStates = { vk::DynamicState::eViewport, vk::DynamicState::eScissor };
	vk::PipelineDynamicStateCreateInfo pipelineDynamicStateCreateInfo(vk::PipelineDynamicStateCreateFlags(), dynamicStates);

	std::array<vk::PipelineShaderStageCreateInfo, 2> stages = {
			vk::PipelineShaderStageCreateInfo(vk::PipelineShaderStageCreateFlags(), vk::ShaderStageFlagBits::eVertex, shaderManager->GetQuadVertexShader(rotate), "main"),
			vk::PipelineShaderStageCreateInfo(vk::PipelineShaderStageCreateFlags(), vk::ShaderStageFlagBits::eFragment, fragment, "main", specialization),
	};
	vk::GraphicsPipelineCreateInfo graphicsPipelineCreateInfo
	(
	  vk::PipelineCreateFlags(),                  // flags
	  stages,                                     // stages
	  &pipelineVertexInputStateCreateInfo,        // pVertexInputState
	  &pipelineInputAssemblyStateCreateInfo,      // pInputAssemblyState
	  nullptr,                                    // pTessellationState
	  &pipelineViewportStateCreateInfo,           // pViewportState
	  &pipelineRasterizationStateCreateInfo,      // pRasterizationState
	  &pipelineMultisampleStateCreateInfo,        // pMultisampleState
	  &pipelineDepthStencilStateCreateInfo,       // pDepthStencilState
	  &pipelineColorBlendStateCreateInfo,         // pColorBlendState
	  &pipelineDynamicStateCreateInfo,            // pDynamicState
	  *pipelineLayout,                            // layout
	  renderPass,                                 // renderPass
	  subpass                                     // subpass
	);

	return GetContext()->GetDevice().createGraphicsPipelineUnique(GetContext()->GetPipelineCache(), graphicsPipelineCreateInfo).value;
}

void QuadPipeline::Init(ShaderManager *shaderManager, vk::RenderPass renderPass, int subpass)
{
	this->shaderManager = shaderManager;
	if (!pipelineLayout)
	{
		vk::DescriptorSetLayoutBinding binding(0, vk::DescriptorType::eCombinedImageSampler, 1, vk::ShaderStageFlagBits::eFragment); // texture
		descSetLayout = GetContext()->GetDevice().createDescriptorSetLayoutUnique(
				vk::DescriptorSetLayoutCreateInfo(vk::DescriptorSetLayoutCreateFlags(), binding));
		vk::PushConstantRange pushConstant(vk::ShaderStageFlagBits::eFragment, 0, sizeof(QuadFilter));
		pipelineLayout = GetContext()->GetDevice().createPipelineLayoutUnique(
				vk::PipelineLayoutCreateInfo(vk::PipelineLayoutCreateFlags(), descSetLayout.get(), pushConstant));
	}
	if (!linearSampler)
	{
		linearSampler = GetContext()->GetDevice().createSamplerUnique(
				vk::SamplerCreateInfo(vk::SamplerCreateFlags(),
						vk::Filter::eLinear, vk::Filter::eLinear,
						vk::SamplerMipmapMode::eLinear,
						vk::SamplerAddressMode::eClampToEdge,
						vk::SamplerAddressMode::eClampToEdge,
						vk::SamplerAddressMode::eClampToEdge, 0.0f, false,
						16.0f, false, vk::CompareOp::eNever, 0.0f, vk::LodClampNone,
						vk::BorderColor::eFloatOpaqueBlack));
	}
	if (!nearestSampler)
	{
		nearestSampler = GetContext()->GetDevice().createSamplerUnique(
				vk::SamplerCreateInfo(vk::SamplerCreateFlags(),
						vk::Filter::eNearest, vk::Filter::eNearest,
						vk::SamplerMipmapMode::eNearest,
						vk::SamplerAddressMode::eClampToEdge,
						vk::SamplerAddressMode::eClampToEdge,
						vk::SamplerAddressMode::eClampToEdge, 0.0f, false,
						16.0f, false, vk::CompareOp::eNever, 0.0f, vk::LodClampNone,
						vk::BorderColor::eFloatOpaqueBlack));
	}
	if (this->renderPass != renderPass)
	{
		this->renderPass = renderPass;
		this->subpass = subpass;
		pipeline.reset();
		filtered = {};
		fast = {};
		easu = {};
		rcas = {};
	}
}

void QuadDrawer::Init(QuadPipeline *pipeline, bool perImageVertices)
{
	this->pipeline = pipeline;
	this->perImageVertices = perImageVertices;
	buffers.clear();
	buffers.push_back(std::make_unique<QuadBuffer>());
	descriptorSets.clear();
	descriptorSets.resize(VulkanContext::Instance()->GetSwapChainSize());
}

void QuadDrawer::PrepareFrame(unsigned imageIndex)
{
	VulkanContext *context = GetContext();
	// Presentation can update UVs while other swapchain images are still in flight.
	const unsigned bufferIndex = perImageVertices ? imageIndex : 0;
	if (bufferIndex >= buffers.size())
		buffers.resize(bufferIndex + 1);
	if (!buffers[bufferIndex])
		buffers[bufferIndex] = std::make_unique<QuadBuffer>();
	if (imageIndex >= descriptorSets.size())
		descriptorSets.resize(imageIndex + 1);
	auto &descSet = descriptorSets[imageIndex];
	if (!descSet)
	{
		vk::DescriptorSetLayout layout = pipeline->GetDescSetLayout();
		descSet = std::move(context->GetDevice().allocateDescriptorSetsUnique(
				vk::DescriptorSetAllocateInfo(context->GetDescriptorPool(), layout)).front());
	}
}


void QuadDrawer::Draw(vk::CommandBuffer commandBuffer, vk::ImageView imageView, const QuadVertex vertices[4],
		bool nearestFilter, const float *color, std::array<float, 2> uClamp, const QuadFilter& filter)
{
	VulkanContext *context = GetContext();
	const unsigned imageIndex = context->GetCurrentImageIndex();
	PrepareFrame(imageIndex);
	const auto& descSet = descriptorSets[imageIndex];
	if (imageView)
	{
		const bool point = nearestFilter || filter.scaling == config::fsrFinalScaling;
		vk::DescriptorImageInfo imageInfo(point ? pipeline->GetNearestSampler() : pipeline->GetLinearSampler(), imageView, vk::ImageLayout::eShaderReadOnlyOptimal);
		vk::WriteDescriptorSet writeDescriptorSet(*descSet, 0, 0, vk::DescriptorType::eCombinedImageSampler, imageInfo);
		context->GetDevice().updateDescriptorSets(writeDescriptorSet, nullptr);
	}
	commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, pipeline->GetPipelineLayout(), 0, descSet.get(), nullptr);

	auto& buffer = buffers[perImageVertices ? imageIndex : 0];
	buffer->Update(vertices);
	buffer->Bind(commandBuffer);

	if (filter.enabled())
		commandBuffer.pushConstants(pipeline->GetPipelineLayout(), vk::ShaderStageFlagBits::eFragment, 0, sizeof(filter), &filter);
	else
	{
		QuadPushConstants constants { { 1.f, 1.f, 1.f, 1.f }, uClamp };
		if (color != nullptr)
			std::copy_n(color, 4, constants.color);
		commandBuffer.pushConstants(pipeline->GetPipelineLayout(), vk::ShaderStageFlagBits::eFragment, 0, sizeof(constants), &constants);
	}
	buffer->Draw(commandBuffer);
}

size_t QuadBuffer::hashQuadVertexData(const QuadVertex vertices[4]) const
{
	size_t seed = 0;
	seed ^= hashQuadVertex(vertices[0]) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
	seed ^= hashQuadVertex(vertices[1]) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
	seed ^= hashQuadVertex(vertices[2]) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
	seed ^= hashQuadVertex(vertices[3]) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
	return seed;
}
