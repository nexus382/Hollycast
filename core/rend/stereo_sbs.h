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
	return config::StereoFullSbs || config::StereoNativeFullSbs ? Layout::Full : Layout::Half;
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
inline glm::vec4 vertexParams(unsigned eye)
{
	const float strength = config::StereoSeparation;
	const float maxShift = 0.025f * std::min(std::abs(strength) / config::DefaultStereoSeparation, 1.f);
	const float nearCutoff = config::StereoNearCutoffEnabled
			? std::clamp(config::StereoNearCutoff.get(), MinNearCutoff, MaxNearCutoff) : 0.f;
	return {eye == 0 ? strength : -strength, config::StereoConvergence.get(), maxShift, nearCutoff};
}

// Rectangles are measured from the top left of the captured desktop frame.
inline Rect eyeRectangle(unsigned eye, int width, int height, int topInset, float gameAspect)
{
	if (width < 2 || height <= 0)
		return {};
	const Layout mode = layout();
	const int eyeWidth = width / 2;
	// When each half can hold a full-height 16:9 eye, treat the frame as native double-wide.
	// On narrower captures, Virtual Desktop's Full SBS view uses the middle half of the frame.
	const bool centerCrop = mode == Layout::Full && static_cast<int64_t>(eyeWidth) * 9 < static_cast<int64_t>(height) * 16;
	const int packedHeight = centerCrop ? height / 2 : height;
	// The duplicated menu bar fits the same vertical area as gameplay.
	const int inset = centerCrop
			? static_cast<int>(static_cast<int64_t>(std::clamp(topInset, 0, height)) * packedHeight / height)
			: std::clamp(topInset, 0, height);
	const int eyeHeight = packedHeight - inset;
	int dx = 0;
	int dy = 0;
	if (gameAspect > 0.f)
		getWindowboxDimensions(eyeWidth, eyeHeight, mode == Layout::Half ? gameAspect * 0.5f : gameAspect,
				dx, dy, false);
	return {{static_cast<int>(eye) * eyeWidth + dx, (height - packedHeight) / 2 + inset + dy},
			{eyeWidth - 2 * dx, eyeHeight - 2 * dy}};
}

inline float nativeFullEyeAspect(bool stereo, int width, int height, int topInset)
{
	if (!stereo || layout() != Layout::Full)
		return 0.f;
	const Rect rect = eyeRectangle(0, width, height, topInset, 0.f);
	return rect.size.y > 0 ? static_cast<float>(rect.size.x) / rect.size.y : 0.f;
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
