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

inline Choices<6> scaling()
{
	return {
		T("Choose how Vulkan fits the game image to the display. FSR 1 and Fast Edge work when the game renders below the display size."),
		{ T("Standard"), T("Bicubic"), T("Lanczos"), T("Automatic"), T("AMD FSR 1"), T("Fast Edge") },
		{
			T("Follow Linear Interpolation. Turn it off for crisp pixel blocks or on for smoother transitions."),
			T("Blend a wider area for smoother curves and fewer blocky steps. Fine detail can look softer than Lanczos."),
			T("Preserve more fine detail when resizing. Bright or dark outlines can appear near strong edges. Try Anti-ringing if you see them."),
			T("Use linear filtering for uneven scaling to avoid irregular pixel widths. Whole-number scales follow Linear Interpolation."),
			T("AMD FidelityFX Super Resolution 1 enlarges each frame using its edges, then applies optional sharpening. When the image already fits or needs shrinking, Vulkan uses regular scaling."),
			T("Fast Edge smooths along diagonal edges to reduce stair steps, then restores contrast in the same pass. It only runs when the game image is smaller than the display area.")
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
	return T("Adjust how much Fast Edge sharpens textures and tightens the edges of small text. The default is 60%. Zero keeps edge smoothing active. Lower it if textures look grainy or edges shimmer in motion.");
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
inline Choices<2> frameGenMode()
{
	return {
		T("Choose which game frame rates can use an extra picture."),
		{ T("Auto"), T("On") },
		{
			T("Smooth games running around 30 FPS to about 60 FPS. Leave 60 FPS games alone."),
			T("Also allow 60 FPS games to reach 120 FPS. Set Target FPS to 120 and use a display that can show the extra frames.")
		}
	};
}

inline Choices<3> frameGenTarget()
{
	return {
		T("Set the output ceiling for frame generation. Each game frame can produce at most one extra frame."),
		{ T("60 FPS"), T("90 FPS"), T("120 FPS") },
		{
			T("Start here for 30 FPS games on a 60 Hz display. Games already running at 60 FPS keep their original frames."),
			T("Allow doubling up to 90 FPS. A 30 FPS game still tops out at 60 FPS."),
			T("Allow doubling up to 120 FPS. Choose On for 60 FPS games and use a 120 Hz or faster display.")
		}
	};
}


inline Choices<3> frameGenQuality()
{
	return {
		T("Balance detail in generated frames against GPU time."),
		{ T("Performance"), T("Balanced"), T("Quality") },
		{
			T("Reduce GPU work. Try this first if the real frame rate drops when generation starts."),
			T("Use a middle ground between detail and GPU cost. Start here for 30 FPS games."),
			T("Spend more GPU time on moving detail. Check that the real frame rate stays steady.")
		}
	};
}

inline const char *frameGenLowPowerHelp()
{
	return T("Use larger 28-pixel tiles and a shorter motion search. This saves GPU time but can miss fine moving edges. Turn it off to restore your quality and motion settings.");
}

inline Choices<3> frameGenMotion()
{
	return {
		T("Choose how to track moving objects between game frames."),
		{ T("Auto"), T("Standard"), T("Enhanced") },
		{
			T("Choose motion estimation based on the generation quality setting."),
			T("Use a simpler search to reduce GPU work. Fast movement can leave trails."),
			T("Spend more time tracking motion. Try this if edges break up during fast camera pans.")
		}
	};
}

inline const char *frameGenHudHelp()
{
	return T("Keep detected scores, timers and other fixed graphics steady. Turn this off if parts of the scenery appear stuck.");
}

inline const char *frameGenProtectionHelp()
{
	return T("Raise protection to reduce ghosting where motion is uncertain. Lower it for smoother movement if edges look stable.");
}

inline Choices<2> frameGenPacing()
{
	return {
		T("Control software pacing for generated and real frames. On Android, native Swappy pacing takes precedence when active."),
		{ T("Automatic"), T("Fixed") },
		{
			T("Adjust presentation timing when a frame runs late. Start here if the game frame rate varies."),
			T("Keep a regular interval between presentations. Try this when the game runs at a steady speed.")
		}
	};
}

inline Choices<6> frameGenDebug()
{
	return {
		T("Inspect Portable interpolation during gameplay. Choose Normal to return to regular playback."),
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

inline Choices<4> frameGenStats()
{
	return {
		T("Show frame rates during gameplay, even with the performance overlay off."),
		{ T("Off"), T("Real FPS"), T("Generated FPS"), T("Both") },
		{
			T("Hide the frame generation counters. A live comparison still shows both rates."),
			T("Count original game frames presented each second."),
			T("Count only the extra frames presented each second. Zero means no extra pictures were shown."),
			T("Show real, generated and total output FPS together. A 30 FPS game can show about 30 real + 30 generated for 60 FPS.")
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
	if (&setting == &config::FrameGenMode)
		return !config::isTransient("config", "rend.FrameGenMode");
	if (&setting == &config::FrameGenTarget)
		return !config::isTransient("config", "rend.FrameGenTarget");
	if (&setting == &config::FrameGenQuality)
		return !config::isTransient("config", "rend.FrameGenQuality");
	if (&setting == &config::FrameGenMotion)
		return !config::isTransient("config", "rend.FrameGenMotion");
	if (&setting == &config::FrameGenProtection)
		return !config::isTransient("config", "rend.FrameGenProtection");
	if (&setting == &config::FrameGenPacing)
		return !config::isTransient("config", "rend.FrameGenPacing");
	if (&setting == &config::FrameGenDebug)
		return !config::isTransient("config", "rend.FrameGenDebug");
	if (&setting == &config::FrameGenStats)
		return !config::isTransient("config", "rend.FrameGenStats");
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
	if (&setting == &config::FrameGenHud)
		return !config::isTransient("config", "rend.FrameGenHud");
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
	if (config::fsrSelected())
		return T("Set the input size for FSR 1. Try 720p for a 1080p game area or 1440p for 4K. Smaller inputs save rendering time but lose fine detail.");
	return T("Choose the size the game renders before fitting the display. Raise it to smooth edges or lower it to reduce GPU work. Widescreen changes the width.");
}

inline std::string resolutionTip(int height)
{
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

inline void selectResolution(int height)
{
	if (resolutionLocked())
		return;
	config::RenderResolution.set(height);
}

inline constexpr int quickResolutions[] = { 240, 360, 480, 600, 720, 840, 960, 1080, 1200, 1440, 1920, 2160 };

// Suggest a roughly 1.5x enlargement. Integer scaling needs room for at least
// 2x. The suggestion never changes a user's chosen input until they accept it.
inline int suggestedFSRHeight(int available, bool integer)
{
	const int ideal = integer ? available / 2 : available * 2 / 3;
	int best = 0;
	for (int height : quickResolutions)
	{
		if (height >= available || (integer && height > ideal))
			break;
		if (!best || std::abs(height - ideal) < std::abs(best - ideal))
			best = height;
	}
	return best;
}

inline void drawUpscalerInput(const char *upscaler, [[maybe_unused]] bool showLastFrame,
		[[maybe_unused]] bool showFSRStatus = false)
{
#if defined(USE_VULKAN) && !defined(LIBRETRO)
	const bool unsupported = settings.platform.isHikaru() || config::StereoSbs;
	if (unsupported || postprocess::hasConfiguredShaderSelection())
	{
		if (showFSRStatus)
			ImGui::TextWrapped("%s", fsrStatusText(unsupported ? fsr::FrameStatus::Unsupported : fsr::FrameStatus::DisplayShader));
		else if (unsupported)
			ImGui::TextWrapped("%s", T("Fast Edge is unavailable for Hikaru and side-by-side 3D."));
		else
			ImGui::TextWrapped("%s", T("Display shaders bypass Fast Edge. Clear the shader stack to enable it."));
		return;
	}
	if (showLastFrame && showFSRStatus)
	{
		const auto status = fsr::status();
		if (status != fsr::FrameStatus::Inactive)
			ImGui::TextWrapped(T("Last frame — %s"), fsrStatusText(status));
	}
#endif
	if (config::EmulateFramebuffer)
	{
		ImGui::TextWrapped(T("Full framebuffer emulation sets the input size. %s only runs when the game area is larger."), upscaler);
		return;
	}
	const int width = settings.display.width;
	const int height = settings.display.height - getScaledTopInset();
	if (width <= 0 || height <= 0)
		return;
	const float aspect = getOutputFramebufferAspectRatio();
	if (aspect <= 0.f)
		return;
	// Bound both axes, including games stretched into a narrower window.
	const int gameWidth = std::min(width, int(height * aspect));
	const int gameHeight = std::min(height, int(width / aspect));
	const float sourceAspect = 4.f / 3.f * (config::Widescreen && !config::Rotate90 ? getWidescreenHorizontalScale() : 1.f);
	const int available = config::Rotate90 ? std::min(gameWidth, int(gameHeight / sourceAspect))
			: std::min(gameHeight, int(gameWidth / sourceAspect));
	if (config::IntegerScale && config::RenderResolution > available / 2)
		ImGui::TextWrapped(T("Integer Scaling needs room for a 2x image. Lower Internal Resolution or turn off Integer Scaling to use %s."), upscaler);
	const int input = suggestedFSRHeight(available, config::IntegerScale);
	if (input > 0 && input != config::RenderResolution.get())
	{
		ImGui::BeginDisabled(resolutionLocked());
		if (ImGui::Button(strprintf(T("Use %dp %s input"), input, upscaler).c_str()))
			selectResolution(input);
		graphics_help::tooltip(strprintf(T("Set Internal Resolution to a suggested size for %s in this window. Aim for about 1.5x enlargement, or at least 2x with Integer Scaling. You can still choose any input manually."), upscaler).c_str());
		ImGui::EndDisabled();
	}
}

template<size_t N>
inline void combo(const char *label, config::Option<int, false>& setting, const Choices<N>& choices)
{
	ImGui::BeginDisabled(locked(setting));
	graphics_help::combo(label, setting.get(), choices.labels, choices.description, choices.tips);
	ImGui::EndDisabled();
}

inline void slider(const char *label, config::Option<int, false>& setting, const char *help)
{
	ImGui::BeginDisabled(locked(setting));
	ImGui::SliderInt(label, &setting.get(), 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp);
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


inline void drawQuickScalingControls()
{
	using i18n::T;
	if (!isVulkan(config::RendererType))
		return;
	const auto choices = options::scaling();
	int mode = config::FinalScaling;
	ImGui::BeginDisabled(options::locked(config::FinalScaling));
	if (graphics_help::combo(T("Final scaling"), mode, choices.labels, choices.description, choices.tips))
		options::selectScaling(mode);
	ImGui::EndDisabled();
	if (config::fsrSelected())
	{
		options::slider(T("FSR sharpness"), config::FSRSharpness, options::fsrSharpnessHelp());
		options::drawUpscalerInput(T("FSR 1"), false, true);
	}
	else if (config::fastSelected())
	{
		options::slider(T("Fast Edge sharpness"), config::FastSharpness, options::fastSharpnessHelp());
		options::toggle(T("Fast Edge HUD sampling"), config::FastHud, options::fastHudHelp());
		options::drawUpscalerInput(T("Fast Edge"), false);
	}
}

inline void drawQuickOutputFilters()
{
	using i18n::T;
	if (!isVulkan(config::RendererType) || !options::section(T("Output filters"),
			T("Adjust Vulkan scaling, sharpness and edge smoothing. FSR 1 and Fast Edge have their own sharpness controls.")))
		return;
	ImGui::BeginDisabled(config::fsrSelected() || config::fastSelected());
	options::toggle(T("Anti-ringing"), config::FinalAntiRinging, options::antiRingingHelp());
	options::combo(T("Sharpening"), config::FinalSharpening, options::sharpen());
	if (config::FinalSharpening != 0)
		options::slider(T("Output sharpness"), config::FinalSharpness, options::outputSharpnessHelp());
	ImGui::EndDisabled();
	ImGui::BeginDisabled(config::fsrSelected());
	options::slider(T("Output Edge AA"), config::FinalEdgeAA, options::outputEdgeHelp());
	ImGui::EndDisabled();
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
