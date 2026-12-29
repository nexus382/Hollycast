// Portions Copyright 2026 The Hollycast Authors
#pragma once

#if defined(USE_VULKAN) && !defined(LIBRETRO)
#define HOLLYCAST_HAVE_FG
#include "option.h"
#include <algorithm>
#include <atomic>

namespace config
{
// Keep the original key so existing settings and command-line overrides still work.
inline Option<bool, false> FrameGeneration("rend.AMDFrameGeneration", false);
inline Option<int, false> FrameGenMode("rend.FrameGenMode", 0);
inline Option<int, false> FrameGenTarget("rend.FrameGenTarget", 60);
inline Option<int, false> FrameGenQuality("rend.FrameGenQuality", 1);
inline Option<bool, false> FrameGenLowPower("rend.FrameGenLowPower", false);
inline Option<int, false> FrameGenMotion("rend.FrameGenMotion", 0);
inline Option<bool, false> FrameGenHud("rend.FrameGenHud", true);
inline Option<int, false> FrameGenProtection("rend.FrameGenProtection", 70);
inline Option<int, false> FrameGenPacing("rend.FrameGenPacing", 0);
inline Option<int, false> FrameGenStats("rend.FrameGenStats", 0);
inline Option<int, false> FrameGenDebug("rend.FrameGenDebug", 0);
}

namespace framegen
{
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
inline int portableQuality() noexcept
{
	return config::FrameGenLowPower ? 0 : std::clamp(config::FrameGenQuality.get(), 0, 2);
}
inline DebugView debugView() noexcept
{
	const int side = preview();
	if (side >= 0)
		return side == 1 ? previewDebug.load(std::memory_order_relaxed) : DebugView::Normal;
	const int view = config::FrameGenDebug.get();
	return view >= 0 && view <= static_cast<int>(DebugView::Coverage) ? static_cast<DebugView>(view) : DebugView::Normal;
}
inline bool enabled() noexcept
{
	const int side = preview();
	return side < 0 ? config::FrameGeneration.get() : side == 1;
}
}
#endif
