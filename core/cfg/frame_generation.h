// Portions Copyright 2026 The Hollycast Authors
#pragma once

#if defined(USE_VULKAN) && !defined(LIBRETRO)
#define HOLLYCAST_HAVE_FG
#include "option.h"
#include <atomic>

namespace config
{
// Keep the existing keys so earlier settings and command-line overrides still work.
inline Option<bool, false> FrameGeneration("rend.AMDFrameGeneration", false);
inline Option<int, false> FrameGenQuality("rend.FrameGenQuality", 2);
inline Option<bool, false> FrameGenLowPower("rend.FrameGenLowPower", false);
}

namespace framegen
{
enum class Preset { Off, Performance, Quality };

inline bool performance() noexcept
{
	// Legacy Low Power and Performance both select the lighter preset.
	return config::FrameGenLowPower || config::FrameGenQuality == 0;
}

inline Preset preset() noexcept
{
	if (!config::FrameGeneration)
		return Preset::Off;
	return performance() ? Preset::Performance : Preset::Quality;
}

inline void setPreset(Preset value)
{
	// Keep the last active preset for the live A/B preview when switched off.
	if (value != Preset::Off)
	{
		config::FrameGenQuality.set(value == Preset::Performance ? 0 : 2);
		config::FrameGenLowPower.set(false);
	}
	config::FrameGeneration.set(value != Preset::Off);
}

enum class DebugView { Normal, GeneratedOnly, MotionVectors, Confidence, Fallback, Coverage };

// Share of changing samples with a distinct midpoint. A negative value means
// there is no valid sample, including when the scene is still.
inline std::atomic<float> coveragePercent { -1.f };

struct Stats
{
	float realFps = 0;
	float generatedFps = 0;
	float presentedFps = 0;
};

const char *status() noexcept;
Stats stats() noexcept;

// A live A/B preview is deliberately separate from persistent rendering settings.
inline std::atomic<int> previewSide { -1 };
inline std::atomic<DebugView> previewDebug { DebugView::Normal };
inline int preview() noexcept { return previewSide.load(std::memory_order_acquire); }
inline DebugView debugView() noexcept
{
	return preview() == 1 ? previewDebug.load(std::memory_order_relaxed) : DebugView::Normal;
}
inline bool enabled() noexcept
{
	const int side = preview();
	return side < 0 ? config::FrameGeneration.get() : side == 1;
}
}
#endif
