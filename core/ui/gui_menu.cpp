/*
	Copyright 2019 flyinghead
	Portions Copyright 2026 The Hollycast Authors

	This file is part of Hollycast.

	Hollycast is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 2 of the License, or
	(at your option) any later version.

	Hollycast is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with Hollycast.  If not, see <https://www.gnu.org/licenses/>.
 */
#include "gui_menu.h"
#include "gui_debugger.h"
#include "debug/assembly_debugger.h"
#include "app_updater.h"
#include "gui.h"
#include "gui_util.h"
#include "theme.h"
#include "cfg/cfg.h"
#include "achievements/achievements.h"
#include "emulator.h"
#include "log/LogManager.h"
#include "imgui.h"
#include "cfg/option.h"
#include "types.h"
#ifdef USE_HIKARU
#include "hw/hikaru/frontend.h"
#include "hw/hikaru/card_reader.h"
#endif
#include "settings.h"
#include "oslib/i18n.h"
#if defined(__ANDROID__)
#include <mutex>
#endif
#if defined(USE_SDL)
#include "sdl/sdl.h"
#endif

// External game state flag from gui.cpp
extern bool game_started;
extern ImFont *settingsTitleFont;

using namespace i18n;

namespace GuiMenu {

// Menu visibility state
bool menuVisible = true;
static bool menuBarVisibleThisFrame = true;
static float menuBarHeightThisFrame = 0.0f;
static double touchMenuVisibleUntil = 0.0;

#if defined(__ANDROID__)
struct MenuTouchState
{
	bool captureAllTouches = false;
	bool hasTouchArea = false;
	ImVec2 touchAreaMin;
	ImVec2 touchAreaMax;
};

// Android touch dispatch runs on the Java UI thread while ImGui renders on the
// emulation thread. Keep a small, frame-published snapshot instead of reading
// ImGui state from the Java thread.
static std::mutex menuTouchStateMutex;
static MenuTouchState menuTouchState;

static ImGuiStyle androidMenuStyle;
static float androidMenuReferenceScale = 1.0f;
static bool androidMenuStyleReady = false;

void setAndroidMenuStyle(const ImGuiStyle& unscaledStyle, float referenceScale)
{
	androidMenuStyle = unscaledStyle;
	androidMenuStyle.ScaleAllSizes(referenceScale);
	androidMenuReferenceScale = referenceScale;
	androidMenuStyleReady = true;
}

static float androidMenuFontScale()
{
	if (!androidMenuStyleReady || settings.display.uiScale <= 0.01f)
		return 1.0f;
	return androidMenuReferenceScale / settings.display.uiScale;
}

static float androidMenuRevealHeight(ImFont* menuFont)
{
	ImGui::PushFont(menuFont, menuFont->LegacySize * androidMenuFontScale());
	const float framePaddingY = androidMenuStyleReady
			? androidMenuStyle.FramePadding.y : ImGui::GetStyle().FramePadding.y;
	const float revealHeight = (ImGui::GetFontSize() + framePaddingY * 2.0f) * 1.75f;
	ImGui::PopFont();
	return revealHeight;
}

static void applyAndroidMenuStyle(const ImGuiStyle& currentStyle)
{
	if (!androidMenuStyleReady)
		return;

	// Theme colors may change without rebuilding the font atlas. Preserve them
	// while replacing only the menu's geometry with its fixed 90% reference.
	for (int i = 0; i < ImGuiCol_COUNT; ++i)
		androidMenuStyle.Colors[i] = currentStyle.Colors[i];
	ImGui::GetStyle() = androidMenuStyle;
}

static void publishMenuTouchState(bool captureAllTouches, bool hasTouchArea,
		const ImVec2& touchAreaMin = ImVec2(), const ImVec2& touchAreaMax = ImVec2())
{
	const std::lock_guard<std::mutex> lock(menuTouchStateMutex);
	menuTouchState.captureAllTouches = captureAllTouches;
	menuTouchState.hasTouchArea = hasTouchArea;
	menuTouchState.touchAreaMin = touchAreaMin;
	menuTouchState.touchAreaMax = touchAreaMax;
}
#else
static void publishMenuTouchState(bool, bool, const ImVec2& = ImVec2(), const ImVec2& = ImVec2())
{
}
#endif

static bool isFullscreenMenuMode()
{
#if defined(__ANDROID__)
	return true;
#elif defined(USE_SDL)
	return sdl_is_fullscreen();
#else
	return false;
#endif
}

static bool shouldShowMenuBar()
{
	// Explicit locks take priority over pointer position, timers and temporary toggles.
	switch (static_cast<config::MenuBarMode>(config::MenuBarVisibility.get()))
	{
	case config::MenuBarMode::On:
		return true;
	case config::MenuBarMode::Off:
		return false;
	default:
		break;
	}
	if (!menuVisible)
		return false;
	if (!isFullscreenMenuMode())
		return true;

	ImGuiIO& io = ImGui::GetIO();
	ImFont* menuFont = settingsTitleFont != nullptr ? settingsTitleFont : ImGui::GetFont();
#if defined(__ANDROID__)
	const float revealHeight = androidMenuRevealHeight(menuFont);
#else
	ImGui::PushFont(menuFont);
	const float revealHeight = ImGui::GetFrameHeight() * 1.75f;
	ImGui::PopFont();
#endif
	const bool hasPointer = io.MousePos.x != -FLT_MAX && io.MousePos.y != -FLT_MAX;
	const bool pointerAtTop = hasPointer && io.MousePos.y <= revealHeight;
	const bool popupOpen = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);

	// Keep the bar in its current state while a popup owns input. Revealing a
	// hidden bar for a Settings or Live Tune popup focuses the reappearing bar
	// and closes that popup. Menu dropdowns open from an already visible bar, so
	// preserving visibility also keeps them accessible away from the top edge.
	if (popupOpen)
		return menuBarVisibleThisFrame;

	if (io.MouseSource == ImGuiMouseSource_TouchScreen)
	{
#if defined(__ANDROID__)
		// Settings and the controller editor own their touches, including taps
		// along the top edge that would otherwise reveal the gameplay menu.
		const bool panelOwnsTouch = gui_state == GuiState::Settings || gui_state == GuiState::VJoyEditCommands;
		if (!panelOwnsTouch && pointerAtTop && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
			touchMenuVisibleUntil = ImGui::GetTime() + 5.0;
		return ImGui::GetTime() < touchMenuVisibleUntil;
#else
		if (pointerAtTop && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
			touchMenuVisibleUntil = ImGui::GetTime() + 5.0;
		return ImGui::GetTime() < touchMenuVisibleUntil;
#endif
	}

	return pointerAtTop;
}

bool openUrlInShell(const char* url)
{
	if (url == nullptr || *url == '\0')
		return false;
#if defined(TARGET_IPHONE) || (defined(__ANDROID__) && !defined(USE_SDL))
	return os_OpenWebUrl(url);
#else
	ImGuiPlatformIO& platformIo = ImGui::GetPlatformIO();
	if (platformIo.Platform_OpenInShellFn == nullptr)
		return false;
	return platformIo.Platform_OpenInShellFn(ImGui::GetCurrentContext(), url);
#endif
}

void addRomDirectory(const std::string& path)
{
	if (path.empty())
		return;
	config::ContentPath.get().push_back(path);
	SaveSettings();
	gui_refresh_files();
}

void loadRomFile(const std::string& path)
{
	if (!path.empty())
		gui_start_game(path);
}

void rescanRomDirectory()
{
	gui_refresh_files();
}

void saveState()
{
	if (::game_started)
		gui_saveState();
}

void loadState()
{
	if (::game_started)
		gui_loadState();
}

void exitEmulator()
{
	gui_request_exit_emulator();
}

void closeGame()
{
	if (::game_started)
		gui_request_exit_to_library();
}

void pauseOrResume()
{
	if (!::game_started)
		return;
	if (gui_has_held_netplay_session())
	{
		if (gui_state == GuiState::Main)
			gui_start_game(settings.content.path);
		return;
	}
	if (gui_state == GuiState::Closed)
	{
		emu.stop();
		gui_setState(GuiState::Commands);
	}
	else
	{
		gui_setState(GuiState::Closed);
		emu.start();
	}
}

void restartGame()
{
	if (!gui_has_held_netplay_session())
		gui_request_restart_game();
}

void toggleFastForward()
{
	if (::game_started)
		settings.input.fastForwardMode = !settings.input.fastForwardMode;
}

void takeScreenshot()
{
	if (::game_started)
		gui_takeScreenshot();
}

void openCheats()
{
	if (::game_started && !settings.network.online && !settings.raHardcoreMode)
	{
		emu.stop();
		gui_setState(GuiState::Cheats);
	}
}

void openCustomBoxartSettings()
{
	gui_setState(GuiState::Settings);
	gui_focus_boxart_settings_section();
}

static void openSettingsTab(GuiSettingsTab tab)
{
	gui_prepare_settings_tab(tab);
	gui_setState(GuiState::Settings);
}

void openGeneralSettings()
{
	openSettingsTab(GuiSettingsTab::General);
}

void openLibrarySettings()
{
	openSettingsTab(GuiSettingsTab::Library);
}

void openVideoSettings()
{
	openSettingsTab(GuiSettingsTab::Video);
}

void openShaderSettings()
{
	openSettingsTab(GuiSettingsTab::Shader);
}

void openOnScreenDisplaySettings()
{
	openSettingsTab(GuiSettingsTab::OnScreenDisplay);
}

void openAudioSettings()
{
	openSettingsTab(GuiSettingsTab::Audio);
}

void openControlsSettings()
{
	openSettingsTab(GuiSettingsTab::Controls);
}

void openNetworkSettings()
{
	openSettingsTab(GuiSettingsTab::Network);
}

void openAdvancedSettings()
{
	openSettingsTab(GuiSettingsTab::Advanced);
}

void openAboutSettings()
{
	openSettingsTab(GuiSettingsTab::About);
}

bool isGameRunning()
{
	return ::game_started;
}

// Render the main menu bar using standard ImGui.
void renderMainMenuBar()
{
	const themes::Layout* layout = gui_state == GuiState::Main ? themes::currentLayout() : nullptr;
	if (layout != nullptr && layout->hidesToolbar())
	{
		menuBarVisibleThisFrame = false;
		menuBarHeightThisFrame = 0.f;
		publishMenuTouchState(false, false);
		return;
	}
#if defined(TARGET_MAC)
	menuBarVisibleThisFrame = false;
	menuBarHeightThisFrame = 0.0f;
	publishMenuTouchState(false, false);
	return;
#endif

	menuBarVisibleThisFrame = shouldShowMenuBar();
	menuBarHeightThisFrame = 0.0f;
	if (!menuBarVisibleThisFrame)
	{
		ImFont* menuFont = settingsTitleFont != nullptr ? settingsTitleFont : ImGui::GetFont();
#if defined(__ANDROID__)
		const float revealHeight = androidMenuRevealHeight(menuFont);
#else
		ImGui::PushFont(menuFont);
		const float revealHeight = ImGui::GetFrameHeight() * 1.75f;
		ImGui::PopFont();
#endif
		const ImVec2 displaySize = ImGui::GetIO().DisplaySize;
		// A locked-off bar must not intercept touches in its hidden reveal strip.
		publishMenuTouchState(false, menuVisible && isFullscreenMenuMode()
				&& config::MenuBarVisibility != static_cast<int>(config::MenuBarMode::Off),
				ImVec2(0.0f, 0.0f), ImVec2(displaySize.x, revealHeight));
		return;
	}

	// Use ImGui's native main menu bar - it handles everything automatically:
	// - Background styling from current theme (ImGuiCol_MenuBarBg)
	// - Mouse/keyboard interaction
	// - Hover effects (ImGuiCol_HeaderHovered) and dropdown menus
	// - Cross-platform native appearance
	// Theme colors are already set by applyCurrentTheme().
	ImFont* menuFont = settingsTitleFont != nullptr ? settingsTitleFont : ImGui::GetFont();
#if defined(__ANDROID__)
	const ImGuiStyle menuStyleBackup = ImGui::GetStyle();
	if (gui_state == GuiState::Main || gui_state == GuiState::SelectDisk)
		ImGui::PushFont(menuFont, uiScaled(17.f));
	else
	{
		applyAndroidMenuStyle(menuStyleBackup);
		ImGui::PushFont(menuFont, menuFont->LegacySize * androidMenuFontScale());
	}
#else
	ImGui::PushFont(menuFont, uiScaled(17.f));
#endif
	if (ImGui::BeginMainMenuBar())
	{
		menuBarHeightThisFrame = ImGui::GetWindowHeight();
		const ImVec2 menuBarMin = ImGui::GetWindowPos();
		const ImVec2 menuBarSize = ImGui::GetWindowSize();
		const ImVec2 menuBarMax(menuBarMin.x + menuBarSize.x, menuBarMin.y + menuBarSize.y);
		renderFileMenu();
		renderSystemMenu();
		renderToolsMenu();
		renderSettingsMenu();
		renderHelpMenu();
		const bool menuPopupOpen = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
		ImGui::EndMainMenuBar();
		// An open menu consumes outside taps to dismiss itself, never passing them
		// through to a virtual control behind the popup.
		publishMenuTouchState(menuPopupOpen, true, menuBarMin, menuBarMax);
	}
	else
		publishMenuTouchState(false, false);
	ImGui::PopFont();
#if defined(__ANDROID__)
	ImGui::GetStyle() = menuStyleBackup;
#endif
}

// Render File menu
void renderFileMenu()
{
	if (ImGui::BeginMenu(T("File")))
	{
		// Set ROM Directory
		if (ImGui::MenuItem(T("Set ROM Directory"), nullptr, false, true))
		{
			// Open directory selector for ROM path
			select_file_popup(T("Select ROM Directory"), [](bool cancelled, std::string selection) {
				if (!cancelled && !selection.empty())
				{
					addRomDirectory(selection);
				}
				return true;
			}, false, "");
		}

		// Rescan ROM Directory
		if (ImGui::MenuItem(T("Rescan ROM Directory"), nullptr, false, true))
		{
			rescanRomDirectory();
		}

		ImGui::Separator();

		// Load ROM
		if (ImGui::MenuItem(T("Load ROM"), nullptr, false, true))
		{
			// Open file selector for ROM
			select_file_popup(T("Select ROM File"), [](bool cancelled, std::string selection) {
				if (!cancelled && !selection.empty())
				{
					loadRomFile(selection);
				}
				return true;
			}, true, "");
		}

		ImGui::Separator();

		// Save State
		if (ImGui::MenuItem(T("Save State"), nullptr, false, ::game_started))
		{
			saveState();
		}

		// Load State
		if (ImGui::MenuItem(T("Load State"), nullptr, false, ::game_started))
		{
			loadState();
		}

#if !defined(__ANDROID__)
		ImGui::Separator();

		// Exit Emulator
		if (ImGui::MenuItem(T("Exit Emulator"), nullptr, false, true))
		{
			exitEmulator();
		}
#endif

		ImGui::EndMenu();
	}
}

// Render System menu (only visible when game is running)
void renderCardsMenu()
{
#ifdef USE_HIKARU
    const auto info = hikaru::frontend::cardReaderInfo();
    const bool inside = info.location == hikaru::CardLocation::Inside;
    const bool atSlot = info.location == hikaru::CardLocation::Slot;
    ImGui::TextUnformatted(T(inside ? "Card inside reader" : atSlot ? "Card at slot" : "No card in reader"));
    if (ImGui::MenuItem(T(atSlot ? "Take Card" : "Insert Card"), nullptr, false,
            atSlot || (info.location == hikaru::CardLocation::Hand && info.shutterOpen)))
        hikaru::frontend::cardAction();
    if (ImGui::BeginMenu(T("Card in Hand"), !inside && !atSlot)) {
        if (ImGui::MenuItem(T("None"), nullptr, info.selected.empty())) hikaru::frontend::selectCard("");
        for (const auto& name : info.cards)
            if (ImGui::MenuItem(name.c_str(), nullptr, name == info.selected)) hikaru::frontend::selectCard(name);
        ImGui::EndMenu();
    }
    if (info.cards.empty()) ImGui::TextWrapped("%s", T("New cards are issued by the game."));
    if (!info.error.empty()) ImGui::TextWrapped("%s", info.error.c_str());
#endif
}

void renderSystemMenu()
{
	if (ImGui::BeginMenu(T("System"), ::game_started))
	{
		// Pause/Resume
		if (::game_started)
		{
			if (gui_state == GuiState::Closed)
			{
				if (ImGui::MenuItem(T("Pause"), nullptr, false, true))
				{
					pauseOrResume();
				}
			}
			else
			{
				if (ImGui::MenuItem(T("Resume"), nullptr, false, true))
				{
					pauseOrResume();
				}
			}
		}

#ifdef USE_HIKARU
        if (hikaru::frontend::cardReaderAvailable() && ImGui::BeginMenu(T("Cards"))) {
            renderCardsMenu();
            ImGui::EndMenu();
        }
#endif

		// Restart
		if (ImGui::MenuItem(T("Restart"), nullptr, false, ::game_started && !gui_has_held_netplay_session()))
		{
			restartGame();
		}

		// Close Game
		if (ImGui::MenuItem(T("Close Game"), nullptr, false, ::game_started))
		{
			closeGame();
		}

		ImGui::Separator();

		// Fast Forward
		if (ImGui::MenuItem(T("Fast Forward"), nullptr, false, ::game_started))
		{
			toggleFastForward();
		}

		// Screenshot
		if (ImGui::MenuItem(T("Screenshot"), nullptr, false, ::game_started))
		{
			takeScreenshot();
		}

		ImGui::Separator();

		// Save State with submenu
		if (ImGui::BeginMenu(T("Save State"), ::game_started))
		{
			::render_save_state_slots(true);
			ImGui::EndMenu();
		}

		// Load State with submenu
		if (ImGui::BeginMenu(T("Load State"), ::game_started))
		{
			::render_save_state_slots(false);
			ImGui::EndMenu();
		}

		ImGui::Separator();

		// Cheats
		if (ImGui::MenuItem(T("Cheats"), nullptr, false, ::game_started && !settings.network.online && !settings.raHardcoreMode))
		{
			openCheats();
		}

		ImGui::EndMenu();
	}
}

// Render Tools menu
void renderToolsMenu()
{
	if (ImGui::BeginMenu(T("Tools")))
	{
		ImGui::MenuItem(T("CHD Convert"), nullptr, false, false);
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
			ImGui::SetTooltip("%s", T("CHD conversion is not available yet."));

		if (ImGui::MenuItem(T("Assembly Debugger"), nullptr, assembly_debugger::active(), assembly_debugger::available()))
			gui_open_debugger();
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !assembly_debugger::available())
			ImGui::SetTooltip("%s", settings.platform.isHikaru()
					? T("The assembly debugger cannot access Hikaru's CPUs.")
					: T("Load an offline game with hardcore mode and the GDB server disabled."));

		const bool canInspectMemory = ::game_started && !settings.content.path.empty()
				&& !settings.platform.isHikaru() && !settings.network.online && !settings.raHardcoreMode
				&& !config::GGPOEnable && !config::BattleCableEnable && !settings.naomi.multiboard;
		if (ImGui::MenuItem(T("Memory Inspector"), nullptr, false, canInspectMemory))
		{
			openCheats();
			gui_request_memory_inspector();
		}

		// Custom Boxart
		if (ImGui::MenuItem(T("Custom Boxart"), nullptr, false, true))
		{
			openCustomBoxartSettings();
		}

#if defined(_WIN32) && !defined(TARGET_UWP)
		ImGui::Separator();
		const bool showDevTools = config::EnableAchievements.get()
			&& config::AchievementsUseRAIntegration.get()
			&& achievements::isDevToolsSupported();
		std::vector<achievements::DevToolsMenuItem> devToolsMenu;
		if (showDevTools)
			devToolsMenu = achievements::getDevToolsMenu();
		if (ImGui::BeginMenu(T("RetroAchievements Dev Tools"), showDevTools && !devToolsMenu.empty()))
		{
			for (const achievements::DevToolsMenuItem& item : devToolsMenu)
			{
				if (item.id == 0)
					ImGui::Separator();
				else if (ImGui::MenuItem(item.label.c_str(), nullptr, item.checked, item.enabled))
					achievements::activateDevToolsMenuItem(item.id);
			}
			ImGui::EndMenu();
		}
#endif

		ImGui::EndMenu();
	}
}

// Render Settings menu
void renderSettingsMenu()
{
	if (ImGui::BeginMenu(T("Settings")))
	{
		// General
		if (ImGui::MenuItem(T("General"), nullptr, false, true))
		{
			openGeneralSettings();
		}

		// Library
		if (ImGui::MenuItem(T("Library"), nullptr, false, true))
		{
			openLibrarySettings();
		}

		// Video
		if (ImGui::MenuItem(T("Video"), nullptr, false, true))
		{
			openVideoSettings();
		}

		if (ImGui::MenuItem(T("Shader")))
		{
			openShaderSettings();
		}

		if (ImGui::MenuItem(T("On Screen Display"), nullptr, false, true))
		{
			openOnScreenDisplaySettings();
		}

		// Audio
		if (ImGui::MenuItem(T("Audio"), nullptr, false, true))
		{
			openAudioSettings();
		}

		// Controls
		if (ImGui::MenuItem(T("Controls"), nullptr, false, true))
		{
			openControlsSettings();
		}

		// Network
		if (ImGui::MenuItem(T("Network"), nullptr, false, true))
		{
			openNetworkSettings();
		}

		// Advanced
		if (ImGui::MenuItem(T("Advanced"), nullptr, false, true))
		{
			openAdvancedSettings();
		}

		ImGui::EndMenu();
	}
}

// Render Help menu
void renderHelpMenu()
{
	if (ImGui::BeginMenu(T("Help")))
	{
		const bool canOpenLinks = ImGui::GetPlatformIO().Platform_OpenInShellFn != nullptr;
		if (ImGui::MenuItem(T("Discord"), nullptr, false, canOpenLinks))
		{
			if (!openUrlInShell("https://discord.gg/8s8Ecc2BxR"))
				WARN_LOG(COMMON, "Unable to open Discord URL from Help menu");
		}
		if (!canOpenLinks && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
			ImGui::SetTooltip("%s", T("Opening links is not supported on this platform."));

		if (ImGui::MenuItem(T("Report Bug"), nullptr, false, canOpenLinks))
		{
			if (!openUrlInShell("https://github.com/nexus382/Hollycast/issues/new/choose"))
				WARN_LOG(COMMON, "Unable to open bug report URL from Help menu");
		}
		if (!canOpenLinks && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
			ImGui::SetTooltip("%s", T("Opening links is not supported on this platform."));

		ImGui::Separator();

		if (ImGui::MenuItem(T("Check for Updates")))
			app_updates::open();

		ImGui::Separator();

		if (ImGui::MenuItem(T("About Hollycast"), nullptr, false, true))
		{
			openAboutSettings();
		}

		ImGui::EndMenu();
	}
}

// Menu visibility control
// Shows or hides the menu bar programmatically
void setMenuVisible(bool visible)
{
	menuVisible = visible;
}

// Toggle menu visibility
// Useful for keyboard shortcuts (e.g., Alt key)
void toggleMenuVisibility()
{
	menuVisible = !menuVisible;
}

// Check if menu bar is currently visible
bool isMenuBarVisible()
{
	return menuVisible;
}

float mainMenuBarHeight()
{
	return menuBarHeightThisFrame;
}

bool isTouchTarget(float x, float y)
{
#if defined(__ANDROID__)
	const std::lock_guard<std::mutex> lock(menuTouchStateMutex);
	if (menuTouchState.captureAllTouches)
		return true;
	if (!menuTouchState.hasTouchArea)
		return false;
	return x >= menuTouchState.touchAreaMin.x && x < menuTouchState.touchAreaMax.x
			&& y >= menuTouchState.touchAreaMin.y && y < menuTouchState.touchAreaMax.y;
#else
	return false;
#endif
}

// Initialize menu system
// Called during GUI initialization to set up menu state
void initialize()
{
	menuVisible = true;
	menuBarVisibleThisFrame = true;
	touchMenuVisibleUntil = 0.0;
	publishMenuTouchState(false, false);
}

// Cleanup menu system
// Called during GUI shutdown to release resources
void shutdown()
{
	publishMenuTouchState(false, false);
}

} // namespace GuiMenu
