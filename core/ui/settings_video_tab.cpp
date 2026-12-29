/*
	Copyright 2019 flyinghead
	Portions Copyright 2026 The Hollycast Authors

	This file is part of Flycast.

    Flycast is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    Flycast is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Flycast.  If not, see <https://www.gnu.org/licenses/>.
 */
#include "settings_new.h"
#include "graphics_compare.h"
#include "graphics_help.h"
#include "graphics_profile.h"
#include "graphics_controls.h"
#include "settings_new_internal.h"
#include "shader_preview_layout.h"
#include "rend/stereo_sbs.h"
#include "gui_menu.h"
#include "app_update_package.h"
#ifdef USE_METAL
#include "rend/metal/metal_api.h"
#endif
#include "custom_theme.h"
#include "theme.h"
#include "theme_browser.h"
#include "gui_util.h"
#ifdef HOLLYCAST_TEST_HARNESS
#include "test_harness.h"
#include "test_harness_ui.h"
#endif
#include "imgui.h"
#include "imgui_stdlib.h"
#include "audio/audiostream.h"
#include "cfg/cfg.h"
#include "cfg/frame_generation.h"
#include "cfg/option.h"
#include "video_preset.h"
#include "network/ice.h"
#include "network/ggpo.h"
#include "widgets/widgets.h"
#include "version.h"
#include "wsi/context.h"
#include "input/dreamlink/dreampotato.h"
#include "input/gamepad_device.h"
#include "input/keyboard_device.h"
#include "input/dreamlink/maplelinkregistry.h"
#include "input/mouse.h"
#include "hw/maple/maple_devs.h"
#include "hw/maple/maple_cfg.h"
#include "hw/maple/maple_if.h"
#include "hw/pvr/Renderer_if.h"
#ifdef USE_HIKARU
#include "hw/hikaru/frontend.h"
#include "hw/hikaru/roms.h"
#endif
#ifdef USE_DREAMLINK_DEVICES
#include "sdl/dreamlink/dreamlink_sdl_gamepad.h"
#endif
#include "log/LogManager.h"
#include "hw/mem/addrspace.h"
#include "settings.h"
#include "emulator.h"
#include "rewind.h"
#include "gui.h"
#include "boxart/boxart.h"
#include "boxart/screenscraper.h"
#include "boxart/gamesdb.h"
#include "boxart/artwork_adapter.h"
#include "IconsFontAwesome6.h"
#include "mainui.h"
#include "oslib/oslib.h"
#include "oslib/resources.h"
#include "oslib/storage.h"
#include "rend/postprocess/shader_chain.h"
#include "json.hpp"
#include "stdclass.h"
#include "achievements/achievements.h"
#include "vgamepad.h"
#include "rend/vmu_window.h"
#include "network/phone_vmu_backup.h"
#ifdef HAVE_PHONE_VMU
#include "deps/qrcodegen/qrcodegen.hpp"
#endif
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cctype>
#include <cstring>
#include <cfloat>
#include <future>
#include <functional>
#include <cstdio>
#include <ctime>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <filesystem>
#include <mutex>
#include <stdexcept>
#include <vector>
#if defined(__ANDROID__) && HOST_CPU == CPU_ARM64 && USE_VULKAN && !defined(LIBRETRO)
#include "rend/vulkan/adreno.h"
#include <android/api-level.h>

static void renderVulkanDriverSettings()
{
	using i18n::T;
	static std::mutex pickerMutex;
	static std::optional<std::string> pickedZip;
	static std::optional<std::vector<GpuDriverInfo>> drivers;
	static std::future<std::string> installing;
	std::optional<std::string> zip;
	{
		std::lock_guard<std::mutex> lock(pickerMutex);
		zip.swap(pickedZip);
	}

	try
	{
		if (zip)
			installing = std::async(std::launch::async, installGpuDriver, *zip);
		if (installing.valid())
		{
			if (installing.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
			{
				ImGui::TextUnformatted(T("Installing Vulkan driver..."));
				return;
			}
			selectGpuDriver(installing.get());
			drivers.reset();
		}
	}
	catch (const std::exception& e)
	{
		gui_error(std::string(T("Could not install the Vulkan driver.")) + "\n" + e.what());
	}

	if (!drivers)
		drivers = listGpuDrivers();

	const std::string selected = selectedGpuDriver();
	const std::string active = activeGpuDriver();
	const auto labelFor = [](const GpuDriverInfo& driver) {
		return driver.version.empty() ? driver.name : driver.name + " (" + driver.version + ")";
	};
	const auto driverName = [&](const std::string& id) -> std::string {
		if (id.empty())
			return T("System driver");
		const auto it = std::find_if(drivers->begin(), drivers->end(),
				[&](const GpuDriverInfo& driver) { return driver.id == id; });
		return it == drivers->end() ? T("Unavailable driver") : labelFor(*it);
	};
	const auto chooseDriver = [&](const std::string& id) {
		if (id == selected)
			return;
		try
		{
			selectGpuDriver(id);
		}
		catch (const std::exception& e)
		{
			gui_error(std::string(T("Could not select the Vulkan driver.")) + "\n" + e.what());
		}
	};

	ImGui::AlignTextToFramePadding();
	const char *driverHelp = T("Choose the Vulkan driver Hollycast loads on the next start. This only changes the driver for Hollycast.");
	ImGui::TextUnformatted(T("Vulkan Driver"));
	graphics_help::tooltip(driverHelp);
	ImGui::SameLine();
	if (ImGui::BeginCombo("##VulkanDriver", driverName(selected).c_str()))
	{
		if (ImGui::Selectable(T("System driver"), selected.empty()))
			chooseDriver("");
		graphics_help::tooltip(T("Use the Vulkan driver that came with Android. Switch back here if a custom driver causes crashes or visual glitches."));
		for (const GpuDriverInfo& driver : *drivers)
		{
			ImGui::PushID(driver.id.c_str());
			const std::string label = labelFor(driver);
			if (ImGui::Selectable(label.c_str(), driver.id == selected))
				chooseDriver(driver.id);
			graphics_help::tooltip(driver.description.empty()
					? T("Use this installed Vulkan driver after restarting Hollycast. Check that it supports your GPU.")
					: driver.description.c_str());
			ImGui::PopID();
		}
		ImGui::EndCombo();
	}
	else
		graphics_help::tooltip(driverHelp);

	for (const GpuDriverInfo& driver : *drivers)
	{
		if (driver.id != selected)
			continue;
		if (!driver.vendor.empty())
			ImGui::TextWrapped("%s %s", T("Vendor"), driver.vendor.c_str());
		if (!driver.version.empty())
			ImGui::TextWrapped("%s %s", T("Version"), driver.version.c_str());
		if (!driver.description.empty())
			ImGui::TextWrapped("%s", driver.description.c_str());
		break;
	}

	ImGui::TextWrapped("%s %s", T("Driver requested at startup:"), driverName(active).c_str());
	if (auto *context = GraphicsContext::Instance(); context && isVulkan(config::RendererType))
		ImGui::TextWrapped("%s %s (%s)", T("Reported by Vulkan:"), context->getDriverName().c_str(), context->getDriverVersion().c_str());
	if (active != selected)
		ImGui::TextWrapped("%s", T("Restart Hollycast to apply a driver change."));
	ImGui::TextWrapped("%s", T("Driver ZIPs contain native code. Install only from sources you trust."));
	if (ImGui::Button(T("Install Driver ZIP")))
	{
		const auto result = select_storage_popup(false, false, T("Select Vulkan Driver ZIP"),
				[](bool cancelled, const std::string& path) {
					if (!cancelled && !path.empty())
					{
						std::lock_guard<std::mutex> lock(pickerMutex);
						pickedZip = path;
					}
					return true;
				}, "*/*");
		if (result != StoragePopupResult::Supported)
			gui_error(T("The Android file picker is unavailable."));
	}
	graphics_help::tooltip(T("Install and select a Vulkan driver from a ZIP file. Only use trusted packages because the driver runs native code."));
}
#endif

extern ImFont *largeFont;
extern ImFont *settingsTitleFont;
extern ImFont *settingsRightValueFont;
extern ImFont *settingsIconFont;
extern ImFont *aboutAsciiFont;

namespace SettingsNew {











static void filterSlider(const char *id, const char *popup, const char *label, const char *description,
		config::Option<int, false>& value, int defaultValue, int minimum = 0, int maximum = 100)
{
	SettingsUI::PopupConfig row {};
	row.type = SettingsUI::PopupType::Slider;
	row.slider.label = label;
	row.slider.icon = ICON_FA_WAND_MAGIC;
	row.slider.popupID = popup;
	row.slider.description = description;
	row.slider.currentValue = &value.get();
	row.slider.minValue = minimum;
	row.slider.maxValue = maximum;
	row.slider.defaultValue = defaultValue;
	row.slider.valueWidth = 220.f;
	row.slider.sliderWidth = 320.f;
	RenderGeneralPopupSettingRow(id, description, row, nullptr, graphics_compare::options::locked(value));
}

template<size_t N, typename Apply>
static void filterChoiceRow(const char *id, const char *popup, const char *label, int value,
		const graphics_compare::options::Choices<N>& choices, Apply apply, bool locked)
{
	SettingsUI::PopupConfig row {};
	row.type = SettingsUI::PopupType::Options;
	row.options.label = label;
	row.options.icon = ICON_FA_DISPLAY;
	row.options.popupID = popup;
	row.options.options = choices.labels;
	row.options.optionHelp = [&choices](int index) { return choices.tips[index]; };
	row.options.optionCount = static_cast<int>(N);
	int selected = std::clamp(value, 0, static_cast<int>(N) - 1);
	row.options.currentValue = &selected;
	row.options.valueWidth = 220.f;
	row.options.onChange = [apply](int index) {
		apply(index);
		return true;
	};
	RenderGeneralPopupSettingRow(id, choices.description, row, nullptr, locked);
}

template<size_t N>
static void filterChoice(const char *id, const char *popup, const char *label,
		config::Option<int, false>& value, const graphics_compare::options::Choices<N>& choices)
{
	filterChoiceRow(id, popup, label, value.get(), choices, [&value](int index) { value.set(index); },
			graphics_compare::options::locked(value));
}

static void filterSwitch(const char *id, const char *label, const char *description, config::Option<bool, false>& value)
{
	RenderGeneralToggleSettingRow(id, ICON_FA_WAND_MAGIC, label, description, value.get(),
			[&value](bool enabled) { value.set(enabled); }, nullptr, graphics_compare::options::locked(value));
}

static void renderInternalResolution()
{
	constexpr std::array<float, 20> scalings {
		0.5f, 0.75f, 1.f, 1.25f, 1.5f, 1.75f, 2.f, 2.25f, 2.5f, 2.75f,
		3.f, 3.5f, 4.f, 4.5f, 5.f, 5.5f, 6.f, 7.f, 8.f, 9.f
	};
	const std::array<const char*, 20> scalingNames {
		T("Half"), "x0.75", T("Native"), "x1.25", "x1.5", "x1.75", "x2", "x2.25", "x2.5", "x2.75",
		"x3", "x3.5", "x4", "x4.5", "x5", "x5.5", "x6", "x7", "x8", "x9"
	};

	std::array<int, scalings.size()> verticalRes {};
	std::array<std::string, scalings.size()> resolutionLabels {};
	std::array<const char*, scalings.size()> resolutionLabelPtrs {};
	int internalResSelection = -1;
	const int configuredRenderResolution = config::RenderResolution.get();
	// Read both toggles every frame so labels also preview widescreen cheats before a game is loaded.
	float widthScale = 1.f;
	if (!settings.platform.isHikaru() && (config::Widescreen || config::WidescreenGameHacks)
			&& !config::Rotate90 && !config::EmulateFramebuffer)
	{
		widthScale = config::Widescreen && config::SuperWidescreen
				&& settings.display.width > 0 && settings.display.height > 0
			? static_cast<float>(settings.display.width) / settings.display.height / 4.f * 3.f
			: 4.f / 3.f;
	}

	for (size_t i = 0; i < scalings.size(); i++)
	{
		verticalRes[i] = static_cast<int>(scalings[i] * 480.0f);
		// Keep the renderer's even-pixel width rounding for the selected aspect ratio.
		const int horizontalRes = static_cast<int>(std::round(scalings[i] * 640.f * widthScale / 2.f) * 2.f);

		if (verticalRes[i] == configuredRenderResolution)
			internalResSelection = static_cast<int>(i);

		resolutionLabels[i] = std::to_string(horizontalRes) + "x" + std::to_string(verticalRes[i]) + " (" + scalingNames[i] + ")";
		resolutionLabelPtrs[i] = resolutionLabels[i].c_str();
	}

	SettingsUI::PopupConfig internalResCfg {};
	internalResCfg.type = SettingsUI::PopupType::Options;
	internalResCfg.options.label = T("Internal Resolution");
	internalResCfg.options.icon = ICON_FA_DISPLAY;
	internalResCfg.options.popupID = Tnop("InternalResPopup");
	internalResCfg.options.options = resolutionLabelPtrs.data();
	internalResCfg.options.optionCount = static_cast<int>(resolutionLabelPtrs.size());
	internalResCfg.options.currentValue = &internalResSelection;
	// Older and hand-edited configurations can contain resolutions outside
	// the preset list. Show the stored vertical target instead of falsely
	// presenting the first (Half) preset, and preserve it until a preset is
	// explicitly selected.
	const std::string customResolutionLabel = std::to_string(configuredRenderResolution)
		+ "p (" + T("Custom") + ")";
	internalResCfg.options.valueToString = [&, customResolutionLabel](int selectedIndex) {
		if (selectedIndex >= 0 && selectedIndex < static_cast<int>(resolutionLabelPtrs.size()))
			return resolutionLabelPtrs[selectedIndex];
		return customResolutionLabel.c_str();
	};
	internalResCfg.options.valueWidth = 220.0f;
	internalResCfg.options.onChange = [&](int selectedIndex) {
		if (selectedIndex < 0 || selectedIndex >= static_cast<int>(verticalRes.size()))
			return false;
		// RenderResolution is the vertical target size; the renderer derives
		// its scale from this value relative to the native 480-line output.
		graphics_compare::options::selectResolution(verticalRes[selectedIndex]);
		return true;
	};

	std::string choiceText;
	internalResCfg.options.optionHelp = [&](int index) {
		choiceText = graphics_compare::options::resolutionTip(verticalRes[index]);
		return choiceText.c_str();
	};
	RenderGeneralPopupSettingRow(
		Tnop("InternalResolutionSetting"),
		graphics_compare::options::resolutionHelp(), internalResCfg, nullptr, graphics_compare::options::resolutionLocked()
	);
}

static void renderOutputControls(bool vulkan)
{
	namespace choices = graphics_compare::options;
	RenderGeneralToggleSettingRow(
		"LinearInterpolation",
		ICON_FA_WAND_MAGIC,
		T("Linear Interpolation"),
		T("Smoother scaling (linear) vs. sharper pixels (nearest-neighbor)."),
		static_cast<bool>(config::LinearInterpolation),
		[](bool enabled) { config::LinearInterpolation.set(enabled); },
		choices::linearHelp());

	if (vulkan)
	{
		filterChoiceRow("FinalScaling", "FinalScalingPopup", T("Final Scaling"),
				config::FinalScaling.get(), choices::scaling(), choices::selectScaling, choices::locked(config::FinalScaling));
		if (config::fsrSelected())
		{
			filterSlider("FSRSharpness", "FSRSharpnessPopup", T("FSR Sharpness"),
					choices::fsrSharpnessHelp(), config::FSRSharpness, config::defaultFSRSharpness);
			choices::drawUpscalerInput(T("FSR 1"), game_started && !graphics_compare::ownsConfig(), true);
		}
		else if (config::fastSelected())
		{
			filterSlider("FastSharpness", "FastSharpnessPopup", T("Fast Edge Sharpness"),
					choices::fastSharpnessHelp(), config::FastSharpness, config::defaultFastSharpness);
			filterSwitch("FastHud", T("Fast Edge HUD Sampling"), choices::fastHudHelp(), config::FastHud);
			choices::drawUpscalerInput(T("Fast Edge"), game_started && !graphics_compare::ownsConfig());
		}
		ImGui::BeginDisabled(config::fsrSelected() || config::fastSelected());
		filterSwitch("FinalAntiRinging", T("Anti-ringing"), choices::antiRingingHelp(), config::FinalAntiRinging);
		filterChoice("FinalSharpening", "FinalSharpeningPopup", T("Sharpening Method"),
				config::FinalSharpening, choices::sharpen());
		if (config::FinalSharpening != 0)
			filterSlider("FinalSharpness", "FinalSharpnessPopup", T("Output Sharpness"),
					choices::outputSharpnessHelp(), config::FinalSharpness, 0);
		ImGui::EndDisabled();
		ImGui::BeginDisabled(config::fsrSelected());
		filterSlider("FinalEdgeAA", "FinalEdgeAAPopup", T("Output Edge AA"),
				choices::outputEdgeHelp(), config::FinalEdgeAA, 0);
		ImGui::EndDisabled();
		if (!config::EmulateFramebuffer && !isPerPixel(config::RendererType))
		{
			filterSwitch("SelectiveSupersampling", T("Selective texture supersampling"),
					choices::selectiveSupersamplingHelp(), config::SelectiveSupersampling);
			filterSwitch("MixedResolution", T("Mixed Resolution"), choices::mixedResolutionHelp(), config::MixedResolution);
		}
		else
			ImGui::TextWrapped("%s", T("Selective texture supersampling and Mixed Resolution need Per Triangle or Per Strip sorting with full framebuffer emulation off."));
		if (!graphics_compare::ownsConfig())
		{
			filterSwitch("AdaptiveResolution", T("Adaptive Resolution"),
					choices::adaptiveResolutionHelp(), config::AdaptiveResolution);
			if (config::AdaptiveResolution)
				filterSlider("AdaptiveMinPercent", "AdaptiveMinPercentPopup", T("Minimum Internal Resolution"),
						choices::adaptiveMinHelp(), config::AdaptiveMinPercent, 67, 50, 100);
		}
	}
}

#ifdef HOLLYCAST_HAVE_FG
static const char *frameGenerationHint(bool perPixel)
{
	if (perPixel)
		return T("Choose Per Triangle or Per Strip under Transparent Sorting to use frame generation.");
	if (config::EmulateFramebuffer || config::Rotate90 || config::StereoSbs)
		return T("Turn off full framebuffer emulation, rotation and side-by-side 3D to use frame generation.");
	if (postprocess::hasConfiguredShaderSelection())
		return T("Clear the display shader stack to use frame generation.");
	if (settings.network.online || ggpo::active())
		return T("Frame generation is paused during online play.");
	return nullptr;
}

static void renderFrameGeneration(bool perPixel)
{
	namespace choices = graphics_compare::options;
	RenderGeneralToggleSettingRow("FrameGeneration", ICON_FA_TIMELINE, T("Enable Frame Generation (Experimental)"),
			T("Smooth 30 FPS games to about 60 FPS. This can add input lag."),
			config::FrameGeneration.get(), [](bool enabled) { config::FrameGeneration.set(enabled); },
			T("Insert one estimated picture between consecutive game frames. Game speed and input sampling stay the same. Fast motion can cause trails and controls may feel delayed.\n\n"
			  "Start with Auto and 60 FPS for a 30 FPS Dreamcast game. Use Vulkan with Per Triangle or Per Strip sorting. Online play, fast forward and paused comparisons use real frames only."),
			choices::locked(config::FrameGeneration));
	if (!config::FrameGeneration)
		return;
	if (const char *hint = frameGenerationHint(perPixel))
		ImGui::TextWrapped("%s", hint);
	else if (game_started)
	{
		if (const char *status = framegen::status(); status && *status)
			ImGui::TextWrapped(T("Last frame generation status — %s"), status);
	}

	filterChoice("FrameGenMode", "FrameGenModePopup", T("Frame Generation Mode"),
			config::FrameGenMode, choices::frameGenMode());
	const int target = config::FrameGenTarget.get();
	filterChoiceRow("FrameGenTarget", "FrameGenTargetPopup", T("Target FPS"),
			target == 120 ? 2 : target == 90 ? 1 : 0, choices::frameGenTarget(),
			[](int index) { config::FrameGenTarget.set(60 + 30 * index); }, choices::locked(config::FrameGenTarget));
	filterChoice("FrameGenQuality", "FrameGenQualityPopup", T("Generation Quality"),
			config::FrameGenQuality, choices::frameGenQuality());
	filterSwitch("FrameGenLowPower", T("Low Power"), choices::frameGenLowPowerHelp(), config::FrameGenLowPower);
	filterChoice("FrameGenMotion", "FrameGenMotionPopup", T("Motion Estimation"),
			config::FrameGenMotion, choices::frameGenMotion());
	filterSwitch("FrameGenHud", T("HUD Protection"), choices::frameGenHudHelp(), config::FrameGenHud);
	filterSlider("FrameGenProtection", "FrameGenProtectionPopup", T("Artifact Protection"),
			choices::frameGenProtectionHelp(), config::FrameGenProtection, 70);
	filterChoice("FrameGenPacing", "FrameGenPacingPopup", T("Frame Generation Pacing"),
			config::FrameGenPacing, choices::frameGenPacing());
	filterChoice("FrameGenStats", "FrameGenStatsPopup", T("Frame Generation Stats"),
			config::FrameGenStats, choices::frameGenStats());
	filterChoiceRow("FrameGenDebug", "FrameGenDebugPopup", T("Frame Generation Diagnostics"),
			static_cast<int>(framegen::debugView()), choices::frameGenDebug(),
			[](int index) { config::FrameGenDebug.set(index); }, choices::locked(config::FrameGenDebug));
}
#endif

std::array<const char*, 19> getSampleTextureFilterHelp()
{
	// Follow the displayed order in getSampleTextureFilterLabels(), independent of saved filter IDs.
	return {
		T("Use the regular texture sampler. The game and Sampler Override control how textures look."),
		T("Keep individual pixels sharp on textures within the size limit. Diagonal edges can look blocky."),
		T("Blend neighboring pixels for smoother textures. Thin lines and small text may look softer."),
		T("Smooth the colors inside sprites while keeping their transparent outlines crisp. Try this if colors bleed around the edges."),
		T("Smooth fine curves and diagonals while retaining detail. High-contrast edges may show faint halos."),
		T("Use Jinc2 inside sprites and keep transparent edges sharp to reduce bleeding between images on a texture sheet."),
		T("Rebuild pixel-art edges with solid colors and hard outlines. Works best on sprites and simple shapes."),
		T("Blend MMPX with the original artwork for a softer result that keeps more of the original pixel pattern."),
		T("Apply stronger MMPX edge rules to smooth jagged sprite outlines. Small details can change shape."),
		T("Limit Jinc2 halos around high-contrast edges. Try it for signs, logos and HUD text."),
		T("Sharpen fine texture details while limiting bright and dark fringes around edges."),
		T("Add a small amount of sharpening to Jinc2 while reducing halos. Try this if text looks too harsh with Sharp."),
		T("Apply the strongest Jinc2 sharpening while limiting halos. Lower the sharpness if fine patterns shimmer."),
		T("Keep fine lines crisp and limit halos with a narrower filter than Lanczos3. Uses fewer texture samples."),
		T("Sample a wider area than Lanczos2 to preserve fine detail and limit halos. Costs more GPU time."),
		T("Blend fine details gently to smooth painted or photographic textures without emphasizing edges."),
		T("Keep more edge detail than Robidoux. Try it on detailed scenery or replacement textures."),
		T("Sharpen texture edges with bicubic filtering. Thin lines stand out, but some edges may show halos."),
		T("Soften hard transitions with fewer halos than Catmull-Rom. Useful for menus and sprite sheets.")
	};
}

std::array<const char*, 8> getMaxFilteredTextureSizeHelp()
{
	return {
		T("Filter only the narrowest textures, up to 8 pixels wide. This includes tall strips such as 8x32."),
		T("Filter textures up to 16 pixels wide, including 16x8 tiles. Wider textures keep their regular sampling."),
		T("Filter textures up to 32 pixels wide. Try this for small tiles while leaving larger artwork alone."),
		T("Filter textures up to 64 pixels wide. A 64x128 texture qualifies because only the width counts."),
		T("Filter textures up to 128 pixels wide. Leave larger sheets and background textures unchanged."),
		T("Filter textures up to 256 pixels wide. Use this to include medium-sized artwork while limiting GPU work."),
		T("Filter textures up to 512 pixels wide, including larger sprite sheets. Wider replacements keep their regular sampling."),
		T("Remove the width limit, including for replacement textures larger than 1024 pixels. This can increase GPU work.")
	};
}

void renderVideoTab()
{
	ScopedTwoLineRowStyle videoRowStyle(12.0f, true, 0.5f);
	const bool comparing = graphics_compare::ownsConfig();


	// ============================================================
	// PRESET SELECTOR
	// ============================================================
	// Presets also change the SH4 clock and VMU layout, which a graphics profile cannot restore.
	if (!comparing && RenderCollapsingHeader("QualityPresetsSection", ICON_FA_BOOKMARK, T("Quality Presets"), ImGuiTreeNodeFlags_DefaultOpen))
	{
		static int currentPresetIndex = 0;
		static bool presetJustApplied = false;

		// Include Custom so manual changes cannot leave a stale preset label.
		if (!presetJustApplied)
			currentPresetIndex = static_cast<int>(detectCurrentPreset());

		// Build preset labels
		const char* presetLabels[] = {
			T("Potato (Max Performance)"),
			T("Low"),
			T("Medium (Balanced)"),
			T("High"),
			T("God Mode (Max Quality)"),
			T("Custom")
		};
		const char* presetHelp[] = {
			T("Render at 240p with maximum automatic frame skipping. Per-strip sorting reduces work but can draw transparent effects in the wrong order. This preset also docks the VMUs."),
			T("Render at native 480p with normal automatic frame skipping. A lower 190 MHz SH4 clock reduces CPU load but can affect game speed."),
			T("Start at 720p with 16x anisotropic filtering and no frame skipping. A 215 MHz SH4 clock gives games a modest boost."),
			T("Render at 1200p with VSync and a 220 MHz SH4 clock. Copying rendered textures can restore missing effects at an extra cost."),
			T("Render at 1920p with 16x anisotropic filtering and a 250 MHz SH4 clock. This puts the most demand on the CPU and GPU."),
			T("Keep your current settings. Custom appears automatically when your choices differ from every preset.")
		};
		static_assert(IM_ARRAYSIZE(presetHelp) == IM_ARRAYSIZE(presetLabels));
		static_assert(IM_ARRAYSIZE(presetLabels) == static_cast<int>(VideoPresetLevel::Custom) + 1);

		// Preset dropdown (custom so we can drive footer text per option)
		ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
		const char* currentLabel = (currentPresetIndex >= 0 && currentPresetIndex < IM_ARRAYSIZE(presetLabels))
			? presetLabels[currentPresetIndex]
			: T("Custom");
		if (ImGui::BeginCombo("##VideoPreset", currentLabel))
		{
			for (int i = 0; i < IM_ARRAYSIZE(presetLabels); ++i)
			{
				const VideoPreset* preset = getPresetByLevel(static_cast<VideoPresetLevel>(i));
				const bool isSelected = (currentPresetIndex == i);
				if (ImGui::Selectable(presetLabels[i], isSelected))
				{
					currentPresetIndex = i;
					if (preset)
					{
						applyVideoPreset(*preset);
						presetJustApplied = true;
					}
				}
				if (ImGui::IsItemHovered() || ImGui::IsItemFocused())
					SetSettingsFooterText(preset && preset->description ? preset->description : presetHelp[i]);
				if (isSelected)
					ImGui::SetItemDefaultFocus();
				graphics_help::tooltip(presetHelp[i]);
			}
			ImGui::EndCombo();
		}
		else
		{
			const char* help = T("Apply several graphics settings and the emulated SH4 clock together. Start with Medium and lower Internal Resolution if the game runs slowly.");
			if (ImGui::IsItemHovered() || ImGui::IsItemFocused())
				SetSettingsFooterText(help);
			graphics_help::tooltip(help);
		}

		ImGui::Separator();
		presetJustApplied = false;
	}

	if (!comparing)
		graphics_compare::profileControls();

	// Graphics API Selection section
	int renderApi;
	bool perPixel;
	switch (config::RendererType)
	{
	default:
	case RenderType::OpenGL:
		renderApi = 0;
		perPixel = false;
		break;
	case RenderType::OpenGL_OIT:
		renderApi = 0;
		perPixel = true;
		break;
	case RenderType::Vulkan:
		renderApi = 1;
		perPixel = false;
		break;
	case RenderType::Vulkan_OIT:
		renderApi = 1;
		perPixel = true;
		break;
	case RenderType::DirectX9:
		renderApi = 2;
		perPixel = false;
		break;
	case RenderType::DirectX11:
		renderApi = 3;
		perPixel = false;
		break;
	case RenderType::DirectX11_OIT:
		renderApi = 3;
		perPixel = true;
		break;
	case RenderType::Metal:
		renderApi = 4;
		perPixel = false;
		break;
	case RenderType::Metal_OIT:
		renderApi = 4;
		perPixel = true;
		break;
	}

#ifdef USE_METAL
	const bool metalAvailable = metalIsAvailable();
#endif
	const bool hikaruPlatform = settings.platform.isHikaru();
#ifdef USE_HIKARU
	if (hikaruPlatform)
		perPixel = config::HikaruSorting.get() == config::HikaruSortingMode::PerPixel;
#endif
	const int apiCount = 0
#ifdef USE_METAL
		+ (metalAvailable ? 1 : 0)
#endif
#ifdef USE_VULKAN
		+ 1
#endif
#ifdef USE_DX9
		+ (hikaruPlatform ? 0 : 1)
#endif
#ifdef USE_OPENGL
		+ 1
#endif
#ifdef USE_DX11
		+ 1
#endif
		;

	if (RenderCollapsingHeader("GraphicsAPISection", ICON_FA_GEAR, T("Graphics API"), ImGuiTreeNodeFlags_DefaultOpen))
	{
		if (apiCount > 1)
		{
			std::array<const char*, 5> apiLabels {};
			std::array<int, 5> apiValues {};
			int apiOptionCount = 0;
#ifdef USE_OPENGL
			apiLabels[apiOptionCount] = "OpenGL";
			apiValues[apiOptionCount++] = 0;
#endif
#ifdef USE_VULKAN
#ifdef __APPLE
			apiLabels[apiOptionCount] = "Vulkan (Metal)";
#else
			apiLabels[apiOptionCount] = "Vulkan";
#endif
			apiValues[apiOptionCount++] = 1;
#endif
#ifdef USE_DX9
			if (!hikaruPlatform) {
				apiLabels[apiOptionCount] = "DirectX 9";
				apiValues[apiOptionCount++] = 2;
			}
#endif
#ifdef USE_DX11
			apiLabels[apiOptionCount] = "DirectX 11";
			apiValues[apiOptionCount++] = 3;
#endif

#ifdef USE_METAL
			if (metalAvailable) {
				apiLabels[apiOptionCount] = T("Metal (Experimental)");
				apiValues[apiOptionCount++] = 4;
			}
#endif

			int currentApiIndex = 0;
			for (int i = 0; i < apiOptionCount; i++)
			{
				if (apiValues[i] == renderApi)
				{
					currentApiIndex = i;
					break;
				}
			}

			SettingsUI::PopupConfig apiCfg {};
			apiCfg.type = SettingsUI::PopupType::Options;
			apiCfg.options.label = T("Graphics API");
			apiCfg.options.icon = ICON_FA_GEAR;
			apiCfg.options.popupID = Tnop("GraphicsApiPopup");
			apiCfg.options.options = apiLabels.data();
			apiCfg.options.optionCount = apiOptionCount;
			apiCfg.options.currentValue = &currentApiIndex;
			apiCfg.options.valueWidth = 220.0f;
			apiCfg.options.optionHelp = [&](int index) -> const char* {
				if (index < 0 || index >= apiOptionCount)
					return nullptr;
				switch (apiValues[index])
				{
				case 0:
					return T("Use the OpenGL driver to draw the game. Try it if another renderer shows missing textures or crashes.");
				case 1:
					return T("Use Vulkan for AMD FSR 1, final scaling and sharpening. Try it if other renderers struggle at higher resolutions.");
				case 2:
					return T("Use the legacy Windows renderer for older graphics hardware. Per-pixel sorting and sample texture filters are unavailable.");
				case 3:
					return T("Use DirectX 11 on Windows for modern texture filters and per-pixel sorting on supported GPUs. Try it if Vulkan stutters.");
				case 4:
					return T("Use the experimental native macOS renderer. Supported Macs can use MetalFX upscaling and per-pixel sorting.");
				default:
					return nullptr;
				}
			};
			apiCfg.options.onChange = [&](int selectedIndex) {
				if (selectedIndex < 0 || selectedIndex >= apiOptionCount)
					return false;
				renderApi = apiValues[selectedIndex];
				if (renderApi == 2)
					perPixel = false;
#ifdef USE_METAL
				if (renderApi == 4 && !settings.platform.isHikaru() && !metalSupportsPerPixel())
					perPixel = false;
#endif
				return true;
			};

			RenderGeneralPopupSettingRow(
				Tnop("GraphicsApiSetting"),
				T("Choose how Hollycast draws the game. If you see glitches or slowdowns, compare renderers in the same scene with the FPS counter on."),
				apiCfg
			);
		}
	}

#if defined(__ANDROID__) && HOST_CPU == CPU_ARM64 && USE_VULKAN && !defined(LIBRETRO)
	if (!comparing && renderApi == 1 && android_get_device_api_level() >= 28
			&& RenderCollapsingHeader("VulkanDriverSection", ICON_FA_GEAR, T("Vulkan Driver"), ImGuiTreeNodeFlags_DefaultOpen))
		renderVulkanDriverSettings();
#endif

	// Transparent Sorting section
	if (RenderCollapsingHeader("TransparentSortingSection", ICON_FA_WAND_SPARKLES, T("Transparent Sorting"), ImGuiTreeNodeFlags_DefaultOpen))
	{
		{
			bool has_per_pixel = hikaruPlatform || GraphicsContext::Instance()->hasPerPixel();
#ifdef USE_METAL
			if (renderApi == 4 && !hikaruPlatform)
				has_per_pixel = metalSupportsPerPixel();
#endif
			int renderer = perPixel ? 2 : config::PerStripSorting ? 1 : 0;
#ifdef USE_HIKARU
			if (hikaruPlatform) renderer = static_cast<int>(config::HikaruSorting.get());
#endif

			std::array<const char*, 3> sortingLabels {};
			std::array<int, 3> sortingValues {};
			int sortingOptionCount = 0;
			if (has_per_pixel)
			{
				sortingLabels[sortingOptionCount] = T("Per Pixel");
				sortingValues[sortingOptionCount++] = 2;
			}
			sortingLabels[sortingOptionCount] = T("Per Triangle");
			sortingValues[sortingOptionCount++] = 0;
			sortingLabels[sortingOptionCount] = T("Per Strip");
			sortingValues[sortingOptionCount++] = 1;

			int sortingSelection = 0;
			for (int i = 0; i < sortingOptionCount; i++)
			{
				if (sortingValues[i] == renderer)
				{
					sortingSelection = i;
					break;
				}
			}

			SettingsUI::PopupConfig sortingCfg {};
			sortingCfg.type = SettingsUI::PopupType::Options;
			sortingCfg.options.label = T("Sorting Method");
			sortingCfg.options.icon = ICON_FA_WAND_SPARKLES;
			sortingCfg.options.popupID = Tnop("TransparentSortingPopup");
			sortingCfg.options.options = sortingLabels.data();
			sortingCfg.options.optionCount = sortingOptionCount;
			sortingCfg.options.currentValue = &sortingSelection;
			sortingCfg.options.valueWidth = 220.0f;
			sortingCfg.options.optionHelp = [&](int index) -> const char* {
				if (index < 0 || index >= sortingOptionCount)
					return nullptr;
				switch (sortingValues[index])
				{
				case 2:
					return T("Sort transparent layers separately at every pixel. This fixes many overlap errors but can use much more GPU time and memory at high resolutions.");
				case 0:
					return T("Sort each triangle separately. A good starting point for most games, though intersecting effects can appear in the wrong order.");
				case 1:
					return T("Sort groups of connected triangles together. This can reduce work on slower devices but may draw large parts of a transparent object out of order.");
				default:
					return nullptr;
				}
			};
			sortingCfg.options.onChange = [&](int selectedIndex) {
				if (selectedIndex < 0 || selectedIndex >= sortingOptionCount)
					return false;
				const int selectedRenderer = sortingValues[selectedIndex];
#ifdef USE_HIKARU
				if (hikaruPlatform) {
					config::HikaruSorting.set(static_cast<config::HikaruSortingMode>(selectedRenderer));
					perPixel = selectedRenderer == 2;
					return true;
				}
#endif
				switch (selectedRenderer)
				{
				case 0:
					perPixel = false;
					config::PerStripSorting.set(false);
					break;
				case 1:
					perPixel = false;
					config::PerStripSorting.set(true);
					break;
				case 2:
					perPixel = true;
					config::PerStripSorting.set(false);
					break;
				default:
					return false;
				}
				return true;
			};

			RenderGeneralPopupSettingRow(
				Tnop("TransparentSortingSetting"),
				has_per_pixel
					? T("Choose the order for drawing overlapping transparent surfaces. Start with Per Triangle and try Per Pixel if glass, smoke or shadows cover the wrong objects.")
					: T("Choose the order for drawing overlapping transparent surfaces. Per Triangle usually gives more accurate results. Per Pixel is unavailable on this renderer."),
				sortingCfg);
		}
	}

	// Rendering Options section
	if (RenderCollapsingHeader("RenderingOptionsSection", ICON_FA_SLIDERS, T("Rendering Options"), ImGuiTreeNodeFlags_DefaultOpen))
	{
		renderInternalResolution();

#ifdef USE_METAL
		if (renderApi == 4)
		{
			const bool spatial = metalSupportsSpatialFX();
			RenderGeneralToggleSettingRow("MetalFXUpscaling", ICON_FA_DISPLAY, T("MetalFX Upscaling"),
				spatial ? T("Use spatial upscaling when the game image is smaller than its display area.")
				        : T("MetalFX spatial upscaling is unavailable on this Mac."),
				spatial && config::MetalFXUpscaling,
				[](bool enabled) { config::MetalFXUpscaling.set(enabled); },
				T(
					"MetalFX Upscaling\n"
					"Uses Apple's MetalFX spatial upscaler when the game image is smaller than its display area, improving sharpness compared to plain bilinear scaling.\n"
					"Requires macOS 13 or later and a supported GPU.\n\n"
					"Off by default. If the image looks soft when stretched to a large window or display, enable it for a sharper result."
				),
				!spatial);
			if (spatial && config::MetalFXUpscaling && !hikaruPlatform)
			{
				const bool temporal = metalSupportsTemporalFX();
				RenderGeneralToggleSettingRow("MetalFXTemporal", ICON_FA_WAND_MAGIC, T("Use Temporal Upscaling"),
					temporal ? T("Use depth and motion from successive frames. Frames without temporal inputs use spatial upscaling.")
					         : T("MetalFX temporal upscaling is unavailable on this Mac."),
					temporal && config::MetalFXTemporal,
					[](bool enabled) { config::MetalFXTemporal.set(enabled); },
					T(
						"Use Temporal Upscaling\n"
						"Reconstructs the upscaled image using depth and motion information from successive frames for higher quality than spatial upscaling alone.\n"
						"Frames without valid temporal inputs fall back to spatial upscaling. Requires MetalFX Upscaling, macOS 13 or later and a supported GPU.\n\n"
						"Experimental: fast motion or transparency may show artifacts. Off by default."
					),
					!temporal);
			}
		}
#endif

		RenderGeneralToggleSettingRow(
			"IntegerScaling",
			ICON_FA_COMPRESS,
			T("Integer Scaling"),
			T("Pixel-perfect scaling using whole-number multiples."),
			static_cast<bool>(config::IntegerScale),
			[](bool enabled) { config::IntegerScale.set(enabled); },
			T(
				"Integer Scaling\n"
				"Scales the output by the maximum whole-number multiple allowed by your display (1x, 2x, 3x, ...).\n"
				"Best for pixel-art/2D content because it avoids uneven scaling artifacts.\n\n"
				"Tip: for the crispest result, pair Integer Scaling with nearest-neighbor (disable Linear Interpolation)."
			));

		renderOutputControls(renderApi == 1);

#ifdef __ANDROID__
		RenderGeneralToggleSettingRow(
			"FramePacing",
			ICON_FA_TIMELINE,
			T("Frame Pacing (LEGACY)"),
			T("Use Android frame pacing when the shared game pacer is inactive."),
			static_cast<bool>(config::FramePacing),
			[](bool enabled) { config::FramePacing.set(enabled); },
			T("With VSync enabled, Android can pace frames during online play and other modes where Smooth Frame Pacing is inactive.")
		);
#endif

#ifndef LIBRETRO
		if (!hikaruPlatform)
		{
			RenderGeneralToggleSettingRow(
				"SmoothFramePacing",
				ICON_FA_TIMELINE,
				T("Smooth Frame Pacing (BETA)"),
				T("Space out game frames using the game's own timing."),
				static_cast<bool>(config::SmoothFramePacing),
				[](bool enabled) { config::SmoothFramePacing.set(enabled); },
				T("Works with fixed-refresh and variable-refresh displays in offline gameplay. "
				  "Early frames can wait up to one emulated refresh interval, which may add input latency.")
			);
		}
#endif

#ifndef TARGET_IPHONE
		RenderGeneralToggleSettingRow(
			"VSync",
			ICON_FA_ARROWS_ROTATE,
			T("VSync"),
			T("Sync presentation to your display to reduce tearing."),
			static_cast<bool>(config::VSync),
			[](bool enabled) { config::VSync.set(enabled); },
			T(
				"VSync\n"
				"Synchronizes frame presentation to your display refresh to reduce tearing and improve pacing.\n"
				"On some setups it can add input latency, and if you cannot maintain full speed it can contribute to stutter.\n\n"
				"Recommended for most users. If you notice unusual stutter or latency, try toggling it."
			));

		ImGui::Indent();

#if !defined(__ANDROID__) && !defined(TARGET_UWP) && !defined(__SWITCH__)
		if (hostRendererType(config::RendererType, settings.platform.isHikaru()) != RenderType::DirectX9)
		{
			RenderGeneralToggleSettingRow(
				"VariableRefreshRate",
				ICON_FA_DESKTOP,
				T("Variable Refresh Rate (VRR)"),
				T("Let a compatible display follow the game's frame timing."),
				static_cast<bool>(config::VariableRefreshRate),
				[](bool enabled) { config::VariableRefreshRate.set(enabled); },
				T("Enable VRR in your display and graphics settings. VRR takes priority over VSync and Duplicate Frames. On DirectX 11, use borderless mode. If your display or driver has VRR disabled, this can cause tearing.")
			);
		}
#endif

#ifndef __ANDROID__
		if (isVulkan(config::RendererType) || isMetal(config::RendererType))
		{
			RenderGeneralToggleSettingRow(
				"DuplicateFrames",
				ICON_FA_CLONE,
				T("Duplicate Frames"),
				T("Improve pacing on high refresh-rate displays."),
				static_cast<bool>(config::DupeFrames),
				[](bool enabled) { config::DupeFrames.set(enabled); },
				T(
					"Duplicate Frames\n"
					"Duplicates frames on high refresh-rate monitors (120 Hz and above) to improve perceived pacing.\n"
					"Available with Vulkan or Metal when VSync is enabled and VRR and Smooth Frame Pacing are off."
				),
				!config::VSync || config::VariableRefreshRate || (!hikaruPlatform && config::SmoothFramePacing)
			);
		}
#endif

		ImGui::Unindent();
#endif

		RenderGeneralToggleSettingRow(
			"Framebuffer",
			ICON_FA_FILE,
			T("Full Framebuffer Emulation"),
			T("Accurate effects, but extremely expensive."),
			static_cast<bool>(config::EmulateFramebuffer),
			[](bool enabled) { config::EmulateFramebuffer.set(enabled); },
			T(
				"Full Framebuffer Emulation\n"
				"Enables accurate VRAM framebuffer emulation. Required for some games' effects.\n"
				"Very slow, and generally incompatible with upscaling and widescreen.\n\n"
				"Only enable if a game needs it, and be prepared to lower Internal Resolution."
			));

#ifdef HOLLYCAST_HAVE_STEREO_SBS
		if (stereo_sbs::supportsRenderer(config::RendererType.get()) && settings.platform.isConsole())
		{
			const bool available = !config::EmulateFramebuffer && !config::Rotate90;
			ImGui::BeginDisabled(!available || config::StereoSbs.isReadOnly());
			RenderGeneralToggleSettingRow(
				"StereoSbs",
				ICON_FA_DISPLAY,
				T("Side-by-Side 3D"),
				T("Show two eye views for side-by-side 3D."),
				static_cast<bool>(config::StereoSbs),
				[](bool enabled) { config::StereoSbs.set(enabled); },
				T("Render one view for each eye on a compatible 3D display. Use Vulkan, DirectX 11 or OpenGL. Turn off per-pixel sorting, screen rotation, full framebuffer emulation and display shaders.")
			);
			ImGui::EndDisabled();

			if (config::StereoSbs)
			{
				ImGui::BeginDisabled(!available || config::StereoFullSbs.isReadOnly()
						|| config::StereoNativeFullSbs.isReadOnly());
				const char *layouts[] = { T("Half SBS"), T("Full SBS") };
				const char *layoutHelp[] = {
					T("Compress each eye horizontally. Choose this if your display stretches each half back to its normal width."),
					T("Keep each eye's original proportions within its half of the screen. Black bars may appear above and below the image.")
				};
				int layout = static_cast<int>(stereo_sbs::layout());
				ImGui::SetNextItemWidth(uiScaled(240.f));
				if (graphics_help::combo(T("SBS Layout"), layout, layouts,
						T("Match the side-by-side format your 3D display expects. Switch layouts if the picture looks too narrow or too wide."), layoutHelp))
				{
					config::StereoFullSbs.set(static_cast<stereo_sbs::Layout>(layout) == stereo_sbs::Layout::Full);
					config::StereoNativeFullSbs.set(false);
				}
				ImGui::EndDisabled();

				ImGui::BeginDisabled(!available || config::StereoSeparation.isReadOnly());
				// 100% matches the prototype's original separation.
				constexpr float separationPerPercent = config::DefaultStereoSeparation / 100.f;
				float strength = config::StereoSeparation.get() / separationPerPercent;
				ImGui::SetNextItemWidth(uiScaled(240.f));
				if (allowSettingsTouchDrag(ImGui::SliderFloat(T("3D Strength"), &strength, 0.f, 200.f, "%.0f%%",
						ImGuiSliderFlags_AlwaysClamp)))
					config::StereoSeparation.set(strength * separationPerPercent);
				ImGui::EndDisabled();
				graphics_help::tooltip(T("Increase the distance between the two eye views for stronger depth. Lower it if you see double. At zero both eyes see the same scene."));

				ImGui::BeginDisabled(!available || config::StereoConvergence.isReadOnly());
				ImGui::SetNextItemWidth(uiScaled(240.f));
				allowSettingsTouchDrag(ImGui::SliderFloat(T("Convergence"), &config::StereoConvergence.get(), 0.f, 1.f, "%.4f",
						ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp));
				ImGui::EndDisabled();
				graphics_help::tooltip(T("Set which objects line up in both eyes and appear at screen depth. Higher values bring that point closer to you."));

				RenderGeneralToggleSettingRow(
					"StereoNearCutoffEnabled",
					ICON_FA_DISPLAY,
					T("Near Depth Cutoff"),
					T("If the HUD pops out too much, use this setting to make it sit flat on the screen."),
					static_cast<bool>(config::StereoNearCutoffEnabled),
					[](bool enabled) { config::StereoNearCutoffEnabled.set(enabled); },
					T("Remove 3D depth from the closest objects. Adjust Cutoff Depth until the HUD sits flat while nearby scenery keeps its depth."),
					!available || config::StereoNearCutoffEnabled.isReadOnly());

				if (config::StereoNearCutoffEnabled)
				{
					ImGui::BeginDisabled(!available || config::StereoNearCutoff.isReadOnly());
					ImGui::SetNextItemWidth(uiScaled(240.f));
					float cutoff = config::StereoNearCutoff.get();
					if (allowSettingsTouchDrag(ImGui::SliderFloat(T("Cutoff Depth"), &cutoff,
							stereo_sbs::MinNearCutoff, stereo_sbs::MaxNearCutoff, "%.4f",
							ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp)))
						config::StereoNearCutoff.set(cutoff);
					ImGui::EndDisabled();
					graphics_help::tooltip(T("Lower the cutoff to flatten more of the scene. Raise it if nearby objects lose their depth along with the HUD."));
				}

				RenderGeneralToggleSettingRow(
					"StereoSwapEyes",
					ICON_FA_RIGHT_LEFT,
					T("Swap Eyes"),
					T("Reverse the left and right eye views."),
					static_cast<bool>(config::StereoSwapEyes),
					[](bool enabled) { config::StereoSwapEyes.set(enabled); },
					T("Exchange the left and right views if nearby objects appear far away and the background pops forward."),
					!available || config::StereoSwapEyes.isReadOnly());

				ImGui::BeginDisabled(!available || config::StereoSeparation.isReadOnly()
						|| config::StereoConvergence.isReadOnly() || config::StereoSwapEyes.isReadOnly()
						|| config::StereoNearCutoffEnabled.isReadOnly() || config::StereoNearCutoff.isReadOnly());
				if (ImGui::Button(T("Reset 3D Tuning")))
				{
					config::StereoSeparation.set(config::DefaultStereoSeparation);
					config::StereoConvergence.set(config::DefaultStereoConvergence);
					config::StereoSwapEyes.set(false);
					config::StereoNearCutoffEnabled.set(false);
					config::StereoNearCutoff.set(config::DefaultStereoNearCutoff);
				}
				ImGui::EndDisabled();
				graphics_help::tooltip(T("Restore the default strength, convergence, eye order and cutoff settings. Keep the current SBS layout and 3D mode."));
			}
		}
#endif

		RenderGeneralToggleSettingRow(
			"CustomTextures",
			ICON_FA_IMAGE,
			T("Load Custom Textures"),
			T("Enable texture replacement packs."),
			static_cast<bool>(config::CustomTextures),
			[](bool enabled) { config::CustomTextures.set(enabled); },
			T(
				"Load Custom Textures\n"
				"Loads custom/high-res textures from `data/textures/<game id>`.\n"
				"Great for community texture packs, but can increase load time and memory usage.\n"
				"Supports KTX2/XUBC7, KTX2/XUASTC, KTX2/ETC1S, DDS/BC7, PNG, and JPEG.\n\n"
				"If you see stutter from texture streaming, consider enabling Preload Custom Textures."
			),
			game_started);

		const bool gpuPreloadSupported = rend_supports_gpu_texture_preload();
		int configuredMode = static_cast<int>(config::customTexturePreloadMode());

		std::vector<const char*> texturePreloadingOptions{T("Off"), T("System Memory")};

		if (gpuPreloadSupported) {
			// Assumption: (config::CustomTexturePreloadMode::VideoMemory) is 2 - not available when !gpuPreloadSupported
			assert(texturePreloadingOptions.size() == static_cast<size_t>(config::CustomTexturePreloadMode::VideoMemory));
			texturePreloadingOptions.push_back(T("Video Memory"));
		}

		SettingsUI::PopupConfig texturePreloadCfg {};
		texturePreloadCfg.type = SettingsUI::PopupType::Options;
		texturePreloadCfg.options.label = T("Preload Custom Textures");
		texturePreloadCfg.options.icon = ICON_FA_DOWNLOAD;
		texturePreloadCfg.options.popupID = Tnop("PreloadTexturesPopup");
		texturePreloadCfg.options.options = texturePreloadingOptions.data();
		texturePreloadCfg.options.optionCount = static_cast<int>(texturePreloadingOptions.size());
		texturePreloadCfg.options.currentValue = &configuredMode;
		texturePreloadCfg.options.valueWidth = 220.0f;
		texturePreloadCfg.options.optionHelp = [](int index) -> const char* {
			switch (static_cast<config::CustomTexturePreloadMode>(index))
			{
			case config::CustomTexturePreloadMode::Off:
				return T("Load replacement textures as the game needs them. This saves memory at startup but can cause a pause when new artwork appears.");
			case config::CustomTexturePreloadMode::SystemMemory:
				return T("Load the texture pack into system RAM at startup. This reduces disk reads during play, but the GPU still needs to receive each texture.");
			case config::CustomTexturePreloadMode::VideoMemory:
				return T("Upload replacement textures to the GPU ahead of time. This can reduce stutter but uses more video memory and may delay startup.");
			default:
				return nullptr;
			}
		};
		texturePreloadCfg.options.onChange = [&](int selectedType) {
			if (selectedType < 0 || selectedType >= texturePreloadingOptions.size())
				return false;
			config::PreloadCustomTextures = selectedType;
			return true;
		};

		ImGui::Indent();
		RenderGeneralPopupSettingRow(
			Tnop("PreloadTextures"),
			T("Trade memory for fewer texture hitches."),
			texturePreloadCfg,
			T(
				"Preload Custom Textures\n"
				"Preloads custom textures at game start.\n"
				"Can reduce runtime stutter at the cost of increased memory usage and longer initial load times."
			),
			!config::CustomTextures
		);
		ImGui::Unindent();
	}

#ifdef HOLLYCAST_HAVE_FG
	if (!comparing && (!game_started || settings.platform.isConsole())
			&& RenderCollapsingHeader("FrameGenerationSection", ICON_FA_TIMELINE, T("Frame Generation"), ImGuiTreeNodeFlags_DefaultOpen))
	{
		if (renderApi == 1)
			renderFrameGeneration(perPixel);
		else
			ImGui::TextWrapped("%s", T("Select Vulkan under Graphics API to use frame generation with Dreamcast games."));
	}
#endif

	// Aspect Ratio section
	if (RenderCollapsingHeader("AspectRatioSection", ICON_FA_TV, T("Aspect Ratio"), ImGuiTreeNodeFlags_DefaultOpen))
	{
		RenderGeneralToggleSettingRow(
			"Widescreen",
			ICON_FA_TV,
			T("Widescreen"),
			T("Renders a wider view (may reveal glitches)."),
			static_cast<bool>(config::Widescreen),
			[](bool enabled) { config::Widescreen.set(enabled); },
			T(
				"Widescreen\n"
				"Draws geometry outside the normal 4:3 view to render a wider scene.\n"
				"Some games were not authored for widescreen, so newly revealed areas can show visual glitches, missing geometry, or incorrect culling.\n\n"
				"If a game looks broken in widescreen, disable this (or try Widescreen Game Cheats if supported)."
			));

		ImGui::Indent();
		RenderGeneralToggleSettingRow(
			"SuperWidescreen",
			ICON_FA_EXPAND,
			T("Super Widescreen"),
			T("Fills ultra-wide displays (more likely to reveal issues)."),
			static_cast<bool>(config::SuperWidescreen),
			[](bool enabled) { config::SuperWidescreen.set(enabled); },
			T(
				"Super Widescreen\n"
				"Uses the full width of the screen/window when the aspect ratio is wider than 16:9.\n"
				"More likely to reveal out-of-bounds glitches than standard widescreen.\n\n"
				"Not compatible with Integer Scaling or Stretch to Fill."
			),
			(!config::Widescreen || config::IntegerScale || config::StretchToFill) && !config::SuperWidescreen);
		ImGui::Unindent();

		RenderGeneralToggleSettingRow(
			"WidescreenGameCheats",
			ICON_FA_CODE,
			T("Widescreen Game Cheats"),
			T("Game-specific widescreen patches (when available)."),
			static_cast<bool>(config::WidescreenGameHacks),
			[](bool enabled) { config::WidescreenGameHacks.set(enabled); },
			T(
				"Widescreen Game Cheats\n"
				"Modifies supported games to display in a 16:9 anamorphic format (game-specific patches).\n"
				"Only some games are supported, but when it works it can be cleaner than geometry widescreen."
			));

		RenderGeneralToggleSettingRow(
			"FrameRateGameCheats",
			ICON_FA_CODE,
			T("60 FPS Game Cheats"),
			T("Enables 60 FPS patches for supported Dreamcast game revisions. Restart the game to apply changes."),
			static_cast<bool>(config::FrameRateGameCheats),
			[](bool enabled) { config::FrameRateGameCheats.set(enabled); },
			T("Some games may not function properly. Please report any games that have issues with speed, timing, or physics when 60 FPS codes are enabled."));

		RenderGeneralToggleSettingRow(
			"StretchToFill",
			ICON_FA_EXPAND,
			T("Stretch to Fill"),
			T("Stretch the screen to fill the entire screen or window."),
			static_cast<bool>(config::StretchToFill),
			[](bool enabled) { config::StretchToFill.set(enabled); },
			T("Remove black bars by stretching the picture to the window edges. Objects can look wider or taller. Turn off Super Widescreen to use this option."),
			config::SuperWidescreen);

		{
			SettingsUI::PopupSliderConfig stretchCfg {};
			stretchCfg.label = T("Horizontal Stretching");
			stretchCfg.icon = ICON_FA_EXPAND;
			stretchCfg.popupID = Tnop("HorizontalStretchPopup");
			stretchCfg.description = /* xgettext:no-c-format */ T("Stretches the image sideways to fill your display. Use 132% for 16:9 correction.");
			stretchCfg.currentValue = &config::ScreenStretching.get();
			stretchCfg.minValue = 100;
			stretchCfg.maxValue = 250;
			stretchCfg.format = "%d%%";
			stretchCfg.valueWidth = 220.0f;
			stretchCfg.sliderWidth = 320.0f;

			SettingsUI::PopupConfig stretchPopupCfg {};
			stretchPopupCfg.type = SettingsUI::PopupType::Slider;
			stretchPopupCfg.slider = stretchCfg;

			RenderGeneralPopupSettingRow(
				Tnop("HorizontalStretchingSetting"),
				/* xgettext:no-c-format */ T("Fine-tune horizontal scaling (often 132% for 16:9 correction)."),
				stretchPopupCfg,
				/* xgettext:no-c-format */ T(
					"Horizontal Stretching\n"
					"Stretches the image sideways.\n"
					"132% is a common value for 16:9 correction, but the best value depends on your display and personal preference."
				),
				config::StretchToFill
			);
		}

		RenderGeneralToggleSettingRow(
			"RotateScreen",
			ICON_FA_ROTATE_RIGHT,
			T("Rotate Screen 90Ã‚Â°"),
			T("Rotate the entire output for rotated games."),
			static_cast<bool>(config::Rotate90),
			[](bool enabled) { config::Rotate90.set(enabled); },
			T(
				"Rotate Screen 90Ã‚Â°\n"
				"Rotates the screen 90 degrees counterclockwise.\n"
				"Useful for games designed for rotated/vertical displays."
			));
	}

	// Per Pixel Settings (only shown when Per Pixel sorting is enabled)
	if (perPixel && RenderCollapsingHeader("PerPixelSettingsSection", ICON_FA_IMAGE, T("Per Pixel Settings"), ImGuiTreeNodeFlags_DefaultOpen))
	{
		const std::array<int64_t, 4> bufSizes{ 512_MB, 1_GB, 2_GB, 4_GB };
		const std::array<const char*, 4> bufSizesText{ "512 MB", "1 GB", "2 GB", "4 GB" };
		int pixelBufferSelection = 0;
		for (int i = 0; i < static_cast<int>(bufSizes.size()); ++i)
		{
			if (bufSizes[i] == config::PixelBufferSize)
			{
				pixelBufferSelection = i;
				break;
			}
		}

		SettingsUI::PopupConfig pixelBufferCfg {};
		pixelBufferCfg.type = SettingsUI::PopupType::Options;
		pixelBufferCfg.options.label = T("Pixel Buffer Size");
		pixelBufferCfg.options.icon = ICON_FA_MEMORY;
		pixelBufferCfg.options.popupID = Tnop("PixelBufferSizePopup");
		pixelBufferCfg.options.options = bufSizesText.data();
		pixelBufferCfg.options.optionCount = static_cast<int>(bufSizesText.size());
		pixelBufferCfg.options.currentValue = &pixelBufferSelection;
		pixelBufferCfg.options.valueWidth = 220.0f;
		pixelBufferCfg.options.optionHelp = [](int index) -> const char* {
			switch (index)
			{
			case 0:
				return T("Start at 512 MB to keep memory use low. Increase the budget if transparent objects disappear in busy scenes.");
			case 1:
				return T("Allow 1 GB for overlapping transparent effects. Try this if 512 MB leaves gaps in glass, smoke or shadows.");
			case 2:
				return T("Allow 2 GB for higher resolutions or scenes with many transparent layers. Try this if effects are still missing at 1 GB.");
			case 3:
				return T("Reserve up to 4 GB for the most demanding scenes. Use this only if smaller budgets lose effects and your GPU has enough free memory.");
			default:
				return nullptr;
			}
		};
		pixelBufferCfg.options.onChange = [&](int selectedIndex) {
			if (selectedIndex < 0 || selectedIndex >= static_cast<int>(bufSizes.size()))
				return false;
			config::PixelBufferSize.set(bufSizes[selectedIndex]);
			return true;
		};

		RenderGeneralPopupSettingRow(
			Tnop("PixelBufferSizeSetting"),
			T("Memory budget for Per-Pixel transparency rendering."),
			pixelBufferCfg,
			hikaruPlatform
				? T("Pixel Buffer Size\n"
					"Controls the memory budget for Hikaru per-pixel transparency. Targets are allocated as needed.\n"
					"Higher resolutions and overlapping effects require more memory. Increase this budget if transparency is missing or the renderer falls back to depth peeling.")
				: T("Pixel Buffer Size\n"
					"Controls the memory budget for Per-Pixel (OIT) transparency rendering.\n"
					"If you increase Internal Resolution a lot or see missing or incorrect transparency in complex scenes, you may need a larger buffer.\n"
					"Lower values reduce memory usage, but can limit transparency accuracy in heavier scenes.")
		);

#ifdef USE_HIKARU
		auto& maximumLayers = hikaruPlatform ? config::HikaruMaxLayers : config::PerPixelLayers;
#else
		auto& maximumLayers = config::PerPixelLayers;
#endif
		static int perPixelLayersTemp = maximumLayers.get();
		if (!ImGui::IsPopupOpen("PerPixelMaximumLayersPopup"))
			perPixelLayersTemp = maximumLayers.get();

		SettingsUI::PopupSliderConfig perPixelLayersCfg {};
		perPixelLayersCfg.label = T("Maximum Layers");
		perPixelLayersCfg.icon = ICON_FA_LAYER_GROUP;
		perPixelLayersCfg.popupID = Tnop("PerPixelMaximumLayersPopup");
		perPixelLayersCfg.description = hikaruPlatform
			? T("Limits Hikaru depth-peeling layers. Supported OpenGL and Vulkan fragment lists use Pixel Buffer Size instead; this limit still applies to their peeling fallback.")
			: renderApi == 4
			? T("Controls how many transparent layers are resolved per pixel. Metal retains the nearest layers when the limit is exceeded. Lower values can improve performance.")
			: T("Controls how many transparent layers can be resolved per pixel in complex scenes.\n"
				"Increase this if you see missing transparency or incorrect layering.\n"
				"Lower values reduce memory pressure and can improve performance.");
		perPixelLayersCfg.currentValue = &perPixelLayersTemp;
		perPixelLayersCfg.minValue = hikaruPlatform ? 1 : 8;
		perPixelLayersCfg.maxValue = 128;
		perPixelLayersCfg.format = "%d";
		perPixelLayersCfg.valueWidth = 220.0f;
		perPixelLayersCfg.sliderWidth = 320.0f;
		perPixelLayersCfg.onValueChange = [&]() {
			maximumLayers.set(perPixelLayersTemp);
		};

		SettingsUI::PopupConfig perPixelLayersPopupCfg {};
		perPixelLayersPopupCfg.type = SettingsUI::PopupType::Slider;
		perPixelLayersPopupCfg.slider = perPixelLayersCfg;

		RenderGeneralPopupSettingRow(
			Tnop("PerPixelMaximumLayersSetting"),
			T("Maximum transparent layers resolved per pixel."),
			perPixelLayersPopupCfg,
			hikaruPlatform
				? T("Per-Pixel Maximum Layers\nLimits depth peeling and its fallback paths. Successful OpenGL and Vulkan fragment lists retain fragments within Pixel Buffer Size, without a fixed layer count.")
				: renderApi == 4
				? T("Per-Pixel Maximum Layers\nMetal retains the nearest layers when the limit is exceeded. Increase the limit if transparency is missing; lower it to reduce resolve work.")
				: T("Per-Pixel Maximum Layers\n"
					"Limits how many transparent layers can be resolved per pixel in complex scenes.\n"
					"Increase this if you see missing transparency or incorrect layering.\n"
					"Decrease it to improve performance and reduce memory pressure.")
		);
	}

	// Performance section
	if (RenderCollapsingHeader("PerformanceSection", ICON_FA_GAUGE_HIGH, T("Performance"), ImGuiTreeNodeFlags_DefaultOpen))
	{
		ImGui::Spacing();

		{
			const std::array<const char*, 3> autoSkipLabels { T("Disabled"), T("Normal"), T("Maximum") };
			int autoSkipSelection = config::AutoSkipFrame.get();
			if (autoSkipSelection < 0 || autoSkipSelection >= static_cast<int>(autoSkipLabels.size()))
				autoSkipSelection = 0;

			SettingsUI::PopupConfig autoSkipCfg {};
			autoSkipCfg.type = SettingsUI::PopupType::Options;
			autoSkipCfg.options.label = T("Automatic Frame Skipping");
			autoSkipCfg.options.icon = ICON_FA_FORWARD;
			autoSkipCfg.options.popupID = Tnop("AutoFrameSkipPopup");
			autoSkipCfg.options.options = autoSkipLabels.data();
			autoSkipCfg.options.optionCount = static_cast<int>(autoSkipLabels.size());
			autoSkipCfg.options.currentValue = &autoSkipSelection;
			autoSkipCfg.options.valueWidth = 220.0f;
			autoSkipCfg.options.optionHelp = [](int index) -> const char* {
				switch (index)
				{
				case 0:
					return T("Wait for the renderer to finish each frame. This keeps motion smooth when the game runs at full speed. Fixed frame skipping still applies.");
				case 1:
					return T("Skip a frame only when the renderer is busy and the emulated CPU is also falling behind. Try this for occasional slowdowns.");
				case 2:
					return T("Skip whenever the renderer is still busy, even if the emulated CPU keeps up. This favors game speed but can make motion look choppy.");
				default:
					return nullptr;
				}
			};
			autoSkipCfg.options.onChange = [&](int selectedIndex) {
				if (selectedIndex < 0 || selectedIndex >= static_cast<int>(autoSkipLabels.size()))
					return false;
				config::AutoSkipFrame.set(selectedIndex);
				return true;
			};

			RenderGeneralPopupSettingRow(
				Tnop("AutoFrameSkippingSetting"),
				T("Auto-skip frames to maintain full-speed gameplay."),
				autoSkipCfg,
				T("Skip drawing frames when the renderer falls behind to help keep gameplay at full speed. Try lowering Internal Resolution first if you want smoother motion.")
			);
		}

		{
			SettingsUI::PopupSliderConfig frameSkipCfg {};
			frameSkipCfg.label = T("Frame Skipping");
			frameSkipCfg.icon = ICON_FA_FORWARD;
			frameSkipCfg.popupID = Tnop("FrameSkipPopup");
			frameSkipCfg.description = T("Set how many frames to skip between rendered frames.");
			frameSkipCfg.currentValue = &config::SkipFrame.get();
			frameSkipCfg.minValue = 0;
			frameSkipCfg.maxValue = 6;
			frameSkipCfg.format = "%d";
			frameSkipCfg.valueWidth = 220.0f;
			frameSkipCfg.sliderWidth = 320.0f;

			SettingsUI::PopupConfig frameSkipPopupCfg {};
			frameSkipPopupCfg.type = SettingsUI::PopupType::Slider;
			frameSkipPopupCfg.slider = frameSkipCfg;

			RenderGeneralPopupSettingRow(
				Tnop("FrameSkippingSetting"),
				T("Force a fixed number of skipped frames."),
				frameSkipPopupCfg,
				T(
					"Frame Skipping\n"
					"Forces a fixed number of frames to be skipped between rendered frames.\n"
					"This is more aggressive and less adaptive than Automatic Frame Skipping.\n\n"
					"Use only if you know a title benefits from it, or as a last resort when tuning for speed."
				)
			);
		}

		// 2x height toggle rows for Performance settings
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(SettingsLayoutScaled(8.0f), SettingsLayoutScaled(12.0f)));
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, SettingsLayoutScaled(8.0f)));

		// Shadows toggle
		RenderGeneralToggleSettingRow(
			"Shadows",
			ICON_FA_MOON,
			T("Shadows"),
			T("Modifier volumes (often used for shadows)."),
			static_cast<bool>(config::ModifierVolumes),
			[](bool enabled) { config::ModifierVolumes.set(enabled); },
			T(
				"Shadows (Modifier Volumes)\n"
				"Enables modifier volumes, which are usually used for shadowing and related effects.\n"
				"Disable if a game shows shadow-related artifacts, or if you need a little extra performance."
			));

		// Fog toggle
		RenderGeneralToggleSettingRow(
			"Fog",
			ICON_FA_CLOUD,
			T("Fog"),
			T("Atmospheric fog effects."),
			static_cast<bool>(config::Fog),
			[](bool enabled) { config::Fog.set(enabled); },
			T(
				"Fog\n"
				"Enables atmospheric fog effects.\n"
				"Disable if you see fog artifacts, or if you need extra performance in heavy scenes."
			));

		ImGui::PopStyleVar(2);
	}

	// Advanced section
	if (RenderCollapsingHeader("AdvancedSection", ICON_FA_WAND_MAGIC, T("Advanced"), ImGuiTreeNodeFlags_DefaultOpen))
	{
		ImGui::Spacing();

		// 2x height toggle rows for Advanced settings
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(SettingsLayoutScaled(8.0f), SettingsLayoutScaled(12.0f)));
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, SettingsLayoutScaled(8.0f)));

		// Delay Frame Swapping
		RenderGeneralToggleSettingRow(
			"DelayFrameSwapping",
			ICON_FA_CLOCK,
			T("Delay Frame Swapping"),
			T("Delay the frame swap to reduce flashing or unstable video playback."),
			static_cast<bool>(config::DelayFrameSwapping),
			[](bool enabled) { config::DelayFrameSwapping = enabled; },
			T(
				"Delay Frame Swapping\n"
				"Waits for the Dreamcast read/write frame buffers to line up before presenting the next frame.\n\n"
				"This can reduce flashing screens, unstable video playback, or pacing issues in titles that swap buffers in unusual ways.\n"
				"Leave it off if it causes slowdown or extra latency on slower devices."
			));

		// Fix Upscale Bleeding Edge
		RenderGeneralToggleSettingRow(
			"FixUpscaleBleedingEdge",
			ICON_FA_PLUG,
			T("Fix Upscale Bleeding Edge"),
			T("Reduce texture bleeding when upscaling."),
			static_cast<bool>(config::FixUpscaleBleedingEdge),
			[](bool enabled) { config::FixUpscaleBleedingEdge = enabled; },
			T(
				"Fix Upscale Bleeding Edge\n"
				"Helps with texture bleeding when upscaling.\n"
				"Disable if pixels warp in 2D games (MVC2, CVS, KOF, etc.)."
			));

		// Scale Vertex Position
		RenderGeneralToggleSettingRow(
			"ScaleVertexPosition",
			ICON_FA_MICROCHIP,
			T("Scale Vertex Position"),
			T("Fix depth/texture issues on some GPUs."),
			static_cast<bool>(config::ScaleVertexPos),
			[](bool enabled) { config::ScaleVertexPos = enabled; },
			T("Helps with texture corruption and depth issues on AMD and Mali GPUs. Can also help other GPUs in some cases."));

		// Copy Rendered Textures to VRAM
		RenderGeneralToggleSettingRow(
			"RenderToTextureBuffer",
			ICON_FA_COPY,
			T("Copy Rendered Textures"),
			T("Accuracy option for render-to-texture effects."),
			static_cast<bool>(config::RenderToTextureBuffer),
			[](bool enabled) { config::RenderToTextureBuffer = enabled; },
			T(
				"Copy Rendered Textures\n"
				"Copies render-to-texture results back into VRAM.\n"
				"Slower, but more accurate. Enable if a game has missing or incorrect render-to-texture effects."
			));

		ImGui::PopStyleVar(2);

		// Anisotropic Filtering
		{
			const std::array<int, 5> anisoValues { 1, 2, 4, 8, 16 };
			const std::array<const char*, 5> anisoLabels { T("Disabled"), "2x", "4x", "8x", "16x" };
			int anisoSelection = 0;
			for (size_t i = 0; i < anisoValues.size(); i++)
			{
				if (anisoValues[i] == config::AnisotropicFiltering.get())
				{
					anisoSelection = static_cast<int>(i);
					break;
				}
			}

			SettingsUI::PopupConfig anisoCfg {};
			anisoCfg.type = SettingsUI::PopupType::Options;
			anisoCfg.options.label = T("Anisotropic Filtering");
			anisoCfg.options.icon = ICON_FA_GEM;
			anisoCfg.options.popupID = Tnop("AnisotropicPopup");
			anisoCfg.options.options = anisoLabels.data();
			anisoCfg.options.optionCount = static_cast<int>(anisoLabels.size());
			anisoCfg.options.currentValue = &anisoSelection;
			anisoCfg.options.valueWidth = 220.0f;
			anisoCfg.options.optionHelp = [](int index) -> const char* {
				switch (index)
				{
				case 0:
					return T("Skip the extra filtering. This saves GPU work, but roads and floors can look blurry as they recede.");
				case 1:
					return T("Use 2x filtering for a small improvement on angled surfaces with little extra GPU work.");
				case 2:
					return T("Use 4x filtering to keep road markings and floor patterns clearer at moderate distances.");
				case 3:
					return T("Use 8x filtering for sharper details at steep viewing angles. Try this if 16x slows the game down.");
				case 4:
					return T("Use 16x filtering for the clearest distant surfaces when viewed nearly edge-on. This asks the most of the GPU.");
				default:
					return nullptr;
				}
			};
			anisoCfg.options.onChange = [&](int selectedIndex) {
				if (selectedIndex < 0 || selectedIndex >= static_cast<int>(anisoValues.size()))
					return false;
				config::AnisotropicFiltering.set(anisoValues[selectedIndex]);
				return true;
			};

			RenderGeneralPopupSettingRow(
				Tnop("AnisotropicFilteringSetting"),
				T("Sharper textures at steep angles (mipmapped textures only)."),
				anisoCfg,
				T(
					"Anisotropic Filtering\n"
					"Makes mipmapped textures viewed at sharp angles look cleaner (less shimmer).\n"
					"Increases GPU cost.\n\n"
					"Only affects mipmapped textures. If you want this to do anything, keep mipmaps enabled."
				));
		}

		// Texture Sampling (legacy sampler override)
		const std::array<const char*, 3> textureFilterLabels {
			T("Default"),
			T("Force Nearest-Neighbor"),
			T("Force Linear")
		};
		int textureFilteringSelection = config::TextureFiltering.get();
		if (textureFilteringSelection < 0 || textureFilteringSelection >= static_cast<int>(textureFilterLabels.size()))
			textureFilteringSelection = 0;

		SettingsUI::PopupConfig textureFilterCfg {};
		textureFilterCfg.type = SettingsUI::PopupType::Options;
		textureFilterCfg.options.label = T("Sampler Override");
		textureFilterCfg.options.icon = ICON_FA_FILTER;
		textureFilterCfg.options.popupID = Tnop("TextureFilteringPopup");
		textureFilterCfg.options.options = textureFilterLabels.data();
		textureFilterCfg.options.optionCount = static_cast<int>(textureFilterLabels.size());
		textureFilterCfg.options.currentValue = &textureFilteringSelection;
		textureFilterCfg.options.valueWidth = 220.0f;
		textureFilterCfg.options.optionHelp = [](int index) -> const char* {
			switch (index)
			{
			case 0:
				return T("Let the game choose sharp or smooth sampling for each texture. Keep this when using Sample Texture Filter.");
			case 1:
				return T("Use the closest texture pixel without blending. Pixel art stays crisp, but 3D surfaces can look blocky in motion.");
			case 2:
				return T("Blend neighboring texture pixels. This smooths 3D surfaces but can soften text and pixel art.");
			default:
				return nullptr;
			}
		};
		textureFilterCfg.options.onChange = [&](int selectedIndex) {
			if (selectedIndex < 0 || selectedIndex >= static_cast<int>(textureFilterLabels.size()))
				return false;
			config::TextureFiltering.set(selectedIndex);
			return true;
		};

		RenderGeneralPopupSettingRow(
			Tnop("TextureFilteringSetting"),
			T("Choose how the regular texture sampler handles neighboring pixels."),
			textureFilterCfg,
			T("Override the game's texture sampling for a sharper or smoother image. To apply a filter only to smaller textures, choose Default and set Sample Texture Filter."));

		const auto sampleTextureFilterLabels = getSampleTextureFilterLabels();
		const auto sampleTextureFilterDescriptions = getSampleTextureFilterHelp();
		if (config::SampleTextureFilter.get() == 14)
			config::SampleTextureFilter.set(0);
		int sampleTextureFilterSelection = getSampleTextureFilterOptionIndex(config::SampleTextureFilter.get());

		SettingsUI::PopupConfig sampleTextureFilterCfg {};
		sampleTextureFilterCfg.type = SettingsUI::PopupType::Options;
		sampleTextureFilterCfg.options.label = T("Sample Texture Filter");
		sampleTextureFilterCfg.options.icon = ICON_FA_FILTER;
		sampleTextureFilterCfg.options.popupID = Tnop("SampleTextureFilterPopup");
		sampleTextureFilterCfg.options.options = sampleTextureFilterLabels.data();
		sampleTextureFilterCfg.options.optionCount = static_cast<int>(sampleTextureFilterLabels.size());
		sampleTextureFilterCfg.options.currentValue = &sampleTextureFilterSelection;
		sampleTextureFilterCfg.options.valueWidth = 270.0f;
		sampleTextureFilterCfg.options.description = sampleTextureFilterDescriptions[sampleTextureFilterSelection];
		sampleTextureFilterCfg.options.optionHelp = [&](int index) {
			return index >= 0 && index < static_cast<int>(sampleTextureFilterDescriptions.size())
					? sampleTextureFilterDescriptions[index] : nullptr;
		};
		sampleTextureFilterCfg.options.onChange = [&](int selectedIndex) {
			if (selectedIndex < 0 || selectedIndex >= static_cast<int>(sampleTextureFilterLabels.size()))
				return false;
			config::SampleTextureFilter.set(sampleTextureFilterValues[selectedIndex]);
			return true;
		};

		const bool sampleTextureFilterSupported = config::RendererType != RenderType::DirectX9;
		RenderGeneralPopupSettingRow(
			Tnop("SampleTextureFilterSetting"),
			T("Choose how to smooth or sharpen textures within the size limit."),
			sampleTextureFilterCfg,
			sampleTextureFilterSupported
				? sampleTextureFilterCfg.options.description
				: T("Sample-time filtering is not available on DirectX 9."),
			!sampleTextureFilterSupported);
		const auto maxFilteredTextureSizeLabels = getMaxFilteredTextureSizeLabels();
		const auto maxFilteredTextureSizeHelp = getMaxFilteredTextureSizeHelp();
		int maxFilteredTextureSizeSelection = 5;
		for (size_t i = 0; i < maxFilteredTextureSizeValues.size(); i++)
		{
			if (maxFilteredTextureSizeValues[i] == config::MaxFilteredTextureSize.get())
			{
				maxFilteredTextureSizeSelection = static_cast<int>(i);
				break;
			}
		}

		SettingsUI::PopupConfig maxFilteredTextureSizeCfg {};
		maxFilteredTextureSizeCfg.type = SettingsUI::PopupType::Options;
		maxFilteredTextureSizeCfg.options.label = T("Max Filtered Texture Size");
		maxFilteredTextureSizeCfg.options.icon = ICON_FA_EXPAND;
		maxFilteredTextureSizeCfg.options.popupID = Tnop("MaxFilteredTextureSizePopup");
		maxFilteredTextureSizeCfg.options.options = maxFilteredTextureSizeLabels.data();
		maxFilteredTextureSizeCfg.options.optionCount = static_cast<int>(maxFilteredTextureSizeLabels.size());
		maxFilteredTextureSizeCfg.options.currentValue = &maxFilteredTextureSizeSelection;
		maxFilteredTextureSizeCfg.options.valueWidth = 170.0f;
		maxFilteredTextureSizeCfg.options.optionHelp = [&](int index) {
			return index >= 0 && index < static_cast<int>(maxFilteredTextureSizeHelp.size())
					? maxFilteredTextureSizeHelp[index] : nullptr;
		};
		maxFilteredTextureSizeCfg.options.onChange = [&](int selectedIndex) {
			if (selectedIndex < 0 || selectedIndex >= static_cast<int>(maxFilteredTextureSizeValues.size()))
				return false;
			config::MaxFilteredTextureSize.set(maxFilteredTextureSizeValues[selectedIndex]);
			return true;
		};

		RenderGeneralPopupSettingRow(
			Tnop("MaxFilteredTextureSizeSetting"),
			T("Limit filtering to smaller texture groups."),
			maxFilteredTextureSizeCfg,
			T(
				"Max Filtered Texture Size\n"
				"Controls the largest texture group affected by texture upscaling and sample texture filters.\n"
				"Upscaling checks the original width. Sample filters check the uploaded width, including upscaling and replacement textures.\n"
				"Buckets use texture width, so 8x8 includes 8x16 and 8x32, while 16x16 includes 16x8.\n"
				"1024x1024+ includes larger texture-pack assets.\n\n"
				"Live preview updates sample-time filtering immediately. Already-uploaded texture-upscale results may require a cache refresh or game restart."
			));
		ImGui::Spacing();
		const bool canLiveTune = !comparing && game_started && !ggpo::active() && (!emu.running() || achievements::canPause());
		if (!canLiveTune)
			ImGui::BeginDisabled();
		const char* liveTuneLabel = T("Texture Filtering Live Tune");
		const float liveTuneWidth = std::max(uiScaled(260.f),
			ImGui::CalcTextSize(liveTuneLabel).x + ImGui::GetStyle().FramePadding.x * 2.0f);
		if (ImGui::Button(liveTuneLabel, ImVec2(liveTuneWidth, uiScaled(34.f))))
		{
			applyPendingSettings();
			GamepadDevice::load_system_mappings();
			closeShaderLiveTune();
			g_textureFilterLiveTune.store(true, std::memory_order_relaxed);
			// Resume through Loading when replacement textures need a refresh or preload.
			gui_resume_game();
		}
		if (!canLiveTune)
			ImGui::EndDisabled();
		graphics_help::tooltip(canLiveTune ? T("Try different texture filters and size limits while the game runs behind the controls.")
				: comparing ? T("Close Compare A/B to tune texture filtering during gameplay.")
				: !game_started ? T("Start a game to preview texture filtering during gameplay.")
				: ggpo::active() ? T("Live tuning is unavailable during rollback netplay.")
				: T("The current game must be pausable for live texture filtering."));
		if (canLiveTune && graphics_compare::available())
		{
			if (ImGui::Button(T("Compare A/B")))
			{
				applyPendingSettings();
				graphics_compare::open(graphics_compare::Panel::Filtering);
			}
			graphics_help::tooltip(T("Compare up to three sets of texture filters and size limits on the same game scene."));
		}

	}

#ifdef VIDEO_ROUTING
	// Video Routing section (platform-specific)
#ifdef __APPLE__
	const char *routingTitle = T("Video Routing (Syphon)");
#elif defined(_WIN32)
	const bool routingSupported = renderApi == 0 || renderApi == 3;
	const char *routingTitle = routingSupported ? T("Video Routing (Spout)")
			: T("Video Routing (Only available with OpenGL or DirectX 11)");
#else
	const char *routingTitle = T("Video Routing");
#endif
	if (!comparing && RenderCollapsingHeader("VideoRoutingSection", ICON_FA_SHARE_NODES, routingTitle, ImGuiTreeNodeFlags_DefaultOpen))
	{
#ifdef _WIN32
		DisabledScope routingScope(!routingSupported);
#endif

		// Send Video to Another Program
		RenderGeneralToggleSettingRow(
			"VideoRouting",
			ICON_FA_SHARE_NODES,
			T("Send Video to Another Program"),
			T("Stream GPU texture directly to OBS Studio"),
			static_cast<bool>(config::VideoRouting),
			[](bool enabled) { config::VideoRouting.set(enabled); },
			T(
				"Video Routing\n"
				"Routes a GPU texture directly to OBS Studio (or a compatible capture tool), avoiding CPU-intensive Display/Window Capture.\n"
				"This can improve capture quality and reduce overhead compared to capturing the emulator window."
			));

		{
			DisabledScope scope(!config::VideoRouting);

			// Scale Down Before Sending (Indented)
			ImGui::Indent();
			{
				RenderGeneralToggleSettingRow(
					"VideoRoutingScale",
					ICON_FA_COMPRESS,
					T("Scale Down Before Sending"),
					T("Share smaller texture for better performance"),
					static_cast<bool>(config::VideoRoutingScale),
					[](bool enabled) { config::VideoRoutingScale.set(enabled); },
					T(
						"Scale Down Before Sending\n"
						"Shares a smaller texture to reduce capture bandwidth and GPU/CPU overhead.\n"
						"Can improve performance on some systems, but results vary."
					));
			}

			ImGui::Unindent();


			{
				static int vres = config::VideoRoutingVRes;
				if (vres != config::VideoRoutingVRes)
					vres = config::VideoRoutingVRes;

				SettingsUI::PopupSliderConfig vresCfg {};
				vresCfg.label = T("Output Vertical Resolution");
				vresCfg.icon = ICON_FA_SLIDERS;
				vresCfg.popupID = Tnop("VideoRoutingVResPopup");
				vresCfg.description = T("Set the vertical resolution used for the shared OBS texture output.");
				vresCfg.currentValue = &vres;
				vresCfg.minValue = 120;
				vresCfg.maxValue = 2160;
				vresCfg.defaultValue = 720;
				vresCfg.format = "%d px";
				vresCfg.valueWidth = 220.0f;
				vresCfg.sliderWidth = 320.0f;
				vresCfg.onValueChange = [&]() {
					config::VideoRoutingVRes = vres;
				};

				SettingsUI::PopupConfig vresPopupCfg {};
				vresPopupCfg.type = SettingsUI::PopupType::Slider;
				vresPopupCfg.slider = vresCfg;

				RenderGeneralPopupSettingRow(
					Tnop("VideoRoutingVResSetting"),
					T("Set vertical resolution for the shared output texture."),
					vresPopupCfg,
					T(
						"Output Vertical Resolution\n"
						"Sets the vertical resolution used for the shared texture routing output.\n"
						"Lower values reduce bandwidth and overhead. Higher values improve capture clarity."
					),
					!config::VideoRoutingScale);

				config::VideoRoutingVRes = vres;
			}

			const int outputWidth = config::VideoRoutingScale
				? config::VideoRoutingVRes * settings.display.width / settings.display.height
				: settings.display.width;
			const int outputHeight = config::VideoRoutingScale
				? config::VideoRoutingVRes
				: settings.display.height;
			const std::string outputSizeText = std::to_string(outputWidth) + " x " + std::to_string(outputHeight);

			ImGui::PushID("VideoRoutingOutputTextureSize");
				BeginTwoLineSettingRow(
					"##row",
					T("Calculated size of the shared output texture."),
					T(
						"Output Texture Size\n"
						"Shows the calculated size of the shared output texture based on your routing settings."
					),
					true);
			BeginTwoLineSettingRowContent();

			SettingIcon(ICON_FA_EXPAND, SettingsLayoutSize(20.0f, 20.0f));
			ImGui::SameLine(0, SettingsLayoutScaled(8.0f));
			ImGui::PushFont(largeFont);
			ImGui::TextUnformatted(T("Output Texture Size"));
			ImGui::PopFont();

			const float valueWidth = SettingsLayoutScaled(220.0f);
			ImGui::SameLine(RightColumnX(valueWidth));
			const float valueStartX = ImGui::GetCursorPosX();
			const float valueTextWidth = ImGui::CalcTextSize(outputSizeText.c_str()).x;
			ImGui::SetCursorPosX(valueStartX + std::max(0.0f, (valueWidth - valueTextWidth) * 0.5f));
			ImGui::PushFont(largeFont);
			ImGui::TextUnformatted(outputSizeText.c_str());
			ImGui::PopFont();

			EndTwoLineSettingRow();
			ImGui::PopID();
		}
	}
#endif


	// Changing Hikaru sorting must not overwrite Dreamcast/Naomi's OIT choice.
	// The API remains a shared preference; the sorting modes are independent.
	const bool hostPerPixel = hikaruPlatform ? isPerPixel(config::RendererType) : perPixel;
	switch (renderApi)
	{
	case 0:
		config::RendererType = hostPerPixel ? RenderType::OpenGL_OIT : RenderType::OpenGL;
		break;
	case 1:
		config::RendererType = hostPerPixel ? RenderType::Vulkan_OIT : RenderType::Vulkan;
		break;
	case 4:
		config::RendererType = hostPerPixel ? RenderType::Metal_OIT : RenderType::Metal;
		break;
	case 2:
		config::RendererType = RenderType::DirectX9;
		break;
		case 3:
			config::RendererType = hostPerPixel ? RenderType::DirectX11_OIT : RenderType::DirectX11;
			break;
	}
}

} // namespace SettingsNew
