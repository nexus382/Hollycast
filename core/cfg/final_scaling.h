// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include "option.h"

namespace config
{
inline Option<int, false> FinalScaling("rend.FinalScaling", 0);
inline constexpr int automaticFinalScaling = 3;
inline constexpr int fsrFinalScaling = 4;
inline constexpr int fastFinalScaling = 5;
// Manual preserves the input resolution of existing installations and profiles.
enum class UpscalePreset { Manual, Performance, Balanced, Quality };
inline Option<int, false> UpscalingQuality("rend.UpscalingQuality", static_cast<int>(UpscalePreset::Manual));
inline constexpr int defaultFSRSharpness = 50;
inline Option<int, false> FSRSharpness("rend.FSRSharpness", defaultFSRSharpness);
inline constexpr int defaultFastSharpness = 60;
inline constexpr int maxFastSharpness = 300;
inline Option<int, false> FastSharpness("rend.FastSharpness", defaultFastSharpness);
inline Option<bool, false> FastHud("rend.FastHud", true);
inline Option<bool, false> SelectiveSupersampling("rend.SelectiveSupersampling", false);
inline Option<bool, false> MixedResolution("rend.MixedResolution", false);
inline Option<bool, false> AdaptiveResolution("rend.AdaptiveResolution", false);
inline Option<int, false> AdaptiveMinPercent("rend.AdaptiveMinPercent", 67);

inline bool fsrSelected()
{
	return isVulkan(RendererType) && FinalScaling == fsrFinalScaling;
}

inline bool fastSelected()
{
	return isVulkan(RendererType) && FinalScaling == fastFinalScaling;
}

inline bool upscalerSelected()
{
	return fastSelected() || fsrSelected();
}

// Fractional enlargements repeat a different number of pixels per column.
// Leave exact multiples, including 1:1, under the user's interpolation setting.
constexpr bool fractionalFinalScale(unsigned width, unsigned height, unsigned outputWidth, unsigned outputHeight)
{
	return width && height && (outputWidth % width != 0 || outputHeight % height != 0);
}

inline Option<bool, false> FinalAntiRinging("rend.FinalAntiRinging", true);
inline Option<int, false> FinalSharpening("rend.FinalSharpening", 3);
inline Option<int, false> FinalSharpness("rend.FinalSharpness", 0);
inline Option<int, false> FinalEdgeAA("rend.FinalEdgeAA", 0);
}
