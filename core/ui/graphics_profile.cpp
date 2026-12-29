// Portions Copyright 2026 The Hollycast Authors
#include "graphics_profile.h"
#include "graphics_help.h"
#include "settings_new_internal.h"
#include "rend/postprocess/shader_chain.h"
#include "rend/transform_matrix.h"
#include "json.hpp"
#ifdef USE_METAL
#include "rend/metal/metal_api.h"
#endif
#include <cstdio>
#include <limits>
#include "cfg/final_scaling.h"
#include <algorithm>
#include <initializer_list>
#include <sstream>
#include <string_view>
#include <type_traits>

namespace graphics_compare
{
namespace
{
using i18n::T;

std::string rendererName(RenderType type)
{
	std::string name;
	if (isVulkan(type))
		name = "Vulkan";
	else if (isOpenGL(type))
		name = "OpenGL";
	else if (isMetal(type))
		name = "Metal";
	else if (isDirectX(type))
		name = type == RenderType::DirectX9 ? "DX9" : "DX11";
	else
		return std::to_string(static_cast<int>(type));
	if (isPerPixel(type))
		name += " OIT";
	return name;
}

std::string sampleFilterName(int value)
{
	return SettingsNew::getSampleTextureFilterLabels()[SettingsNew::getSampleTextureFilterOptionIndex(value)];
}

std::string choice(int value, std::initializer_list<const char *> labels)
{
	if (value < 0 || static_cast<size_t>(value) >= labels.size())
		return std::to_string(value);
	return T(labels.begin()[value]);
}


std::string shaderName(const std::string& path)
{
	if (path.empty())
		return T("Off");
	// Presets may use Windows separators, POSIX separators or Android document URIs.
	size_t start = path.find_last_of("/\\") + 1;
	for (const auto separator : { "%2F", "%2f", "%5C", "%5c" })
	{
		const size_t encoded = path.rfind(separator);
		if (encoded != std::string::npos)
			start = std::max(start, encoded + 3);
	}
	return path.substr(start);
}

std::string shaderStack(const std::vector<std::string>& paths)
{
	std::string text;
	for (const auto& path : paths)
	{
		if (path.empty())
			continue;
		if (!text.empty())
			text += " + ";
		text += shaderName(path);
	}
	return text.empty() ? T("Off") : text;
}

std::string shaderControls(std::string_view value, std::string_view other)
{
	// A preset can expose hundreds of parameters. Show the first changed
	// assignment rather than dumping both complete lists into the comparison.
	while (!value.empty() && !other.empty())
	{
		const auto entry = value.substr(0, value.find(';'));
		const auto peer = other.substr(0, other.find(';'));
		if (entry != peer)
			break;
		value.remove_prefix(std::min(value.size(), entry.size() + 1));
		other.remove_prefix(std::min(other.size(), peer.size() + 1));
	}
	if (value.empty())
		return T("Default");
	// The settings UI writes identifiers and numeric components. Avoid displaying
	// arbitrary paths from hand-edited configuration files.
	if (value.find_first_of("/\\\r\n") != std::string::npos)
		return T("Custom");
	const size_t end = value.find(';');
	constexpr size_t maxLength = 96;
	const auto display = value.substr(0, std::min(end, maxLength));
	return std::string(display) + (display.size() < value.size() ? " ..." : "");
}

// All operations use this same fixed ordering, including options currently hidden
// by another setting. Never change the list based on the running game or renderer.
template<typename Visit>
void visitOptions(const Visit& visit)
{
	using namespace config;
	const auto toggle = [](bool value) { return T(value ? "On" : "Off"); };
	const auto number = [](int value) { return std::to_string(value); };
	const auto percent = [](int value) { return std::to_string(value) + "%"; };
	const auto resolution = [](int value) { return std::to_string(value) + "p"; };
	const auto scale = [](int value) { return std::to_string(value) + "x"; };
	const auto decimal = [](float value) {
		std::ostringstream out;
		out << value;
		return out.str();
	};

	visit(RendererType, "Renderer", rendererName, "pvr.rend");
	visit(RenderResolution, "Resolution", resolution, "rend.Resolution");
#ifdef USE_METAL
	visit(MetalFXUpscaling, "MetalFX", toggle);
	visit(MetalFXTemporal, "MetalFX temporal", toggle);
#endif
	visit(IntegerScale, "Integer scaling", toggle);
	visit(LinearInterpolation, "Linear interpolation", toggle);
	visit(FinalScaling, "Final scaling", [](int v) { return choice(v, { "Standard", "Bicubic", "Lanczos", "Automatic", "AMD FSR 1", "Fast Edge" }); }, "rend.FinalScaling");
	visit(UpscalingQuality, "Upscaling quality", [](int v) { return choice(v, { "Manual", "Performance", "Balanced", "Quality" }); }, "rend.UpscalingQuality");
	visit(FSRSharpness, "FSR sharpness", percent, "rend.FSRSharpness");
	visit(FastSharpness, "Fast Edge sharpness", percent, "rend.FastSharpness");
	visit(FastHud, "HUD enhancement", toggle, "rend.FastHud");
	visit(FinalAntiRinging, "Anti-ringing", toggle, "rend.FinalAntiRinging");
	visit(FinalSharpening, "Sharpening", [](int v) { return choice(v, { "Off", "Contrast adaptive", "Edge aware", "Automatic" }); }, "rend.FinalSharpening");
	visit(FinalSharpness, "Output sharpness", percent, "rend.FinalSharpness");
	visit(FinalEdgeAA, "Output Edge AA", percent, "rend.FinalEdgeAA");
	visit(SelectiveSupersampling, "Selective texture supersampling", toggle, "rend.SelectiveSupersampling");
	visit(MixedResolution, "Mixed Resolution", toggle, "rend.MixedResolution");
	visit(SampleTextureFilter, "Sample texture filter", sampleFilterName);
	visit(MaxFilteredTextureSize, "Max filtered texture size", [](int value) {
		return std::to_string(value) + (value == 1024 ? "+ px" : " px");
	});
	visit(TextureFiltering, "Sampler override", [](int value) {
		return choice(value, { "Default", "Nearest-Neighbor", "Linear" });
	});
	visit(AnisotropicFiltering, "Anisotropic filtering", scale);
	visit(TextureUpscale, "Texture upscaling", scale);
	visit(UseMipmaps, "Mipmaps", toggle);
	visit(CustomTextures, "Custom textures", toggle);
	visit(PreloadCustomTextures, "Preload custom textures", [](int value) {
		return choice(value, { "Off", "System memory", "Video memory" });
	});
	visit(PostProcessShaders, "Shader stack", shaderStack);
	visit(PostProcessShader, "Single shader", shaderName);
	visit(PostProcessShaderTechnique, "Shader technique", shaderControls);
	visit(PostProcessShaderParameters, "Shader parameters", shaderControls);

	visit(Widescreen, "Widescreen", toggle);
	visit(SuperWidescreen, "Super widescreen", toggle);
	visit(WidescreenGameHacks, "Widescreen game cheats (next launch)", toggle);
	visit(FrameRateGameCheats, "Frame rate game cheats (next launch)", toggle);
	visit(StretchToFill, "Stretch to fill", toggle);
	visit(ScreenStretching, "Screen stretching", percent);
	visit(Rotate90, "Rotate 90 degrees", toggle);
#ifdef HOLLYCAST_HAVE_STEREO_SBS
	visit(StereoSbs, "Side-by-side 3D", toggle);
	visit(StereoFullSbs, "Full side-by-side", toggle);
	visit(StereoNativeFullSbs, "Native full side-by-side", toggle);
	visit(StereoSeparation, "Stereo separation", decimal);
	visit(StereoConvergence, "Stereo convergence", decimal);
	visit(StereoNearCutoffEnabled, "Stereo near cutoff", toggle);
	visit(StereoNearCutoff, "Stereo near cutoff distance", decimal);
	visit(StereoSwapEyes, "Swap eyes", toggle);
#endif
	visit(PerStripSorting, "Per-strip sorting", toggle);
	visit(PixelBufferSize, "Pixel buffer", [](int64_t value) {
		constexpr int64_t mib = 1024 * 1024;
		return value % mib == 0 ? std::to_string(value / mib) + " MiB" : std::to_string(value) + " B";
	});
	visit(PerPixelLayers, "Per-pixel layers", number);
#ifdef USE_HIKARU
	visit(HikaruSorting, "Hikaru sorting", [](HikaruSortingMode value) {
		return choice(static_cast<int>(value), { "Per triangle", "Per strip", "Per pixel" });
	});
	visit(HikaruMaxLayers, "Hikaru layers", number);
#endif
	visit(ModifierVolumes, "Modifier volumes", toggle);
	visit(Fog, "Fog", toggle);
	visit(EmulateFramebuffer, "Emulate framebuffer", toggle);
	visit(DelayFrameSwapping, "Delay frame swapping", toggle);
	visit(FixUpscaleBleedingEdge, "Fix upscale bleeding edge", toggle);
	visit(ScaleVertexPos, "Scale vertex position", toggle, "rend.ScaleVertexPosition");
	visit(ExtraDepthScale, "Depth scale", decimal);
	visit(RenderToTextureBuffer, "Copy rendered textures", toggle);
	visit(TranslucentPolygonDepthMask, "Translucent polygon depth mask", toggle);
	visit(ThreadedRendering, "Multi-threading", toggle);
	visit(MaxThreads, "Max threads", number);
	visit(AutoSkipFrame, "Automatic frame skipping", [](int value) {
		return choice(value, { "Off", "Normal", "Maximum" });
	});
	visit(SkipFrame, "Frame skip", number);
	visit(SmoothFramePacing, "Smooth frame pacing", toggle);
#ifdef __ANDROID__
	visit(FramePacing, "Android frame pacing", toggle);
#endif
#ifndef TARGET_IPHONE
	visit(VSync, "VSync", toggle);
#ifndef __ANDROID__
	visit(DupeFrames, "Duplicate frames", toggle);
#if !defined(TARGET_UWP) && !defined(__SWITCH__)
	visit(VariableRefreshRate, "Variable refresh rate", toggle);
#endif
#endif
#endif
}
}

void Profile::capture()
{
	values.clear();
	visitOptions([&](auto& option, auto...) { values.emplace_back(option.get()); });

	using namespace config;
	description = rendererName(RendererType.get()) + " | ";
	if (const int input = getAutomaticUpscaleHeight())
		description += std::to_string(input) + "p -> ";
	description += std::to_string(RenderResolution.get()) + "p";
	if (fsrSelected())
		description += " | AMD FSR 1 " + std::to_string(FSRSharpness.get()) + "%";
	else if (fastSelected())
		description += " | Fast Edge " + std::to_string(FastSharpness.get()) + "%";
#ifdef USE_METAL
	if (isMetal(RendererType.get()) && MetalFXUpscaling.get())
		description += MetalFXTemporal.get() ? " | MetalFX Temporal" : " | MetalFX";
#endif
	if (SampleTextureFilter.get() != 0)
		description += " | " + sampleFilterName(SampleTextureFilter.get());
	if (AnisotropicFiltering.get() > 1)
		description += " | " + std::to_string(AnisotropicFiltering.get()) + "x AF";
	const auto& paths = PostProcessShaders.get();
	if (paths.size() > 1)
		description += " | " + std::to_string(paths.size()) + " " + T("shaders");
	else if (!paths.empty() || !PostProcessShader.get().empty())
		description += " | " + shaderName(paths.empty() ? PostProcessShader.get() : paths.front());
}

void Profile::deferSave(bool defer)
{
	visitOptions([defer](auto& option, auto...) { option.deferSave(defer); });
}

void Profile::apply() const
{
	if (values.empty())
		return;
	auto it = values.begin();
	visitOptions([&](auto& option, const char *, auto, const char *sessionKey = nullptr) {
		const auto& value = std::get<std::decay_t<decltype(option.get())>>(*it++);
		// Leave the transient flags intact when tuning a command-line trial.
		if (option.isReadOnly() && !(sessionKey && config::isTransient("config", sessionKey)))
			return;
		if (value != option.get())
			option.set(value);
	});
}

namespace
{
using Json = nlohmann::json;

bool supportedRenderer(RenderType type)
{
	switch (type)
	{
#ifdef USE_VULKAN
	case RenderType::Vulkan:
	case RenderType::Vulkan_OIT:
		return true;
#endif
#ifdef USE_OPENGL
	case RenderType::OpenGL:
	case RenderType::OpenGL_OIT:
		return true;
#endif
#ifdef USE_DX11
	case RenderType::DirectX11:
	case RenderType::DirectX11_OIT:
		return true;
#endif
#ifdef USE_DX9
	case RenderType::DirectX9:
		return !settings.platform.isHikaru();
#endif
#ifdef USE_METAL
	case RenderType::Metal:
	case RenderType::Metal_OIT:
		return metalIsAvailable();
#endif
	default:
		return false;
	}
}

template<typename V>
bool readValue(const Json& data, V& value, const config::BaseOption *key)
{
	if constexpr (std::is_same_v<V, bool>)
	{
		if (!data.is_boolean())
			return false;
	}
	else if constexpr (std::is_integral_v<V> || std::is_enum_v<V>)
	{
		using Integer = std::conditional_t<std::is_enum_v<V>, int, V>;
		if (!data.is_number_integer() || data < std::numeric_limits<Integer>::lowest()
				|| data > std::numeric_limits<Integer>::max())
			return false;
	}
	else if constexpr (std::is_floating_point_v<V>)
	{
		if (!data.is_number())
			return false;
	}
	else if constexpr (std::is_same_v<V, std::string>)
	{
		if (!data.is_string())
			return false;
	}
	else if (!data.is_array() || !std::all_of(data.begin(), data.end(), [](const Json& s) { return s.is_string(); }))
		return false;
	value = data.get<V>();
	if constexpr (std::is_same_v<V, RenderType>)
		return supportedRenderer(value);
#ifdef USE_HIKARU
	if constexpr (std::is_same_v<V, config::HikaruSortingMode>)
		return value >= V::PerTriangle && value <= V::PerPixel;
#endif
	if constexpr (std::is_floating_point_v<V>)
		return std::isfinite(value);
	if constexpr (std::is_same_v<V, int>)
	{
		using namespace config;
		if (key == &RenderResolution || key == &ScreenStretching)
			return value > 0 && value <= 16384;
		if (key == &TextureUpscale)
			return value >= 1 && value <= 6;
		if (key == &MaxThreads)
			return value >= 0 && value <= 1024;
		if (key == &FastSharpness)
			return value >= 0 && value <= maxFastSharpness;
		if (key == &FinalSharpness || key == &FinalEdgeAA || key == &FSRSharpness)
			return value >= 0 && value <= 100;
		if (key == &FinalScaling)
			return value >= 0 && value <= fastFinalScaling;
		if (key == &UpscalingQuality)
			return value >= 0 && value <= static_cast<int>(UpscalePreset::Quality);
		if (key == &FinalSharpening)
			return value >= 0 && value <= 3;
	}
	if constexpr (std::is_same_v<V, int64_t>)
		return value > 0 && value <= (int64_t{ 16 } << 30);
	return true;
}

std::string slotKey(int slot, const std::string& game)
{
	std::string key = "slot" + std::to_string(slot + 1);
	// IDs can include characters with special meaning in an INI key.
	constexpr char hex[] = "0123456789abcdef";
	if (!game.empty())
		key += ".game.";
	for (unsigned char c : game)
	{
		key += hex[c >> 4];
		key += hex[c & 15];
	}
	return key;
}
}

std::string Profile::serializeCurrent(const std::string& name)
{
	Json data = { { "version", 1 }, { "name", name } };
	auto& fields = data["graphics"];
	// Use fixed, untranslated keys so build-specific fields cannot shift the others.
	visitOptions([&](auto& option, const char *label, auto, const char *key = nullptr) {
		fields[key ? key : label] = option.get();
	});
	return data.dump(-1, ' ', false, Json::error_handler_t::replace);
}

bool Profile::loadSaved(const std::string& data)
{
	const Json saved = Json::parse(data, nullptr, false);
	if (!saved.is_object() || !saved.contains("version") || saved["version"] != 1
			|| !saved.contains("graphics") || !saved["graphics"].is_object())
		return false;
	const Json& fields = saved["graphics"];
	Profile loaded;
	bool valid = true;
	visitOptions([&](auto& option, const char *label, auto, const char *key = nullptr) {
		auto value = option.get();
		auto found = fields.find(key ? key : label);
		// Earlier graphics profiles stored this option under its former display label.
		if (found == fields.end() && static_cast<const config::BaseOption *>(&option) == &config::ScaleVertexPos)
			found = fields.find("Native depth interpolation");
		if (found != fields.end())
			valid &= readValue(*found, value, &option);
		else if (static_cast<const config::BaseOption *>(&option) == &config::RendererType
				|| static_cast<const config::BaseOption *>(&option) == &config::RenderResolution)
			valid = false;
		else if constexpr (std::is_same_v<decltype(value), int>)
		{
			// Profiles saved before automatic upscaling always used their stored height.
			if (static_cast<const config::BaseOption *>(&option) == &config::UpscalingQuality)
				value = static_cast<int>(config::UpscalePreset::Manual);
		}
		loaded.values.emplace_back(std::move(value));
	});
	// Validate the complete selection before changing any live setting.
	if (!valid)
		return false;
	const auto paths = postprocess::configuredShaderPaths();
	const auto technique = config::PostProcessShaderTechnique.get();
	const auto parameters = config::PostProcessShaderParameters.get();
	loaded.apply();
	if (paths != postprocess::configuredShaderPaths() || technique != config::PostProcessShaderTechnique.get()
			|| parameters != config::PostProcessShaderParameters.get())
		postprocess::requestShaderChainReload();
	return true;
}

bool profileControls()
{
	static bool confirm = false;
	const bool open = ImGui::TreeNode(T("Saved graphics profiles"));
	graphics_help::tooltip(T("Save the current graphics settings or load a slot into the side being edited. Profiles leave audio, controllers and CPU settings alone."));
	if (!open)
	{
		confirm = false;
		return false;
	}
	static int scope = 0;
	static int slot = 0;
	static std::string activeKey;
	static std::string saved;
	static char name[64] {};
	static bool error = false;
	const std::string& game = settings.content.gameId;
	if (game.empty())
		scope = 0;
	ImGui::BeginDisabled(game.empty());
	const char *scopes[] = { T("All games"), T("This game") };
	const char *scopeHelp[] = { T("Show profiles available to any game."), T("Show profiles saved for this game ID. Loading is manual.") };
	graphics_help::combo(T("Scope"), scope, scopes, T("Choose where to store the profile. Start a game to use its own slots."), scopeHelp);
	ImGui::EndDisabled();
	const char *slots[] = { T("Slot 1"), T("Slot 2"), T("Slot 3") };
	const char *slotHelp[] = { T("Use the first graphics slot."), T("Use the second graphics slot."), T("Use the third graphics slot.") };
	graphics_help::combo(T("Profile"), slot, slots, T("Each scope has three independent graphics slots. Selecting a slot does not load it."), slotHelp);
	const std::string key = slotKey(slot, scope == 0 ? std::string() : game);
	constexpr const char *section = "graphics_profiles";
	if (key != activeKey)
	{
		activeKey = key;
		saved = config::loadStr(section, key);
		const Json data = Json::parse(saved, nullptr, false);
		std::string label;
		if (data.is_object() && data.contains("name") && data["name"].is_string())
			label = data["name"].get<std::string>();
		std::snprintf(name, sizeof(name), "%s", label.c_str());
		error = confirm = false;
	}
	if (ImGui::InputTextWithHint(T("Name"), saved.empty() ? T("Empty slot") : T("Unnamed profile"), name, sizeof(name)))
		confirm = false;
	graphics_help::tooltip(T("Give this slot an optional name. Save to keep the new name and current graphics settings."));
	bool changed = false;
	ImGui::BeginDisabled(saved.empty());
	if (ImGui::Button(T("Load profile")))
	{
		changed = Profile::loadSaved(saved);
		error = !changed;
		confirm = false;
	}
	graphics_help::tooltip(T("Apply the saved graphics settings now. Locked game settings stay in effect. In Compare, choose Use A, Use B or Use C to keep the result."));
	ImGui::EndDisabled();
	const char *save = saved.empty() ? T("Save profile") : confirm ? T("Confirm overwrite") : T("Overwrite profile");
	if (ImGui::GetItemRectSize().x + ImGui::GetStyle().ItemSpacing.x + ImGui::CalcTextSize(save).x
			+ 2 * ImGui::GetStyle().FramePadding.x <= ImGui::GetContentRegionAvail().x)
		ImGui::SameLine();
	if (ImGui::Button(save))
	{
		if (saved.empty() || confirm)
		{
			saved = Profile::serializeCurrent(name);
			config::saveStr(section, key, saved);
			error = confirm = false;
		}
		else
			confirm = true;
	}
	graphics_help::tooltip(T("Store the current graphics and shader choices in this slot. Saved profiles survive cancelling a comparison."));
	if (confirm)
	{
		if (ImGui::Button(T("Cancel overwrite")))
			confirm = false;
		graphics_help::tooltip(T("Keep the existing profile and cancel the overwrite."));
	}
	if (error)
		ImGui::TextWrapped("%s", T("This profile is damaged or uses an unsupported renderer. Your settings were left unchanged."));
	ImGui::TreePop();
	return changed;
}

bool Profile::onlyOutputChanges() const
{
	if (values.empty())
		return false;
	using namespace config;
	bool changed = false;
	bool reusable = true;
	auto it = values.begin();
	visitOptions([&](auto& option, auto...) {
		const auto& value = std::get<std::decay_t<decltype(option.get())>>(*it++);
		if (value == option.get())
			return;
		changed = true;
		const BaseOption *key = &option;
		// HUD coverage is computed in the scene pass before the final resize.
		if constexpr (std::is_same_v<std::decay_t<decltype(value)>, int>)
		{
			if (key == &FinalScaling && FastHud && (value == fastFinalScaling || FinalScaling == fastFinalScaling))
				reusable = false;
			// Crossing into or out of an automatic preset changes the scene size.
			if (key == &FinalScaling && UpscalingQuality != 0
					&& (value >= fsrFinalScaling) != (FinalScaling >= fsrFinalScaling))
				reusable = false;
		}
		if (key != &FinalScaling && key != &FSRSharpness && key != &FastSharpness
				&& key != &FinalAntiRinging && key != &LinearInterpolation
				&& key != &FinalSharpening && key != &FinalSharpness && key != &FinalEdgeAA)
			reusable = false;
	});
	return changed && reusable;
}

bool Profile::matchesCurrent() const
{
	if (values.empty())
		return false;
	auto it = values.begin();
	bool matches = true;
	visitOptions([&](auto& option, auto...) {
		const auto& value = std::get<std::decay_t<decltype(option.get())>>(*it++);
		if (value != option.get())
			matches = false;
	});
	return matches;
}

std::vector<std::string> Profile::differences(const Profile& other) const
{
	std::vector<std::string> result;
	if (values.empty() || other.values.empty())
		return result;
	auto left = values.begin();
	auto right = other.values.begin();
	std::string stackChange;
	visitOptions([&](auto& option, const char *label, auto format, auto...) {
		using Type = std::decay_t<decltype(option.get())>;
		const auto& a = std::get<Type>(*left++);
		const auto& b = std::get<Type>(*right++);
		if (a == b)
			return;
		const auto describe = [&](const Type& value, const Type& peer) -> std::string {
			if constexpr (std::is_invocable_v<decltype(format), const Type&, const Type&>)
				return format(value, peer);
			else
				return format(value);
		};
		const auto before = describe(a, b);
		const auto after = describe(b, a);
		const std::string change = before != after ? before + " -> " + after : before + " (" + T("changed") + ")";
		// Single-layer stacks mirror the path into the legacy single-shader key.
		if constexpr (std::is_same_v<Type, std::vector<std::string>>)
			stackChange = change;
		if constexpr (std::is_same_v<Type, std::string>)
			if (&option == &config::PostProcessShader && change == stackChange)
				return;
		result.emplace_back(std::string(T(label)) + "  " + change);
	});
	return result;
}
}
