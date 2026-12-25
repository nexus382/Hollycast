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
#include "settings_new_internal.h"
#include "shader_preview_layout.h"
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
#include "cfg/option.h"
#include "video_preset.h"
#include "network/ice.h"
#include "network/ggpo.h"
#ifdef HOLLYCAST_HAVE_REMOTE_PLAY
#include "remoteplay/cloudflare_tunnel.h"
#include "remoteplay/remote_play.h"
#endif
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
#ifdef __ANDROID__
#if HOST_CPU == CPU_ARM64 && USE_VULKAN
#include "rend/vulkan/adreno.h"
#endif
#endif

extern ImFont *largeFont;
extern ImFont *settingsTitleFont;
extern ImFont *settingsRightValueFont;
extern ImFont *settingsIconFont;
extern ImFont *aboutAsciiFont;

namespace SettingsNew {

#ifdef USE_GGPO
static void renderGgpoAddress(const std::string& endpoint)
{
	ImGui::PushID(endpoint.c_str());
	ImGui::TextUnformatted(endpoint.c_str());
	ImGui::SameLine();
	if (ImGui::Button(T("Copy")))
	{
#ifdef __ANDROID__
		os_CopySensitiveTextToClipboard(endpoint.c_str());
#else
		ImGui::SetClipboardText(endpoint.c_str());
#endif
	}
	ImGui::PopID();
}

void renderGgpoLocalAddresses(int port)
{
	static std::vector<std::string> addresses;
	static double refreshAt = 0;
	const double now = ImGui::GetTime();
	if (now >= refreshAt)
	{
		addresses = ggpo::localIPv4Addresses();
		refreshAt = now + 3;
	}

	ImGui::TextUnformatted(T("Your local address"));
	if (port == 0)
	{
		ImGui::TextWrapped("%s", T("Use this address when both players are on the same network."));
		ImGui::TextWrapped("%s", T("If Player 1 uses an alternate port, share the local address and port shown on their waiting screen."));
	}
	if (addresses.empty())
		ImGui::TextDisabled("%s", T("No local IPv4 address found."));
	else
	{
		const std::string suffix = port > 0 ? ":" + std::to_string(port) : "";
		renderGgpoAddress(addresses.front() + suffix);
		if (addresses.size() > 1 && ImGui::TreeNode(T("Other local addresses")))
		{
			ImGui::TextWrapped("%s", T("These addresses belong to other network adapters. Use the address on the network shared with the other player."));
			for (size_t i = 1; i < addresses.size(); ++i)
				renderGgpoAddress(addresses[i] + suffix);
			ImGui::TreePop();
		}
	}
}

void renderGgpoInternetAddress(bool host)
{
	if (!ImGui::CollapsingHeader(T("Playing over the internet?"), ImGuiTreeNodeFlags_DefaultOpen))
		return;

	static std::future<std::string> lookup;
	static std::string address;
	static bool checked = false;
	ImGui::TextWrapped("%s", host
			? T("Player 1: check your public IPv4, enter Player 2's public IPv4 above, and start the game. Share the address shown on the waiting screen.")
			: T("Player 2: check and share your public IPv4 with Player 1. Enter the address from Player 1's waiting screen above, then start the same game."));
	ImGui::TextWrapped("%s", T("This check may use ipify to find your public IPv4."));
	if (lookup.valid() && lookup.wait_for(std::chrono::seconds::zero()) == std::future_status::ready)
	{
		address = lookup.get();
		checked = true;
	}
	{
		DisabledScope _(lookup.valid());
		if (ImGui::Button(T("Check public IPv4")))
		{
			address.clear();
			lookup = std::async(std::launch::async, ggpo::internetIPv4Address);
		}
	}
	if (lookup.valid())
		ImGui::TextDisabled("%s", T("Checking public IPv4..."));
	else if (checked && address.empty())
		ImGui::TextWrapped("%s", T("Public IPv4 lookup failed. Check your connection and try again."));
	else if (!address.empty())
	{
		ImGui::TextUnformatted(T("Your public IPv4"));
		renderGgpoAddress(address);
		ImGui::TextWrapped("%s", host
				? T("For Player 1, the waiting screen adds the port Player 2 needs.")
				: T("Share this address with Player 1."));
		ImGui::TextWrapped("%s", T("Check again when you switch networks. A public IPv4 alone does not guarantee you can host."));
	}
	ImGui::TextWrapped("%s", T("The host needs a reachable gameplay port. Dreamcast hosts also need the next TCP port for starting saves. Mobile carriers may block hosting, so try joining from the phone."));
}
#endif

#ifdef HOLLYCAST_HAVE_REMOTE_PLAY
static void renderRemotePlaySettings()
{
	const auto phone = remoteplay::phoneServerStatus();
	if (phone.running)
	{
		ImGui::TextWrapped("%s", phone.phoneController == remoteplay::PhoneController::FishingRod
				? T("The phone fishing rod is using the Remote Play port. Turn it off in Controls before starting Remote Play.")
				: T("The phone steering wheel is using the Remote Play port. Turn it off in Controls before starting Remote Play."));
		return;
	}

	static bool internet = false;
	static std::string tunnelError;
	const auto session = remoteplay::serverStatus();
	ImGui::TextUnformatted(T("Remote Play connection"));
	{
		DisabledScope disabled(session.running);
		if (ImGui::RadioButton(T("Local (this PC or home network)"), !internet))
			internet = false;
		if (ImGui::RadioButton(T("Internet via Cloudflare (experimental)"), internet))
			internet = true;
	}
	if (internet)
		ImGui::TextWrapped("%s", T("Use this for guests on cellular or another network. Cloudflare creates a temporary HTTPS join link to this PC without router port forwarding."));
	else
		ImGui::TextWrapped("%s", T("Join from a browser on this PC or another device on your home network. Local play uses HTTP and needs no Cloudflare installation."));
	ImGui::TextWrapped("%s", T("The host runs the game. Up to four browser guests can use its controller ports. Streaming adds delay."));
#ifndef HOLLYCAST_HAVE_WEBRTC
	ImGui::TextWrapped("%s", T("This build streams video without game audio."));
#else
	bool sendAudio = config::RemotePlaySendAudio;
	if (ImGui::Checkbox(T("Send game audio to guests"), &sendAudio))
	{
		config::RemotePlaySendAudio = sendAudio;
		remoteplay::updateStreamSettings();
	}
#endif

	if (!session.running)
	{
#if defined(USE_OPENGL) && defined(USE_VULKAN)
		const bool supportedRenderer = isOpenGL(config::RendererType) || isVulkan(config::RendererType);
		if (!supportedRenderer)
			ImGui::TextWrapped("%s", T("Select OpenGL or Vulkan in Video settings to stream gameplay."));
#elif defined(USE_VULKAN)
		const bool supportedRenderer = isVulkan(config::RendererType);
		if (!supportedRenderer)
			ImGui::TextWrapped("%s", T("Select Vulkan in Video settings to stream gameplay."));
#else
		const bool supportedRenderer = isOpenGL(config::RendererType);
		if (!supportedRenderer)
			ImGui::TextWrapped("%s", T("Select OpenGL in Video settings to stream gameplay."));
#endif
		const bool needsCloudflared = internet && !remoteplay::cloudflaredAvailable();
		if (needsCloudflared)
#ifdef __ANDROID__
			ImGui::TextWrapped("%s", T("This Android build does not include Cloudflare Tunnel. Select Local to play on your home network."));
#else
			ImGui::TextWrapped("%s", T("Internet play requires cloudflared. For this PC or your home network, select Local and start right away."));
#endif
		int port = config::RemotePlayPort;
		ImGui::SetNextItemWidth(SettingsLayoutScaled(130.0f));
		if (ImGui::InputInt(T("Port"), &port, 0))
			config::RemotePlayPort = std::clamp(port, 1, 65535);
		if (!internet)
			ImGui::TextWrapped(T("After starting, join on this PC at http://127.0.0.1:%d. Home-network addresses will also appear here."),
					std::clamp(port, 1, 65535));
		{
			DisabledScope disabled(!supportedRenderer || needsCloudflared);
			if (ImGui::Button(internet ? T("Start Internet Remote Play") : T("Start Local Remote Play")))
			{
				tunnelError.clear();
				std::string error;
				if (remoteplay::serverStart(!internet, error) && internet
						&& !remoteplay::tunnelStart(remoteplay::serverStatus().port, tunnelError))
					remoteplay::serverStop();
			}
		}
		if (!session.error.empty())
			ImGui::TextWrapped("%s", session.error.c_str());
		if (internet && !tunnelError.empty())
			ImGui::TextWrapped("%s", tunnelError.c_str());
	}
	else
	{
		if (ImGui::Button(T("Stop Remote Play")))
		{
			remoteplay::serverStop();
			return;
		}
		ImGui::Text("%s: %s", T("PIN"), session.pin.c_str());
		if (internet)
		{
			ImGui::TextUnformatted(T("Internet join link"));
			const auto tunnel = remoteplay::tunnelStatus();
			if (tunnel.state == remoteplay::TunnelState::Starting)
				ImGui::TextWrapped("%s", T("Please wait... Preparing the phone connection."));
			else if (tunnel.state == remoteplay::TunnelState::Failed)
				ImGui::TextWrapped("%s", tunnel.error.c_str());
			else if (tunnel.state == remoteplay::TunnelState::Running && !tunnel.publicUrl.empty())
			{
#if defined(HOLLYCAST_HAVE_WEBRTC) && defined(USE_GGPO)
				if (!tunnel.shortUrl.empty())
				{
					const auto code = tunnel.shortUrl.substr(tunnel.shortUrl.rfind('/') + 1);
					ImGui::Text(T("Join code  %.4s %.4s"), code.c_str(), code.c_str() + 4);
					ImGui::TextWrapped("%s", tunnel.shortUrl.c_str());
					ImGui::TextWrapped("%s", T("The short link lasts about three minutes. Guests still need the PIN."));
					if (ImGui::Button(T("Copy short link")))
						ImGui::SetClipboardText(tunnel.shortUrl.c_str());
					if (ImGui::TreeNode(T("Short link QR code")))
					{
						RenderPairingQrCode(tunnel.shortUrl);
						ImGui::TreePop();
					}
					ImGui::TextUnformatted(T("Direct join link"));
				}
				else if (tunnel.canCreateShortLink && ImGui::Button(T("Create short link")))
					remoteplay::createShortLink();
#endif
				ImGui::TextWrapped("%s", tunnel.publicUrl.c_str());
				if (ImGui::Button(T("Copy address")))
					ImGui::SetClipboardText(tunnel.publicUrl.c_str());
			}
		}
		else
		{
			const std::string loopbackUrl = "http://127.0.0.1:" + std::to_string(session.port);
			ImGui::TextUnformatted(T("Browser on this PC"));
			ImGui::TextWrapped("%s", loopbackUrl.c_str());
			if (ImGui::Button(T("Copy this PC's link")))
				ImGui::SetClipboardText(loopbackUrl.c_str());
			ImGui::TextUnformatted(T("Guests on your home network"));
#ifdef USE_GGPO
			static std::vector<std::string> addresses;
			static double refreshAt = 0;
			if (ImGui::GetTime() >= refreshAt)
			{
				addresses = ggpo::localIPv4Addresses();
				refreshAt = ImGui::GetTime() + 3;
			}
			for (const auto& address : addresses)
			{
				const std::string url = "http://" + address + ":" + std::to_string(session.port);
				ImGui::PushID(url.c_str());
				ImGui::TextWrapped("%s", url.c_str());
				if (ImGui::Button(T("Copy address")))
					ImGui::SetClipboardText(url.c_str());
				ImGui::PopID();
			}
			if (addresses.empty())
#endif
				ImGui::TextWrapped(T("Enter this PC's home-network IP address and port %d in the guest browser."), session.port);
		}
		ImGui::Spacing();
		for (size_t i = 0; i < session.players.size(); ++i)
		{
			const auto player = session.players[i];
			const char *state = player == remoteplay::PlayerState::Connected ? T("Connected")
					: player == remoteplay::PlayerState::Joining ? T("Joining...") : T("Available");
			ImGui::TextWrapped(T("Player %d (Port %c): %s"), (int)i + 1, 'A' + (int)i, state);
		}
	}
	if (ImGui::TreeNode("RemotePlayVideo", "%s", T("Stream settings")))
	{
		// Apply on release so dragging doesn't restart the encoder for each value.
		bool apply = false;
		const auto streamSlider = [&](const char *label, config::Option<int>& option,
				int min, int max, const char *format = "%d") {
			int value = option;
			if (ImGui::SliderInt(label, &value, min, max, format))
			{
				option = value;
				apply |= !ImGui::IsItemActive();
			}
			apply |= ImGui::IsItemDeactivatedAfterEdit();
		};
		streamSlider(T("Stream frame rate"), config::RemotePlayFps, 5, 60);
		streamSlider(T("Stream width"), config::RemotePlayWidth, remoteplay::minStreamWidth, remoteplay::maxStreamWidth);
		ImGui::TextWrapped("%s", T("Stream height follows the game's aspect ratio. Higher resolutions use more bandwidth and encoding power."));
#ifdef HOLLYCAST_HAVE_WEBRTC
		streamSlider(T("WebRTC video bitrate"), config::RemotePlayBitrateKbps,
				remoteplay::minVideoBitrateKbps, remoteplay::maxVideoBitrateKbps, "%d kbps");
		ImGui::TextWrapped("%s", T("Higher bitrates can improve video quality on connections with enough upload bandwidth."));
#endif
		streamSlider(T("JPEG fallback quality"), config::RemotePlayJpegQuality,
				remoteplay::minJpegQuality, remoteplay::maxJpegQuality);
		if (apply)
			remoteplay::updateStreamSettings();
		ImGui::TreePop();
	}
}
#endif

void renderNetworkTab()
{
	ScopedTwoLineRowStyle networkRowStyle(12.0f, true, 0.5f);

	enum NetworkMode { Offline, Rollback, RemotePlay, Naomi, BattleCable };
#ifdef HOLLYCAST_HAVE_REMOTE_PLAY
	static bool remotePlaySelected = false;
	const bool remoteRunning = remoteplay::serverIsRunning();
#else
	constexpr bool remotePlaySelected = false;
	constexpr bool remoteRunning = false;
#endif
	NetworkMode mode = config::GGPOEnable ? Rollback : config::NetworkEnable ? Naomi
			: config::BattleCableEnable ? BattleCable : remotePlaySelected ? RemotePlay : Offline;
	ImGui::TextUnformatted(T("Multiplayer connection"));
	{
		DisabledScope disabled(remoteRunning || (game_started && mode != Offline && mode != RemotePlay));
		const auto choose = [&](NetworkMode option, const char *label, const char *description) {
			DisabledScope duringGame(game_started && option != Offline && option != RemotePlay && option != mode);
			if (ImGui::RadioButton(label, mode == option) && mode != option)
			{
				mode = option;
				config::GGPOEnable = mode == Rollback;
				config::NetworkEnable = mode == Naomi;
				config::BattleCableEnable = mode == BattleCable;
#ifdef HOLLYCAST_HAVE_REMOTE_PLAY
				remotePlaySelected = mode == RemotePlay;
#endif
			}
			if (description != nullptr)
			{
				ImGui::Indent();
				ImGui::TextWrapped("%s", description);
				ImGui::Unindent();
			}
		};
		choose(Offline, T("Off"), nullptr);
#ifdef USE_GGPO
		choose(Rollback, T("GGPO rollback"), T("Play a compatible game, including supported Dreamcast split-screen games. Each player runs the same game. Rollback keeps controls responsive, but peers need a reachable connection and matching game data."));
#endif
#ifdef HOLLYCAST_HAVE_REMOTE_PLAY
		choose(RemotePlay, T("Remote Play (browser)"), T("Share one running game with browser guests. Only the host needs the game, and the stream adds delay."));
#endif
		choose(Naomi, T("Naomi network"), T("Use the arcade game's built-in multiplayer. Requires a compatible Naomi title."));
		choose(BattleCable, T("Battle Cable"), T("Link two emulated consoles. Requires a game with link-cable support."));
	}
#ifdef HOLLYCAST_HAVE_REMOTE_PLAY
	if (remoteRunning || mode == RemotePlay)
	{
		ImGui::Separator();
		renderRemotePlaySettings();
	}
#endif

	if (!remoteRunning && mode != RemotePlay)
	{
		if (config::GGPOEnable || config::NetworkEnable || config::BattleCableEnable)
		{
			ImGui::Spacing();

			if (RenderCollapsingHeader("ConfigurationSection", ICON_FA_SLIDERS, T("Configuration"), ImGuiTreeNodeFlags_DefaultOpen))
			{
				// GGPO Settings
				if (config::GGPOEnable)
				{
#if defined(USE_GGPO) && defined(HOLLYCAST_HAVE_WEBRTC)
					const bool canConfigure = !game_started && !gui_has_held_netplay_session();
					if (canConfigure)
						ImGui::TextWrapped("%s", T("Select a Dreamcast game in your library to host or join a private room with an eight-digit code."));
					if (canConfigure && ImGui::TreeNode("GGPODirect", "%s", T("Manual connection for arcade games")))
#endif
					{
						RenderGeneralToggleSettingRow(
							"PlayAsPlayer1",
							ICON_FA_USER,
							T("Play as Player 1"),
							T("Host the game session"),
							static_cast<bool>(config::ActAsServer),
							[](bool enabled) { config::ActAsServer = enabled; },
							T(
								"Play as Player 1\n"
								"When enabled, you host the session (Player 1).\n"
								"Deselect to connect as Player 2."
							));

#ifdef USE_GGPO
						renderGgpoLocalAddresses();
#endif

						RenderGeneralTextInputSettingRow(
							"GGPONetPeerRow",
							ICON_FA_NETWORK_WIRED,
							T("Other player's address"),
							config::ActAsServer ? T("Enter Player 2's address.") : T("Enter Player 1's address. If their waiting screen shows a port, include it with the address."),
							[]() {
								InputText("##PeerInput", &config::NetworkServer.get(),
									ImGuiInputTextFlags_CharsNoBlank | ImGuiInputTextFlags_CallbackCharFilter,
									dnsCharFilter);
							},
							T("Enter the other player's IP address and optional port."));

#ifdef USE_GGPO
						renderGgpoInternetAddress(config::ActAsServer);
#endif
#if defined(USE_GGPO) && defined(HOLLYCAST_HAVE_WEBRTC)
						ImGui::TreePop();
#endif
					}
#if !defined(USE_GGPO) || !defined(HOLLYCAST_HAVE_WEBRTC)
					if (config::ActAsServer)
#endif
						RenderGeneralToggleSettingRow(
							"GGPOAutoDelay",
							ICON_FA_CLOCK,
							T("Test Connection and Set Delay"),
							T("Measure the connection before play and adjust frame delay based on how often the game waits for peer inputs."),
							static_cast<bool>(config::GGPOAutoDelay),
							[](bool enabled) { config::GGPOAutoDelay = enabled; },
							T("Player 1 controls this option. Each player keeps their saved manual delay for sessions that do not use the test."));

					// Frame Delay
					{
						static int ggpoDelayTemp = config::GGPODelay.get();

						SettingsUI::PopupSliderConfig ggpoDelayCfg {};
						ggpoDelayCfg.label = T("Frame Delay");
						ggpoDelayCfg.icon = ICON_FA_CLOCK;
						ggpoDelayCfg.popupID = Tnop("GGPOFrameDelayPopup");
						ggpoDelayCfg.description = T("Sets Frame Delay, advisable for sessions with ping >100 ms.");
						ggpoDelayCfg.currentValue = &ggpoDelayTemp;
						ggpoDelayCfg.minValue = 0;
						ggpoDelayCfg.maxValue = 20;
						ggpoDelayCfg.defaultValue = 0;
						ggpoDelayCfg.format = "%d";
						ggpoDelayCfg.valueWidth = 220.0f;
						ggpoDelayCfg.sliderWidth = 320.0f;
						ggpoDelayCfg.onValueChange = []() {
							config::GGPODelay.set(ggpoDelayTemp);
						};

						SettingsUI::PopupConfig ggpoDelayPopupCfg {};
						ggpoDelayPopupCfg.type = SettingsUI::PopupType::Slider;
						ggpoDelayPopupCfg.slider = ggpoDelayCfg;

						RenderGeneralPopupSettingRow(
							Tnop("GGPOFrameDelaySetting"),
							T("Extra buffering for higher ping sessions."),
							ggpoDelayPopupCfg,
							T(
								"Frame Delay\n"
								"Adds a fixed frame delay to help stabilize gameplay for higher-latency connections.\n"
								"Often advisable when ping is > 100 ms.\n\n"
								"Too much delay increases input lag; use the lowest value that feels stable."
							));
					}

					// Analog Axes Configuration
					if (RenderCollapsingHeader("AnalogAxesSection", ICON_FA_GAMEPAD, T("Analog Axes"), ImGuiTreeNodeFlags_DefaultOpen))
					{
						{
							const char* axesOptions[] = { T("Disabled"), T("Horizontal"), T("Full") };
							int axesSelection = config::GGPOAnalogAxes.get();
							if (axesSelection < 0 || axesSelection > 2)
								axesSelection = 0;

							SettingsUI::PopupConfig axesCfg {};
							axesCfg.type = SettingsUI::PopupType::Options;
							axesCfg.options.label = T("Left Thumbstick");
							axesCfg.options.icon = ICON_FA_GAMEPAD;
							axesCfg.options.popupID = Tnop("GGPOAnalogAxesPopup");
							axesCfg.options.options = axesOptions;
							axesCfg.options.optionCount = IM_ARRAYSIZE(axesOptions);
							axesCfg.options.currentValue = &axesSelection;
							axesCfg.options.valueWidth = 220.0f;
							axesCfg.options.onChange = [&](int selectedIndex) {
								config::GGPOAnalogAxes.set(selectedIndex);
								return true;
							};

							RenderGeneralPopupSettingRow(
								Tnop("GGPOAnalogAxesSetting"),
								T("Control how the left thumbstick is used in GGPO."),
								axesCfg,
								T(
									"Left Thumbstick (GGPO)\n"
									"Configures how the left thumbstick is mapped during GGPO sessions:\n"
									"Disabled, Horizontal only, or Full analog axes.\n\n"
									"Choose the option that matches the game and your preferred control style."
								));
						}

						RenderGeneralToggleSettingRow(
							"EnableChat",
							ICON_FA_COMMENTS,
							T("Enable Chat"),
							T("Open chat on message received"),
							static_cast<bool>(config::GGPOChat),
							[](bool enabled) { config::GGPOChat.set(enabled); },
							T(
								"Enable Chat\n"
								"Opens the chat window when a message is received during GGPO sessions."
							));

						if (config::GGPOChat)
						{
							RenderGeneralToggleSettingRow(
								"GGPOChatTimeoutToggle",
								ICON_FA_HOURGLASS,
								T("Chat Auto-Close"),
								T("Automatically close chat window"),
								static_cast<bool>(config::GGPOChatTimeoutToggle),
								[](bool enabled) { config::GGPOChatTimeoutToggle = enabled; },
								T(
									"Chat Auto-Close\n"
									"Automatically closes the chat window after a timeout.\n"
									"Useful if you want chat notifications without leaving the overlay open."
								));

							if (config::GGPOChatTimeoutToggle)
							{
								ImGui::PushID("GGPOChatTimeoutRow");
								const bool rowActivated = BeginTwoLineSettingRow(
									"##row",
									T("Sets duration that chat window stays open after new message is received"),
									T(
										"Chat Window Timeout\n"
										"Controls how long the chat window stays open after receiving a new message.\n\n"
										"Increase this if you want more time to read messages.\n"
										"Decrease it if you only want brief notifications without the overlay staying on screen."
									));
								BeginTwoLineSettingRowContent();

								SettingIcon(ICON_FA_HOURGLASS, SettingsLayoutSize(20.0f, 20.0f));
								ImGui::SameLine(0, SettingsLayoutScaled(8.0f));
								ImGui::PushFont(largeFont);
								ImGui::TextUnformatted(T("Chat Window Timeout (s)"));
								ImGui::PopFont();

								const float inputWidth = SettingsLayoutScaled(220.0f);
								ImGui::SameLine(RightColumnX(inputWidth));
								if (rowActivated)
									ImGui::SetKeyboardFocusHere();
								ImGui::SetNextItemWidth(inputWidth);
								char chatTimeout[256];
								snprintf(chatTimeout, sizeof(chatTimeout), "%d", (int)config::GGPOChatTimeout);
								if (InputText("##ChatTimeoutInput", chatTimeout, sizeof(chatTimeout), ImGuiInputTextFlags_CharsDecimal))
									config::GGPOChatTimeout.set(atoi(chatTimeout));

								EndTwoLineSettingRow();
								ImGui::PopID();
							}
						}
					}

					RenderGeneralToggleSettingRow(
						"NetworkStats",
						ICON_FA_CHART_BAR,
						T("Network Statistics"),
						T("Display netplay stats on screen"),
						static_cast<bool>(config::NetworkStats),
						[](bool enabled) { config::NetworkStats = enabled; },
						T(
							"Network Statistics\n"
							"Shows a small on-screen overlay with live netplay information.\n"
							"This is useful for diagnosing stutter, desyncs, or “why does this feel laggy?” situations.\n\n"
							"If you are tuning settings for a stable experience, enable this along with the FPS counter and test during real gameplay.\n"
							"Look for stable latency/jitter and minimal dropped or delayed packets."
						));
				}
				// Naomi Network Settings
				else if (config::NetworkEnable)
				{
					int role = 0;
					if (!config::ActAsServer)
						role = config::NaomiSatellite ? 2 : 1;

					const char* const networkRoles[] = {
						T("Server"),
						T("Client"),
						T("Satellite")
					};

					SettingsUI::PopupConfig networkRoleCfg {};
					networkRoleCfg.type = SettingsUI::PopupType::Options;
					networkRoleCfg.options.label = T("Network Role");
					networkRoleCfg.options.icon = ICON_FA_GLOBE;
					networkRoleCfg.options.popupID = Tnop("NetworkRolePopup");
					networkRoleCfg.options.options = networkRoles;
					networkRoleCfg.options.optionCount = IM_ARRAYSIZE(networkRoles);
					networkRoleCfg.options.currentValue = &role;
					networkRoleCfg.options.valueWidth = 220.0f;
					networkRoleCfg.options.onChange = [](int selectedType) {
						switch (selectedType) {
						case 0:
							config::ActAsServer = true;
							config::NaomiSatellite = false;
							break;
						case 1:
							config::ActAsServer = false;
							config::NaomiSatellite = false;
							break;
						case 2:
							config::ActAsServer = false;
							config::NaomiSatellite = true;
							break;
						}
						return true;
					};
					RenderGeneralPopupSettingRow(
						Tnop("NetworkRoleSetting"),
						T("Choose the network role."),
						networkRoleCfg,
						T(
							"Network Role\n"
							"Selects the active network role:\n"
							"Server to create a local server for Naomi network games, client to connect to a server, "
							"satellite to monitor games that support it (Virtual-On Oratorio Tangram and Club Kart)\n\n"
							"If you cannot connect to each other, check firewalls/NAT rules and confirm both players are using the same game/version.\n"
							"Use the Local Port setting if you need to match a specific port or avoid conflicts."
						)
					);

					// Server Address (only when not acting as server)
					if (!config::ActAsServer)
					{
						RenderGeneralTextInputSettingRow(
							"NaomiServerRow",
							ICON_FA_NETWORK_WIRED,
							T("Server"),
							T("The server to connect to. Leave blank to find a server automatically on the default port"),
							[]() {
								InputText("##ServerInput", &config::NetworkServer.get(),
									ImGuiInputTextFlags_CharsNoBlank | ImGuiInputTextFlags_CallbackCharFilter,
									dnsCharFilter);
							},
							T(
								"Naomi Netplay: Server Address\n"
								"Enter the host to connect to (for example: a hostname or an IP address).\n"
								"If a port is supported by your setup, it is typically written as `host:port`.\n\n"
								"Leave this field blank to use automatic discovery (when available) on the default port.\n"
								"If you have connection issues, try entering the host explicitly and verify your Local Port and firewall/NAT rules."
							));
					}

					// Local Port
					{
						ImGui::PushID("NaomiLocalPortRow");
						const bool rowActivated = BeginTwoLineSettingRow(
							"##row",
							T("The local UDP port to use"),
							T(
								"Local Port\n"
								"Sets the local UDP port used for Naomi netplay / Battle Cable connections.\n\n"
								"If you cannot connect, make sure both players are using compatible settings and that your firewall/router is not blocking this port.\n"
								"Only change this if you have a port conflict or you need to match a specific setup."
							));
						BeginTwoLineSettingRowContent();

						SettingIcon(ICON_FA_KEY, SettingsLayoutSize(20.0f, 20.0f));
						ImGui::SameLine(0, SettingsLayoutScaled(8.0f));
						ImGui::PushFont(largeFont);
						ImGui::TextUnformatted(T("Local Port"));
						ImGui::PopFont();

						const float inputWidth = SettingsLayoutScaled(220.0f);
						ImGui::SameLine(RightColumnX(inputWidth));
						if (rowActivated)
							ImGui::SetKeyboardFocusHere();
						ImGui::SetNextItemWidth(inputWidth);
						char localPort[256];
						snprintf(localPort, sizeof(localPort), "%d", (int)config::LocalPort);
						if (InputText("##LocalPortInput", localPort, sizeof(localPort), ImGuiInputTextFlags_CharsDecimal))
							config::LocalPort.set(atoi(localPort));

						EndTwoLineSettingRow();
						ImGui::PopID();
					}
				}
			}
		}
		// Battle Cable Settings
		else if (config::BattleCableEnable)
		{
#if defined(USE_ICE) && defined(USE_WEBSOCKET)
			if (ImGui::BeginTabBar("battleMode", ImGuiTabBarFlags_NoTooltip))
			{
				// Match Code Tab
				const std::string matchCodeTabLabel = std::string(T("Match Code")) + "###Match Code";
				if (ImGui::BeginTabItem(matchCodeTabLabel.c_str()))
				{
					ice::State state = ice::getState();
					ImGuiInputTextFlags textFlags = state == ice::Offline ?
						ImGuiInputTextFlags_CharsNoBlank : ImGuiInputTextFlags_ReadOnly;
					static std::string matchCode;
					const std::string matchCodeLabel = std::string(T("Code")) + "###Match Code";
					InputText(matchCodeLabel.c_str(), &matchCode, textFlags);
					ImGui::SameLine();
					ShowFooterHelpMarker(T("Choose a unique word or number and share it with your opponent"));

					if (state == ice::Offline)
					{
						if (ImGui::Button(T("Connect")) && !matchCode.empty())
							ice::init(matchCode, true);
					}
					else
					{
						if (ImGui::Button(T("Disconnect")))
							try { ice::term(); } catch (...) {}
					}

					// Display connection status
					std::string status;
					switch (state)
					{
					case ice::Offline:
						status = ice::getStatusText();
						break;
					case ice::Online:
						status = T("Waiting at meeting point...");
						break;
					case ice::ChalAccepted:
						status = T("Preparing game...");
						break;
					case ice::Playing:
						status = T("Playing ") + matchCode + " (" + ice::getStatusText() + ")";
						break;
					default:
						break;
					}
					ImGui::TextDisabled("%s", status.c_str());

						RenderGeneralToggleSettingRow(
							"NetworkStatsBattleCable",
							ICON_FA_CHART_BAR,
							T("Network Stats"),
							T("Display network statistics"),
							static_cast<bool>(config::NetworkStats),
							[](bool enabled) { config::NetworkStats = enabled; },
							T(
								"Network Statistics\n"
								"Shows a small on-screen overlay with live connection information.\n\n"
								"Use this to diagnose lag spikes, unstable connections, or dropped packets during Battle Cable sessions.\n"
								"For best results, enable the FPS counter too and test during actual gameplay."
							));

					ImGui::EndTabItem();
				}

				// Manual Tab
				const std::string manualTabLabel = std::string(T("Manual")) + "###Manual";
				if (ImGui::BeginTabItem(manualTabLabel.c_str()))
				{
#endif
					RenderGeneralTextInputSettingRow(
						"BattlePeerRow",
						ICON_FA_NETWORK_WIRED,
						T("Peer"),
						T("The peer to connect to. Leave blank to find a player automatically on the default port"),
						[]() {
							InputText("##BattlePeerInput", &config::NetworkServer.get(),
								ImGuiInputTextFlags_CharsNoBlank | ImGuiInputTextFlags_CallbackCharFilter,
								dnsCharFilter);
						},
						T(
							"Battle Cable: Peer Address\n"
							"Enter the opponent to connect to (hostname or IP address).\n"
							"If your setup supports specifying a port, it is typically written as `host:port`.\n\n"
							"Leave this field blank to use automatic discovery (when available) on the default port.\n"
							"If matchmaking fails, try entering the peer explicitly and verify your Local Port and firewall/NAT rules."
						));

					{
						ImGui::PushID("BattleLocalPortRow");
						const bool rowActivated = BeginTwoLineSettingRow(
							"##row",
							T("The local UDP port to use"),
							T(
								"Local Port\n"
								"Sets the local UDP port used for Battle Cable sessions.\n\n"
								"If you cannot connect, verify firewall/router rules and ensure both peers are using the same port.\n"
								"Leave this at the default unless you have a reason to change it."
							));
						BeginTwoLineSettingRowContent();

						SettingIcon(ICON_FA_KEY, SettingsLayoutSize(20.0f, 20.0f));
						ImGui::SameLine(0, SettingsLayoutScaled(8.0f));
						ImGui::PushFont(largeFont);
						ImGui::TextUnformatted(T("Local Port"));
						ImGui::PopFont();

						const float inputWidth = SettingsLayoutScaled(220.0f);
						ImGui::SameLine(RightColumnX(inputWidth));
						if (rowActivated)
							ImGui::SetKeyboardFocusHere();
						ImGui::SetNextItemWidth(inputWidth);
						char localPort[256];
						snprintf(localPort, sizeof(localPort), "%d", (int)config::LocalPort);
						if (InputText("##BattleLocalPortInput", localPort, sizeof(localPort), ImGuiInputTextFlags_CharsDecimal))
							config::LocalPort.set(atoi(localPort));

						EndTwoLineSettingRow();
						ImGui::PopID();
					}
#if defined(USE_ICE) && defined(USE_WEBSOCKET)
					ImGui::EndTabItem();
				}
				ImGui::EndTabBar();
			}
#endif

			RenderGeneralToggleSettingRow(
				"ActAsMaster",
				ICON_FA_CROWN,
				T("Act as Master"),
				T("Host for Maximum Speed mode"),
				static_cast<bool>(config::ActAsServer),
				[](bool enabled) { config::ActAsServer = enabled; },
				T(
					"Maximum Speed: Master Peer\n"
					"Only used by Maximum Speed mode.\n"
					"Exactly one peer must be the master for the session to work correctly.\n\n"
					"If you run into connection problems, try switching which player is master.\n"
					"In general, the player with the more stable connection and lower latency is a good choice."
				));
		}
	}

	ImGui::Spacing();

	if (RenderCollapsingHeader("NetworkOptionsSection", ICON_FA_GEAR, T("Network Options"), ImGuiTreeNodeFlags_DefaultOpen))
	{
		RenderGeneralToggleSettingRow(
			"EnableUPnP",
			ICON_FA_NETWORK_WIRED,
			T("Enable UPnP"),
			T("Automatically configure your network router for netplay"),
			static_cast<bool>(config::EnableUPnP),
			[](bool enabled) { config::EnableUPnP.set(enabled); },
			T(
				"Enable UPnP\n"
				"Attempts to automatically create the required port mappings on your router.\n\n"
				"This can make hosting/connecting easier on home networks, but it depends on your router supporting UPnP and allowing it.\n"
				"If it does not work (or if you prefer not to use UPnP), disable this and use manual port forwarding instead."
			));

		RenderGeneralToggleSettingRow(
			"BroadcastOutputs",
			ICON_FA_TOWER_BROADCAST,
			T("Broadcast Digital Outputs"),
			T("Broadcast audio/video"),
			static_cast<bool>(config::NetworkOutput),
			[](bool enabled) { config::NetworkOutput.set(enabled); },
			T(
				"Broadcast Digital Outputs\n"
				"Exports certain arcade I/O “outputs” over the network (for example, values used by some Naomi driving/force-feedback setups).\n\n"
				"This is not a general gameplay video/audio streaming feature.\n"
				"Enable it only if you are using external tooling or hardware that expects network output data."
			));

		RenderGeneralToggleSettingRow(
			"BroadbandAdapter",
			ICON_FA_SERVER,
			T("Broadband Adapter"),
			T("Emulate the Ethernet Broadband Adapter (BBA) instead of the Modem"),
			static_cast<bool>(config::EmulateBBA),
			[](bool enabled) { config::EmulateBBA.set(enabled); },
			T(
				"Broadband Adapter (BBA)\n"
				"Emulates the Dreamcast Ethernet Broadband Adapter (BBA) instead of the modem.\n\n"
				"Use this for games and features that expect Ethernet networking.\n"
				"If a title expects the modem path (or you are troubleshooting connectivity), try toggling this and re-testing."
			),
			game_started);

		RenderGeneralToggleSettingRow(
			"DCNet",
			ICON_FA_CLOUD,
			T("DCNet Cloud"),
			T("Dreamcast Internet via cloud"),
			static_cast<bool>(config::UseDCNet),
			[](bool enabled) { config::UseDCNet.set(enabled); },
			T(
				"DCNet Cloud\n"
				"Routes Dreamcast networking through a cloud-backed service instead of relying entirely on your local network configuration.\n\n"
				"This can simplify getting “online” in certain scenarios, but it also changes the networking path.\n"
				"If you have trouble connecting, try toggling this setting and re-testing with the same game and the same network options."
			));

		// ISP Username
		std::string& ispUsername = config::ISPUsername.get();
		RenderGeneralTextInputSettingRow(
			"ISPUsernameRow",
			ICON_FA_USER,
			T("ISP Username"),
			T("The ISP user name stored in the console Flash RAM. Used by some online games as the player name. Leave blank to keep the current Flash RAM value"),
			[&]() {
				InputText("##ISPUsernameInput", &ispUsername,
					ImGuiInputTextFlags_CharsNoBlank | ImGuiInputTextFlags_CallbackCharFilter,
					[](ImGuiInputTextCallbackData* data) {
						return static_cast<int>(data->EventChar <= ' ' || data->EventChar > '~');
					});
				auto it = std::remove_if(ispUsername.begin(), ispUsername.end(),
					[](char c) { return c <= ' ' || c > '~'; });
				ispUsername.erase(it, ispUsername.end());
			});

#if !defined(NDEBUG) || defined(DEBUGFAST)
		// DNS Server (debug builds only)
		RenderGeneralTextInputSettingRow(
			"DNSServerRow",
			ICON_FA_ADDRESS_BOOK,
			T("DNS Server"),
			T("DNS server name or IP address"),
			[]() {
				InputText("##DNSInput", &config::DNS.get(),
					ImGuiInputTextFlags_CharsNoBlank | ImGuiInputTextFlags_CallbackCharFilter,
					dnsCharFilter);
			},
			T(
				"DNS Server\n"
				"Overrides the DNS server used by the emulated network stack.\n\n"
				"Only change this if you know you need a specific DNS provider or you are debugging connectivity.\n"
				"Note: When DCNet Cloud is enabled, DNS behavior may be handled differently and this field may not apply."
			),
			config::UseDCNet);
#endif
	}

#ifdef NAOMI_MULTIBOARD
	// Multiboard Screens
	ImGui::Spacing();

	if (RenderCollapsingHeader("MultiboardSection", ICON_FA_TABLE, T("Multiboard"), ImGuiTreeNodeFlags_DefaultOpen))
	{
		OptionRadioButton<int>(T("1 (Twin, Satellite)"), config::MultiboardSlaves, 1,
			T("One screen configuration (F355 Twin, Derby Owners Club satellite)"));
		ImGui::SameLine();
		OptionRadioButton<int>(T("2+ (Deluxe, Main screen)"), config::MultiboardSlaves, 2,
			T("Two or three screens configuration (Airline Pilot, Derby Owners Club main screen, F355 Deluxe, Sega Strike Fighter)"));
	}
#endif
}


} // namespace SettingsNew
