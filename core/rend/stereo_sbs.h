// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include "rend/transform_matrix.h"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace stereo_sbs
{
enum class Layout { Half, Full };

inline Layout layout()
{
#ifdef HOLLYCAST_HAVE_STEREO_SBS
	return config::StereoFullSbs || config::StereoNativeFullSbs ? Layout::Full : Layout::Half;
#else
	return Layout::Half;
#endif
}

inline void getVideoShift(float& x, float& y, float displayAspect, bool scene)
{
	::getVideoShift(x, y, displayAspect);
	// Full SBS can change the projected scene width while keeping the allocated target width.
	if (displayAspect > 0.f && scene && config::Widescreen && config::SuperWidescreen)
		x *= getWidescreenHorizontalScale() / getWidescreenHorizontalScale(displayAspect);
}

inline bool supportsRenderer(RenderType type)
{
	return type == RenderType::Vulkan || type == RenderType::DirectX11 || type == RenderType::OpenGL;
}

inline bool requested([[maybe_unused]] RenderType type)
{
#ifdef HOLLYCAST_HAVE_STEREO_SBS
	return supportsRenderer(type) && settings.platform.isConsole() && config::StereoSbs
			&& !config::EmulateFramebuffer && !config::Rotate90;
#else
	return false;
#endif
}

inline constexpr float MinNearCutoff = 0.0001f;
inline constexpr float MaxNearCutoff = 1024.f;

// Signed separation, convergence, maximum NDC shift, and near cutoff (zero when disabled).
inline glm::vec4 vertexParams([[maybe_unused]] unsigned eye)
{
#ifdef HOLLYCAST_HAVE_STEREO_SBS
	const float strength = config::StereoSeparation;
	const float maxShift = 0.025f * std::min(std::abs(strength) / config::DefaultStereoSeparation, 1.f);
	const float nearCutoff = config::StereoNearCutoffEnabled
			? std::clamp(config::StereoNearCutoff.get(), MinNearCutoff, MaxNearCutoff) : 0.f;
	return {eye == 0 ? strength : -strength, config::StereoConvergence.get(), maxShift, nearCutoff};
#else
	return {};
#endif
}

// Rectangles are measured from the top left of the captured desktop frame.
inline Rect menuRectangle(unsigned eye, int width, int height)
{
	if (width < 2 || height <= 0)
		return {};
	const int eyeWidth = width / 2;
	const int x = static_cast<int>(eye) * eyeWidth;
	if (layout() == Layout::Half)
		return {{x, 0}, {eyeWidth, height}};

	// Fit the logical 16:9 menu independently of the game's aspect ratio.
	const int menuWidth = std::max(1, static_cast<int>(
			std::min<int64_t>(eyeWidth, static_cast<int64_t>(height) * 16 / 9)));
	const int menuHeight = std::max(1, static_cast<int>(
			std::min<int64_t>(height, static_cast<int64_t>(eyeWidth) * 9 / 16)));
	return {{x + (eyeWidth - menuWidth) / 2, (height - menuHeight) / 2}, {menuWidth, menuHeight}};
}

inline Rect eyeRectangle(unsigned eye, int width, int height, int topInset, float gameAspect)
{
	if (width < 2 || height <= 0)
		return {};
	const Layout mode = layout();
	const int eyeWidth = width / 2;
	int inset = std::clamp(topInset, 0, height);
	if (mode == Layout::Full && inset > 0)
	{
		const Rect menu = menuRectangle(eye, width, height);
		// Reserve through the bottom of the actual bar, including its offset in the eye.
		inset = menu.origin.y + static_cast<int>((static_cast<int64_t>(inset) * menu.size.y + height - 1) / height);
	}

	const int x = static_cast<int>(eye) * eyeWidth;
	if (gameAspect <= 0.f)
		return {{x, inset}, {eyeWidth, height - inset}};

	const auto fit = [&](int top, float aspect) {
		const int availableHeight = height - top;
		int dx = 0;
		int dy = 0;
		getWindowboxDimensions(eyeWidth, availableHeight, aspect, dx, dy, false);
		return Rect{{x + dx, top + dy}, {eyeWidth - 2 * dx, availableHeight - 2 * dy}};
	};
	if (mode == Layout::Half)
		return fit(inset, gameAspect * 0.5f);

	// Keep the largest centered fit unless the bar overlaps it. Move it down
	// without resizing if it still fits between the bar and the bottom edge.
	Rect game = fit(0, gameAspect);
	if (game.origin.y >= inset)
		return game;
	if (game.size.y > height - inset)
		return fit(inset, gameAspect);
	game.origin.y = inset;
	return game;
}

inline float nativeFullEyeAspect(bool stereo, int width, int height, int topInset)
{
	if (!stereo || layout() != Layout::Full)
		return 0.f;
	const Rect rect = eyeRectangle(0, width, height, topInset, 0.f);
	if (rect.size.y <= 0)
		return 0.f;
	const float aspect = static_cast<float>(rect.size.x) / rect.size.y;
	// Super Widescreen extends the standard widescreen projection on wider eyes.
	if (config::Widescreen && config::SuperWidescreen && !config::StretchToFill)
		return std::max(aspect, 16.f / 9.f);
	return aspect;
}

inline glm::ivec2 overlaySize(const Rect& canvas, int width, int height)
{
	if (layout() != Layout::Full || canvas.size.y <= 0)
		return {width, height};

	// Keep the capture's logical height so the UI scales uniformly into the Full SBS eye.
	const auto logicalWidth = static_cast<int64_t>(canvas.size.x) * height;
	return {static_cast<int>((logicalWidth + canvas.size.y / 2) / canvas.size.y), height};
}
}
