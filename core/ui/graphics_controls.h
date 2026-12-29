// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include "cfg/final_scaling.h"
#include "cfg/frame_generation.h"
#include "imgui.h"
#include "oslib/i18n.h"
#include "rend/osd.h"
#include "rend/postprocess/shader_chain.h"
#include "rend/transform_matrix.h"
#if defined(USE_VULKAN) && !defined(LIBRETRO)
#include "rend/vulkan/fsr_status.h"
#endif
#include "graphics_help.h"
#include "stdclass.h"
#include <algorithm>
#include <cstdlib>
#include <iterator>

namespace graphics_compare
{
namespace options
{
using i18n::T;

template<size_t N>
struct Choices
{
	const char *description;
	const char *labels[N];
	const char *tips[N];
};

inline Choices<4> scaling()
{
	return {
		T("Choose the resize filter used when Upscaling Method is Off."),
		{ T("Standard"), T("Bicubic"), T("Lanczos"), T("Automatic") },
		{
			T("Follow Linear Interpolation. Turn it off for crisp pixel blocks or on for smoother transitions."),
			T("Blend a wider area for smoother curves and fewer blocky steps. Fine detail can look softer than Lanczos."),
			T("Preserve more fine detail when resizing. Bright or dark outlines can appear near strong edges. Try Anti-ringing if you see them."),
			T("Use linear filtering for uneven scaling to avoid irregular pixel widths. Whole-number scales follow Linear Interpolation.")
		}
	};
}

inline Choices<3> upscaleMethod()
{
	return {
		T("Render the game at a lower resolution and upscale it to the selected target. Frame generation works independently."),
		{ T("Off"), T("Fast Edge"), T("AMD FSR 1") },
		{
			T("Use the manual internal resolution and the resize filter under Advanced Scaling."),
			T("Reconstruct edges and restore texture contrast in one pass. Use HUD enhancement for small text and counters."),
			T("Use AMD FidelityFX Super Resolution 1 to reconstruct edges, then sharpen the enlarged image in a second pass.")
		}
	};
}

inline Choices<4> upscaleQuality()
{
	return {
		T("Choose how much detail to render before upscaling to Target Resolution. Adaptive Resolution can lower the input further."),
		{ T("Quality"), T("Balanced"), T("Performance"), T("Manual") },
		{
			T("Render at about 89% of each target dimension for finer detail. A 1080p target uses 960p input."),
			T("Render at about 78% of each target dimension to balance detail and GPU cost. A 1080p target uses 840p input."),
			T("Render at about 67% of each target dimension to reduce scene rendering work. A 1080p target uses 720p input."),
			T("Choose the input size yourself. The upscaler enlarges it to the game area in the window when there is room.")
		}
	};
}

inline Choices<4> sharpen()
{
	return {
		T("Choose how to restore contrast after scaling. FSR 1 and Fast Edge have their own sharpening controls."),
		{ T("Off"), T("Contrast adaptive"), T("Edge aware"), T("Automatic") },
		{
			T("Disable output sharpening. Edge AA can still smooth diagonal steps. FSR and Fast Edge sharpening work independently."),
			T("Increase local contrast in all directions and ease off on very strong edges. High amounts can emphasize grain."),
			T("Sharpen along contours to limit outlines across their edges. Useful for thin strokes and detailed textures."),
			T("Adapt to local contrast and scaling. Protect thin lines and reduce sharpening where it would undo diagonal smoothing.")
		}
	};
}

inline const char *linearHelp()
{
	return T("Blend nearby pixels when resizing for smoother edges. Turn off to keep crisp pixel blocks. Bicubic, Lanczos, FSR 1, Fast Edge and fractional Automatic scaling choose their own filters.");
}

inline const char *fsrSharpnessHelp()
{
	return T("Adjust FSR 1's contrast-adaptive sharpening (RCAS). Zero keeps only the upscale. Reduce the amount if you see bright outlines or grain. This setting is independent of Output Sharpness.");
}

inline const char *fastHudHelp()
{
	return T("Sample small, flat, transparent overlays more precisely before Fast Edge enlarges the picture. This can smooth text and counters. Turn it off if small sprites look soft. Requires Per Strip or Per Triangle sorting.");
}

inline const char *fastSharpnessHelp()
{
	return T("Adjust Fast Edge reconstruction and texture contrast from 0% to 300%. The default is 60%. Higher settings can accentuate grain, outlines and shimmering. Zero disables added sharpening while output edge AA remains available.");
}

inline const char *selectiveSupersamplingHelp()
{
	return T("Take extra subpixel samples at higher-contrast texture edges on 3D surfaces. This smooths texture edges, not polygon silhouettes. Advanced texture filters, paletted textures, bump maps, punch-through polygons and render-to-texture passes are excluded. Requires Vulkan with Per Triangle or Per Strip sorting and full framebuffer emulation off.");
}

inline const char *mixedResolutionHelp()
{
	return T("Keep the main scene at full resolution while reducing higher-resolution render-to-texture effects. It applies when their scale is above the guest resolution and Render To Texture Buffer is off. Requires Vulkan with Per Triangle or Per Strip sorting and full framebuffer emulation off.");
}

inline const char *adaptiveResolutionHelp()
{
#ifdef __ANDROID__
	return T("Adjust internal resolution to stay within the GPU frame budget. Battery Saver and thermal pressure can lower the maximum. The selected minimum still applies. Paused in Compare Graphics, during frame generation and during selective texture supersampling.");
#else
	return T("Lower internal resolution when GPU work misses the frame budget, down to the selected minimum. It pauses in Compare Graphics, during frame generation, with selective texture supersampling, and in unsupported rendering modes.");
#endif
}

inline const char *adaptiveMinHelp()
{
	return T("Set the lowest internal resolution Adaptive Resolution can use as a percentage of the configured height. Higher values preserve detail but leave less room to reduce GPU work.");
}

#if defined(USE_VULKAN) && !defined(LIBRETRO)
inline const char *fsrStatusText(fsr::FrameStatus status)
{
	switch (status)
	{
	case fsr::FrameStatus::Active:
		return T("AMD FSR 1 active");
	case fsr::FrameStatus::NoUpscale:
		return T("FSR 1 bypassed. Lower Internal Resolution or enlarge the window.");
	case fsr::FrameStatus::DisplayShader:
		return T("Display shaders bypass FSR 1. Clear the shader stack to enable it.");
	case fsr::FrameStatus::Unsupported:
		return T("FSR 1 is unavailable for Hikaru and side-by-side 3D.");
	case fsr::FrameStatus::Unavailable:
		return T("FSR 1 is unavailable. Vulkan is using regular scaling.");
	default:
		return "";
	}
}
#endif

inline const char *antiRingingHelp()
{
	return T("Limit bright and dark halos near strong edges when resizing with Bicubic or Lanczos. Turning it off can make edges look crisper.");
}

inline const char *outputSharpnessHelp()
{
	return T("Increase fine contrast in ordinary Vulkan output. Zero turns sharpening off.");
}

inline const char *outputEdgeHelp()
{
	return T("Smooth diagonal steps in ordinary Vulkan output and Fast Edge. Higher amounts can soften fine detail. FSR 1 uses its own edge filter.");
}

#ifdef HOLLYCAST_HAVE_FG
inline Choices<3> frameGenPreset()
{
	return {
		T("Insert one estimated frame between game frames in 30 FPS Dreamcast games. Game speed and input sampling stay the same. Fast motion can leave trails and controls may feel delayed."),
		{ T("Off"), T("Performance"), T("Quality") },
		{
			T("Show only the frames drawn by the game. Choose this for the lowest input delay."),
			T("Use a shorter motion search and larger areas to reduce GPU work. Try this if Quality causes uneven motion."),
			T("Track smaller details and use depth when available. Start here for moving characters and thin edges. This uses more GPU time.")
		}
	};
}

inline Choices<6> frameGenDebug()
{
	return {
		T("Inspect generated frames on side B of the live comparison. Choose Normal to see regular playback."),
		{ T("Normal"), T("Generated frames only"), T("Motion vectors"), T("Motion confidence"),
		  T("Fallback / held pixels"), T("Interpolation coverage") },
		{
			T("Alternate each generated frame with the next real frame."),
			T("Show each generated frame in both display slots. Look for ghosting or broken edges during motion."),
			T("Gray means stationary. Red increases for motion to the right and green for motion down. Blue shows confidence."),
			T("Brighter pixels indicate more reliable motion estimates. Dark areas are less certain."),
			T("Orange marks held pixels. Cyan marks interpolation. Stable areas appear in dim grayscale."),
			T("Of the pixels that change between game frames, cyan pixels differ from both originals. Orange pixels match an original. Black means unchanged. The percentage estimates the cyan share of changing pixels.")
		}
	};
}
#endif


// Test launches supply starting values for these controls. Keep real game
// overrides locked and use the same rules in Video and the comparison panel.
inline bool locked(const config::Option<int, false>& setting)
{
	if (!setting.isReadOnly())
		return false;
	if (&setting == &config::FinalScaling)
		return !config::isTransient("config", "rend.FinalScaling");
	if (&setting == &config::UpscalingQuality)
		return !config::isTransient("config", "rend.UpscalingQuality");
	if (&setting == &config::FSRSharpness)
		return !config::isTransient("config", "rend.FSRSharpness");
	if (&setting == &config::FastSharpness)
		return !config::isTransient("config", "rend.FastSharpness");
	if (&setting == &config::AdaptiveMinPercent)
		return !config::isTransient("config", "rend.AdaptiveMinPercent");
	if (&setting == &config::FinalSharpening)
		return !config::isTransient("config", "rend.FinalSharpening");
	if (&setting == &config::FinalSharpness)
		return !config::isTransient("config", "rend.FinalSharpness");
	if (&setting == &config::FinalEdgeAA)
		return !config::isTransient("config", "rend.FinalEdgeAA");
#ifdef HOLLYCAST_HAVE_FG
	if (&setting == &config::FrameGenQuality)
		return !config::isTransient("config", "rend.FrameGenQuality");
#endif
	return true;
}

inline bool locked(const config::Option<bool, false>& setting)
{
	if (!setting.isReadOnly())
		return false;
	if (&setting == &config::FinalAntiRinging)
		return !config::isTransient("config", "rend.FinalAntiRinging");
	if (&setting == &config::FastHud)
		return !config::isTransient("config", "rend.FastHud");
	if (&setting == &config::SelectiveSupersampling)
		return !config::isTransient("config", "rend.SelectiveSupersampling");
	if (&setting == &config::MixedResolution)
		return !config::isTransient("config", "rend.MixedResolution");
	if (&setting == &config::AdaptiveResolution)
		return !config::isTransient("config", "rend.AdaptiveResolution");
#ifdef HOLLYCAST_HAVE_FG
	if (&setting == &config::FrameGeneration)
		return !config::isTransient("config", "rend.AMDFrameGeneration");
	if (&setting == &config::FrameGenLowPower)
		return !config::isTransient("config", "rend.FrameGenLowPower");
#endif
	return true;
}

inline void selectScaling(int mode)
{
	if (mode < 0 || mode > config::fastFinalScaling || locked(config::FinalScaling))
		return;
	config::FinalScaling.set(mode);
}

inline const char *resolutionHelp()
{
	if (getAutomaticUpscaleHeight())
		return T("Choose the resolution the upscaler produces. The game renders below this size. Match the game area in your window to avoid a second resize.");
	if (config::upscalerSelected())
		return T("Choose the size the game renders. Use an input smaller than the game area to upscale directly to the window.");
	return T("Choose the size the game renders before fitting the display. Raise it to smooth edges or lower it to reduce GPU work. Widescreen changes the width.");
}

inline std::string resolutionTip(int height)
{
	if (const int input = getAutomaticUpscaleHeight(height))
		return strprintf(T("Render at %dp and upscale to %dp with the selected preset. A higher target increases GPU work."), input, height);
	if (height == 480)
		return T("480p is the native 1x reference. It keeps the original detail and uses less GPU time than rendering larger images.");
	const double scale = height / 480.0;
	return strprintf(T("%dp requests %.2fx the native width and height, or %.2fx the pixels at the same aspect ratio. %s"),
			height, scale, scale * scale, height < 480
				? T("This saves rendering work but loses fine detail.")
				: T("More pixels can smooth jagged edges but cost more GPU time."));
}

inline bool resolutionLocked()
{
	return config::RenderResolution.isReadOnly() && !config::isTransient("config", "rend.Resolution");
}

inline bool qualityLocked()
{
	return resolutionLocked() || locked(config::UpscalingQuality);
}

inline int upscaleMethodIndex()
{
	return config::fastSelected() ? 1 : config::fsrSelected() ? 2 : 0;
}

inline void selectUpscaleMethod(int method)
{
	if (method < 0 || method > 2 || method == upscaleMethodIndex() || locked(config::FinalScaling))
		return;
	if (method != 0 && !config::upscalerSelected() && !qualityLocked() && config::UpscalingQuality == 0)
		config::UpscalingQuality.set(static_cast<int>(config::UpscalePreset::Quality));
	constexpr int modes[] = { 0, config::fastFinalScaling, config::fsrFinalScaling };
	selectScaling(modes[method]);
}

// List the highest quality first without changing saved preset values.
inline constexpr config::UpscalePreset qualityOrder[] = {
	config::UpscalePreset::Quality, config::UpscalePreset::Balanced,
	config::UpscalePreset::Performance, config::UpscalePreset::Manual
};

inline int qualityIndex()
{
	const auto preset = static_cast<config::UpscalePreset>(config::UpscalingQuality.get());
	for (size_t i = 0; i < std::size(qualityOrder); ++i)
		if (qualityOrder[i] == preset)
			return static_cast<int>(i);
	return static_cast<int>(std::size(qualityOrder) - 1);
}

inline void selectQuality(int index)
{
	if (index >= 0 && size_t(index) < std::size(qualityOrder) && !qualityLocked())
		config::UpscalingQuality.set(static_cast<int>(qualityOrder[index]));
}

inline void selectResolution(int height)
{
	if (!resolutionLocked())
		config::RenderResolution.set(height);
}

inline constexpr int quickResolutions[] = { 240, 360, 480, 600, 720, 840, 960, 1080, 1200, 1440, 1920, 2160 };

inline std::string upscaleSummary()
{
	if (const int height = getAutomaticUpscaleHeight())
	{
		const auto input = getUpscaleSize(height);
		const auto target = getUpscaleTargetSize();
		if (input.x && target.x)
			return strprintf(T("Preset input %dx%d   Target %dx%d"), input.x, input.y, target.x, target.y);
	}
	return T("Use a smaller internal resolution to upscale to the game area.");
}

#if defined(USE_VULKAN) && !defined(LIBRETRO)
inline std::string upscaleFrameText(const upscaling::FrameInfo& frame)
{
	if (!frame.input.x || !frame.viewport.x)
		return {};
	if (!frame.target.x)
		return strprintf(T("Last frame %ux%u   Game area %ux%u   Upscaling bypassed"),
				frame.input.x, frame.input.y, frame.viewport.x, frame.viewport.y);

	const char *method = frame.method == config::fsrFinalScaling ? T("AMD FSR 1") : T("Fast Edge");
	std::string text = strprintf(T("Last frame   %s   %ux%u to %ux%u"), method,
			frame.input.x, frame.input.y, frame.target.x, frame.target.y);
	if (frame.target != frame.viewport)
		text += strprintf(T("   Game area %ux%u"), frame.viewport.x, frame.viewport.y);
	return text;
}
#endif

inline void drawUpscaleStatus([[maybe_unused]] bool showLastFrame)
{
#if defined(USE_VULKAN) && !defined(LIBRETRO)
	const bool unsupported = settings.platform.isHikaru() || config::StereoSbs;
	if (unsupported || postprocess::hasConfiguredShaderSelection())
	{
		if (config::fsrSelected())
			ImGui::TextWrapped("%s", fsrStatusText(unsupported ? fsr::FrameStatus::Unsupported : fsr::FrameStatus::DisplayShader));
		else if (unsupported)
			ImGui::TextWrapped("%s", T("Fast Edge is unavailable for Hikaru and side-by-side 3D."));
		else
			ImGui::TextWrapped("%s", T("Display shaders bypass Fast Edge. Clear the shader stack to enable it."));
		return;
	}
	if (showLastFrame)
	{
		const auto text = upscaleFrameText(upscaling::lastFrame());
		if (!text.empty())
			ImGui::TextWrapped("%s", text.c_str());
		if (config::fsrSelected())
		{
			const auto status = fsr::status();
			if (status != fsr::FrameStatus::Inactive && (text.empty() || status != fsr::FrameStatus::Active))
				ImGui::TextWrapped("%s", fsrStatusText(status));
		}
	}
#endif
	if (config::EmulateFramebuffer)
		ImGui::TextWrapped("%s", T("Full framebuffer emulation sets the input size."));
	else if (config::IntegerScale)
		ImGui::TextWrapped("%s", T("Turn off Integer Scaling under Advanced Scaling to use automatic input sizes."));
	else if (resolutionLocked())
		ImGui::TextWrapped("%s", T("An override fixes the internal resolution for this game."));
	else if (config::UpscalingQuality != 0 && !getAutomaticUpscaleHeight())
		ImGui::TextWrapped("%s", T("Automatic sizing is unavailable. Using the manual internal resolution."));
}

template<size_t N>
inline void combo(const char *label, config::Option<int, false>& setting, const Choices<N>& choices)
{
	ImGui::BeginDisabled(locked(setting));
	graphics_help::combo(label, setting.get(), choices.labels, choices.description, choices.tips);
	ImGui::EndDisabled();
}

inline void slider(const char *label, config::Option<int, false>& setting, const char *help, int maximum = 100)
{
	ImGui::BeginDisabled(locked(setting));
	ImGui::SliderInt(label, &setting.get(), 0, maximum, "%d%%", ImGuiSliderFlags_AlwaysClamp);
	graphics_help::tooltip(help);
	ImGui::EndDisabled();
}

inline void toggle(const char *label, config::Option<bool, false>& setting, const char *help)
{
	ImGui::BeginDisabled(locked(setting));
	ImGui::Checkbox(label, &setting.get());
	graphics_help::tooltip(help);
	ImGui::EndDisabled();
}

inline bool section(const char *label, const char *help)
{
	const bool open = ImGui::TreeNode(label);
	graphics_help::tooltip(help);
	return open;
}
}


inline void drawQuickUpscalingMethod()
{
	using i18n::T;
	if (!isVulkan(config::RendererType))
		return;
	const auto methods = options::upscaleMethod();
	int method = options::upscaleMethodIndex();
	ImGui::BeginDisabled(options::locked(config::FinalScaling));
	if (graphics_help::combo(T("Upscaling method"), method, methods.labels, methods.description, methods.tips))
		options::selectUpscaleMethod(method);
	ImGui::EndDisabled();
}

inline void drawQuickScalingControls()
{
	using i18n::T;
	if (!config::upscalerSelected())
		return;
	const auto quality = options::upscaleQuality();
	int index = options::qualityIndex();
	ImGui::BeginDisabled(options::qualityLocked());
	if (graphics_help::combo(T("Upscaling quality"), index, quality.labels, quality.description, quality.tips))
		options::selectQuality(index);
	ImGui::EndDisabled();
	ImGui::TextWrapped("%s", options::upscaleSummary().c_str());
	options::drawUpscaleStatus(false);
	if (config::fsrSelected())
	{
		options::slider(T("FSR sharpness"), config::FSRSharpness, options::fsrSharpnessHelp());
	}
	else if (config::fastSelected())
	{
		options::slider(T("Fast Edge sharpness"), config::FastSharpness, options::fastSharpnessHelp(), config::maxFastSharpness);
		options::toggle(T("HUD enhancement"), config::FastHud, options::fastHudHelp());
	}
}

inline void drawQuickOutputFilters()
{
	using i18n::T;
	if (!isVulkan(config::RendererType) || !options::section(T("Output filters"),
			T("Adjust Vulkan scaling, sharpness and edge smoothing. FSR 1 and Fast Edge have their own sharpness controls.")))
		return;
	if (!config::upscalerSelected())
	{
		options::combo(T("Resize filter"), config::FinalScaling, options::scaling());
		options::toggle(T("Anti-ringing"), config::FinalAntiRinging, options::antiRingingHelp());
		options::combo(T("Sharpening"), config::FinalSharpening, options::sharpen());
		if (config::FinalSharpening != 0)
			options::slider(T("Output sharpness"), config::FinalSharpness, options::outputSharpnessHelp());
	}
	if (!config::fsrSelected())
		options::slider(T("Output Edge AA"), config::FinalEdgeAA, options::outputEdgeHelp());
	if (!config::EmulateFramebuffer && !isPerPixel(config::RendererType))
	{
		options::toggle(T("Selective texture supersampling"), config::SelectiveSupersampling,
				options::selectiveSupersamplingHelp());
		options::toggle(T("Mixed Resolution"), config::MixedResolution, options::mixedResolutionHelp());
	}
	else
		ImGui::TextWrapped("%s", T("Selective texture supersampling and Mixed Resolution need Per Triangle or Per Strip sorting with full framebuffer emulation off."));
	ImGui::TreePop();
}
}
