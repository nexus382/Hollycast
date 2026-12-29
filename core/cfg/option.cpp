/*
	Copyright 2024 flyinghead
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
#include "option.h"
#include "network/net_handshake.h"
#include "debug/gdb_server.h"
#include "hw/pvr/Renderer_if.h"

namespace config {

// Dynarec

Option<bool> DynarecEnabled("Dynarec.Enabled", true);
Option<int> Sh4Clock("Sh4Clock", 200);
Option<int> FastForwardSpeedLimit("FastForwardSpeedLimit", 300);
Option<bool> FastForwardAudio("FastForwardAudio", false);

// General

Option<int> Cable("Dreamcast.Cable", 3);			// TV Composite
Option<int> Region("Dreamcast.Region", 1);			// USA
Option<int> Broadcast("Dreamcast.Broadcast", 0);	// NTSC
Option<int> Language("Dreamcast.Language", 1);		// English
OptionString UILanguage("UILanguage", "");
Option<bool> AutoLoadState("Dreamcast.AutoLoadState");
Option<bool> AutoSaveState("Dreamcast.AutoSaveState");
Option<bool> SaveProtection("Dreamcast.SaveProtection", true);
Option<int, false> SavestateSlot("Dreamcast.SavestateSlot");
Option<bool> RewindEnable("Dreamcast.RewindEnable", false);
Option<int> RewindInterval("Dreamcast.RewindInterval", 250);
Option<int> RewindCompression("Dreamcast.RewindCompression", 0);
Option<int> RewindDuration("Dreamcast.RewindDuration", 30);
Option<bool> ForceFreePlay("ForceFreePlay", true);
Option<bool, false> FetchBoxart("FetchBoxart", true);
Option<int, false> ArtworkProvider("ArtworkProvider", 1); // ScreenScraper first, then library-wide LaunchBox and TGDB passes.
Option<std::string, false> ScreenScraperUser("ScreenScraperUser");
Option<int, false> ScreenScraperMedia("ScreenScraperMedia", 4095); // Manual selections; automatic media follows the baseline and selected theme.
Option<bool, false> BoxartDisplayMode("BoxartDisplayMode", true);
Option<int, false> BoxartSourceMode("BoxartSourceMode", 0);
Option<bool, false> LibraryShowSystemSelectors("LibraryShowSystemSelectors", false, "ui");
Option<bool, false> LibraryScanOnStartup("LibraryScanOnStartup", true, "ui");
Option<int, false> LibraryDisplayStyle("Dreamcast.LibraryDisplayStyle", 0);
Option<int, false> LibraryGameInfoHoverDelay("Dreamcast.LibraryGameInfoHoverDelay", 4);
Option<int, false> LibraryImageSource("Dreamcast.LibraryImageSource", 0);
Option<int, false> LibraryCoverMedia("Dreamcast.LibraryCoverMedia", static_cast<int>(LibraryCoverMediaMode::Cover));
Option<int, false> LibraryIconScale("Dreamcast.LibraryIconScale", 100);
Option<std::vector<std::string>, false> LibraryFavourites("LibraryFavourites", {}, "ui");
Option<int, false> VmuIconMode("Dreamcast.VmuIconMode", 0);
Option<bool, false> VmuEditorAutoBackup("VmuEditorAutoBackup", true, "ui");
Option<int, false> UIScaling("UIScaling", 100);
Option<int, false> UITheme("UITheme", 0);
Option<std::string, false> UICustomTheme("UICustomTheme", "");
Option<std::string, false> CustomTheme("CustomTheme", "demo-disc");
Option<std::string, false> ThemeLayout("ThemeLayout");
Option<int, false> ThemeIconMedia("ThemeIconMedia", -1);
Option<int, false> MenuBarVisibility("MenuBarVisibility", static_cast<int>(MenuBarMode::Auto));

// Sound

Option<bool> DSPEnabled("aica.DSPEnabled", false);
#if HOST_CPU == CPU_ARM
Option<int> AudioBufferSize("aica.BufferSize", 5644);	// 128 ms
#else
Option<int> AudioBufferSize("aica.BufferSize", 2822);	// 64 ms
#endif
Option<bool> AutoLatency("aica.AutoLatency",
#ifdef __ANDROID__
		true
#else
		false
#endif
		);

OptionString AudioBackend("backend", "auto", "audio");
#ifdef USE_HIKARU
Option<HikaruSortingMode> HikaruSorting("HikaruSorting", HikaruSortingMode::PerTriangle);
Option<int> HikaruMaxLayers("HikaruMaxLayers", 32);
Option<bool> HikaruAudioPacing("HikaruAudioPacing", true);
Option<bool> HikaruBraveMouseAim("HikaruBraveMouseAim", false, "input");
Option<bool> HikaruBraveGamepad("HikaruBraveGamepad", true, "input");
Option<bool> HikaruAirTrixDpadBoard("HikaruAirTrixDpadBoard", false, "input");
Option<bool> HikaruPlanetDpadStick("HikaruPlanetDpadStick", true, "input");
Option<int, false> HikaruAirTrixRegion("HikaruAirTrixRegion", -1, "input");
Option<int, false> HikaruBraveRegion("HikaruBraveRegion", -1, "input");
Option<int, false> HikaruPlanetRegion("HikaruPlanetRegion", -1, "input");
Option<int, false> HikaruVirtualOn4Region("HikaruVirtualOn4Region", -1, "input");
Option<int, false> HikaruNascarRegion("HikaruNascarRegion", -1, "input");
Option<int, false> HikaruStarWarsRacerRegion("HikaruStarWarsRacerRegion", -1, "input");
Option<bool> HikaruStarWarsRacerGamepad("HikaruStarWarsRacerGamepad", true, "input");
Option<bool> HikaruNascarGamepad("HikaruNascarGamepad", true, "input");
Option<bool> HikaruVirtualOn4TwinStick("HikaruVirtualOn4TwinStick", true, "input");
#endif
AudioVolumeOption AudioVolume;
Option<bool> VmuSound("VmuSound", false, "audio");
Option<int, false> PhoneVmuPort("PhoneVmuPort", 28743, "network");
Option<std::string, false> PhoneVmuToken("PhoneVmuToken", "", "network");

// Rendering

RendererOption RendererType;
Option<bool> UseMipmaps("rend.UseMipmaps", true);
Option<bool> Widescreen("rend.WideScreen");
Option<bool> SuperWidescreen("rend.SuperWideScreen");
Option<bool> ShowFPS("rend.ShowFPS");
Option<bool, false> ShowBootGameFeatures("osd.ShowBootGameFeatures", true);
Option<bool> RenderToTextureBuffer("rend.RenderToTextureBuffer");
Option<bool> TranslucentPolygonDepthMask("rend.TranslucentPolygonDepthMask");
Option<bool> ModifierVolumes("rend.ModifierVolumes", true);
Option<int> TextureUpscale("rend.TextureUpscale2", 1);
Option<int> MaxFilteredTextureSize("rend.MaxFilteredTextureSize", 256);
Option<float> ExtraDepthScale("rend.ExtraDepthScale", 1.f);
Option<bool> CustomTextures("rend.CustomTextures");
Option<int> PreloadCustomTextures("rend.PreloadCustomTextures", 0);
Option<bool> DumpTextures("rend.DumpTextures");
Option<bool> DumpUniqueTextures("rend.DumpUniqueTextures");
Option<bool> DumpReplacedTextures("rend.DumpReplacedTextures");
Option<bool> SplitTextureSheets("rend.SplitTextureSheets");
Option<int> ScreenStretching("rend.ScreenStretching", 100);
Option<bool> StretchToFill("rend.StretchToFill");
Option<bool> Fog("rend.Fog", true);
Option<bool> FloatVMUs("rend.FloatVMUs");
#if defined(__ANDROID__) && !defined(LIBRETRO)
Option<bool> VmuSecondaryScreen("rend.VmuSecondaryScreen", true);
Option<int> VmuSecondaryScreenScaling("rend.VmuSecondaryScreenScaling", 0);
#endif
#ifdef HAVE_MOVABLE_VMUS
Option<bool, false> MovableVMUs("rend.MovableVMUs", false);
// Retain custom placement when the movement toggle is switched off.
Option<bool, false> VmuLayoutEnabled("rend.VmuLayoutEnabled", false);
Option<int, false> VmuWindowSize("rend.VmuWindowSize", vmu_window::DefaultSizePercent);
Option<int, false> VmuWindowTransparency("rend.VmuWindowTransparency", vmu_window::DefaultTransparencyPercent);
#endif
Option<bool> Rotate90("rend.Rotate90");
Option<bool> PerStripSorting("rend.PerStripSorting");
#ifdef __APPLE__
Option<bool> DelayFrameSwapping("rend.DelayFrameSwapping", false);
#else
Option<bool> DelayFrameSwapping("rend.DelayFrameSwapping", true);
#endif
Option<bool> WidescreenGameHacks("rend.WidescreenGameHacks");
Option<bool> FrameRateGameCheats("rend.FrameRateGameCheats");
std::array<Option<int>, 4> CrosshairColor {
	Option<int>("rend.CrossHairColor1"),
	Option<int>("rend.CrossHairColor2"),
	Option<int>("rend.CrossHairColor3"),
	Option<int>("rend.CrossHairColor4"),
};
Option<int> CrosshairSize("rend.CrosshairSize", 40);
Option<int> SkipFrame("ta.skip");
Option<int> MaxThreads("pvr.MaxThreads", 3);
Option<int> AutoSkipFrame("pvr.AutoSkipFrame", 0);
Option<int> RenderResolution("rend.Resolution", 480);
Option<bool> IntegerScale("rend.IntegerScale", false);
Option<bool> LinearInterpolation("rend.LinearInterpolation", true);
Option<bool> MetalFXUpscaling("rend.MetalFXUpscaling", false);
Option<bool> MetalFXTemporal("rend.MetalFXTemporal", false);
OptionString PostProcessShader("rend.PostProcessShader");
Option<std::vector<std::string>> PostProcessShaders("rend.PostProcessShaders");
Option<std::string, false> PostProcessShaderDirectory("rend.PostProcessShaderDirectory");
OptionString PostProcessShaderParameters("rend.PostProcessShaderParameters");
OptionString PostProcessShaderTechnique("rend.PostProcessShaderTechnique");
Option<bool> VSync("rend.vsync", true);
#ifndef LIBRETRO
Option<bool> SmoothFramePacing("rend.SmoothFramePacing", true);
#endif
#if !defined(LIBRETRO) && !defined(TARGET_IPHONE) && !defined(__ANDROID__) && !defined(TARGET_UWP) && !defined(__SWITCH__)
Option<bool, false> VariableRefreshRate("rend.VariableRefreshRate", false);
#endif
Option<int64_t> PixelBufferSize("rend.PixelBufferSize", 512_MB);
Option<int> AnisotropicFiltering("rend.AnisotropicFiltering", 1);
Option<int> TextureFiltering("rend.TextureFiltering", 0); // Default
Option<int> SampleTextureFilter("rend.SampleTextureFilter", 0);
Option<bool> ThreadedRendering("rend.ThreadedRendering", true);
Option<bool> DupeFrames("rend.DupeFrames", false);
Option<int> PerPixelLayers("rend.PerPixelLayers", 32);

void ScalePosOption::load()
{
	// Prefer the new key, including an explicit false, over the old GPU workaround.
	if (settings.hasPerGameConfig())
	{
		const std::string key = section + "." + name;
		set(doLoad(settings.gameId, hasEntry(settings.gameId, key) ? key : section + "." + legacyName));
	}
	else
	{
		const std::string key = hasEntry(section, name) ? name : legacyName;
		set(doLoad(section, key));
		if (isTransient(section, key))
			override(value);
	}
}

void ScalePosOption::save() const
{
	if (!settings.hasPerGameConfig() || overridden || saveDeferred)
		return Option<bool>::save();

	// Dropping a per-game override must not uncover its legacy value on the next load.
	deleteEntry(settings.gameId, section + "." + legacyName);
	const std::string key = section + "." + name;
	if (value == loadBool(section, hasEntry(section, name) ? name : legacyName, defaultValue))
		deleteEntry(settings.gameId, key);
	else
		doSave(settings.gameId, key);
}

#ifdef TARGET_UWP
ScalePosOption ScaleVertexPos(true);
#else
ScalePosOption ScaleVertexPos(false);
#endif

Option<bool> EmulateFramebuffer("rend.EmulateFramebuffer", false);
// Keep the configuration keys used by the first Vulkan prototype.
Option<bool> StereoSbs("rend.VulkanStereoSbs", false);
Option<bool> StereoFullSbs("rend.VulkanStereoFullSbs", false);
// Keep reading the old native-only selection as Full SBS.
Option<bool> StereoNativeFullSbs("rend.StereoNativeFullSbs", false);
Option<float> StereoSeparation("rend.StereoSeparation", DefaultStereoSeparation);
Option<float> StereoConvergence("rend.StereoConvergence", DefaultStereoConvergence);
Option<bool> StereoNearCutoffEnabled("rend.StereoNearCutoffEnabled", false);
Option<float> StereoNearCutoff("rend.StereoNearCutoff", DefaultStereoNearCutoff);
Option<bool> StereoSwapEyes("rend.StereoSwapEyes", false);
Option<bool> FixUpscaleBleedingEdge("rend.FixUpscaleBleedingEdge", true);
Option<bool> CustomGpuDriver("rend.CustomGpuDriver", false);
Option<bool> FramePacing("rend.FramePacing", true);

CustomTexturePreloadMode customTexturePreloadMode()
{
	const auto mode = static_cast<CustomTexturePreloadMode>(PreloadCustomTextures.get());
	switch (mode)
	{
	case CustomTexturePreloadMode::Off:
	case CustomTexturePreloadMode::SystemMemory:
		return mode;
	case CustomTexturePreloadMode::VideoMemory:
		if (rend_supports_gpu_texture_preload()) {
			return mode;
		} else {
			// Not supported
			return CustomTexturePreloadMode::Off;
		}
	default:
		return CustomTexturePreloadMode::Off;
	}
}
#ifdef VIDEO_ROUTING
Option<bool, false> VideoRouting("rend.VideoRouting", false);
Option<bool, false> VideoRoutingScale("rend.VideoRoutingScale", false);
Option<int, false> VideoRoutingVRes("rend.VideoRoutingVRes", 720);
#endif

// Misc

Option<bool> SerialConsole("Debug.SerialConsoleEnabled");
Option<bool> SerialPTY("Debug.SerialPTY");
Option<bool> GDB("Debug.GDBEnabled");
Option<bool> GDBRemote("Debug.GDBRemote");
Option<int> GDBPort("Debug.GDBPort", debugger::DEFAULT_PORT);
Option<bool> GDBWaitForConnection("Debug.GDBWaitForConnection");
Option<bool> UseReios("UseReios");
Option<bool> FastGDRomLoad("FastGDRomLoad", false);
Option<bool> RamMod32MB("Dreamcast.RamMod32MB", false);

Option<bool> OpenGlChecks("OpenGlChecks", false, "validate");

Option<std::vector<std::string>, false> ContentPath("Dreamcast.ContentPath");
Option<std::vector<std::string>, false> BiosPath("Dreamcast.BiosPath");
Option<std::string, false> VMUPath("Dreamcast.VMUPath");
Option<std::string, false> GameListPath("Dreamcast.GameListPath");
#ifdef DREAMPOTATO_INTEGRATED_MODE
Option<std::string, false> DreamPotatoFolderPath("Dreamcast.DreamPotatoPath");
#endif
Option<std::vector<std::string>, false> SavestatePath("Dreamcast.SavestatePath");
Option<std::string, false> SavePath("Dreamcast.SavePath");
Option<std::vector<std::string>, false> TexturePath("Dreamcast.TexturePath");
Option<std::string, false> TextureDumpPath("Dreamcast.TextureDumpPath");
Option<std::string, false> BoxartPath("Dreamcast.BoxartPath");
Option<std::vector<std::string>, false> MappingsPath("Dreamcast.MappingsPath");
Option<std::vector<std::string>, false> CheatPath("Dreamcast.CheatPath");
Option<bool, false> HideLegacyNaomiRoms("Dreamcast.HideLegacyNaomiRoms", true);
Option<bool, false> DiscordPresence("DiscordPresence", true);
#if defined(__ANDROID__) && !defined(LIBRETRO)
Option<bool, false> UseSafFilePicker("UseSafFilePicker", true);
#endif
OptionString LogServer("LogServer", "", "log");

// Profiler
Option<bool> ProfilerEnabled("Profiler.Enabled");
Option<bool> ProfilerDrawToGUI("Profiler.DrawGUI");
Option<bool> ProfilerOutputTTY("Profiler.OutputTTY");
Option<float> ProfilerFrameWarningTime("Profiler.FrameWarningTime", 1.0f / 55.0f);

// Network

Option<bool> NetworkEnable("Enable", false, "network");
Option<bool> ActAsServer("ActAsServer", false, "network");
Option<bool> NaomiSatellite("NaomiSatellite", false, "network");
OptionString DNS("DNS", "dns.flyca.st", "network");
OptionString NetworkServer("server", "", "network");
Option<int> LocalPort("LocalPort", defaultNaomiServerPort(), "network");
Option<bool> EmulateBBA("EmulateBBA", false, "network");
Option<bool> EnableUPnP("EnableUPnP", true, "network");
Option<bool> GGPOEnable("GGPO", false, "network");
Option<int> GGPODelay("GGPODelay", 0, "network");
Option<bool> GGPOAutoDelay("GGPOAutoDelay", false, "network");
Option<bool> NetworkStats("Stats", true, "network");
Option<int> GGPOAnalogAxes("GGPOAnalogAxes", 0, "network");
Option<bool> GGPOChat("GGPOChat", true, "network");
Option<bool> GGPOChatTimeoutToggle("GGPOChatTimeoutToggle", true, "network");
Option<int> GGPOChatTimeout("GGPOChatTimeout", 10, "network");
Option<bool> NetworkOutput("NetworkOutput", false, "network");
Option<int> MultiboardSlaves("MultiboardSlaves", 1, "network");
Option<bool> BattleCableEnable("BattleCable", false, "network");
Option<bool> UseDCNet("DCNet", true, "network");
OptionString ISPUsername("ISPUsername", "flycast1", "network");

#ifdef USE_OMX
Option<int> OmxAudioLatency("audio_latency", 100, "omx");
Option<bool> OmxAudioHdmi("audio_hdmi", true, "omx");
#endif

// Maple

Option<int> MouseSensitivity("MouseSensitivity", 100, "input");
Option<bool> VirtualGamepadEnabled("VirtualGamepadEnabled", true, "input");
Option<bool> VirtualGamepadHapticFeedback("VirtualGamepadHapticFeedback", true, "input");
Option<bool> VirtualGamepadVisualFeedback("VirtualGamepadVisualFeedback", true, "input");
// Preserve the original stick response for existing configurations.
Option<bool> VirtualGamepadCircularStick("VirtualGamepadCircularStick", false, "input");
Option<bool> VirtualGamepadFastForwardHold("VirtualGamepadFastForwardHold", false, "input");
Option<int> VirtualGamepadVibration("VirtualGamepadVibration", 20, "input");
Option<int> VirtualGamepadTransparency("VirtualGamepadTransparency", 37, "input");
Option<int> VirtualGamepadIdleTimeout("VirtualGamepadIdleTimeout", 10, "input");
Option<int> VirtualGamepadFingerSize("VirtualGamepadFingerSize", 0, "input");
Option<int> RemotePlayPort("RemotePlayPort", 8765, "remoteplay");
Option<int> RemotePlayFps("RemotePlayFps", 30, "remoteplay");
Option<int> RemotePlayWidth("RemotePlayWidth", 640, "remoteplay");
Option<int> RemotePlayJpegQuality("RemotePlayJpegQuality", 70, "remoteplay");
OptionString RemotePlayCloudflaredPath("RemotePlayCloudflaredPath", "", "remoteplay");
Option<int> RemotePlayBitrateKbps("RemotePlayBitrateKbps", 1500, "remoteplay");
Option<bool> RemotePlaySendAudio("RemotePlaySendAudio", true, "remoteplay");
OptionString RemotePlayTurnUrl("RemotePlayTurnUrl", "", "remoteplay");
OptionString RemotePlayTurnUsername("RemotePlayTurnUsername", "", "remoteplay");
OptionString RemotePlayTurnPassword("RemotePlayTurnPassword", "", "remoteplay");

std::array<Option<MapleDeviceType>, 4> MapleMainDevices {
	Option<MapleDeviceType>("device1", MDT_SegaController, "input"),
	Option<MapleDeviceType>("device2", MDT_None, "input"),
	Option<MapleDeviceType>("device3", MDT_None, "input"),
	Option<MapleDeviceType>("device4", MDT_None, "input"),
};
std::array<std::array<Option<MapleDeviceType>, 2>, 4> MapleExpansionDevices {{
	{{Option<MapleDeviceType>("device1.1", MDT_SegaVMU, "input"),
	Option<MapleDeviceType>("device1.2", MDT_SegaVMU, "input")}},

	{{Option<MapleDeviceType>("device2.1", MDT_None, "input"),
	Option<MapleDeviceType>("device2.2", MDT_None, "input")}},

	{{Option<MapleDeviceType>("device3.1", MDT_None, "input"),
	Option<MapleDeviceType>("device3.2", MDT_None, "input")}},

	{{Option<MapleDeviceType>("device4.1", MDT_None, "input"),
	Option<MapleDeviceType>("device4.2", MDT_None, "input")}},
}};

std::array<std::array<Option<int>, 2>, 4> NetworkExpansionDevices{{
	{{Option<int>("device1.1.net", 0, "input"),
	Option<int>("device1.2.net", 0, "input")}},

	{{Option<int>("device2.1.net", 0, "input"),
	Option<int>("device2.2.net", 0, "input")}},

	{{Option<int>("device3.1.net", 0, "input"),
	Option<int>("device3.2.net", 0, "input")}},

	{{Option<int>("device4.1.net", 0, "input"),
	Option<int>("device4.2.net", 0, "input")}},
}};
std::array<std::array<Option<std::string, false>, 2>, 4> MapleVmuSlotFileNames{{
	{{Option<std::string, false>("device1.1.vmu", "", "input"),
	Option<std::string, false>("device1.2.vmu", "", "input")}},

	{{Option<std::string, false>("device2.1.vmu", "", "input"),
	Option<std::string, false>("device2.2.vmu", "", "input")}},

	{{Option<std::string, false>("device3.1.vmu", "", "input"),
	Option<std::string, false>("device3.2.vmu", "", "input")}},

	{{Option<std::string, false>("device4.1.vmu", "", "input"),
	Option<std::string, false>("device4.2.vmu", "", "input")}},
}};
std::array<std::array<Option<bool>, 2>, 4> DreamLinkSelect{{
	{{Option<bool>("device1.1.dreamlink", true, "input"),
	Option<bool>("device1.2.dreamlink", true, "input")}},

	{{Option<bool>("device2.1.dreamlink", true, "input"),
	Option<bool>("device2.2.dreamlink", true, "input")}},

	{{Option<bool>("device3.1.dreamlink", true, "input"),
	Option<bool>("device3.2.dreamlink", true, "input")}},

	{{Option<bool>("device4.1.dreamlink", true, "input"),
	Option<bool>("device4.2.dreamlink", true, "input")}},
}};
Option<bool> PerGameVmu("PerGameVmu", true, "config");
#ifdef _WIN32
Option<bool, false> UseRawInput("RawInput", false, "input");
#endif
Option<bool> UsePhysicalVmuMemory("UsePhysicalVmuMemory", true);
#ifdef DREAMPOTATO_INTEGRATED_MODE
Option<bool> DreamPotatoIntegratedMode("DreamPotatoIntegratedMode", true);
#endif

#ifdef USE_LUA
Option<std::string, false> LuaFileName("LuaFileName", "flycast.lua");
#endif

// RetroAchievements

Option<bool> EnableAchievements("Enabled", false, "achievements");
Option<bool> ShowAchievementPopups("Show", true, "achievements");
Option<bool> ShowAchievementNotifications("ShowNotifications", true, "achievements");
Option<bool> ShowLeaderboardNotifications("ShowLeaderboardNotifications", true, "achievements");
Option<int> AchievementNotificationDuration("NotificationDuration", 5, "achievements");
Option<int> LeaderboardNotificationDuration("LeaderboardNotificationDuration", 5, "achievements");
Option<int> AchievementNotificationCorner("NotificationCorner", 0, "achievements");
Option<int> AchievementNotificationOpacity("NotificationOpacity", 100, "achievements");
Option<int> AchievementNotificationSize("NotificationSize", 100, "achievements");
Option<bool> ShowAchievementChallengeIndicators("ShowChallengeIndicators", true, "achievements");
Option<bool> ShowAchievementProgressIndicators("ShowProgressIndicators", true, "achievements");
Option<int> AchievementIndicatorCorner("IndicatorCorner", 0, "achievements");
Option<int> AchievementIndicatorSize("IndicatorSize", 100, "achievements");
Option<bool> AchievementsSoundEffects("SoundEffects", false, "achievements");
Option<bool> AchievementsLoginSound("LoginSound", false, "achievements");
Option<bool> AchievementsUnlockSound("UnlockSound", false, "achievements");
Option<bool> AchievementsLeaderboardSound("LeaderboardSound", false, "achievements");
Option<bool> AchievementsGameCompleteSound("GameCompleteSound", false, "achievements");
Option<bool> AchievementsGameSetSound("GameSetSound", false, "achievements");
Option<bool> AchievementsLeaderboardCancelSound("LeaderboardCancelSound", false, "achievements");
Option<bool> AchievementsHardcoreMode("HardcoreMode", false, "achievements");
OptionString AchievementsUserName("UserName", "", "achievements");
OptionString AchievementsToken("Token", "", "achievements");
OptionString AchievementsHostUrl("HostUrl", "", "achievements");

} // namespace config
