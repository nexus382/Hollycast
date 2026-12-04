// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include "rend/transform_matrix.h"
#include <algorithm>
#include <cmath>

namespace stereo_sbs
{
enum class Layout { Half, VirtualDesktop, Full };

inline Layout layout()
{
	if (config::StereoNativeFullSbs)
		return Layout::Full;
	return config::StereoFullSbs ? Layout::VirtualDesktop : Layout::Half;
}

inline float nativeFullEyeAspect(bool stereo, int width, int height, int topInset)
{
	if (!stereo || layout() != Layout::Full || width < 2 || height <= topInset)
		return 0.f;
	return static_cast<float>(width / 2) / (height - topInset);
}

inline void getVideoShift(float& x, float& y, float displayAspect, bool scene)
{
	::getVideoShift(x, y, displayAspect);
	// Native Full changes the projected scene width while keeping the allocated target width.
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
	const Layout mode = layout();
	const int eyeWidth = width / 2;
	// Virtual Desktop crops the top and bottom quarters when unpacking its Full SBS mode.
	const int packedHeight = mode == Layout::VirtualDesktop ? height / 2 : height;
	// The duplicated menu bar is scaled into the same strip.
	const int inset = std::clamp(mode == Layout::VirtualDesktop ? topInset / 2 : topInset, 0, packedHeight);
	const int eyeHeight = packedHeight - inset;
	int dx = 0;
	int dy = 0;
	if (gameAspect > 0.f)
		getWindowboxDimensions(eyeWidth, eyeHeight, mode == Layout::Half ? gameAspect * 0.5f : gameAspect,
				dx, dy, false);
	return {{static_cast<int>(eye) * eyeWidth + dx, (height - packedHeight) / 2 + inset + dy},
			{eyeWidth - 2 * dx, eyeHeight - 2 * dy}};
}
}
