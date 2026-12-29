// Portions Copyright 2026 The Hollycast Authors
#include "portable_framegen.h"
#include "portable_framegen_shaders.h"
#include "buffer.h"
#include "compiler.h"
#include "texture.h"
#include "vulkan_context.h"
#include "cfg/frame_generation.h"
#include "emulator.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace
{
using Access = vk::AccessFlagBits;
using Stage = vk::PipelineStageFlagBits;
using Layout = vk::ImageLayout;
using Usage = vk::ImageUsageFlagBits;
using Feature = vk::FormatFeatureFlagBits;
using Descriptor = vk::DescriptorType;
constexpr auto compute = vk::ShaderStageFlagBits::eCompute;
constexpr auto sampled = Layout::eShaderReadOnlyOptimal;
constexpr auto storage = Layout::eGeneral;
constexpr auto format = vk::Format::eR8G8B8A8Unorm;
constexpr uint32_t hudOffset = 48;
constexpr uint32_t hudBytes = 20 * sizeof(uint32_t);
constexpr auto waiting = "Waiting for a compatible game frame";
constexpr auto warming = "Initializing frame history";
constexpr auto active = "Portable interpolation active";
std::atomic<const char *> providerStatus { waiting };

constexpr Event resetEvents[] = { Event::Start, Event::Pause, Event::Resume, Event::LoadState,
		Event::DiskChange, Event::Terminate };

void invalidate(Event, void *param)
{
	framegen::coveragePercent.store(-1.f, std::memory_order_relaxed);
	static_cast<std::atomic_bool *>(param)->store(true, std::memory_order_relaxed);
}

struct Parameters
{
	int32_t tileSize;
	int32_t firstStep;
	float protection;
	int32_t protectHud;
	std::array<uint32_t, 4> geometry {};
	uint32_t hasDepth = 0;
	uint32_t hasMotion = 0;
	uint32_t limited = 0;
	uint32_t debugMode = 0;
};
static_assert(offsetof(Parameters, geometry) == 16 && offsetof(Parameters, hasDepth) == 32
		&& offsetof(Parameters, debugMode) == 44 && sizeof(Parameters) == hudOffset);

Parameters parameters(uint32_t height)
{
	const int quality = framegen::portableQuality();
	const int motion = config::FrameGenMotion.get();
	const bool enhanced = motion == 2 || (motion == 0 && (quality == 2 || height >= 720));
	constexpr int tileSizes[] = { 12, 8, 6 };
	// A separate grid keeps the lightweight search independent of the saved preset.
	const bool lowPower = config::FrameGenLowPower.get();
	const int firstStep = lowPower ? 4 : (enhanced ? 16 : 8);
	return { lowPower ? 28 : tileSizes[quality], firstStep,
			std::clamp(config::FrameGenProtection.get(), 0, 100) * 0.01f, config::FrameGenHud.get() ? 1 : 0 };
}

vk::UniquePipeline makePipeline(VulkanContext& ctx, vk::PipelineLayout layout, const char *source)
{
	vk::UniqueShaderModule shader;
	std::string error;
	if (!ShaderCompiler::TryCompile(compute, source, shader, error))
		throw std::runtime_error(error);
	return ctx.GetDevice().createComputePipelineUnique(ctx.GetPipelineCache(),
			vk::ComputePipelineCreateInfo({}, vk::PipelineShaderStageCreateInfo({}, compute, *shader, "main"), layout)).value;
}

vk::ImageMemoryBarrier transition(vk::Image image, Layout before, Layout after,
		vk::AccessFlags src, vk::AccessFlags dst, vk::ImageAspectFlags aspects = vk::ImageAspectFlagBits::eColor)
{
	return { src, dst, before, after, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, image,
			vk::ImageSubresourceRange(aspects, 0, 1, 0, 1) };
}

// An undefined old layout discards contents but must still wait for prior
// submissions to finish sampling or writing this shared scratch image.
vk::ImageMemoryBarrier overwrite(const FramebufferAttachment& image)
{
	return transition(image.GetImage(), Layout::eUndefined, storage,
			Access::eShaderRead | Access::eShaderWrite, Access::eShaderWrite);
}

vk::ImageMemoryBarrier readable(const FramebufferAttachment& image)
{
	return transition(image.GetImage(), storage, sampled, Access::eShaderWrite, Access::eShaderRead);
}
}

struct PortableFrameGen::Frames
{
	vk::Extent2D size;
	uint32_t tileSize;
	vk::Extent2D grid;
	vk::Extent2D halfSize, coarseGrid;
	FramebufferAttachment history, motionMap, midpoint, levels, coarseMap;
	vk::UniqueSampler linear, nearest;
	bool depthValid = false;
	bool motionValid = false;
	vk::UniqueDescriptorSetLayout setLayout;
	vk::UniquePipelineLayout layout;
	vk::UniquePipeline pyramid, coarse, camera, motion, cut, interpolate, remember, coverage;
	struct Slot
	{
		vk::DescriptorSet scene, history;
		std::unique_ptr<BufferData> counts;
		bool pending = false;
	};
	vk::UniqueDescriptorPool pool;
	std::vector<Slot> slots;

	Frames(VulkanContext& ctx, vk::Extent2D extent, uint32_t tileSize)
		: size(extent), tileSize(tileSize),
		  grid((size.width + tileSize - 1) / tileSize, (size.height + tileSize - 1) / tileSize),
		  halfSize((size.width + 1) / 2, (size.height + 1) / 2),
		  coarseGrid((grid.width + 3) / 4, (grid.height + 3) / 4),
		  history(ctx.GetPhysicalDevice(), ctx.GetDevice()),
		  motionMap(ctx.GetPhysicalDevice(), ctx.GetDevice()),
		  midpoint(ctx.GetPhysicalDevice(), ctx.GetDevice()),
		  levels(ctx.GetPhysicalDevice(), ctx.GetDevice()),
		  coarseMap(ctx.GetPhysicalDevice(), ctx.GetDevice())
	{
		const auto device = ctx.GetDevice();
		const auto usage = Usage::eSampled | Usage::eStorage | Usage::eColorAttachment;
		history.Init(size.width, size.height, format, usage, "Portable FG history", false);
		// Raw vectors, one scene-cut row, then confidence-weighted vectors.
		motionMap.Init(grid.width, 2 * grid.height + 1, format, usage, "Portable FG motion and cut", false);
		midpoint.Init(size.width, size.height, format, usage, "Portable FG midpoint", false);
		if (tileSize <= 8)
			levels.Init(halfSize.width, halfSize.height, format, usage, "Portable FG half resolution", false);
		coarseMap.Init(coarseGrid.width, coarseGrid.height + 1, format, usage, "Portable FG coarse and camera", false);

		constexpr auto clamp = vk::SamplerAddressMode::eClampToEdge;
		linear = device.createSamplerUnique(vk::SamplerCreateInfo({}, vk::Filter::eLinear, vk::Filter::eLinear,
				vk::SamplerMipmapMode::eNearest, clamp, clamp, clamp));
		nearest = device.createSamplerUnique(vk::SamplerCreateInfo({}, vk::Filter::eNearest, vk::Filter::eNearest,
				vk::SamplerMipmapMode::eNearest, clamp, clamp, clamp));
		// Share the output binding with the history copy in a second set so
		// devices with only four compute storage images can run every pass.
		constexpr auto sampler = Descriptor::eCombinedImageSampler;
		constexpr auto output = Descriptor::eStorageImage;
		const std::array<vk::DescriptorSetLayoutBinding, 10> bindings {{
			{ 0, sampler, 1, compute }, { 1, sampler, 1, compute }, { 2, sampler, 1, compute },
			{ 3, output, 1, compute }, { 4, output, 1, compute }, { 6, sampler, 1, compute },
			{ 7, output, 1, compute }, { 8, sampler, 1, compute }, { 9, output, 1, compute },
			{ 10, Descriptor::eStorageBuffer, 1, compute }
		}};
		setLayout = device.createDescriptorSetLayoutUnique(vk::DescriptorSetLayoutCreateInfo({}, bindings));
		const vk::PushConstantRange range(compute, 0, hudOffset + hudBytes);
		layout = device.createPipelineLayoutUnique(vk::PipelineLayoutCreateInfo({}, *setLayout, range));
		if (tileSize <= 8)
		{
			pyramid = makePipeline(ctx, *layout, portable_framegen_shaders::pyramid);
			coarse = makePipeline(ctx, *layout, portable_framegen_shaders::coarse);
			camera = makePipeline(ctx, *layout, portable_framegen_shaders::camera);
		}
		motion = makePipeline(ctx, *layout, portable_framegen_shaders::motion);
		cut = makePipeline(ctx, *layout, portable_framegen_shaders::cut);
		interpolate = makePipeline(ctx, *layout, portable_framegen_shaders::interpolate);
		remember = makePipeline(ctx, *layout, portable_framegen_shaders::remember);

		const uint32_t count = 2 * ctx.GetSwapChainSize();
		const std::array<vk::DescriptorPoolSize, 3> sizes {{
			{ sampler, 5 * count }, { output, 4 * count }, { Descriptor::eStorageBuffer, count }
		}};
		pool = device.createDescriptorPoolUnique(vk::DescriptorPoolCreateInfo({}, count, sizes));
		const std::vector<vk::DescriptorSetLayout> layouts(count, *setLayout);
		const auto sets = device.allocateDescriptorSets(vk::DescriptorSetAllocateInfo(*pool, layouts));
		// The borrowed scene and depth views are updated per swapchain slot.
		slots.resize(ctx.GetSwapChainSize());
		for (uint32_t i = 0; i < slots.size(); ++i)
		{
			Slot& slot = slots[i];
			slot.scene = sets[2 * i];
			slot.history = sets[2 * i + 1];
			const auto bind = [&](vk::DescriptorSet set, uint32_t binding, const FramebufferAttachment& image, bool read) {
				const vk::DescriptorImageInfo info(read ? *linear : vk::Sampler{}, image.GetImageView(), read ? sampled : storage);
				device.updateDescriptorSets(vk::WriteDescriptorSet(set, binding, 0, 1, read ? sampler : output, &info), nullptr);
			};
			bind(slot.scene, 1, history, true);
			bind(slot.scene, 2, motionMap, true);
			bind(slot.scene, 3, motionMap, false);
			bind(slot.scene, 4, midpoint, false);
			bind(slot.history, 4, history, false);
			if (pyramid)
			{
				bind(slot.scene, 7, levels, false);
				bind(slot.scene, 8, levels, true);
			}
			bind(slot.scene, 9, coarseMap, false);
		}
		NOTICE_LOG(RENDERER, "Portable frame generation ready: %ux%u, %u px tiles", size.width, size.height, tileSize);
	}

	void prepareCoverage(VulkanContext& ctx, Slot& slot, bool enabled)
	{
		if (!enabled)
		{
			framegen::coveragePercent.store(-1.f, std::memory_order_relaxed);
			for (auto& s : slots)
				s.pending = false;
			return;
		}
		if (!coverage)
			coverage = makePipeline(ctx, *layout, portable_framegen_shaders::coverage);
		std::array<uint32_t, 2> counts;
		if (!slot.counts)
		{
			slot.counts = std::make_unique<BufferData>(sizeof(counts), vk::BufferUsageFlagBits::eStorageBuffer);
			const vk::DescriptorBufferInfo info(*slot.counts->buffer, 0, sizeof(counts));
			ctx.GetDevice().updateDescriptorSets(vk::WriteDescriptorSet(slot.scene, 10, 0, 1,
					Descriptor::eStorageBuffer, nullptr, &info), nullptr);
		}
		if (slot.pending)
		{
			// The completed slot may use a non-coherent host-visible heap.
			auto& allocation = slot.counts->allocation;
			const void *mapped = allocation.MapMemory(false);
			allocation.InvalidateMemory(0, sizeof(counts));
			std::memcpy(counts.data(), mapped, sizeof(counts));
			allocation.UnmapMemory(false);
			const auto total = counts[0] + counts[1];
			framegen::coveragePercent.store(total ? 100.f * counts[1] / total : -1.f, std::memory_order_relaxed);
		}
	}

	vk::ImageView record(VulkanContext& ctx, vk::Image image, vk::ImageView view, vk::Image depth,
			vk::ImageView depthView, vk::ImageAspectFlags depthAspects, const Parameters& params, bool reset)
	{
		// NewFrame has already waited on this swapchain slot's draw fence.
		Slot& slot = slots.at(ctx.GetCurrentImageIndex());
		const auto set = slot.scene;
		const bool count = !reset && params.debugMode == static_cast<uint32_t>(framegen::DebugView::Coverage);
		if (count || coverage)
			prepareCoverage(ctx, slot, count);
		const vk::DescriptorImageInfo input(*linear, view, sampled);
		const vk::DescriptorImageInfo z(*nearest, params.hasDepth ? depthView : view, sampled);
		const std::array writes {
			vk::WriteDescriptorSet(set, 0, 0, 1, Descriptor::eCombinedImageSampler, &input),
			vk::WriteDescriptorSet(set, 6, 0, 1, Descriptor::eCombinedImageSampler, &z),
			vk::WriteDescriptorSet(slot.history, 0, 0, 1, Descriptor::eCombinedImageSampler, &input),
			vk::WriteDescriptorSet(slot.history, 6, 0, 1, Descriptor::eCombinedImageSampler, &z)
		};
		ctx.GetDevice().updateDescriptorSets(writes, nullptr);
		const auto cmd = ctx.GetCurrentCommandBuffer();
		const auto dispatch = [&](vk::Pipeline pipeline, vk::Extent2D extent) {
			cmd.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline);
			cmd.dispatch((extent.width + 7) / 8, (extent.height + 7) / 8, 1);
		};
		cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, *layout, 0, set, nullptr);
		cmd.pushConstants(*layout, compute, 0, sizeof(params), &params);
		cmd.pipelineBarrier(Stage::eColorAttachmentOutput, Stage::eComputeShader | Stage::eFragmentShader, {},
				nullptr, nullptr, transition(image, sampled, sampled, Access::eColorAttachmentWrite, Access::eShaderRead));
		const auto tests = Stage::eEarlyFragmentTests | Stage::eLateFragmentTests;
		if (params.hasDepth)
			cmd.pipelineBarrier(tests, Stage::eComputeShader, {}, nullptr, nullptr,
					transition(depth, Layout::eDepthStencilAttachmentOptimal, sampled,
							Access::eDepthStencilAttachmentWrite, Access::eShaderRead, depthAspects));

		if (!reset)
		{
			// The motion pass reads last pair's resolved rows and writes only
			// the raw rows. The resolve pass can replace them after the barrier.
			const auto shader = Access::eShaderRead | Access::eShaderWrite;
			const std::array start {
				params.hasMotion ? transition(motionMap.GetImage(), sampled, storage, shader, shader) : overwrite(motionMap),
				overwrite(midpoint), overwrite(coarseMap)
			};
			cmd.pipelineBarrier(Stage::eComputeShader | Stage::eFragmentShader, Stage::eComputeShader, {}, nullptr, nullptr, start);
			cmd.pushConstants(*layout, compute, hudOffset, hudBytes, ctx.GetFrameGenHud().data());
			if (pyramid && !params.limited)
			{
				cmd.pipelineBarrier(Stage::eComputeShader, Stage::eComputeShader, {}, nullptr, nullptr, overwrite(levels));
				dispatch(*pyramid, halfSize);
				cmd.pipelineBarrier(Stage::eComputeShader, Stage::eComputeShader, {}, nullptr, nullptr, readable(levels));
				// Each coarse patch uses one eight-lane row to score all
				// search directions at once. A group covers eight patches.
				dispatch(*coarse, { coarseGrid.width * 8, coarseGrid.height });
				const auto sync = transition(coarseMap.GetImage(), storage, storage, shader, shader);
				cmd.pipelineBarrier(Stage::eComputeShader, Stage::eComputeShader, {}, nullptr, nullptr, sync);
				dispatch(*camera, { 1, 1 });
				cmd.pipelineBarrier(Stage::eComputeShader, Stage::eComputeShader, {}, nullptr, nullptr, sync);
			}
			dispatch(*motion, grid);
			cmd.pipelineBarrier(Stage::eComputeShader, Stage::eComputeShader, {}, nullptr, nullptr,
					transition(motionMap.GetImage(), storage, storage, shader, shader));
			// The first workgroup row contains the scene vote. All other groups
			// refine independent tiles using the same read-only motion estimates.
			dispatch(*cut, { grid.width, grid.height + 8 });
			cmd.pipelineBarrier(Stage::eComputeShader, Stage::eComputeShader, {}, nullptr, nullptr, readable(motionMap));
			dispatch(*interpolate, size);
			if (count)
			{
				cmd.pipelineBarrier(Stage::eComputeShader, Stage::eComputeShader, {}, nullptr, nullptr,
						transition(midpoint.GetImage(), storage, storage, Access::eShaderWrite, Access::eShaderRead));
				dispatch(*coverage, { 1, 1 });
				cmd.pipelineBarrier(Stage::eComputeShader, Stage::eHost, {},
						vk::MemoryBarrier(Access::eShaderWrite, Access::eHostRead), nullptr, nullptr);
				slot.pending = true;
			}
			cmd.pipelineBarrier(Stage::eComputeShader, Stage::eFragmentShader | Stage::eComputeShader, {},
					nullptr, nullptr, readable(midpoint));
		}

		// Serialize the history write after both readers, including on a reset.
		cmd.pipelineBarrier(Stage::eComputeShader, Stage::eComputeShader, {}, nullptr, nullptr, overwrite(history));
		cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, *layout, 0, slot.history, nullptr);
		dispatch(*remember, size);
		// Later scene rendering can reuse the borrowed color attachment once
		// this final compute read has completed.
		cmd.pipelineBarrier(Stage::eComputeShader, Stage::eComputeShader | Stage::eColorAttachmentOutput,
				{}, nullptr, nullptr, readable(history));
		if (params.hasDepth)
			cmd.pipelineBarrier(Stage::eComputeShader, tests, {}, nullptr, nullptr,
					transition(depth, sampled, Layout::eDepthStencilAttachmentOptimal, Access::eShaderRead,
							Access::eDepthStencilAttachmentRead | Access::eDepthStencilAttachmentWrite, depthAspects));
		depthValid = params.hasDepth != 0;
		motionValid = !reset;
		return reset ? vk::ImageView{} : midpoint.GetImageView();
	}
};

PortableFrameGen::PortableFrameGen()
{
	for (auto event : resetEvents)
		EventManager::listen(event, invalidate, &invalidated);
}

PortableFrameGen::~PortableFrameGen()
{
	for (auto event : resetEvents)
		EventManager::unlisten(event, invalidate, &invalidated);
}

const char *PortableFrameGen::status() noexcept
{
	return providerStatus.load(std::memory_order_relaxed);
}

void PortableFrameGen::unavailable(const char *reason) noexcept
{
	if (reason != active)
		framegen::coveragePercent.store(-1.f, std::memory_order_relaxed);
	providerStatus.store(reason, std::memory_order_relaxed);
}

void PortableFrameGen::resetHistory() noexcept
{
	framegen::coveragePercent.store(-1.f, std::memory_order_relaxed);
	invalidated.store(true, std::memory_order_relaxed);
	const auto current = status();
	if (current == active || current == warming)
		unavailable(waiting);
}

void PortableFrameGen::release(VulkanContext& ctx) noexcept
{
	if (frames)
	{
		ctx.WaitIdle();
		frames.reset();
	}
	failed = false;
	resetHistory();
	unavailable(waiting);
}

vk::ImageView PortableFrameGen::execute(VulkanContext& ctx, vk::Image image, vk::ImageView view, vk::Extent2D size,
		vk::Image depth, vk::ImageView depthView, vk::ImageAspectFlags depthAspects, float frameTimeMs) noexcept
{
	if (failed)
		return {};
	if (!image || !view || !size.width || !size.height || !ctx.GetSwapChainSize()
			|| !std::isfinite(frameTimeMs) || frameTimeMs <= 0.f)
	{
		resetHistory();
		return {};
	}
	try
	{
		Parameters params = parameters(size.height);
		if (!frames || frames->size != size || frames->tileSize != static_cast<uint32_t>(params.tileSize)
				|| frames->slots.size() != ctx.GetSwapChainSize())
		{
			release(ctx);
			const auto required = Feature::eSampledImage | Feature::eSampledImageFilterLinear
					| Feature::eStorageImage | Feature::eColorAttachment;
			const auto features = ctx.GetPhysicalDevice().getFormatProperties(format).optimalTilingFeatures;
			if (!ctx.SupportsGraphicsCompute() || (features & required) != required)
			{
				failed = true;
				unavailable("Requires Vulkan graphics compute and RGBA8 storage images");
				return {};
			}
			frames = std::make_unique<Frames>(ctx, size, params.tileSize);
		}
		const bool refine = params.tileSize <= 8;
		params.hasDepth = refine && depth && depthView && ctx.CanSampleDepth()
				&& bool(depthAspects & vk::ImageAspectFlagBits::eDepth);
		const bool reset = invalidated.exchange(false, std::memory_order_relaxed)
				|| frames->depthValid != bool(params.hasDepth);
		params.limited = config::FrameGenLowPower || isBudgetLimited();
		params.debugMode = static_cast<uint32_t>(framegen::debugView());
		if (params.limited)
			params.firstStep = std::min(params.firstStep, 8);
		else if (refine && !reset)
		{
			params.geometry = ctx.GetFrameGenGeometry();
			params.hasMotion = frames->motionValid;
		}
		const auto result = frames->record(ctx, image, view, depth, depthView, depthAspects, params, reset);
		unavailable(result ? active : warming);
		return result;
	}
	catch (const std::exception& error)
	{
		WARN_LOG(RENDERER, "Portable FG: %s. Presenting original frames.", error.what());
	}
	catch (...)
	{
		WARN_LOG(RENDERER, "Portable FG failed. Presenting original frames.");
	}
	release(ctx);
	failed = true;
	unavailable("Portable Vulkan frame generation failed");
	return {};
}
