// Portions Copyright 2026 The Hollycast Authors
#include "graphics_compare.h"
#include "graphics_compare_view.h"
#include "graphics_help.h"
#include "graphics_motion.h"
#include "graphics_profile.h"
#include "graphics_controls.h"
#include "gui.h"
#include "imgui_driver.h"
#include "settings.h"
#include "settings_new.h"
#include "achievements/achievements.h"
#include "cfg/final_scaling.h"
#include "cfg/frame_generation.h"
#include "emulator.h"
#include "hw/pvr/Renderer_if.h"
#include "hw/pvr/ta_ctx.h"
#include "input/gamepad_device.h"
#include "network/ggpo.h"
#include "oslib/process_memory.h"
#include "rend/postprocess/shader_chain.h"
#include "rend/transform_matrix.h"
#ifdef USE_HIKARU
#include "hw/hikaru/frontend.h"
#endif
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif

namespace graphics_compare
{
namespace
{
using Clock = std::chrono::steady_clock;
using i18n::T;

constexpr int bankCount = 3;
constexpr int clipLengths[] = { 12, 30, 60 };
constexpr size_t sceneBudget = 32 * 1024 * 1024;
// A recapture hides the panel while temporary settings are still applied.
std::atomic_bool previewSettings { false };


// Copy before Process parses in place and the render queue recycles the context.
// Keep the immutable input separate from each renderer's indices and textures.
struct Scene
{
	std::vector<std::unique_ptr<TA_context>> passes;
	rend_context initial {};
	size_t dataSize = 0;
	double time = 0.;

	void capture(TA_context& source, size_t budget)
	{
		passes.clear();
		dataSize = 0;
		initial = source.rend;
		for (auto *list : { &initial.global_param_op, &initial.global_param_pt, &initial.global_param_tr })
			for (auto& poly : *list)
				poly.texture = poly.texture1 = nullptr;
		for (TA_context *pass = &source; pass; pass = pass->nextContext)
		{
			const auto bytes = pass->getTADataEnd() - pass->getTADataBegin();
			if (bytes < 0 || bytes > static_cast<ptrdiff_t>(TA_DATA_SIZE) || passes.size() >= MAX_PASSES
					|| size_t(bytes) + 32 > budget - dataSize)
			{
				passes.clear();
				return;
			}
			dataSize += bytes + 32;
			auto copy = std::make_unique<TA_context>();
			copy->Address = pass->Address;
			copy->lastFrameUsed = pass->lastFrameUsed;
			// No TA writes occur during replay. Reserve a guard packet for the parser.
			copy->tad.Reset(static_cast<u8 *>(allocAligned(32, bytes + 32)));
			if (!copy->getTADataBegin())
			{
				passes.clear();
				return;
			}
			std::memcpy(copy->getTADataBegin(), pass->getTADataBegin(), bytes);
			copy->tad.thd_data += bytes;
			std::memset(copy->tad.thd_data, 0, 32);
			if (!passes.empty())
				passes.back()->nextContext = copy.get();
			passes.push_back(std::move(copy));
		}
	}

	bool render()
	{
		auto& first = *passes.front();
		first.rend = initial;
		int width, height;
		getScaledFramebufferSize(first.rend, width, height);
		first.rend.framebufferWidth = width;
		first.rend.framebufferHeight = height;
		renderer->Process(&first);
		return renderer->Render() && renderer->Present();
	}
};

struct FrameDimensions
{
	int width = 0, height = 0;
	int displayWidth = 0, displayHeight = 0;
};

struct Image
{
	std::vector<u8> rgba;
	int width = 0, height = 0;
	bool nearest = false;
	std::string status;
#if defined(USE_VULKAN) && !defined(LIBRETRO)
	uint64_t outputId = 0;
	postprocess::ShaderPresentation sourcePresentation {};
	FrameDimensions sourceDimensions {};
#endif

	bool read(const postprocess::ShaderPresentation& presentation, const FrameDimensions& dimensions,
			[[maybe_unused]] uint64_t retainedId = 0) try
	{
		std::vector<u8> rgb;
		if (getInternalRenderHeight() > 2160)
			height = 2160;
#if defined(USE_VULKAN) && !defined(LIBRETRO)
		if (retainedId)
		{
			if (!readRetainedOutput(retainedId, rgb, width, height))
				return false;
		}
		else
#endif
#ifdef USE_HIKARU
		if (settings.platform.isHikaru())
		{
			if (!hikaru::frontend::getLastFrame(rgb, width, height))
				return false;
		}
		else
#endif
		if (!renderer || !renderer->GetLastFrame(rgb, width, height))
			return false;
		if (width <= 0 || height <= 0 || rgb.size() != uint64_t(width) * height * 3)
			return false;
#if defined(USE_VULKAN) && !defined(LIBRETRO)
		if (isVulkan(config::RendererType) && !settings.platform.isHikaru())
		{
			outputId = retainedOutputId();
			sourcePresentation = presentation;
			sourceDimensions = dimensions;
		}
#endif

		// A display-space pass can include the window bars. Only compare the
		// game rectangle, so the divider crosses the same pixels on each side.
		const int stride = width;
		int x = 0, y = 0;
		if (presentation.hasBorders())
		{
			const auto scale = [](int position, int source, int output) {
				return int((int64_t(position) * output + source / 2) / source);
			};
			x = scale(presentation.x, presentation.width, width);
			y = scale(presentation.y, presentation.height, height);
			width = scale(presentation.x + presentation.contentWidth, presentation.width, width) - x;
			height = scale(presentation.y + presentation.contentHeight, presentation.height, height) - y;
			if (width <= 0 || height <= 0)
				return false;
		}
		nearest = !config::LinearInterpolation && (!isVulkan(config::RendererType) || config::FinalScaling.get() <= 0);
		const int sourceWidth = width, sourceHeight = height;
		// Limit retained images even when the backend returns an ultrawide
		// or rotated display image larger than the requested dimensions.
		constexpr size_t maxPixels = 4096 * 2304;
		if (size_t(width) * height > maxPixels)
		{
			const double scale = std::sqrt(double(maxPixels) / (double(width) * height));
			width = std::max(1, int(width * scale));
			height = std::max(1, int(height * scale));
		}
		rgba.resize(size_t(width) * height * 4);
		for (int row = 0; row < height; ++row)
		{
			auto *dst = rgba.data() + size_t(row) * width * 4;
			const auto *src = rgb.data() + ((y + size_t(row) * sourceHeight / height) * stride + x) * 3;
			for (int column = 0; column < width; ++column)
			{
				const auto *pixel = src + (width == sourceWidth ? column : size_t(column) * sourceWidth / width) * 3;
				*dst++ = pixel[0];
				*dst++ = pixel[1];
				*dst++ = pixel[2];
				*dst++ = 255;
			}
		}
		if (!postprocess::configuredShaderPaths().empty())
		{
			const auto shader = postprocess::getShaderChainStatusSummary();
			if (!shader.error.empty())
				status = shader.error;
			else if (shader.activePath.empty())
				status = T("The display shader is inactive.");
			else
				status = T("Display shader active");
		}
#if defined(USE_VULKAN) && !defined(LIBRETRO)
		if (config::fsrSelected())
		{
			const auto result = settings.platform.isHikaru() || config::StereoSbs
					? fsr::FrameStatus::Unsupported : fsr::captureStatus();
			if (!status.empty())
				status += "\n";
			status += options::fsrStatusText(result);
		}
#endif
		if (!status.empty())
			status += "\n";
		if (dimensions.width > 0 && dimensions.height > 0 && dimensions.displayWidth > 0 && dimensions.displayHeight > 0)
			status += std::string(T("Render")) + " " + std::to_string(dimensions.width) + "x" + std::to_string(dimensions.height)
					+ "  |  " + T("Display") + " " + std::to_string(dimensions.displayWidth) + "x" + std::to_string(dimensions.displayHeight);
		else
			status += std::string(T("Capture")) + " " + std::to_string(width) + "x" + std::to_string(height);
		if (dimensions.displayWidth > 0 && dimensions.displayHeight > 0 && isVulkan(config::RendererType)
				&& (dimensions.displayWidth > width || dimensions.displayHeight > height))
			status += std::string("\n") + T("Capture") + " " + std::to_string(width) + "x" + std::to_string(height);
		return true;
	}
	catch (const FlycastException& e)
	{
		WARN_LOG(RENDERER, "Graphics comparison readback failed: %s", e.what());
		return false;
	}
	catch (const std::bad_alloc& e)
	{
		WARN_LOG(RENDERER, "Graphics comparison image allocation failed: %s", e.what());
		return false;
	}

	float aspect() const { return float(width) / height; }

	// Downsample the completed display image. Even a low-memory clip must
	// run the shader chain at exactly the same size as the still.
	std::shared_ptr<Image> reduced(int divisor) const
	{
		auto result = std::make_shared<Image>();
		result->status = status;
		result->width = (width + divisor - 1) / divisor;
		result->height = (height + divisor - 1) / divisor;
		result->rgba.resize(size_t(result->width) * result->height * 4);
		auto *dst = result->rgba.data();
		for (int y = 0; y < height; y += divisor)
			for (int x = 0; x < width; x += divisor)
			{
				const int rows = std::min(divisor, height - y);
				const int cols = std::min(divisor, width - x);
				const int count = rows * cols;
				int r = count / 2, g = r, b = r;
				for (int j = 0; j < rows; ++j)
				{
					auto *src = rgba.data() + ((y + j) * width + x) * 4;
					for (int i = 0; i < cols; ++i, src += 4)
					{
						r += src[0];
						g += src[1];
						b += src[2];
					}
				}
				*dst++ = u8(r / count);
				*dst++ = u8(g / count);
				*dst++ = u8(b / count);
				*dst++ = 255;
			}
		return result;
	}
};

using Snapshot = std::shared_ptr<Image>;

struct Bank
{
	const char *name;
	Profile profile;
	Snapshot image;
	std::vector<Snapshot> loop;
	Snapshot paused;
	int pausedFrame = -1;
	std::weak_ptr<Image> uploaded;
	RenderType rendererType {};
	bool framebuffer = false;
	bool stale = false;
	unsigned moment = 0;

	void clearLoop()
	{
		loop.clear();
		paused.reset();
		pausedFrame = -1;
	}

	void captureProfile()
	{
		profile.capture();
		rendererType = config::RendererType;
		framebuffer = config::EmulateFramebuffer;
	}

	ImTextureID texture(const Snapshot& frame)
	{
		if (!frame)
			return {};
		ImTextureID id = imguiDriver->getTexture(name);
		// One texture per bank, even during playback. A driver reset can also
		// invalidate the named texture without changing the selected frame.
		if (!id || frame != uploaded.lock())
		{
			id = imguiDriver->updateStreamingTexture(name, frame->rgba.data(), frame->width, frame->height, frame->nearest);
			if (id)
				uploaded = frame;
		}
		return id;
	}
};

struct Difference
{
	static constexpr const char *name = "##graphicsCompareDifference";
	std::weak_ptr<Image> left, right;
	int gain = 0;
	View::Mode mode = View::Mode::Color;
	std::vector<u8> pixels;

	void sameSize(const Image& a, const Image& b, int multiplier)
	{
		size_t pos = 0;
#if defined(__SSE2__) || defined(_M_X64)
		const auto scale = _mm_set1_epi16(short(multiplier));
		const auto alpha = _mm_set1_epi32(int(0xff000000u));
		const auto zero = _mm_setzero_si128();
		for (; pos + 16 <= pixels.size(); pos += 16)
		{
			const auto x = _mm_loadu_si128(reinterpret_cast<const __m128i *>(a.rgba.data() + pos));
			const auto y = _mm_loadu_si128(reinterpret_cast<const __m128i *>(b.rgba.data() + pos));
			const auto delta = _mm_or_si128(_mm_subs_epu8(x, y), _mm_subs_epu8(y, x));
			const auto low = _mm_mullo_epi16(_mm_unpacklo_epi8(delta, zero), scale);
			const auto high = _mm_mullo_epi16(_mm_unpackhi_epi8(delta, zero), scale);
			_mm_storeu_si128(reinterpret_cast<__m128i *>(pixels.data() + pos),
					_mm_or_si128(_mm_packus_epi16(low, high), alpha));
		}
#endif
		for (; pos < pixels.size(); pos += 4)
		{
			for (size_t c = pos; c < pos + 3; ++c)
				pixels[c] = u8(std::min(255, std::abs(a.rgba[c] - b.rgba[c]) * multiplier));
			pixels[pos + 3] = 255;
		}
	}

	void align(const Image& grid, const Image& other, int multiplier)
	{
		std::vector<int> columns(grid.width);
		for (int x = 0; x < grid.width; ++x)
			columns[x] = int((2LL * x + 1) * other.width / (2LL * grid.width)) * 4;
		for (int y = 0; y < grid.height; ++y)
		{
			const size_t row = (2LL * y + 1) * other.height / (2LL * grid.height);
			const auto *src = other.rgba.data() + row * other.width * 4;
			size_t pos = size_t(y) * grid.width * 4;
			for (int x : columns)
			{
				for (int channel = 0; channel < 3; ++channel)
					pixels[pos + channel] = u8(std::min(255, std::abs(grid.rgba[pos + channel] - src[x + channel]) * multiplier));
				pixels[pos + 3] = 255;
				pos += 4;
			}
		}
	}

	void detail(const Image& grid, const Image& other, bool gridFirst, int multiplier, View::Mode kind)
	{
		// Keep just three rows of paired luminance samples. Extend the outer
		// pixels so the image border itself never becomes a high-contrast edge.
		struct Pair { int a, b; };
		const int stride = grid.width + 2;
		std::vector<Pair> rows(3 * stride);
		std::vector<int> columns(grid.width);
		for (int x = 0; x < grid.width; ++x)
			columns[x] = int((2LL * x + 1) * other.width / (2LL * grid.width)) * 4;
		const auto luma = [](const u8 *p) { return (54 * p[0] + 183 * p[1] + 19 * p[2] + 128) >> 8; };
		const auto fill = [&](Pair *row, int y) {
			const size_t otherY = (2LL * y + 1) * other.height / (2LL * grid.height);
			const auto *src = grid.rgba.data() + size_t(y) * grid.width * 4;
			const auto *peer = other.rgba.data() + otherY * other.width * 4;
			for (int x = 0; x < grid.width; ++x)
				row[x] = { luma(src + x * 4), luma(peer + columns[x]) };
			row[-1] = row[0];
			row[grid.width] = row[grid.width - 1];
		};
		Pair *above = rows.data() + 1, *center = above + stride, *below = center + stride;
		fill(center, 0);
		std::copy_n(center - 1, stride, above - 1);
		u8 *dst = pixels.data();
		for (int y = 0; y < grid.height; ++y)
		{
			fill(below, std::min(y + 1, grid.height - 1));
			for (int x = 0; x < grid.width; ++x, dst += 4)
			{
				if (kind == View::Mode::Sharpness)
				{
					// Compare absolute Laplacian responses. Tint the stronger
					// response with that side's badge color, regardless of grid.
					const int a = 4 * center[x].a - center[x - 1].a - center[x + 1].a - above[x].a - below[x].a;
					const int b = 4 * center[x].b - center[x - 1].b - center[x + 1].b - above[x].b - below[x].b;
					const int delta = std::abs(a) - std::abs(b);
					const bool first = (delta > 0) == gridFirst;
					const int value = std::min(255, (std::abs(delta) * multiplier + 2) / 4);
					dst[0] = u8(first ? value / 3 : value);
					dst[1] = u8(first ? value * 7 / 8 : value * 3 / 4);
					dst[2] = u8(first ? value : value / 3);
				}
				else
				{
					// Sobel is linear. Filtering the difference also detects an
					// edge that changed direction but kept the same strength.
					const auto delta = [](Pair p) { return p.a - p.b; };
					const int tl = delta(above[x - 1]), tr = delta(above[x + 1]);
					const int bl = delta(below[x - 1]), br = delta(below[x + 1]);
					const int dx = tr + br - tl - bl + 2 * (delta(center[x + 1]) - delta(center[x - 1]));
					const int dy = bl + br - tl - tr + 2 * (delta(below[x]) - delta(above[x]));
					dst[0] = dst[1] = dst[2] = u8(std::min(255, ((std::abs(dx) + std::abs(dy)) * multiplier + 2) / 4));
				}
				dst[3] = 255;
			}
			std::swap(above, center);
			std::swap(center, below);
		}
	}

	ImTextureID texture(const Snapshot& a, const Snapshot& b, int multiplier, View::Mode kind)
	{
		ImTextureID id = imguiDriver->getTexture(name);
		if (id && gain == multiplier && mode == kind && left.lock() == a && right.lock() == b)
			return id;
		// Sample corresponding pixel centers on the denser grid, before
		// any UI blending, badges or magnification.
		const auto& grid = a->rgba.size() >= b->rgba.size() ? *a : *b;
		const auto& other = &grid == a.get() ? *b : *a;
		pixels.resize(grid.rgba.size());
		if (kind != View::Mode::Color)
			detail(grid, other, &grid == a.get(), multiplier, kind);
		else if (grid.width == other.width && grid.height == other.height)
			sameSize(grid, other, multiplier);
		else
			align(grid, other, multiplier);
		id = imguiDriver->updateStreamingTexture(name, pixels.data(), grid.width, grid.height, true);
		if (id)
		{
			left = a;
			right = b;
			gain = multiplier;
			mode = kind;
		}
		return id;
	}
};

enum class Capture { Initial, Single, Motion };

struct Comparison
{
	Bank banks[bankCount] { { "##graphicsCompareA" }, { "##graphicsCompareB" }, { "##graphicsCompareC" } };
	Profile original;
	Scene scene;
	// The last scene is also the full-size still. Earlier scenes contain only
	// copied PVR data, never guest state, VMU data or renderer-owned textures.
	std::vector<Scene> earlier;
	size_t sceneBytes = 0;
	size_t commandBudget = sceneBudget;
	size_t imageBudget = 0;
	int length = 0;
	int quality = 0;
	int speed = 0;
	int requestedFrames = 0;
	int captureCount = 0;
	int clipDivisor = 1;
	int cacheDivisor = 1;
	std::vector<double> offsets;
	uint64_t lastCycles = 0;
	int replayIndex = 0;
	int startFrame = 0;
	int seek = -1;
	int retiredBank = -1;
	bool resume = false;
	unsigned moment = 0;
	postprocess::ShaderPresentation presentation {};
	FrameDimensions dimensions {};
	View view;
	Difference difference;
	Panel panel = Panel::Quick;
	Capture capture = Capture::Initial;
	int edit = 1;
	int target = -1;
	int cursor = -1;
	bool expanded = false;
#ifdef HOLLYCAST_HAVE_FG
	bool originalSupportsFrameGen = false;
	bool startFrameGenPreview = false;
	int frameGenDebug = 0;
#endif
	bool waiting = false;
	bool ready = false;
	bool reading = false;
	bool rendering = false;
	bool preparing = false;
	bool building = false;
	bool playing = false;
	uint64_t generation = 0;
#if defined(USE_VULKAN) && !defined(LIBRETRO)
	bool refreshOutput = false;
	Clock::time_point nextOutputRead {};
#endif
	Clock::time_point deadline, playStart;
	std::string message;

	int left() const { return view.left - 'A'; }
	int right() const { return view.right - 'A'; }
	int indexAt(int position) const { return view.letter(position) - 'A'; }
	bool included(int index) const { return view.triple || index == left() || index == right(); }
	int count() const { return int(offsets.size()); }
	int clipStart() const { return int(earlier.size()) + 1 - count(); }
	Scene& at(int frame) { return frame < int(earlier.size()) ? earlier[frame] : scene; }
	const Snapshot& display(const Bank& bank) const
	{
		if (cursor < 0 || cursor >= int(bank.loop.size()))
			return bank.image;
		if (!playing && cursor == bank.pausedFrame)
			return bank.paused;
		return bank.loop[cursor];
	}

	void startClock()
	{
		startFrame = cursor;
		playStart = Clock::now();
		playing = true;
	}

	int capacity(int requested, int divisor) const
	{
		// A newly selected profile can still be waiting for its first replay.
		// Estimate it from a visible capture and recheck actual readbacks.
		Snapshot estimate;
		for (int i = 0; i < view.size(); ++i)
		{
			const auto& image = banks[indexAt(i)].image;
			if (image && (!estimate || image->rgba.size() > estimate->rgba.size()))
				estimate = image;
		}
		if (!estimate)
			return 0;
		uint64_t bytes[bankCount] {}, reserve = 0;
		for (int i = 0; i < view.size(); ++i)
		{
			const auto& image = banks[indexAt(i)].image;
			const auto& s = image ? image : estimate;
			bytes[i] = motion::rgbaBytes((s->width + divisor - 1) / divisor, (s->height + divisor - 1) / divisor);
			if (divisor > 1)
				reserve += s->rgba.size();
		}
		return motion::frameLimit(requested, imageBudget, bytes[0], bytes[1], reserve, bytes[2]);
	}

	bool fitsCache(size_t additional, size_t fullSize) const
	{
		uint64_t bytes = additional;
		for (int i = 0; i < view.size(); ++i)
		{
			const int index = indexAt(i);
			const auto& bank = banks[index];
			for (const auto& frame : bank.loop)
				bytes += frame->rgba.size();
			if (cacheDivisor > 1)
			{
				const auto& paused = bank.paused ? bank.paused : bank.image;
				bytes += index == target ? fullSize : paused ? paused->rgba.size() : 0;
			}
		}
		return bytes <= imageBudget;
	}

	bool busy() const { return rendering || reading || preparing || building || (target >= 0 && target != edit); }

	bool canReplay() const
	{
		return !scene.passes.empty() && renderer && !config::EmulateFramebuffer && !settings.platform.isHikaru();
	}

	bool canRecord() const
	{
		if (!canReplay() || !settings.platform.isConsole())
			return false;
		for (int i = 0; i < view.size(); ++i)
		{
			const auto& bank = banks[indexAt(i)];
			if (bank.framebuffer || bank.rendererType != config::RendererType.get())
				return false;
		}
		return true;
	}

	void apply(const Profile& profile)
	{
		if (profile.matchesCurrent())
			return;
		const auto previous = postprocess::configuredShaderPaths();
		const auto technique = config::PostProcessShaderTechnique.get();
		const auto params = config::PostProcessShaderParameters.get();
		profile.apply();
		if (previous != postprocess::configuredShaderPaths() || technique != config::PostProcessShaderTechnique.get()
				|| params != config::PostProcessShaderParameters.get())
			postprocess::requestShaderChainReload();
		generation = postprocess::shaderChainReloadGeneration();
	}

	void schedule(int index)
	{
#if defined(USE_VULKAN) && !defined(LIBRETRO)
		refreshOutput = false;
#endif
		apply(banks[index].profile);
		if (!canReplay())
		{
			target = -1;
			building = false;
			return;
		}
		target = index;
		replayIndex = building ? clipStart() + std::max(0, seek) : int(earlier.size());
		deadline = Clock::now() + std::chrono::milliseconds(building ? 1 : 90);
	}

	void changed()
	{
		Bank& bank = banks[edit];
#if defined(USE_VULKAN) && !defined(LIBRETRO)
		const bool outputOnly = cursor < 0 && bank.image && bank.image->outputId && bank.moment == moment
				&& ((!bank.stale && target < 0) || (refreshOutput && target == edit))
				&& generation == postprocess::shaderChainReloadGeneration() && bank.profile.onlyOutputChanges();
#endif
		generation = postprocess::shaderChainReloadGeneration();
		bank.captureProfile();
		bank.stale = true;
		bank.clearLoop();
		cursor = -1;
		playing = false;
		schedule(edit);
#if defined(USE_VULKAN) && !defined(LIBRETRO)
		if (outputOnly && target == edit)
		{
			refreshOutput = true;
			deadline = std::max(Clock::now(), nextOutputRead);
		}
#endif
	}

	void copyFrom(int source)
	{
		// A source can be unrendered or from an earlier moment. Copy only
		// the options and always capture the destination from its own replay.
		apply(banks[source].profile);
		banks[edit].image.reset();
		changed();
	}

	void refreshVisible()
	{
		for (int i = 0; i < view.size(); ++i)
		{
			const int index = indexAt(i);
			auto& bank = banks[index];
			if (!bank.stale || bank.framebuffer)
				continue;
			if (target >= 0 && bank.profile.matchesCurrent())
			{
				bank.image = banks[target].image;
				bank.moment = moment;
				bank.stale = false;
				continue;
			}
			schedule(index);
			if (target >= 0)
				return;
		}
		target = -1;
		apply(banks[edit].profile);
	}

	void select(int index)
	{
		edit = index;
		if (!included(edit))
		{
			if (index < left())
				view.left = char('A' + index);
			else if (index > right())
				view.right = char('A' + index);
			else
				view.right = 'B';
		}
		apply(banks[edit].profile);
		// Release the outgoing loop before allocating another one.
		for (int i = 0; i < bankCount; ++i)
			if (!included(i))
			{
				banks[i].clearLoop();
				retiredBank = i;
			}
		if (cursor >= 0)
			buildLoop(playing, cursor);
		// A third loop may not fit. The newly selected still can still be shown.
		if (cursor < 0 && !building)
			refreshVisible();
	}

	void continueLoop()
	{
		for (int position = 0; position < view.size(); ++position)
		{
			const int i = indexAt(position);
			auto& bank = banks[i];
			if (seek >= 0)
			{
				if (bank.pausedFrame == seek)
					continue;
				bank.paused.reset();
				bank.pausedFrame = -1;
				if (seek == count() - 1)
				{
					bank.paused = bank.image;
					bank.pausedFrame = seek;
					continue;
				}
			}
			else if (int(bank.loop.size()) == count())
				continue;
			else
				bank.clearLoop();
			building = true;
			schedule(i);
			return;
		}
		target = -1;
		building = false;
		apply(banks[edit].profile);
		cursor = startFrame;
		if (seek < 0 && resume)
			startClock();
		else if (seek < 0 && cacheDivisor > 1)
		{
			pauseAt(cursor);
			return;
		}
		seek = -1;
	}

	void pauseAt(int frame)
	{
		playing = false;
		cursor = frame;
		if (cacheDivisor > 1)
		{
			seek = startFrame = frame;
			resume = false;
			continueLoop();
		}
	}

	void buildLoop(bool play = true, int from = 0)
	{
		const int divisor = view.showingDifference() ? 1 : clipDivisor;
		const int frames = capacity(std::min(captureCount, int(earlier.size()) + 1), divisor);
		if (frames < 2 || !canRecord())
		{
			failed(T("The selected profiles cannot be cached. Try a smaller window or a reduced clip."));
			return;
		}
		// End every variant on the same full-size still. A switch to
		// Difference can shorten the clip without discarding its commands.
		if (cacheDivisor != divisor || count() != frames)
			for (auto& bank : banks)
				bank.clearLoop();
		cacheDivisor = divisor;
		// Preserve the same recorded moment when changing the number of
		// profiles shortens the loop or makes room for earlier frames.
		startFrame = std::clamp(from + (cursor >= 0 ? frames - count() : 0), 0, frames - 1);
		cursor = seek = -1;
		playing = false;
		resume = play;
		offsets.resize(frames);
		const int start = clipStart();
		for (int i = 0; i < frames; ++i)
			offsets[i] = at(start + i).time - at(start).time;
		continueLoop();
	}

	void clearMotion()
	{
		cursor = seek = -1;
		playing = false;
		for (auto& bank : banks)
			bank.clearLoop();
		offsets.clear();
		earlier.clear();
		sceneBytes = 0;
		lastCycles = 0;
	}

	void failed(const char *reason)
	{
		cursor = seek = -1;
		playing = false;
		for (auto& bank : banks)
			bank.clearLoop();
		target = -1;
		reading = building = rendering = false;
		apply(banks[edit].profile);
		message = reason;
	}

	void arm(Capture mode)
	{
		clearMotion();
		commandBudget = sceneBudget;
		if (mode == Capture::Motion)
		{
			imageBudget = motion::cacheBudget(process_memory::availableBytes());
			commandBudget = std::min<size_t>(sceneBudget * 3, imageBudget / 6);
			clipDivisor = 1 << quality;
			requestedFrames = clipLengths[length];
			captureCount = capacity(requestedFrames, view.showingDifference() ? 1 : clipDivisor);
			if (captureCount < 2)
			{
				message = T("Not enough memory for this clip. Try a smaller window or a reduced clip.");
				return;
			}
		}
		capture = mode;
		waiting = true;
		ready = reading = false;
		target = -1;
		scene = {};
		presentation = {};
		dimensions = {};
		deadline = Clock::now() + std::chrono::seconds(mode == Capture::Motion ? 10 : 4);
		if (gui_is_open())
		{
			GamepadDevice::load_system_mappings();
			gui_resume_game();
		}
	}

	void initialize(const Snapshot& image)
	{
		original.capture();
#ifdef HOLLYCAST_HAVE_FG
		// The live trial restores the original renderer before it resumes.
		originalSupportsFrameGen = settings.platform.isConsole() && config::RendererType.get() == RenderType::Vulkan;
		frameGenDebug = static_cast<int>(framegen::debugView());
#endif
		previewSettings = true;
		Profile::deferSave(true);
		for (auto& bank : banks)
		{
			bank.captureProfile();
			bank.image = image;
		}
		if (!canReplay())
			return;

		const auto editable = [](const auto& option, const char *key) {
			return !option.isReadOnly() || config::isTransient("config", key);
		};
		// Prepare C's settings now but defer the expensive GPU allocation
		// until C is requested. Never present a copy of B as a rendered C.
		if (editable(config::RenderResolution, "rend.Resolution"))
		{
			const int current = getInternalRenderHeight();
			options::selectResolution(current < 1440 ? 1440 : std::max(2160, current));
		}
		if (editable(config::FinalScaling, "rend.FinalScaling"))
			config::FinalScaling.set(0);
		if (editable(config::FSRSharpness, "rend.FSRSharpness"))
			config::FSRSharpness.set(0);
		if (editable(config::FinalSharpness, "rend.FinalSharpness"))
			config::FinalSharpness.set(0);
		if (editable(config::FinalEdgeAA, "rend.FinalEdgeAA"))
			config::FinalEdgeAA.set(0);
		if (editable(config::SelectiveSupersampling, "rend.SelectiveSupersampling"))
			config::SelectiveSupersampling.set(false);
		if (editable(config::MixedResolution, "rend.MixedResolution"))
			config::MixedResolution.set(false);
		banks[2].captureProfile();
		banks[2].image.reset();
		banks[2].stale = true;
		apply(original);
#if defined(USE_VULKAN) && !defined(LIBRETRO)
		if (panel == Panel::Quick && isVulkan(config::RendererType) && !config::StereoSbs
				&& !config::Rotate90 && !postprocess::hasConfiguredShaderSelection()
				&& dimensions.width > 0 && dimensions.height > 0
				&& dimensions.width <= dimensions.displayWidth && dimensions.height <= dimensions.displayHeight
				&& (dimensions.width < dimensions.displayWidth || dimensions.height < dimensions.displayHeight)
				&& !options::locked(config::FinalScaling)
				&& (config::upscalerSelected() || config::UpscalingQuality == 0 || !options::locked(config::UpscalingQuality)))
		{
			// A and B share the same input size. Replay the alternate scene
			// because Fast Edge HUD sampling takes place before the resize.
			const bool fast = config::fastSelected();
			const int alternate = fast ? 0 : 1;
			if (fast)
			{
				const int height = getInternalRenderHeight();
				options::selectScaling(0);
				options::selectResolution(height);
				if (editable(config::LinearInterpolation, "rend.LinearInterpolation"))
					config::LinearInterpolation.set(true);
				if (editable(config::FinalSharpness, "rend.FinalSharpness"))
					config::FinalSharpness.set(0);
				if (editable(config::FinalEdgeAA, "rend.FinalEdgeAA"))
					config::FinalEdgeAA.set(0);
			}
			else
			{
				// A dormant preset must not change B's input size.
				if (!config::upscalerSelected() && config::UpscalingQuality != 0)
					config::UpscalingQuality.set(static_cast<int>(config::UpscalePreset::Manual));
				options::selectScaling(config::fastFinalScaling);
			}
			banks[alternate].captureProfile();
			banks[alternate].stale = true;
			schedule(alternate);
		}
#endif
	}
};

Comparison session;
std::atomic_bool visible { false }, flipRequested { false }, held { false }, canceled { false }, invalidated { false };
#ifdef HOLLYCAST_HAVE_FG
Clock::time_point nextFrameGenFlip;
#endif

void hide()
{
	visible = false;
	GamepadDevice::ClearGraphicsCompareHold();
	flipRequested = false;
}

void reset()
{
	hide();
	if (session.preparing)
		postprocess::finishShaderCompilation();
	if (previewSettings)
	{
		Profile::deferSave(false);
		previewSettings = false;
	}
	if (imguiDriver)
	{
		for (const Bank& bank : session.banks)
			imguiDriver->deleteTexture(bank.name);
		imguiDriver->deleteTexture(Difference::name);
	}
	session = {};
}

void finish(int keep)
{
	session.apply(keep < 0 ? session.original : session.banks[keep].profile);
	hide();
	Profile::deferSave(false);
	if (keep >= 0)
		SaveSettings();
	previewSettings = false;
	// Free CPU copies now. The current draw list can still refer to the
	// retained ImGui textures, so reset those at the next poll.
	session.clearMotion();
	session.scene = {};
	for (auto& bank : session.banks)
		bank.image.reset();
	session.difference = {};
	invalidated = true;
}

bool allowed()
{
	return game_started && !settings.network.online && !ggpo::active() && !settings.raHardcoreMode
			&& !settings.naomi.slave && !settings.naomi.multiboard && !gui_has_held_netplay_session();
}
}

bool active() { return visible.load(std::memory_order_relaxed); }
bool ownsConfig() { return previewSettings.load(); }
void flip()
{
	if (active()
#ifdef HOLLYCAST_HAVE_FG
			|| framegen::preview() >= 0
#endif
			)
		flipRequested = true;
}
void setHold(bool down) { held = down; }
void cancel() { canceled = true; }
void invalidate() { invalidated = true; }
bool replaying() { return session.rendering; }
bool needsImage() { return session.waiting || session.rendering || session.reading; }
bool preparingShader() { return session.preparing; }
bool available() { return !active() && !session.waiting && allowed(); }

void setFrameDimensions(int width, int height, int displayWidth, int displayHeight)
{
	session.dimensions = { width, height, displayWidth, displayHeight };
}

void setShaderPresentation(const postprocess::ShaderPresentation& presentation)
{
	if (needsImage())
		session.presentation = presentation;
}

void open(Panel panel)
{
	if (!available() || (emu.running() && !achievements::canPause()))
		return;
	// The first snapshot and every bank replay need the same viewport.
	SettingsNew::stopTextureFilterLiveTune();
	SettingsNew::closeShaderLiveTune();
	session.panel = panel;
	session.arm(Capture::Initial);
}

void record(TA_context& source)
{
	if (session.waiting && !session.ready)
		session.scene.capture(source, session.commandBudget - session.sceneBytes);
}

void presented(std::uint64_t cycles, std::uint32_t fieldCycles)
{
	if (!session.waiting || session.ready)
		return;
	if (session.capture == Capture::Motion && !session.scene.passes.empty())
	{
		if (!session.earlier.empty())
			session.scene.time = session.earlier.back().time
					+ motion::interval(session.lastCycles, cycles, fieldCycles, SH4_MAIN_CLOCK);
		session.lastCycles = cycles;
		session.sceneBytes += session.scene.dataSize;
		session.earlier.emplace_back(std::move(session.scene));
		session.scene = {};
		session.ready = int(session.earlier.size()) == session.captureCount || session.sceneBytes >= session.commandBudget;
	}
	else if (!session.scene.passes.empty() || config::EmulateFramebuffer || settings.platform.isHikaru()
			|| !session.earlier.empty())
		session.ready = true;
}

void poll()
{
	if (invalidated.exchange(false))
	{
#ifdef HOLLYCAST_HAVE_FG
		if (session.startFrameGenPreview)
		{
			framegen::previewDebug = static_cast<framegen::DebugView>(session.frameGenDebug);
			nextFrameGenFlip = Clock::now() + std::chrono::seconds(4);
		}
		framegen::previewSide = session.startFrameGenPreview ? 0 : -1;
#endif
		reset();
	}
#ifdef HOLLYCAST_HAVE_FG
	const int side = framegen::preview();
	if (side >= 0)
	{
		if (!allowed() || gui_is_open() || !emu.running() || canceled.exchange(false))
		{
			framegen::previewSide = -1;
			flipRequested = false;
		}
		else if (flipRequested.exchange(false) || Clock::now() >= nextFrameGenFlip)
		{
			framegen::previewSide = 1 - side;
			nextFrameGenFlip = Clock::now() + std::chrono::seconds(4);
		}
		return;
	}
#endif
	if (canceled.exchange(false) && active())
	{
		finish(-1);
		return;
	}
	if (session.waiting)
	{
		if (gui_state == GuiState::Loading)
			return;
		if (!allowed() || gui_is_open())
		{
			if (session.capture != Capture::Initial && game_started && !emu.running())
				session.apply(session.original);
			reset();
			return;
		}
		if (!session.ready && Clock::now() < session.deadline)
			return;

		gui_open_settings();
		if (gui_state != GuiState::Commands || emu.running())
		{
			reset();
			return;
		}
		auto image = std::make_shared<Image>();
		if (!image->read(session.presentation, session.dimensions))
		{
			if (session.capture != Capture::Initial)
				session.apply(session.original);
			reset();
			gui_error(T("No game image is available yet. Try Compare Graphics during gameplay."));
			return;
		}
		session.waiting = false;
		session.generation = postprocess::shaderChainReloadGeneration();
		if (session.capture == Capture::Initial)
			session.initialize(image);
		else
		{
			auto& bank = session.banks[session.edit];
			bank.image = std::move(image);
			bank.captureProfile();
			bank.stale = false;
			bank.moment = ++session.moment;
			session.message.clear();
			if (session.capture == Capture::Motion)
			{
				if (!session.earlier.empty())
				{
					session.scene = std::move(session.earlier.back());
					session.earlier.pop_back();
				}
				for (auto& other : session.banks)
					if (&other != &bank)
						other.stale = true;
				if (session.earlier.empty() || !session.canRecord())
					session.message = T("Motion capture needs at least two replayable frames. Showing the last still.");
				else
					session.buildLoop();
			}
		}
		visible = true;
	}
	if (!active())
		return;
	if (!session.view.showingDifference() && !session.difference.pixels.empty())
	{
		imguiDriver->deleteTexture(Difference::name);
		session.difference = {};
	}
	if (session.retiredBank >= 0)
	{
		// A radio button can change the pair after the previous draw list
		// has referenced a texture. Wait until that list has been submitted.
		auto& bank = session.banks[session.retiredBank];
		imguiDriver->deleteTexture(bank.name);
		bank.uploaded.reset();
		session.retiredBank = -1;
	}
	if (gui_state != GuiState::Commands || !allowed() || emu.running())
	{
		if (!emu.running() && game_started)
			session.apply(session.original);
		reset();
		return;
	}
	if (session.reading)
	{
		auto& bank = session.banks[session.target];
		auto image = std::make_shared<Image>();
		if (!image->read(session.presentation, session.dimensions))
			session.failed(T("Image capture failed. Showing the previous preview."));
		else
		{
			session.reading = false;
			session.message.clear();
			if (session.seek >= 0)
			{
				if (!session.fitsCache(0, image->rgba.size()))
				{
					session.failed(T("The paused frames exceed available memory. Try a smaller window."));
					return;
				}
				bank.paused = std::move(image);
				bank.pausedFrame = session.seek;
				session.continueLoop();
			}
			else
			{
				if (session.building)
				{
					// Recheck actual readback sizes. A resized window or
					// shader can exceed the pre-recording estimate.
					auto cached = session.cacheDivisor == 1 ? image : image->reduced(session.cacheDivisor);
					if (!session.fitsCache(cached->rgba.size(), image->rgba.size()))
					{
						session.failed(T("The rendered frames exceed available memory. Try Half or Quarter."));
						return;
					}
					bank.loop.push_back(std::move(cached));
					if (int(bank.loop.size()) < session.count())
					{
						++session.replayIndex;
						session.deadline = Clock::now() + std::chrono::milliseconds(1);
						return;
					}
				}
				// At full size the still and the last frame share one image.
				bank.image = std::move(image);
				bank.moment = session.moment;
				bank.stale = false;
				if (session.building)
					session.continueLoop();
				else
					session.refreshVisible();
			}
		}
	}
	if (session.building || (session.target >= 0 && session.target != session.edit))
		return;
	if (!session.banks[session.edit].profile.matchesCurrent()
			|| session.generation != postprocess::shaderChainReloadGeneration())
		session.changed();
	if (session.playing)
	{
		if (session.view.showingDifference() && session.cacheDivisor > 1)
		{
			session.buildLoop(true, session.cursor);
			return;
		}
		const auto elapsed = std::chrono::duration<double>(Clock::now() - session.playStart);
		session.cursor = motion::frameAt(session.offsets, session.startFrame, elapsed.count(), 1. / (1 << session.speed));
	}
}

bool renderPending()
{
	if (!active() || session.target < 0 || Clock::now() < session.deadline || emu.running())
		return false;
	if (!session.canReplay())
	{
		session.failed(T("This scene cannot be replayed. Capture a new frame."));
		return false;
	}
	// Show the loading notice for one UI frame before the GPU compiler
	// consumes its ready signal, just as during live tuning.
	if (!session.preparing && postprocess::shaderCompilationPending())
		return false;
	if (!session.preparing && postprocess::hasConfiguredShaderSelection()
			&& postprocess::getShaderChainStatusSummary().reloadGeneration != session.generation)
	{
		session.preparing = true;
		postprocess::prepareShaderCompilation();
		return false;
	}
	if (session.preparing && postprocess::shaderCompilationPending() && !postprocess::prepareShaderCompilation())
		return false;
	session.preparing = false;
#if defined(USE_VULKAN) && !defined(LIBRETRO)
	if (session.refreshOutput)
	{
		session.refreshOutput = false;
		auto& bank = session.banks[session.target];
		const auto& source = bank.image;
		auto image = std::make_shared<Image>();
		// A renderer switch, resize or intervening presentation invalidates
		// the source. In that case retain the normal replay scheduled below.
		if (source && source->outputId && image->read(source->sourcePresentation, source->sourceDimensions, source->outputId)
				&& image->width == source->width && image->height == source->height)
		{
			bank.image = std::move(image);
			bank.stale = false;
			session.message.clear();
			session.nextOutputRead = Clock::now() + std::chrono::milliseconds(33);
			session.refreshVisible();
			return false;
		}
	}
#endif
	session.presentation = {};
	session.dimensions = {};
	session.rendering = true;
	Scene& scene = session.at(session.replayIndex);
	bool rendered;
	try {
		rendered = scene.render();
	} catch (...) {
		session.failed(T("The renderer could not preview this scene."));
		throw;
	}
	session.rendering = false;
	if (!rendered)
	{
		session.failed(T("No image returned. Capture a new frame to refresh the preview."));
		return false;
	}
	if (&scene != &session.scene)
		// The next bank reparses the immutable TA input. Release expanded
		// vertices, indices and texture references between motion frames.
		scene.passes.front()->rend = {};
	session.reading = true;
	return true;
}

namespace
{
void quickControls()
{
	graphics_compare::drawQuickScalingControls();
	const int height = getInternalRenderHeight();
	const std::string current = std::to_string(height) + "p";
	ImGui::BeginDisabled(options::resolutionLocked() || (config::upscalerSelected()
			&& config::UpscalingQuality != 0 && options::locked(config::UpscalingQuality)));
	if (ImGui::BeginCombo(T("Internal resolution"), current.c_str()))
	{
		for (int value : options::quickResolutions)
		{
			if (ImGui::Selectable((std::to_string(value) + "p").c_str(), value == height))
				options::selectResolution(value);
			if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
				graphics_help::tooltip(options::resolutionTip(value).c_str());
		}
		ImGui::EndCombo();
	}
	else
		graphics_help::tooltip(options::resolutionHelp());
	ImGui::EndDisabled();
	ImGui::BeginDisabled(config::LinearInterpolation.isReadOnly());
	ImGui::Checkbox(T("Linear interpolation"), &config::LinearInterpolation.get());
	graphics_help::tooltip(options::linearHelp());
	ImGui::EndDisabled();
	graphics_compare::drawQuickOutputFilters();
	ImGui::TextWrapped("%s", T("Video has more graphics settings. Adjust one side at a time, then choose which settings to keep."));
}

void panelContents(Capture& capture)
{
	const char *panels[] = { T("Quick settings"), T("Video"), T("Shaders"), T("Filtering"), T("Changes") };
	const char *panelHelp[] = {
		T("Adjust common settings such as internal resolution and output filters."),
		T("Open video settings for this profile. Options that affect the entire emulator are hidden here."),
		T("Choose and adjust display shaders for the selected profile. Display shaders bypass FSR 1 and Fast Edge."),
		T("Choose how to filter game textures and which texture sizes to process."),
		T("List the settings that differ between the selected profiles.")
	};
	int panel = static_cast<int>(session.panel);
	ImGui::SetNextItemWidth(-1.f);
	if (graphics_help::combo("##Graphics panel", panel, panels,
			T("Choose which settings to edit or review the differences between profiles."), panelHelp))
		session.panel = static_cast<Panel>(panel);
	ImGui::Separator();

	const char *edits[] = { T("Edit A"), T("Edit B"), T("Edit C") };
	const char *editHelp[] = {
		T("Preview changes to A while keeping B and C unchanged."),
		T("Preview changes to B while keeping A and C unchanged."),
		T("Preview changes to C while keeping A and B unchanged.")
	};
	ImGui::BeginDisabled(session.target >= 0);
	for (int i = 0; i < bankCount; ++i)
	{
		if (i)
			ImGui::SameLine();
		if (ImGui::RadioButton(edits[i], session.edit == i))
			session.select(i);
		graphics_help::tooltip(editHelp[i]);
	}
	const char *copyLabels[] = { T("Copy from A"), T("Copy from B"), T("Copy from C") };
	const char *copyHelp[] = {
		T("Replace the selected profile's settings with A's settings and refresh its preview."),
		T("Replace the selected profile's settings with B's settings and refresh its preview."),
		T("Replace the selected profile's settings with C's settings and refresh its preview.")
	};
	bool first = true;
	for (int i = 0; i < bankCount; ++i)
	{
		if (i == session.edit)
			continue;
		if (!first && ImGui::GetItemRectSize().x + ImGui::CalcTextSize(copyLabels[i]).x
				+ 2 * ImGui::GetStyle().FramePadding.x + ImGui::GetStyle().ItemSpacing.x <= ImGui::GetContentRegionAvail().x)
			ImGui::SameLine();
		if (ImGui::Button(copyLabels[i]))
			session.copyFrom(i);
		graphics_help::tooltip(copyHelp[i]);
		first = false;
	}
	ImGui::EndDisabled();
	if (!session.message.empty())
		ImGui::TextWrapped("%s", session.message.c_str());

	const auto& left = session.banks[session.left()];
	const auto& right = session.banks[session.right()];
	const auto& last = session.banks[session.indexAt(session.view.size() - 1)];
	if (session.target >= 0)
		ImGui::TextDisabled("%s %c", T("Updating..."), 'A' + session.target);
	else if (left.stale || right.stale || last.stale)
		ImGui::TextWrapped("%s", T("Capture a new frame to show the changed settings."));
	else if (left.moment != right.moment || left.moment != last.moment)
		ImGui::TextWrapped("%s", T("These frames were captured at different times."));
	else if (session.cursor >= 0)
	{
		const auto& preview = session.display(left);
		ImGui::TextDisabled("%s   %dx%d   /   %s", T("Motion preview"), preview->width, preview->height, T("Game paused"));
		if (session.count() < session.requestedFrames)
			ImGui::TextWrapped("%s", T("Memory or recording time limited this clip to fewer frames."));
	}
	else
		ImGui::TextDisabled("%s", T("Same frame  /  Game paused"));
	if (session.view.mode == View::Mode::Color)
		ImGui::TextWrapped("%s", T("Absolute RGB difference. Black pixels match. Different sizes are aligned by relative pixel position."));
	else if (session.view.mode == View::Mode::Sharpness)
		ImGui::TextWrapped("%s", T("Stronger fine detail appears cyan for the first profile and amber for the second. Black means equal local contrast."));
	else if (session.view.mode == View::Mode::Edges)
		ImGui::TextWrapped("%s", T("Bright pixels mark changes in edge strength, position or direction. Black means matching edges."));

	ImGui::BeginDisabled(session.target >= 0);
	const char *captures[] = { T("Capture next frame A"), T("Capture next frame B"), T("Capture next frame C") };
	if (ImGui::Button(captures[session.edit]))
		capture = Capture::Single;
	graphics_help::tooltip(T("Advance gameplay and replace only the selected still. This clears the motion clip."));
	const char *record = T("Record motion");
	if (ImGui::GetItemRectSize().x + ImGui::CalcTextSize(record).x + ImGui::GetStyle().FramePadding.x * 2
			+ ImGui::GetStyle().ItemSpacing.x <= ImGui::GetContentRegionAvail().x)
		ImGui::SameLine();
	ImGui::BeginDisabled(!session.canRecord());
	if (ImGui::Button(record))
		capture = Capture::Motion;
	graphics_help::tooltip(T("Advance gameplay to record a new clip, then replay it with the selected profiles. Available memory can limit its length."));
	const char *lengths[] = { T("12 frames"), T("30 frames"), T("60 frames") };
	const char *lengthHelp[] = {
		T("Record up to 12 frames for a quick check with the lowest memory use."),
		T("Record up to 30 frames to follow a short movement."),
		T("Record up to 60 frames for the longest loop. This uses the most memory.")
	};
	const char *qualities[] = { T("Full"), T("Half"), T("Quarter") };
	const char *qualityHelp[] = {
		T("Keep the full capture resolution during playback for the most detail."),
		T("Halve the width and height of each playback frame to save memory."),
		T("Use a quarter of the width and height for the lowest memory use during playback.")
	};
	const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * .5f;
	ImGui::SetNextItemWidth(half);
	graphics_help::combo("##Motion length", session.length, lengths,
			T("Choose how many game frames to record for the next motion comparison."), lengthHelp);
	ImGui::SameLine();
	ImGui::SetNextItemWidth(-1.f);
	graphics_help::combo("##Motion quality", session.quality, qualities,
			T("Choose the next loop's playback resolution. Pausing and Difference always use full detail."), qualityHelp);
	ImGui::EndDisabled();
#ifdef HOLLYCAST_HAVE_FG
	if (session.originalSupportsFrameGen)
	{
		const auto choices = options::frameGenDebug();
		ImGui::TextUnformatted(T("Frame Generation Diagnostics (B)"));
		ImGui::SetNextItemWidth(-1.f);
		graphics_help::combo("##FrameGenDebug", session.frameGenDebug, choices.labels, choices.description, choices.tips);
		if (ImGui::Button(T("Compare frame generation live")))
			session.startFrameGenPreview = true;
		graphics_help::tooltip(T("Compare a 30 FPS game with real frames (A) and the last selected frame generation preset (B). The view switches every four seconds or when you press Compare Flip. Pause to stop. Unsaved comparison edits are discarded."));
	}
#endif
	ImGui::EndDisabled();
	if (!session.canReplay())
		ImGui::TextWrapped("%s", T("Same-frame replay is unavailable. Capture advances gameplay and updates one preview."));
	else if (!session.canRecord())
		ImGui::TextWrapped("%s", T("Motion needs Dreamcast, one renderer and framebuffer emulation off for all selected profiles."));
	else
		ImGui::TextWrapped("%s", T("Capture and recording advance gameplay. Replays use the textures available at pause."));
	ImGui::Separator();

	// Another bank temporarily owns the live configuration during replay.
	// Do not show its settings under the selected editor's name.
	if (session.building || (session.target >= 0 && session.target != session.edit))
		return;
	ImGui::BeginDisabled(session.busy());
	ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * .54f);
	ImGui::BeginDisabled(session.target >= 0);
	const bool loaded = profileControls();
	ImGui::EndDisabled();
	if (loaded)
		session.changed();
	switch (session.panel)
	{
	case Panel::Quick:
		quickControls();
		break;
	case Panel::Video:
		SettingsNew::renderVideoTab();
		break;
	case Panel::Shaders:
		SettingsNew::renderShaderTab();
		break;
	case Panel::Filtering:
		SettingsNew::renderTextureFilterControls();
		break;
	case Panel::Changes:
	{
		for (int i = 1; i < session.view.size(); ++i)
		{
			if (session.view.triple)
				ImGui::Text("A / %c", session.view.letter(i));
			const auto diff = left.profile.differences(session.banks[session.indexAt(i)].profile);
			if (diff.empty())
				ImGui::TextWrapped("%s", T("Both sides use the same settings."));
			for (const auto& line : diff)
				ImGui::TextWrapped("%s", line.c_str());
		}
		ImGui::TextWrapped("%s", T("Timing and threading take effect during play. Cheats and some texture changes require a reload. Stereo captures show the left eye."));
		break;
	}
	}
	ImGui::PopItemWidth();
	ImGui::EndDisabled();
	ImGui::Separator();
	for (int i = 0; i < bankCount; ++i)
	{
		const auto& bank = session.banks[i];
		if (!bank.image)
		{
			ImGui::TextWrapped("%c   %s   %s", 'A' + i, bank.profile.summary().c_str(), T("Select to preview"));
			continue;
		}
		ImGui::TextWrapped("%c   %s", 'A' + i, bank.profile.summary().c_str());
		const auto& shown = session.display(bank);
		if (shown && !shown->status.empty())
			ImGui::TextWrapped("%s", shown->status.c_str());
	}
}

void viewer(const ImVec2& size)
{
	if (flipRequested.exchange(false))
		session.view.flip();
	session.view.hold = held;
	View::Frame frames[bankCount];
	Snapshot images[bankCount];
	for (int i = 0; i < session.view.size(); ++i)
	{
		auto& bank = session.banks[session.indexAt(i)];
		images[i] = session.display(bank);
		if (!images[i])
			continue;
		auto& frame = frames[i];
		frame.label = bank.profile.summary();
		frame.aspect = images[i]->aspect();
		for (int j = 0; j < i; ++j)
			if (images[j] == images[i])
				frame.texture = frames[j].texture;
		if (!frame.texture)
			frame.texture = bank.texture(images[i]);
	}
	ImTextureID difference {};
	if (session.view.showingDifference() && images[0] && images[1] && !session.building)
		difference = session.difference.texture(images[0], images[1], session.view.gain, session.view.mode);
	session.view.draw(frames, ImGui::GetCursorScreenPos(), size, size.x < uiScaled(560), difference);
}

void motionControls()
{
	if (session.building)
	{
		const int step = session.seek >= 0 ? session.seek : int(session.banks[session.target].loop.size());
		ImGui::Text("%s  %c   %d / %d", T("Rendering motion"), 'A' + session.target, step + 1, session.count());
		return;
	}
	if (session.earlier.empty())
		return;

	ImGui::BeginDisabled(session.target >= 0 || !session.canRecord());
	const bool togglePlayback = ImGui::Button(session.playing ? T("Pause loop") : T("Play loop"));
	graphics_help::tooltip(session.playing ? T("Pause the loop to inspect the current frame at full resolution.")
			: T("Replay the recorded clip with the selected profiles while the game stays paused."));
	if (togglePlayback)
	{
		if (session.playing)
			session.pauseAt(session.cursor);
		else if (session.cursor < 0 || (session.view.showingDifference() && session.cacheDivisor > 1))
			session.buildLoop(true, std::max(0, session.cursor));
		else
			session.startClock();
	}
	ImGui::EndDisabled();
	if (session.cursor < 0 || session.building)
		return;
	ImGui::SameLine();
	const bool showStill = ImGui::Button(T("Still frame"));
	graphics_help::tooltip(T("Return to the still captures. You can play the clip again later."));
	if (showStill)
	{
		session.playing = false;
		session.cursor = -1;
		return;
	}
	const auto sameRow = [](float width) {
		if (ImGui::GetContentRegionAvail().x >= ImGui::GetItemRectSize().x + width + ImGui::GetStyle().ItemSpacing.x)
			ImGui::SameLine();
	};
	const char *speeds[] = { "100%", "50%", "25%" };
	const char *speedHelp[] = {
		T("Play the loop at the original game speed."),
		T("Play at half speed to follow fast motion."),
		T("Play at quarter speed to inspect changes between frames.")
	};
	const float speedWidth = ImGui::CalcTextSize("100%").x + ImGui::GetFrameHeight() + 2 * ImGui::GetStyle().FramePadding.x;
	sameRow(speedWidth);
	ImGui::SetNextItemWidth(speedWidth);
	if (graphics_help::combo("##Motion speed", session.speed, speeds,
			T("Adjust playback speed without changing the game's speed."), speedHelp) && session.playing)
		session.startClock();
	const int count = session.count();
	const float stepWidth = ImGui::GetFrameHeight() * 1.3f;
	sameRow(2 * stepWidth + ImGui::GetStyle().ItemSpacing.x);
	if (ImGui::Button("<###Previous frame", ImVec2(stepWidth, 0)))
		session.pauseAt((session.cursor + count - 1) % count);
	graphics_help::tooltip(T("Pause on the previous frame. The first frame wraps to the last."));
	ImGui::SameLine();
	if (ImGui::Button(">###Next frame", ImVec2(stepWidth, 0)))
		session.pauseAt((session.cursor + 1) % count);
	graphics_help::tooltip(T("Pause on the next frame. The last frame wraps to the first."));
	if (ImGui::GetContentRegionAvail().x >= uiScaled(580))
		ImGui::SameLine();
	ImGui::SetNextItemWidth(-1.f);
	int frame = session.cursor + 1;
	const auto format = std::string("%d / ") + std::to_string(count);
	if (ImGui::SliderInt("##Motion frame", &frame, 1, count, format.c_str(), ImGuiSliderFlags_NoInput))
		session.pauseAt(frame - 1);
	graphics_help::tooltip(T("Choose a frame to pause and inspect it at full resolution in all selected profiles."));
}
}

void draw()
{
	fullScreenWindow(false);
	const auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
			| ImGuiWindowFlags_NoScrollWithMouse | (session.rendering ? ImGuiWindowFlags_NoInputs : 0);
	int keep = -2;
	Capture capture = Capture::Initial;
	if (ImGui::Begin("###GraphicsCompare", nullptr, flags))
	{
		const float width = ImGui::GetContentRegionAvail().x;
		if (ImGui::Button(T("Cancel")))
			keep = -1;
		graphics_help::tooltip(T("Close the comparison and restore the original graphics settings. Gameplay stays at the latest capture."));
		ImGui::BeginDisabled(session.target >= 0);
		const char *uses[] = { T("Use A"), T("Use B"), T("Use C") };
		const char *useHelp[] = {
			T("Save the graphics settings from A and close the comparison."),
			T("Save the graphics settings from B and close the comparison."),
			T("Save the graphics settings from C and close the comparison.")
		};
		for (int i = 0; i < bankCount; ++i)
		{
			ImGui::SameLine();
			if (ImGui::Button(uses[i]))
				keep = i;
			graphics_help::tooltip(useHelp[i]);
		}
		ImGui::EndDisabled();
		if (width >= uiScaled(500))
			ImGui::SameLine();
		const bool toggleExpanded = ImGui::Button(session.expanded ? T("Edit") : T("Expand"));
		graphics_help::tooltip(session.expanded ? T("Show the settings panel again to edit a profile.")
				: T("Hide the settings panel to give the comparison more room."));
		if (toggleExpanded)
			session.expanded = !session.expanded;
		const float pairWidth = ImGui::CalcTextSize("A / B / C").x + ImGui::GetFrameHeight() + 2 * ImGui::GetStyle().FramePadding.x;
		if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + pairWidth <= ImGui::GetCursorScreenPos().x + width)
			ImGui::SameLine();
		ImGui::BeginDisabled(session.target >= 0);
		const char *pairs[] = { "A / B", "A / C", "B / C", "A / B / C" };
		const char *pairHelp[] = {
			T("Compare A with B and select B for editing."),
			T("Compare A with C and select C for editing."),
			T("Compare B with C and select C for editing."),
			T("Show A, B and C together. Move either divider or magnify the same area in all three profiles.")
		};
		int pair = session.view.triple ? 3 : session.left() + session.right() - 1;
		ImGui::SetNextItemWidth(pairWidth);
		if (graphics_help::combo("##Graphics pair", pair, pairs,
				T("Choose a pair for blending or difference views, or split the screen between all three profiles."), pairHelp))
		{
			session.view.selectProfiles(pair);
			session.select(session.view.triple ? session.edit : session.right());
		}
		ImGui::EndDisabled();
		motionControls();
		const ImVec2 room = ImGui::GetContentRegionAvail();
		if (session.expanded)
			viewer(room);
		else
		{
			const bool stack = room.x < uiScaled(860.f) || room.y > room.x;
			const auto gap = ImGui::GetStyle().ItemSpacing;
			const ImVec2 canvas = stack ? ImVec2(room.x, room.y * .55f - gap.y)
					: ImVec2(room.x - std::clamp(room.x * .36f, uiScaled(370), uiScaled(600)) - gap.x, room.y);
			viewer(canvas);
			if (!stack)
				ImGui::SameLine();
			if (ImGui::BeginChild("##GraphicsControls", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_DragScrolling))
				panelContents(capture);
			ImGui::EndChild();
		}
	}
	ImGui::End();
	if (session.rendering)
		return;
#ifdef HOLLYCAST_HAVE_FG
	if (session.startFrameGenPreview)
	{
		// This test uses the real presentation path. Never mix generated
		// frames into paused scene replay or persist the trial setting.
		finish(-1);
		GamepadDevice::load_system_mappings();
		session.startFrameGenPreview = gui_resume_game();
		return;
	}
#endif
	if (!session.busy() && !session.banks[session.edit].profile.matchesCurrent())
		session.changed();
	if (keep != -2)
		finish(keep);
	else if (capture != Capture::Initial && session.target < 0)
	{
		session.arm(capture);
		if (session.waiting)
			hide();
	}
}

} // namespace graphics_compare
