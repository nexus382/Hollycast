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
#include "gui.h"
#include "gui_debugger.h"
#include "rewind.h"
#include "debug/assembly_debugger.h"
#include "debug/gdb_server.h"
#include "app_updater.h"
#include "gui_dcnet.h"
#ifdef HOLLYCAST_HAVE_REMOTE_PLAY
#include "remoteplay/remote_play.h"
#endif
#include "audio/ui_sound.h"
#include "custom_theme.h"
#include "rend/osd.h"
#include "rend/stereo_sbs.h"
#include "cfg/cfg.h"
#include "log/LogManager.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_stdlib.h"
#include "network/net_handshake.h"
#include "network/netservice.h"
#include "network/ggpo.h"
#include "ggpo_lobby.h"
#ifdef HOLLYCAST_HAVE_WEBRTC
#include "network/ggpo_room.h"
#endif
#include "network/ice.h"
#include "input/gamepad_device.h"
#include "test_harness.h"
#include "input/keyboard_device.h"
#include "input/mouse.h"
#include "readiness.h"
#include "setup_checklist_popup.h"
#include "exit_save_prompt.h"
#include "library.h"
#include "library_savestates.h"
#include "library_media.h"
#include "gui_util.h"
#include "save_transfer.h"
#include "vmu_editor/manager.h"
#include "gui_font.h"
#include "imgread/common.h"
#include "imgread/disc_image.h"
#include "emulator.h"
#include "cheats.h"
#include "wsi/context.h"
#ifdef USE_HIKARU
#include "hw/hikaru/roms.h"
#include "hw/hikaru/frontend.h"
#endif
#include "mainui.h"
#include "lua/lua.h"
#include "gui_chat.h"
#include "imgui_driver.h"
#if FC_PROFILER
#include "implot.h"
#endif
#include "boxart/boxart.h"
#include "boxart/screenscraper.h"
#include "theme_library.h"
#include "theme_browser.h"
#include <set>
#include "boxart/vmu_icon.h"
#include "profiler/fc_profiler.h"
#include "hw/naomi/card_reader.h"
#include "oslib/resources.h"
#include "oslib/oslib.h"
#include "achievements/achievements.h"
#include "gui_achievements.h"
#include "IconsFontAwesome6.h"
#include <stb_image_write.h>
#include <stb_image.h>
#include "hw/pvr/Renderer_if.h"
#include "rend/CustomTexture.h"
#include "hw/mem/addrspace.h"
#include "hw/maple/maple_if.h"
#if defined(USE_SDL)
#include "sdl/sdl.h"
#endif
#include "vgamepad.h"
#include "settings.h"
#include "settings_new.h"
#include "graphics_compare.h"
#ifndef LIBRETRO
#include "rend/postprocess/shader_chain.h"
#endif
#include "oslib/i18n.h"
#include "gui_font.h"
using namespace i18n;
#include "gui_menu.h"
#include "performance_overlay.h"
#include <nowide/cstdio.hpp>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif
#include <mutex>
#include <map>
#include <condition_variable>
#include <algorithm>
#include <array>
#include <cctype>
#include <utility>
#include <tuple>
#include <atomic>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

bool game_started;

int insetLeft, insetRight, insetTop, insetBottom;
std::unique_ptr<ImGuiDriver> imguiDriver;

ImVec2 ImGuiDriver::getDisplaySize() const
{
	const int width = settings.display.width;
	const int height = settings.display.height;
	if (!stereoMenu)
		return {static_cast<float>(width), static_cast<float>(height)};

	const Rect canvas = stereo_sbs::menuRectangle(0, width, height);
	const auto logicalSize = stereo_sbs::overlaySize(canvas, width, height);
	return {static_cast<float>(logicalSize.x), static_cast<float>(logicalSize.y)};
}

ImVec2 ImGuiDriver::mapPointerPosition(ImVec2 position) const
{
	if (!stereoMenu)
		return position;

	const ImVec2 size = getDisplaySize();
	for (unsigned eye = 0; eye < 2; ++eye)
	{
		const Rect rect = stereo_sbs::menuRectangle(eye, settings.display.width, settings.display.height);
		const float x = position.x - rect.origin.x;
		const float y = position.y - rect.origin.y;
		if (x >= 0.f && x < rect.size.x && y >= 0.f && y < rect.size.y)
			return {x * size.x / rect.size.x, y * size.y / rect.size.y};
	}
	return {-FLT_MAX, -FLT_MAX};
}

void ImGuiDriver::renderMenuDrawData(ImDrawData* drawData, void (*draw)(ImDrawData*))
{
	if (!stereoMenu)
	{
		draw(drawData);
		return;
	}

	const ImVec2 size = drawData->DisplaySize;
	if (size.x < 1.f || size.y < 1.f)
		return;

	// Keep one logical ImGui frame and one backend upload for both eyes.
	ImDrawData stereoData;
	stereoData.Valid = drawData->Valid;
	stereoData.DisplayPos = drawData->DisplayPos;
	stereoData.DisplaySize = {static_cast<float>(settings.display.width), static_cast<float>(settings.display.height)};
	stereoData.FramebufferScale = drawData->FramebufferScale;
	stereoData.OwnerViewport = drawData->OwnerViewport;
	stereoData.Textures = drawData->Textures;

	auto deleteList = [](ImDrawList* list) { IM_DELETE(list); };
	std::vector<std::unique_ptr<ImDrawList, decltype(deleteList)>> lists;
	lists.reserve(drawData->CmdLists.Size * 2);
	const ImVec2 origin = drawData->DisplayPos;
	for (unsigned eye = 0; eye < 2; ++eye)
	{
		const Rect rect = stereo_sbs::menuRectangle(eye, settings.display.width, settings.display.height);
		const ImVec2 scale(rect.size.x / size.x, rect.size.y / size.y);
		const ImVec2 offset(origin.x + rect.origin.x, origin.y + rect.origin.y);
		for (const ImDrawList* source : drawData->CmdLists)
		{
			std::unique_ptr<ImDrawList, decltype(deleteList)> list(source->CloneOutput(), deleteList);
			for (ImDrawVert& vertex : list->VtxBuffer)
			{
				vertex.pos.x = offset.x + (vertex.pos.x - origin.x) * scale.x;
				vertex.pos.y = offset.y + (vertex.pos.y - origin.y) * scale.y;
			}
			for (ImDrawCmd& command : list->CmdBuffer)
			{
				ImVec4& clip = command.ClipRect;
				clip.x = offset.x + std::clamp(clip.x - origin.x, 0.f, size.x) * scale.x;
				clip.y = offset.y + std::clamp(clip.y - origin.y, 0.f, size.y) * scale.y;
				clip.z = offset.x + std::clamp(clip.z - origin.x, 0.f, size.x) * scale.x;
				clip.w = offset.y + std::clamp(clip.w - origin.y, 0.f, size.y) * scale.y;
			}
			// CloneOutput copies completed draw buffers without the builder state
			// that AddDrawList expects. The source was validated by ImGui::Render.
			stereoData.CmdLists.push_back(list.get());
			stereoData.CmdListsCount++;
			stereoData.TotalVtxCount += list->VtxBuffer.Size;
			stereoData.TotalIdxCount += list->IdxBuffer.Size;
			lists.push_back(std::move(list));
		}
	}
	draw(&stereoData);
}
static bool styleReloadRequested;

static bool inited = false;
static bool launchScreenPending = true;
static SetupChecklistLifecycle setupChecklist;
GuiState gui_state = GuiState::Main;
static bool commandLineStart;
static library::LaunchMode libraryLaunchMode = library::LaunchMode::Default;
static std::string libraryResumeStatePath;
struct PendingRackLaunch
{
	themes::RackCaseAnimation visual;
	std::string layoutKey, itemId, path, title, statePath;
	double started = 0;
	bool fromContextMenu = false, resume = false;
};
static std::optional<PendingRackLaunch> pendingRackLaunch;
// Android storage callbacks can invalidate this cache off the render thread.
static std::atomic<bool> librarySavestateCacheInvalidated{false};
std::string launchOnExitUri;
struct MouseButtonEdge
{
	ImVec2 position;
	int button;
	bool pressed;
	bool touchscreen;
	u64 receivedMs;
};

struct PadButtonEdge
{
	ImGuiKey key;
	bool pressed;
	u64 receivedMs;
};

static constexpr struct {
	u32 button;
	ImGuiKey key;
} menuPadBindings[] = {
	{DC_BTN_B, ImGuiKey_GamepadFaceRight},
	{DC_BTN_Y, ImGuiKey_GamepadFaceUp},
	{DC_BTN_A, ImGuiKey_GamepadFaceDown},
	{DC_DPAD_LEFT, ImGuiKey_GamepadDpadLeft},
	{DC_DPAD_RIGHT, ImGuiKey_GamepadDpadRight},
	{DC_DPAD_UP, ImGuiKey_GamepadDpadUp},
	{DC_DPAD_DOWN, ImGuiKey_GamepadDpadDown},
};

static std::mutex menuInputMutex;
static std::condition_variable menuInputReady;
static bool menuInputPending;
static u32 heldPadButtons;
static u32 suppressedPadButtons;
static std::vector<PadButtonEdge> padButtonEdges;
static ImVec2 mousePosition;
static u32 mouseButtons;
static u32 suppressedMouseButtons;
static float mouseWheel;
static bool mouseInputTouchscreen;
static bool menuInputOpen = true;
static bool discardMenuEdges;
static bool cancelMouseInput;
static std::vector<MouseButtonEdge> mouseButtonEdges;
static bool mouseTouchscreen;
#ifdef HOLLYCAST_HAVE_STEREO_SBS
static std::atomic<bool> stereoPointerVisible;

bool gui_uses_stereo_pointer()
{
	return stereoPointerVisible.load(std::memory_order_relaxed);
}
#endif
static std::atomic<bool> settingsTouchInputActive{false};
static std::string error_msg;
static bool error_msg_shown;
static bool launch_error_help = false;
static std::string osd_message;
static u64 osd_message_end;
static std::mutex osd_message_mutex;
static void (*showOnScreenKeyboard)(bool show);
static bool keysUpNextFrame[512];
bool uiUserScaleUpdated;
static float appliedUserUiScale = 1.f;
static bool clearActiveIdNextFrame;
bool showExitSaveDialog = false;
static bool showAutoLoadDialog = false;
enum class ExitSaveDialogAction { ReturnToLibrary, ExitEmulator, RestartGame };
static ExitSaveDialogAction exitSaveDialogAction = ExitSaveDialogAction::ReturnToLibrary;
enum class PendingRestart { Idle, Suspended, Save, Discard };
static std::atomic<PendingRestart> pendingRestart{PendingRestart::Idle};

GameScanner scanner;
static BackgroundGameLoader gameLoader;
static LibrarySavestateCache librarySavestateCache;
// The selected slot must not wait behind an inventory of the whole library.
static LibrarySavestateCache pauseSlotCache;
static std::atomic<bool> refreshPauseSlot{true};
static std::future<bool> networkStatus;
static Boxart boxart;

static library::MediaBatch libraryMediaBatch;
static bool libraryMediaRefreshPending = false;
static bool libraryMediaRetryPending = false;
static bool libraryStateThumbnailCacheInvalidated = false;

static u32 requiredLibraryMedia(const themes::Theme* theme, const themes::Layout* layout)
{
	return theme && layout
		? themes::requiredMedia(*theme, *layout, themes::iconArtworkSource(config::ThemeIconMedia.get()))
		: artwork::basicMedia;
}

static void rebuildLibraryMedia(u32 automaticMedia, const std::string& label,
		u32 manualMedia = 0, bool retryUnavailable = false);

static void refreshLibraryMedia(bool retryUnavailable = false)
{
	const auto* theme = themes::current();
	rebuildLibraryMedia(requiredLibraryMedia(theme, themes::currentLayout()),
			theme ? theme->name : T("Basic library media"), 0, retryUnavailable);
}

static void advanceLibrarySavestates()
{
	static bool cacheInitialized = false;
	static hostfs::SavestateFolders cachedFolders;
	static u64 scanGeneration = std::numeric_limits<u64>::max();
	const auto folders = hostfs::getSavestateFolders();
	const bool invalidated = librarySavestateCacheInvalidated.exchange(false);
	if (!cacheInitialized || invalidated
			|| folders.custom != cachedFolders.custom || folders.data != cachedFolders.data)
	{
		cachedFolders = folders;
		librarySavestateCache.reset([folders](const std::string& path, const std::string& fileName) {
			return dc_getLatestStateForGame(path, fileName, folders);
		});
		libraryStateThumbnailCacheInvalidated = true;
		cacheInitialized = true;
	}

	{
		std::lock_guard<std::mutex> lock(scanner.get_mutex());
		const u64 currentGeneration = scanner.get_generation();
		if (scanGeneration != currentGeneration)
		{
			const auto& games = scanner.get_game_list();
			std::vector<LibrarySavestateCache::ScanRequest> requests;
			requests.reserve(games.size());
			for (const GameMedia& game : games)
				requests.push_back({game.path, game.fileName, game.device});
			librarySavestateCache.setScanGames(std::move(requests));
			scanGeneration = currentGeneration;
		}
	}
	librarySavestateCache.advance();
}

static void updateLibraryMediaProgress()
{
	if (libraryMediaRefreshPending)
	{
		boxart.startFetch();
		if (boxart.refreshPending())
			return;
		libraryMediaRefreshPending = false;
		// Inventory the reviewed database only after its background reset is published.
		const bool retryUnavailable = libraryMediaRetryPending;
		libraryMediaRetryPending = false;
		refreshLibraryMedia(retryUnavailable);
	}
	auto& batch = libraryMediaBatch;
	const bool enabled = config::FetchBoxart
		&& config::BoxartSourceMode.get() != static_cast<int>(BoxartSourceMode::PhysicalMediaOnly);
	boxart.setMediaBatchPending(enabled && !batch.checked && !batch.games.empty());
	if (!enabled || batch.games.empty() || (batch.checked && !batch.progress.pending)
		|| ImGui::GetTime() < batch.nextCheck || !boxart.customMediaReady()) return;
	const auto advanced = batch.advance(boxart);
	if (advanced.notifyPending)
	{
		os_notify(T("Downloading library media"), 6000, batch.label.c_str());
	}
	if (advanced.completedPass)
	{
		boxart.setMediaBatchPending(false);
		batch.nextCheck = ImGui::GetTime() + 0.5;
		if (batch.progress.pending) batch.finishedAt = 0;
		if (!batch.progress.pending && batch.finishedAt == 0) batch.finishedAt = ImGui::GetTime();
	}
}

static Chat chat;
static std::recursive_mutex guiMutex;
static std::string heldNetplayPath;
#ifdef USE_GGPO
static GgpoLobby netplayLobby;
#endif
static bool openingHeldNetplayLibrary;
using LockGuard = std::lock_guard<std::recursive_mutex>;

static Toast toast;
static std::atomic<bool> cheatAvailabilityPending{false};
static std::mutex uiTasksMutex;
static std::multimap<std::chrono::steady_clock::time_point, std::function<void()>> uiTasks;

static constexpr float GAME_INFO_LONG_PRESS_SECONDS = 3.f;
static bool resetLibraryGameInfoHoverState;
struct LibraryLongPressState
{
	std::string gameId;
	GameMedia game;
	float startTime = 0.f;
	bool tracking = false;
	bool opened = false;
};
static LibraryLongPressState libraryLongPress;
static GameMedia selectedGameForInfo;
static bool touchedLibraryItemThisFrame = false;

static void emuEventCallback(Event event, void *)
{
	switch (event)
	{
	case Event::Resume:
		performance_overlay::reset();
		boxart.resumePlaytime();
		game_started = true;
		vgamepad::startGame();
		break;
	case Event::DiskChange:
	case Event::LoadState:
		graphics_compare::invalidate();
		break;
	case Event::Start:
		graphics_compare::invalidate();
		cheatAvailabilityPending = !settings.content.gameId.empty();
#ifdef HOLLYCAST_HAVE_REMOTE_PLAY
		// Loading a title can replace the global controller with a per-game device.
		gui_runOnUiThread([] {
			const auto phone = remoteplay::phoneServerStatus();
			if (phone.running && (!settings.platform.isConsole()
					|| remoteplay::phoneControllerForPort(phone.phonePort) != phone.phoneController))
				remoteplay::phoneServerStop();
		});
#endif
		SettingsNew::stopTextureFilterLiveTune();
		SettingsNew::closeShaderLiveTune();
		// Renderer contexts can outlive a title, even when the shader paths match.
		postprocess::requestShaderChainReload();
		performance_overlay::reset();
		boxart.startPlaytime(settings.platform.system == DC_PLATFORM_DREAMCAST ? settings.content.gameId : "", settings.content.path);
		markLibraryGameBooted(settings.content.gameId, settings.content.path);
		GamepadDevice::load_system_mappings();
		break;
	case Event::Terminate:
	{
		graphics_compare::invalidate();
		cheatAvailabilityPending = false;
		auto restart = pendingRestart.load();
		if (restart == PendingRestart::Save || restart == PendingRestart::Discard)
			pendingRestart.compare_exchange_strong(restart, PendingRestart::Idle);
		SettingsNew::stopTextureFilterLiveTune();
		performance_overlay::reset();
		boxart.checkpointPlaytime(true);
		GamepadDevice::load_system_mappings();
		game_started = false;
		SettingsNew::closeShaderLiveTune();
		postprocess::requestShaderChainReload();
		break;
	}
	case Event::Pause:
		performance_overlay::reset();
		boxart.checkpointPlaytime(true);
		break;
	case Event::VBlank:
		// VBlank checkpoints playtime without restarting the OSD sample interval.
		boxart.checkpointPlaytime(false);
		break;
	default:
		break;
	}
}

static void clearThumbnailCache();
#ifdef TARGET_MAC
static std::optional<bool> saveStatePopup;
static void renderSaveStatePopup();
#endif

#ifdef __ANDROID__
void androidInstallImGuiClipboard();
#endif

void gui_init()
{
	DEBUG_LOG(COMMON, "gui_init() called");
	if (inited)
		return;
	inited = true;
	launchScreenPending = true;

	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
#ifdef __ANDROID__
	androidInstallImGuiClipboard();
#endif
#if FC_PROFILER
	ImPlot::CreateContext();
#endif
	ImGuiIO& io = ImGui::GetIO();
	io.BackendFlags |= ImGuiBackendFlags_HasGamepad;

	io.IniFilename = nullptr;

	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;  // Enable Keyboard Controls
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;   // Enable Gamepad Controls

    EventManager::listen(Event::Resume, emuEventCallback);
	EventManager::listen(Event::Pause, emuEventCallback);
    EventManager::listen(Event::Start, emuEventCallback);
	EventManager::listen(Event::Terminate, emuEventCallback);
	EventManager::listen(Event::DiskChange, emuEventCallback);
	EventManager::listen(Event::LoadState, emuEventCallback);
	EventManager::listen(Event::VBlank, emuEventCallback);
    ggpo::receiveChatMessages([](int playerNum, const std::string& msg) { chat.receive(playerNum, msg); });

#ifdef TARGET_UWP
	{
		// Detect when the on-screen keyboard is hidden and clear the text input widget id to validate the edit.
		// Otherwise the user will cancel the edit if he presses B, and must press A in the case of multi-line inputs.
		using namespace Windows::UI::ViewManagement;
		InputPane^ inputPane = InputPane::GetForCurrentView();
		if (inputPane)
		{
			inputPane->Hiding += ref new Windows::Foundation::TypedEventHandler<InputPane^, InputPaneVisibilityEventArgs^>(
				[](InputPane^, InputPaneVisibilityEventArgs^)
				{
					clearActiveIdNextFrame = true;
				});
		}
	}
#endif
}

static ImGuiKey keycodeToImGuiKey(u8 keycode)
{
	switch (keycode)
	{
		case 0x2B: return ImGuiKey_Tab;
		case 0x50: return ImGuiKey_LeftArrow;
		case 0x4F: return ImGuiKey_RightArrow;
		case 0x52: return ImGuiKey_UpArrow;
		case 0x51: return ImGuiKey_DownArrow;
		case 0x4B: return ImGuiKey_PageUp;
		case 0x4E: return ImGuiKey_PageDown;
		case 0x4A: return ImGuiKey_Home;
		case 0x4D: return ImGuiKey_End;
		case 0x49: return ImGuiKey_Insert;
		case 0x4C: return ImGuiKey_Delete;
		case 0x2A: return ImGuiKey_Backspace;
		case 0x2C: return ImGuiKey_Space;
		case 0x28: return ImGuiKey_Enter;
		case 0x29: return ImGuiKey_Escape;
		case 0x04: return ImGuiKey_A;
		case 0x06: return ImGuiKey_C;
		case 0x19: return ImGuiKey_V;
		case 0x1B: return ImGuiKey_X;
		case 0x1C: return ImGuiKey_Y;
		case 0x1D: return ImGuiKey_Z;
		case 0xE0:
		case 0xE4:
			return ImGuiMod_Ctrl;
		case 0xE1:
		case 0xE5:
			return ImGuiMod_Shift;
		case 0xE3:
		case 0xE7:
			return ImGuiMod_Super;
		default: return ImGuiKey_None;
	}
}

void gui_updateStyle()
{
	static float uiScale;
	const bool forceReload = styleReloadRequested;
	styleReloadRequested = false;

	verify(inited);

#if !defined(TARGET_UWP) && !defined(__SWITCH__)
	const float dpiScale = std::max(1.f, settings.display.dpi / 100.f * 0.75f);
#if defined(__APPLE__) && !defined(TARGET_IPHONE)
	if (settings.display.pointScale > 1.f)
		// Match macOS point scaling for HiDPI modes.
		settings.display.uiScale = std::max(settings.display.pointScale, dpiScale);
	else
		// Dense 1x modes get only a small physical-DPI boost.
		settings.display.uiScale = 1.f + (dpiScale - 1.f) * 0.15f;
#else
	settings.display.uiScale = dpiScale;
#endif
   	// Limit scaling on small low-res screens
    if (settings.display.width <= 640 || settings.display.height <= 480)
    	settings.display.uiScale = std::min(1.2f, settings.display.uiScale);
#endif
	appliedUserUiScale = std::max(0.01f, config::UIScaling.get() / 100.f);
    settings.display.uiScale *= uiUserScale();
	if (!forceReload && settings.display.uiScale == uiScale && ImGui::GetIO().Fonts->IsBuilt())
		return;
	uiScale = settings.display.uiScale;

	// The theme applies metrics at the current DPI, including on live switches.
	applyCurrentTheme();
	ImguiFileTexture::clearThemeImageFailures();

	gui_loadFonts();

	NOTICE_LOG(RENDERER, "Screen DPI is %.0f, size %d x %d. Scaling by %.2f", settings.display.dpi, settings.display.width, settings.display.height, settings.display.uiScale);
	vgamepad::applyUiScale();
}

void gui_requestStyleReload() { styleReloadRequested = true; }

void gui_keyboard_input(u32 wc)
{
	if (test_harness::controllerInputOwned())
		return;
	ImGuiIO& io = ImGui::GetIO();
	if (io.WantCaptureKeyboard)
		io.AddInputCharacter(wc);
}

void gui_keyboard_inputUTF8(const std::string& s)
{
	if (test_harness::controllerInputOwned())
		return;
	ImGuiIO& io = ImGui::GetIO();
	if (io.WantCaptureKeyboard)
		io.AddInputCharactersUTF8(s.c_str());
}

void gui_keyboard_key(u8 keyCode, bool pressed)
{
	if (test_harness::controllerInputOwned())
		return;
#ifndef LIBRETRO
	postprocess::setShaderHostKey(keyCode, pressed);
#endif
	if (!inited)
		return;
	ImGuiKey key = keycodeToImGuiKey(keyCode);
	if (key == ImGuiKey_None)
		return;
	if (!pressed && ImGui::IsKeyDown(key))
	{
		keysUpNextFrame[keyCode] = true;
		return;
	}
	ImGuiIO& io = ImGui::GetIO();
	io.AddKeyEvent(key, pressed);
}

bool gui_keyboard_captured() {
	ImGuiIO& io = ImGui::GetIO();
	return io.WantCaptureKeyboard;
}

bool gui_mouse_captured() {
	ImGuiIO& io = ImGui::GetIO();
	return io.WantCaptureMouse;
}

void gui_wait_for_menu_input(std::chrono::steady_clock::time_point deadline)
{
#if defined(_WIN32) && !defined(TARGET_UWP)
	// Native window messages are dispatched by os_DoEvents on this same thread.
	const auto remaining = deadline - std::chrono::steady_clock::now();
	if (remaining > std::chrono::steady_clock::duration::zero())
		MsgWaitForMultipleObjectsEx(0, nullptr, static_cast<DWORD>(std::chrono::ceil<std::chrono::milliseconds>(remaining).count()),
				QS_KEY | QS_MOUSEBUTTON, MWMO_INPUTAVAILABLE);
	return;
#elif defined(USE_SDL)
	// SDL pumps input on this thread. A null event leaves it queued for input_sdl_handle.
	if (SDL_WasInit(SDL_INIT_VIDEO))
	{
		const auto remaining = deadline - std::chrono::steady_clock::now();
		if (remaining <= std::chrono::steady_clock::duration::zero()
				|| !SDL_WaitEventTimeout(nullptr, static_cast<int>(std::chrono::ceil<std::chrono::milliseconds>(remaining).count())))
			return;
		// Motion and noisy axes must not uncap menu rendering.
		if (SDL_HasEvents(SDL_KEYDOWN, SDL_KEYUP) || SDL_HasEvents(SDL_MOUSEBUTTONDOWN, SDL_MOUSEWHEEL)
				|| SDL_HasEvents(SDL_JOYHATMOTION, SDL_JOYBUTTONUP) || SDL_HasEvents(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLERBUTTONUP)
				|| SDL_HasEvents(SDL_FINGERDOWN, SDL_FINGERUP) || SDL_HasEvent(SDL_QUIT))
			return;
	}
#endif
	std::unique_lock lock(menuInputMutex);
	menuInputReady.wait_until(lock, deadline, [] { return menuInputPending || !menuInputOpen; });
}

// Call with the input lock held. A press can arrive during presentation, before the wait starts.
static void wakeMenu()
{
	menuInputPending = true;
	menuInputReady.notify_one();
}

void gui_gamepad_button(u32 button, bool pressed)
{
	for (const auto& binding : menuPadBindings)
	{
		if (binding.button != button)
			continue;
		std::lock_guard lock(menuInputMutex);
		// The Android input thread may run between two frames. Sample held state
		// under the same lock as the queue, independently of the emulated pad.
		if (((heldPadButtons & button) != 0) == pressed)
			return;
		if (pressed)
			heldPadButtons |= button;
		else
			heldPadButtons &= ~button;
		if (menuInputOpen && !(suppressedPadButtons & button))
		{
			padButtonEdges.push_back({binding.key, pressed, getTimeMs()});
			wakeMenu();
		}
		if (!pressed)
			suppressedPadButtons &= ~button;
		break;
	}
}

void gui_set_mouse_position(int x, int y, bool touchscreen, bool harnessInput)
{
	// Keep desktop activity outside disposable native sessions. The harness
	// marks its own UI events explicitly; ordinary builds accept normal input.
	if (test_harness::controllerInputOwned() && !harnessInput)
		return;
	// Native UI observations already use the framebuffer coordinates ImGui consumes.
	const float scale = harnessInput ? 1.f : settings.display.pointScale;
	std::lock_guard lock(menuInputMutex);
	mousePosition = {std::round(x * scale), std::round(y * scale)};
	mouseInputTouchscreen = touchscreen;
	if (touchscreen && (mouseButtons & ~suppressedMouseButtons & 1) != 0
			&& settingsTouchInputActive.load(std::memory_order_relaxed))
		queueSettingsTouchSample(mousePosition, true);
#ifndef LIBRETRO
	postprocess::setShaderHostMouse(mousePosition.x, mousePosition.y, mouseButtons);
#endif
}

bool gui_is_menu_touch_target(float x, float y)
{
	// Reuse Android's gesture capture so virtual controls never consume panel taps.
	return SettingsNew::liveTuneActive()
			|| (!ggpo::sessionHeldForLibrary()
					&& (ggpo::reconnectSecondsRemaining() >= 0 || ggpo::reconnectUnpauseSecondsRemaining() >= 0))
			|| GuiMenu::isTouchTarget(std::round(x * settings.display.pointScale),
			std::round(y * settings.display.pointScale));
}

void gui_set_mouse_button(int button, bool pressed, bool touchscreen, bool harnessInput)
{
	if (test_harness::controllerInputOwned() && !harnessInput)
		return;
	if (button < 0 || button >= 32)
		return;
	std::lock_guard lock(menuInputMutex);
	const u32 mask = 1u << button;
	const bool settingsTouch = touchscreen && button == 0 && settingsTouchInputActive.load(std::memory_order_relaxed);
	if (menuInputOpen && button <= 3 && (suppressedMouseButtons & mask) == 0
			&& ((mouseButtons & mask) != 0) != pressed)
	{
		// Settings has a separate gesture queue to distinguish taps from scrolling.
		if (settingsTouch)
			queueSettingsTouchSample(mousePosition, pressed);
		else
			mouseButtonEdges.push_back({mousePosition, button, pressed, touchscreen, getTimeMs()});
		wakeMenu();
	}
	if (pressed)
		mouseButtons |= mask;
	else
	{
		mouseButtons &= ~mask;
		suppressedMouseButtons &= ~mask;
	}
	mouseInputTouchscreen = touchscreen;
#ifndef LIBRETRO
	postprocess::setShaderHostMouse(mousePosition.x, mousePosition.y, mouseButtons);
#endif
}

void gui_set_mouse_wheel(float delta) {
	if (test_harness::controllerInputOwned())
		return;
	std::lock_guard lock(menuInputMutex);
	mouseWheel += delta;
	if (menuInputOpen)
		wakeMenu();
#ifndef LIBRETRO
	postprocess::setShaderHostMouse(mousePosition.x, mousePosition.y, mouseButtons, delta);
#endif
	mouseInputTouchscreen = false;
}

void gui_cancel_mouse_input()
{
	if (test_harness::controllerInputOwned())
		return;
	std::lock_guard lock(menuInputMutex);
	mouseButtonEdges.clear();
	mousePosition = {-1.f, -1.f};
	mouseButtons = suppressedMouseButtons = 0;
	mouseWheel = 0.f;
	mouseInputTouchscreen = false;
	cancelMouseInput = true;
#ifndef LIBRETRO
	postprocess::setShaderHostMouse(mousePosition.x, mousePosition.y, mouseButtons);
#endif
}

// Limit diagnostics to the pause menu. Never trace typed input or library contents.
static bool tracePauseInput()
{
	const auto logger = LogManager::GetInstance();
	return gui_state == GuiState::Commands && logger && logger->IsListenerEnabled(LogListener::FILE_LISTENER);
}

static void gui_newFrame()
{
	imguiDriver->newFrame();
	ImGui::GetIO().DisplaySize = imguiDriver->getDisplaySize();

	ImGuiIO& io = ImGui::GetIO();

	ImVec2 position;
	u32 buttons;
	float wheel = 0.f;
	bool discardEdges, cancelInput;
	std::vector<MouseButtonEdge> edges;
	std::vector<PadButtonEdge> padEdges;
	u32 padButtons;
	{
		std::lock_guard lock(menuInputMutex);
		position = mousePosition;
		mouseTouchscreen = mouseInputTouchscreen;
		buttons = mouseButtons & ~suppressedMouseButtons;
		padButtons = heldPadButtons & ~suppressedPadButtons;
		padEdges.swap(padButtonEdges);
		menuInputPending = false;
		if (io.WantCaptureMouse)
			wheel = std::exchange(mouseWheel, 0.f);
		discardEdges = std::exchange(discardMenuEdges, false);
		cancelInput = std::exchange(cancelMouseInput, false);
		edges.swap(mouseButtonEdges);
	}

	if (discardEdges || cancelInput)
	{
		// ImGui can still hold button events trickled from the previous frame.
		// Cancel held buttons without sending a release that could activate a widget.
		auto& queue = GImGui->InputEventsQueue;
		if (!queue.empty())
		{
			const auto end = std::remove_if(queue.begin(), queue.end(), [discardEdges](const ImGuiInputEvent& event) {
				return event.Type == ImGuiInputEventType_MouseButton || event.Type == ImGuiInputEventType_MousePos
						|| event.Type == ImGuiInputEventType_MouseWheel
						|| (discardEdges && event.Type == ImGuiInputEventType_Key && ImGui::IsGamepadKey(event.Key.Key));
			});
			if (end != queue.end())
				queue.erase(end, queue.end());
		}
		if (GImGui->ActiveIdSource == ImGuiInputSource_Mouse && ImGui::IsAnyMouseDown())
			ImGui::ClearActiveID();
		io.ClearInputMouse();
		io.MouseCtrlLeftAsRightClick = false;
	}

	const auto mapPosition = [&](const ImVec2& point) {
		return point.x >= 0 && point.x < settings.display.width && point.y >= 0 && point.y < settings.display.height
				? imguiDriver->mapPointerPosition(point) : ImVec2(-FLT_MAX, -FLT_MAX);
	};
	// Trace on the render thread after releasing the input lock. ImGui may
	// spread multiple presses from this batch across subsequent frames.
	if ((!edges.empty() || !padEdges.empty()) && tracePauseInput())
	{
		const u64 now = getTimeMs();
		const int frame = ImGui::GetFrameCount() + 1;
		for (const auto& edge : edges)
			NOTICE_LOG(INPUT, "[MenuInput] queued frame=%d %s button=%d down=%d x=%.0f y=%.0f age_ms=%u",
					frame, edge.touchscreen ? "touch" : "mouse", edge.button, edge.pressed,
					edge.position.x, edge.position.y, (unsigned)(now - edge.receivedMs));
		for (const auto& edge : padEdges)
			NOTICE_LOG(INPUT, "[MenuInput] queued frame=%d pad=%s down=%d age_ms=%u",
					frame, ImGui::GetKeyName(edge.key), edge.pressed, (unsigned)(now - edge.receivedMs));
	}
	// Submit each button with its event position so ImGui can trickle fast clicks.
	for (const MouseButtonEdge& edge : edges)
	{
		io.AddMouseSourceEvent(edge.touchscreen ? ImGuiMouseSource_TouchScreen : ImGuiMouseSource_Mouse);
		const ImVec2 point = mapPosition(edge.position);
		io.AddMousePosEvent(point.x, point.y);
		io.AddMouseButtonEvent(edge.button, edge.pressed);
	}

	io.AddMouseSourceEvent(mouseTouchscreen ? ImGuiMouseSource_TouchScreen : ImGuiMouseSource_Mouse);
	const ImVec2 pointerPosition = mapPosition(position);
	const bool pointerPressed = (buttons & 1) != 0;
	static bool settingsHadPointerInput = false;
	const bool inSettings = gui_state == GuiState::Settings;
	const bool handled = (inSettings || settingsHadPointerInput)
			&& handleSettingsTouchInput(pointerPosition, mouseTouchscreen);
	settingsHadPointerInput = inSettings;
	if (!handled)
	{
		io.AddMousePosEvent(pointerPosition.x, pointerPosition.y);
		io.AddMouseButtonEvent(ImGuiMouseButton_Left, pointerPressed);
	}
	if (io.WantCaptureMouse)
		io.AddMouseWheelEvent(0, -wheel / 16);
	io.AddMouseButtonEvent(ImGuiMouseButton_Right, (buttons & (1 << 1)) != 0);
	io.AddMouseButtonEvent(ImGuiMouseButton_Middle, (buttons & (1 << 2)) != 0);
	io.AddMouseButtonEvent(3, (buttons & (1 << 3)) != 0);

	// shows a popup navigation window even in game because of the OSD
	//io.AddKeyEvent(ImGuiKey_GamepadFaceLeft, ((kcode[0] & DC_BTN_X) == 0));
	// A harness cabinet input must not also navigate the always-visible menu
	// bar while playing. Explicit native UI keys/mouse remain independent, and
	// controller navigation is available after opening the emulator menu.
	const bool padNavigation = !test_harness::controllerInputOwned() || gui_is_open();
	if (padNavigation)
		for (const auto& edge : padEdges)
			io.AddKeyEvent(edge.key, edge.pressed);
	// Reconcile held state after the edges, including input supplied by the harness.
	for (const auto& binding : menuPadBindings)
		io.AddKeyEvent(binding.key, padNavigation && (padButtons & binding.button) != 0);

	float analog;
	analog = padNavigation && joyx[0] < 0 ? -(float)joyx[0] / 32768.f : 0.f;
	io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickLeft, analog > 0.1f, analog);
	analog = padNavigation && joyx[0] > 0 ? (float)joyx[0] / 32768.f : 0.f;
	io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickRight, analog > 0.1f, analog);
	analog = padNavigation && joyy[0] < 0 ? -(float)joyy[0] / 32768.f : 0.f;
	io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickUp, analog > 0.1f, analog);
	analog = padNavigation && joyy[0] > 0 ? (float)joyy[0] / 32768.f : 0.f;
	io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickDown, analog > 0.1f, analog);

	// Emergency quit: Shift+Esc or Ctrl+Shift+Esc to force quit (bypasses save dialog)
	// This is a safety measure in case of UI bugs
	if (ImGui::IsKeyPressed(ImGuiKey_Escape) &&
	    (ImGui::GetIO().KeyShift || ImGui::GetIO().KeySuper))
	{
		INFO_LOG(COMMON, "Emergency quit activated");
		showExitSaveDialog = false;  // Clear any pending dialog
		gui_stop_game();  // Stop the game immediately
		dc_exit();  // Exit application
		return;  // Skip the rest of this frame
	}

	if (showOnScreenKeyboard != nullptr)
		showOnScreenKeyboard(io.WantTextInput);
	if (clearActiveIdNextFrame && io.WantTextInput)
	{
		ImGui::ClearActiveID();
		clearActiveIdNextFrame = false;
	}
}

// SDL on-screen keyboard: Delay keys up by one frame to allow quick key presses.
static void delayedKeysUp()
{
	ImGuiIO& io = ImGui::GetIO();
	for (u32 i = 0; i < std::size(keysUpNextFrame); i++)
		if (keysUpNextFrame[i])
			io.AddKeyEvent(keycodeToImGuiKey(i), false);
	memset(keysUpNextFrame, 0, sizeof(keysUpNextFrame));
}

static void gui_endFrame(bool gui_open) {
    imguiDriver->renderDrawData(ImGui::GetDrawData(), gui_open);
    delayedKeysUp();
}

void gui_setOnScreenKeyboardCallback(void (*callback)(bool show)) {
	showOnScreenKeyboard = callback;
}

void gui_set_insets(int left, int right, int top, int bottom)
{
	insetLeft = left;
	insetRight = right;
	insetTop = top;
	insetBottom = bottom;
}

#if 0
#include "oslib/timeseries.h"
TimeSeries renderTimes;
TimeSeries vblankTimes;

void gui_plot_render_time(int width, int height)
{
	std::vector<float> v = renderTimes.data();
	ImGui::PlotLines(T("Render Times"), v.data(), v.size(), 0, "", 0.0, 1.0 / 30.0, ImVec2(300, 50));
	ImGui::Text(T("StdDev: %.1f%%"), renderTimes.stddev() * 100.f / 0.01666666667f);
	v = vblankTimes.data();
	ImGui::PlotLines(T("VBlank"), v.data(), v.size(), 0, "", 0.0, 1.0 / 30.0, ImVec2(300, 50));
	ImGui::Text(T("StdDev: %.1f%%"), vblankTimes.stddev() * 100.f / 0.01666666667f);
}
#endif

bool gui_resume_game()
{
	if (gui_has_held_netplay_session())
		return false;
	if (custom_texture.needsRefresh())
	{
		gui_setState(GuiState::Loading);
		return false;
	}
	gui_setState(GuiState::Closed);
	if (assembly_debugger::active())
		assembly_debugger::resume();
	return true;
}

void gui_open_settings()
{
	const LockGuard lock(guiMutex);
	if (gui_state == GuiState::Closed && !settings.naomi.slave)
	{
		if (!ggpo::active())
		{
			if (achievements::canPause())
			{
				vgamepad::hide();
				try {
					emu.stop();
					gui_setState(GuiState::Commands);
				} catch (const FlycastException& e) {
					gui_stop_game(e.what());
				}
			}
		}
		else
		{
			chat.toggle();
		}
	}
	else if (gui_state == GuiState::Loading)
	{
		gameLoader.cancel();
	}
	else if (gui_state == GuiState::Commands)
	{
		if (graphics_compare::active())
		{
			graphics_compare::cancel();
			return;
		}
		const bool resumeNow = gui_resume_game();
		GamepadDevice::load_system_mappings();
		if (resumeNow)
			emu.start();
	}
	else if (gui_state == GuiState::Pause)
	{
		gui_setState(GuiState::Commands);
	}
	else if (gui_state == GuiState::GameInfo)
	{
		gui_setState(GuiState::Main);
	}
}

void gui_open_shader_settings()
{
	const LockGuard lock(guiMutex);
	if (gui_state != GuiState::Closed || !game_started || settings.network.online
			|| ggpo::active() || !achievements::canPause())
		return;

	try {
		SettingsNew::stopTextureFilterLiveTune();
		vgamepad::hide();
		emu.stop();
		SettingsNew::openTab(SettingsNew::SettingsTab::Shader);
		gui_setState(GuiState::Settings);
	} catch (const FlycastException& e) {
		gui_stop_game(e.what());
	}
}

void gui_open_texture_filter_settings()
{
	const LockGuard lock(guiMutex);
	if (gui_state != GuiState::Closed || !game_started || ggpo::active() || !achievements::canPause())
		return;

	try {
		vgamepad::hide();
		emu.stop();
		SettingsNew::openTab(SettingsNew::SettingsTab::Video);
		gui_setState(GuiState::Settings);
	} catch (const FlycastException& e) {
		gui_stop_game(e.what());
	}
}

static void startGame(const std::string& path, ggpo::QuickSession session)
{
	const LockGuard lock(guiMutex);
	if (gui_state != GuiState::Main && gui_state != GuiState::Closed && gui_state != GuiState::Commands
			&& gui_state != GuiState::Pause)
		return;
	const bool returnToNetplay = !heldNetplayPath.empty() && path == heldNetplayPath
			&& ggpo::sessionHeldForLibrary();
	heldNetplayPath.clear();
	openingHeldNetplayLibrary = false;
	if (returnToNetplay)
	{
		cancelUiSound();
		ggpo::returnToHeldSession();
		gui_setState(GuiState::Closed);
		return;
	}
	libraryLaunchMode = library::LaunchMode::Default;
	libraryResumeStatePath.clear();
	librarySavestateCacheInvalidated = true;
	setupChecklist.gameLaunchStarted(config::loadBool("hollycast", "SetupChecklistPending", false), [](bool pending) {
		config::saveBool("hollycast", "SetupChecklistPending", pending);
	});
	showExitSaveDialog = false;
	showAutoLoadDialog = false;
	cancelUiSound(); // The game's audio is about to take over the backend.
	emu.unloadGame();
#ifdef USE_GGPO
	if (!session.active())
		netplayLobby = {};
#endif
	ggpo::quickSession = std::move(session);
	reset_vmus();
    chat.reset();

	// Clear thumbnail cache when starting a new game
	clearThumbnailCache();

	scanner.stop();
	gui_setState(GuiState::Loading);
	gameLoader.load(path);
}

void gui_start_game(const std::string& path)
{
	startGame(path, {});
}

static void gui_start_library_game(const std::string& path, bool resume, const std::string& statePath)
{
	const LockGuard lock(guiMutex);
	if (gui_state != GuiState::Main)
		return;
	gui_start_game(path);
	if (gui_state == GuiState::Loading)
	{
		libraryLaunchMode = resume ? library::LaunchMode::Resume : library::LaunchMode::Fresh;
		libraryResumeStatePath = statePath;
	}
}

void gui_stop_game(const std::string& message, bool allowAutoSave)
{
	const LockGuard lock(guiMutex);
	heldNetplayPath.clear();
	openingHeldNetplayLibrary = false;
	libraryLaunchMode = library::LaunchMode::Default;
	libraryResumeStatePath.clear();
	showExitSaveDialog = false;
	showAutoLoadDialog = false;
	if (!commandLineStart)
	{
		// Exit to main menu
		emu.unloadGame(allowAutoSave);
		gui_setState(GuiState::Main);
		reset_vmus();

		// Clear thumbnail cache when stopping game
		clearThumbnailCache();

		if (!message.empty())
			gui_error(Ts("Hollycast has stopped.") + "\n\n" + message);
	}
	else
	{
		if (!message.empty())
			ERROR_LOG(COMMON, "Flycast has stopped: %s", message.c_str());
		emu.unloadGame(allowAutoSave);
		// Exit emulator
		dc_exit();
	}
}

static void savestate();
static void savestate(int slot);

static void save_auto_state_before_action()
{
	if (!dc_savestateAllowed())
		return;

	try {
		if (gui_state == GuiState::Closed)
			emu.stop();
		// Exit and restart both use the hidden auto-save slot.
		savestate(dc_getAutoSaveSlot());
	} catch (const FlycastException& e) {
		WARN_LOG(COMMON, "Could not save state before exit or restart: %s", e.what());
	}
}

static void finish_exit_save_action(ExitSaveDialogAction action, bool saveFirst)
{
	if (action == ExitSaveDialogAction::RestartGame)
	{
		// Menus can draw inside a guest frame or under Hikaru's frame lock.
		auto idle = PendingRestart::Idle;
		pendingRestart.compare_exchange_strong(idle, saveFirst ? PendingRestart::Save : PendingRestart::Discard);
		return;
	}

	if (saveFirst)
		save_auto_state_before_action();

	if (action == ExitSaveDialogAction::ExitEmulator && !commandLineStart)
	{
		heldNetplayPath.clear();
		openingHeldNetplayLibrary = false;
		emu.unloadGame(false);
		mainui_stop();
		return;
	}

	gui_stop_game("", false);
}

bool gui_hold_netplay()
{
	const LockGuard lock(guiMutex);
	if (!emu.running() || settings.content.path.empty() || !ggpo::holdSessionForLibrary())
		return false;
	heldNetplayPath = settings.content.path;
	openingHeldNetplayLibrary = true;
	// Keep pumping gameplay frames until GGPO acknowledges the hold at a frame boundary.
	gui_setState(GuiState::Closed);
	return true;
}

static void request_exit_save_action(ExitSaveDialogAction action)
{
	const LockGuard lock(guiMutex);
	if (!heldNetplayPath.empty())
		return;
	if (action == ExitSaveDialogAction::ReturnToLibrary && gui_hold_netplay())
		return;
	const bool maySave = dc_savestateAllowed();
	if (maySave && !config::AutoSaveState && config::SaveProtection)
	{
		exitSaveDialogAction = action;
		showExitSaveDialog = true;
		return;
	}
	finish_exit_save_action(action, maySave && config::AutoSaveState);
}

void gui_request_exit_to_library()
{
	request_exit_save_action(ExitSaveDialogAction::ReturnToLibrary);
}

bool gui_has_held_netplay_session()
{
	const LockGuard lock(guiMutex);
	return !heldNetplayPath.empty();
}

void gui_request_exit_emulator()
{
	if (!game_started)
	{
		mainui_stop();
		return;
	}

	request_exit_save_action(ExitSaveDialogAction::ExitEmulator);
}

void gui_request_restart_game()
{
	if (game_started && !ggpo::active() && !showExitSaveDialog && pendingRestart.load() == PendingRestart::Idle)
		request_exit_save_action(ExitSaveDialogAction::RestartGame);
}

void gui_set_restart_suspended(bool suspended)
{
	const LockGuard lock(guiMutex);
	if (suspended)
		GamepadDevice::ClearFrameStep();
	pendingRestart.store(suspended ? PendingRestart::Suspended : PendingRestart::Idle);
}

static void request_auto_load(library::LaunchMode launchMode, const std::string& resumePath, bool networkStartup);

void gui_apply_pending_restart()
{
	auto restart = pendingRestart.load();
	if (restart == PendingRestart::Idle || restart == PendingRestart::Suspended)
		return;
	const LockGuard lock(guiMutex);
	if (!pendingRestart.compare_exchange_strong(restart, PendingRestart::Idle) || !game_started)
		return;
	try
	{
		if (restart == PendingRestart::Save)
		{
			emu.stop();
			emu.finishPendingPause();
			save_auto_state_before_action();
		}
		if (!emu.resetGame())
			return;
		if (assembly_debugger::active())
		{
			gui_setState(GuiState::Closed);
			assembly_debugger::resume();
			return;
		}
		// A reset uses the default boot policy without repeating a library action
		// or loading a local auto-save into a network session.
		if (NetworkHandshake::instance != nullptr || config::GGPOEnable)
			gui_setState(GuiState::Closed);
		else
			request_auto_load(library::LaunchMode::Default, {}, false);
		if (gui_state == GuiState::Closed)
			emu.start();
	} catch (const FlycastException& e) {
		gui_stop_game(e.what(), false);
	}
}

void gui_request_initial_auto_load()
{
	// A library action applies to this boot only, never the saved auto-load preference.
	const auto launchMode = std::exchange(libraryLaunchMode, library::LaunchMode::Default);
	const std::string resumePath = std::exchange(libraryResumeStatePath, std::string{});
	request_auto_load(launchMode, resumePath, !game_started && NetworkHandshake::instance != nullptr);
}

static void request_auto_load(library::LaunchMode launchMode, const std::string& resumePath, bool networkStartup)
{
	const bool stateAllowed = dc_savestateAllowed() && !settings.raHardcoreMode;
	const int autoSaveSlot = dc_getAutoSaveSlot();
	const bool stateAvailable = launchMode == library::LaunchMode::Resume ? !resumePath.empty()
			: !networkStartup && stateAllowed && dc_getStateCreationDate(autoSaveSlot) != 0;
	const auto action = library::initialAutoLoadAction(launchMode,
			stateAvailable, stateAllowed, config::AutoLoadState, networkStartup);
	if (action == library::AutoLoadAction::StartNetwork)
	{
		networkStatus = NetworkHandshake::instance->start();
		gui_setState(GuiState::NetworkStart);
		return;
	}
	if (launchMode == library::LaunchMode::Resume)
	{
		const StateLoadResult result = action == library::AutoLoadAction::RejectResume
				? StateLoadResult::Rejected : dc_loadstateForPathResult(resumePath);
		if (result != StateLoadResult::Loaded)
		{
			// Reject before a network handshake, and never autosave over a failed Resume.
			gui_stop_game("", false);
			gui_error(!stateAllowed || networkStartup
					? T("Save states cannot be resumed in the current mode. Choose Start Fresh to play.")
					: T("The selected save state could not be loaded. Choose Start Fresh to play."));
			return;
		}
		gui_setState(GuiState::Closed);
		return;
	}
	if (action == library::AutoLoadAction::StartFresh)
	{
		gui_setState(GuiState::Closed);
		return;
	}

	if (action == library::AutoLoadAction::Load)
	{
		if (dc_loadstateResult(autoSaveSlot) == StateLoadResult::PartialApplyFailure)
		{
			gui_stop_game("", false);
			return;
		}
		gui_setState(GuiState::Closed);
		return;
	}

	showAutoLoadDialog = true;
	gui_setState(GuiState::Pause);
}

static void appendVectorData(void *context, void *data, int size)
{
	std::vector<u8>& v = *(std::vector<u8> *)context;
	const u8 *bytes = (const u8 *)data;
	v.insert(v.end(), bytes, bytes + size);
}

static void getScreenshot(std::vector<u8>& data, int width = 0)
{
	data.clear();
	std::vector<u8> rawData;
	int height = 0;
	if (settings.platform.isHikaru())
	{
#ifdef USE_HIKARU
		if (!hikaru::frontend::getLastFrame(rawData, width, height))
			return;
#else
		return;
#endif
	}
	else if (renderer == nullptr || !renderer->GetLastFrame(rawData, width, height))
		return;
	stbi_flip_vertically_on_write(0);
	stbi_write_png_to_func(appendVectorData, &data, width, height, 3, &rawData[0], 0);
}

void gui_captureStateThumbnail(std::vector<u8>& pngData)
{
#ifdef __ANDROID__
	if (!os_IsRenderThread())
	{
		pngData.clear();
		return;
	}
#endif
	getScreenshot(pngData, 640);
}

static void savestate(int slot)
{
	// Potential optimization: move screenshot/state compression/write off the UI thread.
	std::vector<u8> pngData;
	gui_captureStateThumbnail(pngData);
	if (!dc_savestate(slot, pngData.data(), pngData.size()))
		return;
#ifdef __ANDROID__
	if (!os_IsRenderThread())
		return;
#endif
	ImguiStateTexture savestatePic(slot);
	savestatePic.invalidate();
}

static void savestate()
{
	savestate(config::SavestateSlot);
}

static void render_exit_save_dialog()
{
	if (!showExitSaveDialog)
		return;

	// Center dialog
	ImGui::SetNextWindowPos(
		ImVec2(ImGui::GetIO().DisplaySize.x * 0.5f, ImGui::GetIO().DisplaySize.y * 0.5f),
		ImGuiCond_Always, ImVec2(0.5f, 0.5f));

	if (!ImGui::IsPopupOpen(Tnop("Exit Save Prompt")))
		ImGui::OpenPopup(Tnop("Exit Save Prompt"));

	const bool exitEmulator = exitSaveDialogAction == ExitSaveDialogAction::ExitEmulator;
	const bool restart = exitSaveDialogAction == ExitSaveDialogAction::RestartGame;
	const char* message = restart ? T("Do you want to save state before restarting the game?")
			: exitEmulator ? T("Do you want to save state before exiting the emulator?")
			: T("Do you want to save state before returning to the library?");
	const char* saveLabel = restart ? T("Save & Restart") : T("Save & Exit");
	const char* discardLabel = restart ? T("Restart Without Saving") : T("Exit Without Saving");
	const char* cancelButton = T("Cancel");
	exit_prompt::sizeNextWindow(message, saveLabel, discardLabel, cancelButton);
	const std::string exitGamePopup = std::string(restart ? T("Restart Game?")
			: exitEmulator ? T("Exit Emulator?") : T("Exit Game?")) + "###Exit Save Prompt";
	if (ImGui::BeginPopupModal(exitGamePopup.c_str(), NULL,
		ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar))
	{
		// Check if save is allowed
		bool canSave = dc_savestateAllowed();
		const auto choice = exit_prompt::drawChoices(message, saveLabel, discardLabel, cancelButton);
		if (choice == exit_prompt::Choice::Save)
		{
			if (canSave)
			{
				ImGui::CloseCurrentPopup();
				showExitSaveDialog = false;
				finish_exit_save_action(exitSaveDialogAction, true);
			}
			else
			{
				// Show error that save isn't allowed
				ImGui::OpenPopup(Tnop("Save Not Allowed"));
			}
		}
		if (choice == exit_prompt::Choice::Discard)
		{
			ImGui::CloseCurrentPopup();
			showExitSaveDialog = false;
			finish_exit_save_action(exitSaveDialogAction, false);
		}
		if (choice == exit_prompt::Choice::Cancel)
		{
			ImGui::CloseCurrentPopup();
			showExitSaveDialog = false;
			exitSaveDialogAction = ExitSaveDialogAction::ReturnToLibrary;
		}

		// Error popup for save not allowed
		const std::string saveNotAllowedPopup = std::string(T("Save Not Allowed")) + "###Save Not Allowed";
		if (ImGui::BeginPopupModal(saveNotAllowedPopup.c_str(), NULL,
			ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove))
		{
			ImGui::TextUnformatted(T("Cannot save state in current mode."));
			ImGui::TextUnformatted(T("Possible reasons:"));
			ImGui::BulletText("%s", T("No game loaded"));
			ImGui::BulletText("%s", T("Network play active"));
			ImGui::BulletText("%s", T("Multi-board arcade mode"));
			ImGui::NewLine();
			if (ImGui::Button(T("OK"), ImVec2(120, 0)))
			{
				ImGui::CloseCurrentPopup();
			}
			ImGui::EndPopup();
		}

		ImGui::EndPopup();
	}
}

static void render_auto_load_dialog()
{
	static bool wasDialogShown = false;

	if (!showAutoLoadDialog)
	{
		wasDialogShown = false;
		return;
	}

	ImGui::SetNextWindowPos(
		ImVec2(ImGui::GetIO().DisplaySize.x * 0.5f, ImGui::GetIO().DisplaySize.y * 0.5f),
		ImGuiCond_Always, ImVec2(0.5f, 0.5f));

	if (!wasDialogShown)
	{
		ImGui::OpenPopup(Tnop("Auto-Load Prompt"));
		wasDialogShown = true;
	}

	const std::string popupTitle = std::string(T("Load Auto-Save?")) + "###Auto-Load Prompt";
	if (ImGui::BeginPopupModal(popupTitle.c_str(), nullptr,
			ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar))
	{
		ImGui::TextUnformatted(T("A hidden Auto-Save was found for this game."));
		ImGui::TextUnformatted(T("Do you want to load it?"));
		const int autoSaveSlot = dc_getAutoSaveSlot();
		const time_t savestateDate = dc_getStateCreationDate(autoSaveSlot);
		if (savestateDate != 0)
			ImGui::TextColored(ImGui::GetStyle().Colors[ImGuiCol_TextDisabled], "%s", timeToShortDateTimeString(savestateDate).c_str());

		ImGui::Spacing();
		ImguiStateTexture savestatePic(autoSaveSlot);
		savestatePic.draw(ScaledVec2(320.f, 0.f));
		ImGui::Spacing();

		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(uiScaled(20), ImGui::GetStyle().ItemSpacing.y));
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ScaledVec2(10, 10));
		const char *yesButton = T("Yes");
		const char *noButton = T("No");
		const float buttonWidth = std::max(ImGui::CalcTextSize(yesButton).x, ImGui::CalcTextSize(noButton).x)
			+ ImGui::GetStyle().FramePadding.x * 2 + uiScaled(60.f);

		if (ImGui::Button(yesButton, ImVec2(buttonWidth, 0)))
		{
			const StateLoadResult result = dc_loadstateResult(autoSaveSlot);
			ImGui::CloseCurrentPopup();
			showAutoLoadDialog = false;
			if (result == StateLoadResult::PartialApplyFailure)
				gui_stop_game("", false);
			else
				gui_setState(GuiState::Closed);
		}
		ImGui::SameLine();
		if (ImGui::Button(noButton, ImVec2(buttonWidth, 0)))
		{
			ImGui::CloseCurrentPopup();
			showAutoLoadDialog = false;
			gui_setState(GuiState::Closed);
		}

		ImGui::PopStyleVar(2);
		ImGui::EndPopup();
	}
}

static const SavestateInfo *pauseSlotInfo(int slot, bool trace)
{
	static int lastSlot = -1;
	static u64 lastGeneration = 0;
	const u64 generation = dc_getSavestateGeneration();
	if (refreshPauseSlot.exchange(false) || lastSlot != slot || lastGeneration != generation)
	{
		lastSlot = slot;
		lastGeneration = generation;
		// A missing state can require enumerating the ROM directory via Android's
		// document provider. Share one background lookup (including misses) between
		// the date and preview. A reset discards any late result for the previous slot.
		pauseSlotCache.reset([slot, folders = hostfs::getSavestateFolders(), trace](
				const std::string& path, const std::string& fileName) {
			const u64 start = getTimeMs();
			SavestateInfo state;
			state.path = hostfs::getSavestatePathForGame(path, fileName, slot, folders);
			if (!state.path.empty())
				state.creationDate = dc_getStateCreationDateForPath(state.path);
			if (trace)
				NOTICE_LOG(INPUT, "[MenuInput] slot_lookup_ms=%u found=%d", (unsigned)(getTimeMs() - start), state.creationDate != 0);
			return state;
		});
	}
	const auto& state = pauseSlotCache.get(settings.content.path, settings.content.fileName);
	return pauseSlotCache.busy() ? nullptr : &state;
}

static void gui_display_commands()
{
	fullScreenWindow(false);
	ImGui::SetNextWindowBgAlpha(0.8f);
	ImguiStyleVar _{ImGuiStyleVar_WindowBorderSize, 0};

	ImGui::Begin("##commands", nullptr, ImGuiWindowFlags_NoDecoration);
	{
		ImguiStyleVar _{ImGuiStyleVar_ButtonTextAlign, ImVec2(0.f, 0.5f)};	// left aligned

		float columnWidth = std::min(200.f,
				(ImGui::GetContentRegionAvail().x - uiScaled(100 + 150) - ImGui::GetStyle().FramePadding.x * 2)
				/ 2 / uiScaled(1));
		float buttonWidth = 150.f;	// not scaled
		bool lowWidth = ImGui::GetContentRegionAvail().x < uiScaled(100 + buttonWidth * 3)
				+ ImGui::GetStyle().FramePadding.x * 2 + ImGui::GetStyle().ItemSpacing.x * 2;
		if (lowWidth)
			buttonWidth = std::min(150.f,
					(ImGui::GetContentRegionAvail().x - ImGui::GetStyle().FramePadding.x * 2 - ImGui::GetStyle().ItemSpacing.x * 2)
					/ 3 / uiScaled(1));
		bool lowHeight = ImGui::GetContentRegionAvail().y < uiScaled(100 + 50 * 2 + buttonWidth * 3 / 4) + ImGui::GetTextLineHeightWithSpacing() * 2
				+ ImGui::GetStyle().ItemSpacing.y * 2 + ImGui::GetStyle().WindowPadding.y;

		GameMedia game;
		game.path = settings.content.path;
		game.fileName = settings.content.fileName;
		game.arcade = settings.platform.isArcade();
		GameBoxart art = boxart.getBoxart(game);
		ImguiFileTexture tex(art.boxartPath);
		// Use a fallback image when artwork is unavailable
		tex.draw(ScaledVec2(100, 100));

		ImGui::SameLine();
		if (!lowHeight)
		{
			ImGui::BeginChild("game_info", ScaledVec2(0, 100.f), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
			ImGui::PushFont(nullptr, uiLargeFontSize());
			ImGui::Text("%s", art.name.c_str());
			ImGui::PopFont();
			{
				ImguiStyleColor _(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
				ImGui::TextWrapped("%s", art.fileName.c_str());
				if (!art.arcade && !art.uniqueId.empty())
					ImGui::Text(T("UID: %s"), art.uniqueId.c_str());
			}
			ImGui::EndChild();
		}

		if (lowWidth) {
			ImGui::Columns(3, "buttons", false);
		}
		else
		{
			ImGui::Columns(4, "buttons", false);
			ImGui::SetColumnWidth(0, uiScaled(100.f)  + ImGui::GetStyle().ItemSpacing.x);
			ImGui::SetColumnWidth(1, uiScaled(columnWidth));
			ImGui::SetColumnWidth(2, uiScaled(columnWidth));
			const ImVec2 vmuPos = ImGui::GetStyle().WindowPadding + ScaledVec2(0.f, 100.f)
					+ ImVec2(insetLeft, ImGui::GetStyle().ItemSpacing.y + getScaledTopInset());
			ImguiVmuTexture::displayVmus(vmuPos);
			ImGui::NextColumn();
		}
		ImguiStyleVar _1{ImGuiStyleVar_FramePadding, ScaledVec2(12.f, 3.f)};

		// Resume
		const bool resume = IconButton(ICON_FA_PLAY, T("Resume"), ScaledVec2(buttonWidth, 50)).realize();
		const bool trace = tracePauseInput();
		if (trace)
		{
			static int previousFrame = -1;
			static u64 previousMs = 0;
			const int frame = ImGui::GetFrameCount();
			const u64 now = getTimeMs();
			const bool touchDown = ImGui::IsMouseClicked(0);
			const bool touchUp = ImGui::IsMouseReleased(0);
			const bool padDown = ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown, false);
			const bool padUp = ImGui::IsKeyReleased(ImGuiKey_GamepadFaceDown);
			if (previousFrame != frame - 1 || touchDown || touchUp || padDown || padUp || resume)
			{
				const ImVec2 pos = ImGui::GetMousePos();
				const ImVec2 minPos = ImGui::GetItemRectMin();
				const ImVec2 maxPos = ImGui::GetItemRectMax();
				NOTICE_LOG(INPUT, "[MenuInput] frame=%d gap_ms=%u pointer_down=%d up=%d xy=%.0f,%.0f pad_down=%d up=%d "
						"Resume rect=%.0f,%.0f-%.0f,%.0f hovered=%d focused=%d active=%d activated=%d",
						frame, previousFrame == frame - 1 ? (unsigned)(now - previousMs) : 0,
						touchDown, touchUp, ImGui::IsMousePosValid(&pos) ? pos.x : -1.f, ImGui::IsMousePosValid(&pos) ? pos.y : -1.f,
						padDown, padUp, minPos.x, minPos.y, maxPos.x, maxPos.y,
						ImGui::IsItemHovered(), ImGui::IsItemFocused(), ImGui::IsItemActive(), resume);
			}
			previousFrame = frame;
			previousMs = now;
		}
		if (resume)
		{
			GamepadDevice::load_system_mappings();
			const bool resumed = gui_resume_game();
			if (trace)
				NOTICE_LOG(INPUT, "[MenuInput] resumed=%d loading=%d", resumed, gui_state == GuiState::Loading);
		}
		// Cheats
		{
			DisabledScope _{settings.network.online || settings.raHardcoreMode};

			if (IconButton(ICON_FA_MASK, T("Cheats"), ScaledVec2(buttonWidth, 50)).realize() && !settings.network.online)
				gui_setState(GuiState::Cheats);
		}
		// Assembly debugger
		{
			DisabledScope _{!assembly_debugger::available()};
			if (IconButton(ICON_FA_BUG, T("Assembly Debugger"), ScaledVec2(buttonWidth, 50)).realize())
				gui_open_debugger();
		}
		// Achievements
		{
			DisabledScope _{!achievements::isActive()};

			if (IconButton(ICON_FA_TROPHY, T("Achievements"), ScaledVec2(buttonWidth, 50)).realize() && achievements::isActive())
				gui_setState(GuiState::Achievements);
		}
		if (graphics_compare::available()
				&& IconButton(ICON_FA_DISPLAY, T("Compare Graphics"), ScaledVec2(buttonWidth, 50)).realize())
			graphics_compare::open(graphics_compare::Panel::Quick);
#ifdef USE_HIKARU
        if (hikaru::frontend::cardReaderAvailable()) {
            if (ImGui::Button(T("Cards"), ScaledVec2(buttonWidth, 50))) ImGui::OpenPopup("HikaruCards");
            if (ImGui::BeginPopup("HikaruCards")) {
                GuiMenu::renderCardsMenu();
                ImGui::EndPopup();
            }
        }
#endif
		// Barcode
		if (card_reader::barcodeAvailable())
		{
			ImGui::Text("%s", T("Barcode Card"));
			char cardBuf[64] {};
			strncpy(cardBuf, card_reader::barcodeGetCard().c_str(), sizeof(cardBuf) - 1);
			ImGui::SetNextItemWidth(uiScaled(buttonWidth));
			if (InputText("##barcode", cardBuf, sizeof(cardBuf), ImGuiInputTextFlags_None))
				card_reader::barcodeSetCard(cardBuf);
		}

		ImGui::NextColumn();

		// Insert/Eject Disk
		std::string disk_label = gdr::isOpen() ? T("Insert Disk") : T("Eject Disk");
		if (IconButton(ICON_FA_COMPACT_DISC, disk_label, ScaledVec2(buttonWidth, 50)).realize())
		{
			if (gdr::isOpen()) {
				gui_setState(GuiState::SelectDisk);
			}
			else {
				emu.openGdrom();
				gui_resume_game();
			}
		}
			// Settings
			if (ImGui::Button((std::string(ICON_FA_GEAR "  ") + T("Settings")).c_str(), ScaledVec2(buttonWidth, 50)))
			{
				gui_setState(GuiState::Settings);
			}

		// Exit
		if (IconButton(ICON_FA_POWER_OFF, commandLineStart ?  T("Exit") : T("Close Game"), ScaledVec2(buttonWidth, 50)).realize())
			gui_request_exit_to_library();

		ImGui::NextColumn();
		{
			const char* rewindUnavailableReason = rewind_state::unavailableReason();
			const bool canStepBack = rewindUnavailableReason == nullptr && rewind_state::canStep();
			{
				DisabledScope _{!canStepBack};
				const bool stepBackClicked = IconButton(ICON_FA_BACKWARD_STEP, T("Step Back"), ScaledVec2(buttonWidth, 50)).realize();
				if (canStepBack && ImGui::IsItemHovered())
					ImGui::SetTooltip("%s", T("Restore the previous snapshot and resume gameplay."));
				if (stepBackClicked && canStepBack)
				{
					GamepadDevice::load_system_mappings();
					// Resume first: a failed resume (for example a texture
					// refresh) keeps the GUI open, where pending rewind
					// requests are released instead of being honored later.
					if (gui_resume_game())
						rewind_state::requestStep();
				}
			}
			if (rewindUnavailableReason != nullptr)
				ImGui::TextWrapped("%s", T(rewindUnavailableReason));
			else if (config::RewindEnable && !canStepBack)
				ImGui::TextWrapped("%s", T("No earlier rewind snapshot available. Play a little longer to record history."));

			const bool allowed = dc_savestateAllowed();
			DisabledScope _{!allowed};
			const int selectedSlot = config::SavestateSlot;
			const SavestateInfo *state = allowed && gui_state == GuiState::Commands ? pauseSlotInfo(selectedSlot, trace) : nullptr;
			const time_t savestateDate = state ? state->creationDate : 0;

			// Load State
			{
				DisabledScope _{settings.raHardcoreMode || savestateDate == 0};
				if (IconButton(ICON_FA_CLOCK_ROTATE_LEFT, T("Load State"), ScaledVec2(buttonWidth, 50)).realize() && dc_savestateAllowed())
				{
					gui_resume_game();
					if (dc_loadstateResult(config::SavestateSlot) == StateLoadResult::PartialApplyFailure)
						gui_stop_game("", false);
				}
			}

			// Save State
			if (IconButton(ICON_FA_DOWNLOAD, T("Save State"), ScaledVec2(buttonWidth, 50)).realize() && dc_savestateAllowed())
			{
				gui_resume_game();
				savestate();
			}

			// Slot #
			if (ImGui::ArrowButton("##prev-slot", ImGuiDir_Left))
				gui_cycleSaveStateSlot(-1);
			std::string slot = strprintf(T("Slot %d"), (int)config::SavestateSlot + 1);
			float spacingW = (uiScaled(buttonWidth) - ImGui::GetFrameHeight() * 2 - ImGui::CalcTextSize(slot.c_str()).x) / 2;
			ImGui::SameLine(0, spacingW);
			ImGui::Text("%s", slot.c_str());
			ImGui::SameLine(0, spacingW);
			if (ImGui::ArrowButton("##next-slot", ImGuiDir_Right))
				gui_cycleSaveStateSlot(1);
			if (allowed && (!state || selectedSlot != config::SavestateSlot))
				ImGui::TextDisabled("%s", T("Loading..."));
			else if (savestateDate == 0)
				ImGui::TextDisabled("%s", T("Empty"));
			else
			{
				ImGui::TextDisabled("%s", timeToShortDateTimeString(savestateDate).c_str());
				ImguiStateTexture(selectedSlot, state->path).draw(ScaledVec2(buttonWidth, 0.f));
			}
		}

		ImGui::Columns(1, nullptr, false);
	}
	ImGui::End();
}

void error_popup()
{
	if (!error_msg_shown && !error_msg.empty())
	{
		ImVec2 padding = ScaledVec2(20, 20);
		ImguiStyleVar _(ImGuiStyleVar_WindowPadding, padding);
		ImguiStyleVar _1(ImGuiStyleVar_ItemSpacing, padding);
		ImGui::OpenPopup(Tnop("Error"));
		const std::string errorPopup = std::string(T("Error")) + "###Error";
		if (ImGui::BeginPopupModal(errorPopup.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar))
		{
			ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + uiScaled(400.f));
			ImGui::TextWrapped("%s", error_msg.c_str());
			if (launch_error_help)
			{
				ImGui::Spacing();
				ImGui::TextWrapped("%s", T("Check the game image and any accompanying track files. Review firmware and controls in the setup checklist."));
				if (ImGui::Button(T("Open Setup Checklist")))
				{
					error_msg.clear();
					launch_error_help = false;
					ImGui::CloseCurrentPopup();
					gui_open_setup_checklist();
				}
			}
			{
				ImguiStyleVar _(ImGuiStyleVar_FramePadding, ScaledVec2(16, 3));
				float currentwidth = ImGui::GetContentRegionAvail().x;
				ImGui::SetCursorPosX((currentwidth - uiScaled(80.f)) / 2.f + ImGui::GetStyle().WindowPadding.x);
				if (ImGui::Button(T("OK"), ScaledVec2(80.f, 0)))
				{
					error_msg.clear();
					launch_error_help = false;
					ImGui::CloseCurrentPopup();
				}
			}
			ImGui::SetItemDefaultFocus();
			ImGui::PopTextWrapPos();
			ImGui::EndPopup();
		}
		error_msg_shown = true;
	}
}

static void render_reconnect_dialog()
{
	const char *popupId = "###GgpoReconnect";
	const bool open = ImGui::IsPopupOpen(popupId);
	const int waiting = ggpo::reconnectSecondsRemaining();
	const int unpausing = ggpo::reconnectUnpauseSecondsRemaining();
	// The player who opened the library must be able to select the game again.
	if (!heldNetplayPath.empty() || (waiting < 0 && unpausing < 0))
	{
		// Clear the popup entry even when recovery happens while the window is clipped.
		if (open)
			ImGui::ClosePopupToLevel(GImGui->BeginPopupStack.Size, true);
		return;
	}
	if (!open)
	{
		if (!error_msg.empty() || showExitSaveDialog || showAutoLoadDialog)
			return;
		ImGui::OpenPopup(popupId);
	}

	ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
	const std::string title = std::string(unpausing >= 0 ? T("Reconnected") : T("Reconnecting to peer")) + popupId;
	if (ImGui::BeginPopupModal(title.c_str(), nullptr,
			ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings))
	{
		if (unpausing >= 0)
		{
			ImGui::PushFont(boldFont, uiScaled(20.f));
			ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + uiScaled(320.f));
			ImGui::TextWrapped("%s", T("RECONNECTED, UNPAUSING IN..."));
			ImGui::PopTextWrapPos();
			ImGui::PopFont();
			ImGui::PushFont(boldFont, uiScaled(40.f));
			ImGui::Text("%d", unpausing);
			ImGui::PopFont();
		}
		else
		{
			ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + uiScaled(320.f));
#ifdef HOLLYCAST_HAVE_WEBRTC
			if (ggpo::quickSession.room && ggpo::quickSession.room->recovering())
				ImGui::TextWrapped("%s", T("Network interrupted. Finding a new private connection..."));
			else
#endif
				ImGui::TextWrapped("%s", T("Waiting for the other player to return or reconnect."));
			ImGui::PopTextWrapPos();
			ImGui::Text(T("Time remaining: %d s"), waiting);
		}
		ImGui::Spacing();
		const char *cancel = T("Cancel");
		const float buttonWidth = std::max(uiScaled(100.f),
				ImGui::CalcTextSize(cancel).x + 2.f * ImGui::GetStyle().FramePadding.x);
		if (ImGui::Button(cancel, ImVec2(buttonWidth, uiScaled(40.f))))
		{
			ggpo::cancelReconnect();
			ImGui::CloseCurrentPopup();
		}
		ImGui::SetItemDefaultFocus();
		ImGui::EndPopup();
	}
}

static void render_modal_dialogs()
{
	error_popup();
	render_exit_save_dialog();
	render_auto_load_dialog();
	render_reconnect_dialog();
}

static void contentpath_warning_popup()
{
    static bool show_contentpath_selection;

    if (scanner.content_path_looks_incorrect)
    {
        ImGui::OpenPopup(Tnop("Incorrect Content Location?"));
        const std::string incorrectContentPopup = std::string(T("Incorrect Content Location?")) + "###Incorrect Content Location?";
        if (ImGui::BeginPopupModal(incorrectContentPopup.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove))
        {
            ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + uiScaled(400.f));
            ImGui::TextWrapped((std::string("  ") + T("Scanned %d folders but no game can be found!") + std::string("  ")).c_str(), scanner.empty_folders_scanned.load());
			{
				ImguiStyleVar _(ImGuiStyleVar_FramePadding, ScaledVec2(16, 3));
				float currentwidth = ImGui::GetContentRegionAvail().x;
				ImGui::SetCursorPosX((currentwidth - uiScaled(100.f)) / 2.f + ImGui::GetStyle().WindowPadding.x - uiScaled(55.f));
				if (ImGui::Button(T("Reselect"), ScaledVec2(100.f, 0)))
				{
					scanner.content_path_looks_incorrect = false;
					ImGui::CloseCurrentPopup();
					show_contentpath_selection = true;
				}

				ImGui::SameLine();
				ImGui::SetCursorPosX((currentwidth - uiScaled(100.f)) / 2.f + ImGui::GetStyle().WindowPadding.x + uiScaled(55.f));
				if (ImGui::Button(T("Cancel"), ScaledVec2(100.f, 0)))
				{
					scanner.content_path_looks_incorrect = false;
					ImGui::CloseCurrentPopup();
					scanner.stop();
					config::ContentPath.get().clear();
				}
			}
            ImGui::SetItemDefaultFocus();
            ImGui::EndPopup();
        }
    }
    if (show_contentpath_selection)
    {
        scanner.stop();
        const char *title = T("Select a Content Folder");
        ImGui::OpenPopup(title);
        select_file_popup(title, [](bool cancelled, std::string selection)
        {
            show_contentpath_selection = false;
            if (!cancelled)
            {
            	config::ContentPath.get().clear();
                config::ContentPath.get().push_back(selection);
            }
            gui_refresh_files();
            return true;
        });
    }
}

void os_notify(const char *msg, int durationMs, const char *details)
{
	if (gui_state != GuiState::Closed && gui_state != GuiState::Pause)
	{
		std::lock_guard<std::mutex> _{osd_message_mutex};
		osd_message = msg;
		osd_message_end = getTimeMs() + durationMs;
	}
	else {
		toast.show(msg, details != nullptr ? details : "", durationMs);
	}
}

static std::string get_notification()
{
	std::lock_guard<std::mutex> lock(osd_message_mutex);
	if (!osd_message.empty() && getTimeMs() >= osd_message_end)
		osd_message.clear();
	return osd_message;
}

static void drawPauseIcon()
{
	const char *icon = ICON_FA_PAUSE;
	ImFont *font = ImGui::GetFont();
	const float fontSize = uiScaled(52.f);
	const ScaledVec2 padding(14.f, 6.f);
	const ScaledVec2 margin(12.f, 12.f);
	const ImVec2 size =  ImVec2(fontSize * 0.7, fontSize) + padding * 2;
	const ImVec2 displaySize = ImGui::GetIO().DisplaySize;
	ImVec2 pos(displaySize.x - insetRight - margin.x - size.x, insetTop + margin.y);
	ImDrawList *dl = ImGui::GetForegroundDrawList();
	const ImU32 bgCol = alphaOverride(ImGui::GetColorU32(ImGuiCol_WindowBg), 0.45f);
	const ImU32 shadowCol = alphaOverride(0, 0.65f);
	const ImU32 textCol = alphaOverride(ImGui::GetColorU32(ImGuiCol_Text), 0.95f);

	dl->AddRectFilled(pos, pos + size, bgCol, uiScaled(6.f));

	ImVec2 iconPos = pos + padding + ScaledVec2(2.5f, 2.5f);
	dl->AddText(font, fontSize, iconPos + ScaledVec2(2.5f, 2.5f), shadowCol, icon);
	dl->AddText(font, fontSize, iconPos, textCol, icon);
}

inline static void gui_display_demo() {
	ImGui::ShowDemoWindow();
}

static void gameTooltip(const std::string& tip)
{
    if (ImGui::IsItemHovered())
    {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 25.0f);
        ImGui::TextUnformatted(tip.c_str());
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

static GameBoxart getLibraryDisplayArtwork(const GameMedia& game, double animationClock);

static ImVec4 blendThemeColor(ImGuiCol base, ImGuiCol accent, float accentWeight, float alpha = 1.0f)
{
	const ImVec4 a = ImGui::GetStyle().Colors[base];
	const ImVec4 b = ImGui::GetStyle().Colors[accent];
	return ImVec4(a.x + (b.x - a.x) * accentWeight,
			a.y + (b.y - a.y) * accentWeight,
			a.z + (b.z - a.z) * accentWeight, alpha);
}

static ImVec4 themeStatusColor(const char *role, const ImVec4& semantic, const char *widget = "media.status")
{
	const ImVec4 accent = ImGui::GetStyle().Colors[ImGuiCol_ButtonActive];
	constexpr float semanticWeight = 0.62f;
	const ImVec4 fallback(accent.x + (semantic.x - accent.x) * semanticWeight,
			accent.y + (semantic.y - accent.y) * semanticWeight,
			accent.z + (semantic.z - accent.z) * semanticWeight, 1.0f);
	return CustomTheme::roleColor(role, fallback, widget);
}

static const char *game_info_value(const std::string& value)
{
	return value.empty() ? T("Unknown") : value.c_str();
}

static ImFont *game_info_title_font()
{
	return settingsRightValueFont != nullptr ? settingsRightValueFont : (largeFont != nullptr ? largeFont : ImGui::GetFont());
}

static ImFont *game_info_body_font()
{
	return settingsTitleFont != nullptr ? settingsTitleFont : ImGui::GetFont();
}

static std::string format_game_info_release_date(const std::string& value)
{
	if (value.size() < 8 || !std::all_of(value.begin(), value.begin() + 8, [](unsigned char c) { return std::isdigit(c); }))
		return value;
	return value.substr(0, 4) + "-" + value.substr(4, 2) + "-" + value.substr(6, 2);
}

static void draw_game_info_stat(const char *label, const std::string& value)
{
	ImGui::PushFont(game_info_body_font(), uiScaled(17.f));
	ImGui::TextColored(blendThemeColor(ImGuiCol_TextDisabled, ImGuiCol_HeaderActive, 0.35f), "%s", T(label));
	ImGui::TextWrapped("%s", game_info_value(value));
	ImGui::PopFont();
}

struct GameInfoMediaEntry
{
	const char *label;
	std::string path;
	bool selected = false;
	bool required = false; // Only missing assets actually consumed by the hover UI are shown.
};

struct GameInfoMedia
{
	std::string mixImagePath;
	std::string titleImagePath;
	std::string coverPath;
	std::string casePath;
	std::string screenshotPath;
	std::string fanArtPath;
	std::string titleScreenPath;
	std::string physicalPath;
	std::string manualPath;
};

static GameInfoMedia load_game_info_media(const GameMedia& game)
{
	using Mode = config::LibraryCoverMediaMode;
	GameInfoMedia media;
	media.mixImagePath = boxart.getCustomMediaPath(game, Mode::MixImage);
	media.titleImagePath = boxart.getCustomMediaPath(game, Mode::Title);
	media.coverPath = boxart.getCustomMediaPath(game, Mode::Cover);
	media.casePath = boxart.getCustomMediaPath(game, Mode::Case);
	media.screenshotPath = boxart.getCustomMediaPath(game, Mode::Screenshot);
	media.fanArtPath = boxart.getCustomMediaPath(game, Mode::FanArt);
	media.titleScreenPath = boxart.getCustomMediaPath(game, Mode::TitleScreen);
	media.physicalPath = boxart.getDiscArtPath(game);
	media.manualPath = game.manualPath.empty() ? boxart.getCustomMediaPath(game, Mode::Manual) : game.manualPath;
	return media;
}

static const std::string& game_info_title(const GameMedia& details)
{
	return details.name.empty() ? details.fileName : details.name;
}

struct HoverGameInfoCache
{
	std::string gameId;
	GameBoxart art;
	GameInfoMedia media;
	std::string title;
	int selectedMediaIndex = 0;
	bool mediaPopupOpen = false;
	bool ready = false;
};

static void draw_game_info_media_label(const char *label, bool present)
{
	ImGui::PushFont(game_info_body_font(), uiScaled(17.f));
	ImGui::TextColored(present ? themeStatusColor("success", ImVec4(0.20f, 0.76f, 0.38f, 1.0f))
			: CustomTheme::roleColor("warning", ImGui::GetStyle().Colors[ImGuiCol_TextDisabled], "media.status"), "%s", label);
	const bool hasRoomForNextLabel = ImGui::GetContentRegionAvail().x > ImGui::CalcTextSize("Title Screen").x + uiScaled(18.0f);
	ImGui::PopFont();
	if (hasRoomForNextLabel)
		ImGui::SameLine(0.0f, uiScaled(10.0f));
}

static bool draw_game_info_image(const std::string& path, const ImVec2& size)
{
	if (path.empty())
		return false;
	ImguiFileTexture tex(path);
	tex.draw(size);
	return true;
}

static ImVec2 fit_game_info_image(float aspectRatio, ImVec2 boxSize, ImVec2 maxSize)
{
	if (aspectRatio <= 0.0f || boxSize.x <= 0.0f || boxSize.y <= 0.0f)
		return ImVec2(0.0f, 0.0f);

	ImVec2 drawSize(std::min(boxSize.x, maxSize.x), std::min(boxSize.y, maxSize.y));
	if (drawSize.x / drawSize.y > aspectRatio)
		drawSize.x = drawSize.y * aspectRatio;
	else
		drawSize.y = drawSize.x / aspectRatio;
	return drawSize;
}

static std::string game_info_path_filename(const std::string& path)
{
	const size_t pos = path.find_last_of("/\\");
	return pos == std::string::npos ? path : path.substr(pos + 1);
}

static ImTextureID get_game_info_texture_id(const std::string& path)
{
	if (path.empty())
		return {};
	ImguiFileTexture tex(path);
	return tex.getId();
}

static bool draw_game_info_image_contained(const std::string& path, const ImVec2& boxSize, const ImVec2& maxDrawSize, ImVec2 *actualDrawSize = nullptr)
{
	const ImVec2 start = ImGui::GetCursorScreenPos();
	ImGui::Dummy(boxSize);

	ImTextureID id = get_game_info_texture_id(path);
	if (id == ImTextureID{})
		return false;

	const ImVec2 drawSize = fit_game_info_image(imguiDriver->getAspectRatio(id), boxSize, maxDrawSize);
	if (drawSize.x <= 0.0f || drawSize.y <= 0.0f)
		return false;

	if (actualDrawSize != nullptr)
		*actualDrawSize = drawSize;
	const ImVec2 drawPos(start.x + (boxSize.x - drawSize.x) * 0.5f, start.y + (boxSize.y - drawSize.y) * 0.5f);
	ImGui::GetWindowDrawList()->AddImage(id, drawPos, drawPos + drawSize);
	return true;
}

static bool draw_game_info_image_cover_cropped(const std::string& path, ImDrawList *drawList, const ImVec2& pMin, const ImVec2& pMax, ImU32 tint)
{
	ImTextureID id = get_game_info_texture_id(path);
	if (id == ImTextureID{})
		return false;

	const float boxW = pMax.x - pMin.x;
	const float boxH = pMax.y - pMin.y;
	const float imageAspect = imguiDriver->getAspectRatio(id);
	if (boxW <= 0.0f || boxH <= 0.0f || imageAspect <= 0.0f)
		return false;

	const float boxAspect = boxW / boxH;
	ImVec2 uv0(0.0f, 0.0f);
	ImVec2 uv1(1.0f, 1.0f);
	if (imageAspect > boxAspect)
	{
		const float visibleWidth = boxAspect / imageAspect;
		const float crop = (1.0f - visibleWidth) * 0.5f;
		uv0.x = crop;
		uv1.x = 1.0f - crop;
	}
	else
	{
		const float visibleHeight = imageAspect / boxAspect;
		const float crop = (1.0f - visibleHeight) * 0.5f;
		uv0.y = crop;
		uv1.y = 1.0f - crop;
	}
	drawList->AddImage(id, pMin, pMax, uv0, uv1, tint);
	return true;
}

static std::vector<GameInfoMediaEntry> make_game_info_media_entries(const HoverGameInfoCache& cache)
{
	std::vector<GameInfoMediaEntry> entries {
		{ "Mix", cache.media.mixImagePath, false, true },
		{ "Cover", !cache.media.coverPath.empty() ? cache.media.coverPath : cache.art.boxartPath, false, true },
		{ "Case", cache.media.casePath, false },
		{ "Screenshot", cache.media.screenshotPath, false },
		{ "Title Logo", cache.media.titleImagePath, false, true },
		{ "Title Screen", cache.media.titleScreenPath, false },
		{ "Fan Art", cache.media.fanArtPath, false },
		{ "Physical", cache.media.physicalPath, false },
		{ "Manual", cache.media.manualPath, false },
	};
	// Optional images remain browsable when already available. Their absence does
	// not mean the baseline view needs a scrape of every supported media category.
	entries.erase(std::remove_if(entries.begin(), entries.end(), [](const auto& entry) {
		return !entry.required && entry.path.empty();
	}), entries.end());
	if (!entries.empty())
		entries[std::clamp(cache.selectedMediaIndex, 0, (int)entries.size() - 1)].selected = true;
	return entries;
}

static const GameInfoMediaEntry *selected_game_info_media(const std::vector<GameInfoMediaEntry>& mediaEntries)
{
	for (const GameInfoMediaEntry& media : mediaEntries)
		if (media.selected)
			return &media;
	return mediaEntries.empty() ? nullptr : &mediaEntries[0];
}

static int default_game_info_media_index(const HoverGameInfoCache& cache)
{
	std::vector<GameInfoMediaEntry> mediaEntries = make_game_info_media_entries(cache);
	for (int i = 0; i < (int)mediaEntries.size(); i++)
		if (!mediaEntries[i].path.empty())
			return i;
	return 0;
}

static std::string best_game_info_hero_background_path(const GameInfoMedia& media)
{
	if (!media.fanArtPath.empty())
		return media.fanArtPath;
	if (!media.screenshotPath.empty())
		return media.screenshotPath;
	if (!media.titleScreenPath.empty())
		return media.titleScreenPath;
	if (!media.mixImagePath.empty())
		return media.mixImagePath;
	if (!media.coverPath.empty())
		return media.coverPath;
	if (!media.casePath.empty())
		return media.casePath;
	return {};
}

static void draw_game_info_chip(const std::string& text, float scale)
{
	if (text.empty())
		return;
	ImguiStyleVar rounding(ImGuiStyleVar_FrameRounding, 10.f * scale);
	ImguiStyleVar padding(ImGuiStyleVar_FramePadding, ImVec2(10.f * scale, 4.f * scale));
	ImguiStyleColor button(ImGuiCol_Button, blendThemeColor(ImGuiCol_FrameBg, ImGuiCol_ButtonActive, 0.24f, 0.92f));
	ImguiStyleColor buttonHovered(ImGuiCol_ButtonHovered, blendThemeColor(ImGuiCol_FrameBgHovered, ImGuiCol_ButtonActive, 0.38f, 0.95f));
	ImguiStyleColor buttonActive(ImGuiCol_ButtonActive, ImGui::GetStyle().Colors[ImGuiCol_ButtonActive]);
	ImGui::Button(text.c_str());
}

static void draw_game_info_chip_row(const GameMedia& game, float scale)
{
	std::vector<std::string> chips;
	if (!game.players.empty())
		chips.push_back(game.players);
	if (!game.releaseDate.empty())
		chips.push_back(format_game_info_release_date(game.releaseDate).substr(0, 4));
	if (!game.genre.empty())
		chips.push_back(game.genre);
	if (!game.developer.empty())
		chips.push_back(game.developer);

	const float spacing = ImGui::GetStyle().ItemSpacing.x;
	const float padding = ImGui::GetStyle().FramePadding.x * 2.0f;
	const float avail = ImGui::GetContentRegionAvail().x;
	while (!chips.empty())
	{
		float totalWidth = spacing * static_cast<float>(chips.size() - 1);
		for (const std::string& chip : chips)
			totalWidth += ImGui::CalcTextSize(chip.c_str()).x + padding;
		if (totalWidth <= avail || chips.size() <= 2)
		{
			ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (avail - totalWidth) * 0.5f));
			for (size_t i = 0; i < chips.size(); i++)
			{
				if (i != 0)
					ImGui::SameLine();
				draw_game_info_chip(chips[i], scale);
			}
			break;
		}
		chips.pop_back();
	}
}

static void draw_library_hover_hero(const HoverGameInfoCache& cache, const GameMedia& game, float width, float height, float scale)
{
	const auto scaled = [scale](float value) { return value * scale; };
	const auto size = [scale](float x, float y) { return ImVec2(x * scale, y * scale); };
	const ImVec2 heroSize(width, height);
	const ImVec2 p = ImGui::GetCursorScreenPos();
	ImDrawList *dl = ImGui::GetWindowDrawList();
	dl->AddRectFilled(p + size(0.0f, 4.0f), p + heroSize + size(0.0f, 4.0f),
			alphaOverride(ImGui::GetColorU32(ImGuiCol_BorderShadow), 0.45f), scaled(14.0f));
	dl->AddRectFilled(p, p + heroSize, alphaOverride(ImGui::GetColorU32(ImGuiCol_ChildBg), 0.95f), scaled(14.0f));
	if (draw_game_info_image_cover_cropped(best_game_info_hero_background_path(cache.media), dl, p, p + heroSize, IM_COL32(255, 255, 255, 62)))
		dl->AddRectFilled(p, p + heroSize, alphaOverride(ImGui::GetColorU32(ImGuiCol_WindowBg), 0.58f), scaled(14.0f));
	dl->AddRectFilled(ImVec2(p.x, p.y + heroSize.y - scaled(48.0f)), p + heroSize,
			alphaOverride(ImGui::GetColorU32(ImGuiCol_WindowBg), 0.44f), scaled(14.0f));
	dl->AddRectFilled(p + size(24.0f, 16.0f), ImVec2(p.x + heroSize.x - scaled(24.0f), p.y + scaled(84.0f)),
			alphaOverride(ImGui::GetColorU32(ImGuiCol_HeaderActive), 0.12f), scaled(18.0f));
	dl->AddRect(p, p + heroSize, alphaOverride(ImGui::GetColorU32(ImGuiCol_Border), 0.82f), scaled(14.0f), 0, scaled(1.0f));

	if (ImGui::BeginChild("##libraryHoverHero", heroSize, false,
			ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
	{
		const float chipY = height - scaled(38.f);
		ImGui::SetCursorPosY(scaled(10.f));
		const ImVec2 titlePos = ImGui::GetCursorPos();
		const float titleWidth = ImGui::GetContentRegionAvail().x;
		const float titleHeight = std::max(1.f, chipY - titlePos.y - scaled(6.f));
		const bool drewLogo = draw_game_info_image_contained(cache.media.titleImagePath,
				ImVec2(titleWidth, titleHeight), ImVec2(std::min(titleWidth, scaled(680.f)), titleHeight));
		if (!drewLogo)
		{
			// The image helper reserves its rectangle even when no texture exists.
			// Reuse that rectangle for the text fallback rather than drawing below it.
			float fontSize = scaled(21.f);
			ImVec2 textSize;
			do {
				ImGui::PushFont(game_info_title_font(), fontSize);
				textSize = ImGui::CalcTextSize(cache.title.c_str(), nullptr, false, titleWidth);
				ImGui::PopFont();
				if (textSize.y <= titleHeight || fontSize <= scaled(14.f)) break;
				fontSize -= scale;
			} while (true);
			ImGui::SetCursorPos(titlePos + ImVec2(std::max(0.f, (titleWidth - textSize.x) * 0.5f),
					std::max(0.f, (titleHeight - textSize.y) * 0.5f)));
			ImGui::PushFont(game_info_title_font(), fontSize);
			ImGui::PushTextWrapPos(titlePos.x + titleWidth);
			ImGui::TextUnformatted(cache.title.c_str());
			ImGui::PopTextWrapPos();
			ImGui::PopFont();
		}
		ImGui::SetCursorPosY(chipY);
		ImGui::PushFont(game_info_body_font(), scaled(16.f));
		draw_game_info_chip_row(game, scale);
		ImGui::PopFont();
	}
	ImGui::EndChild();
}

static void draw_library_hover_media_card(const std::vector<GameInfoMediaEntry>& mediaEntries, float width, float height, float scale)
{
	const auto scaled = [scale](float value) { return value * scale; };
	if (!ImGui::BeginChild("##libraryHoverMedia", ImVec2(width, height), true,
			ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
	{
		ImGui::EndChild();
		return;
	}

	ImGui::PushFont(game_info_body_font(), scaled(17.f));
	ImGui::TextColored(blendThemeColor(ImGuiCol_TextDisabled, ImGuiCol_HeaderActive, 0.4f), "%s", T("Media Preview"));
	ImGui::PopFont();
	const GameInfoMediaEntry *selected = selected_game_info_media(mediaEntries);
	const std::string selectedPath = selected != nullptr ? selected->path : std::string();
	const char *selectedLabel = selected != nullptr ? selected->label : T("Media");
	const bool found = !selectedPath.empty();
	const float previewHeight = std::max(1.f, ImGui::GetContentRegionAvail().y - scaled(96.f));
	const ImVec2 previewSize(ImGui::GetContentRegionAvail().x, previewHeight);
	const ImVec2 previewPos = ImGui::GetCursorScreenPos();
	ImDrawList *dl = ImGui::GetWindowDrawList();
	dl->AddRectFilled(previewPos, previewPos + previewSize, alphaOverride(ImGui::GetColorU32(ImGuiCol_ChildBg), 0.72f), scaled(9.0f));
	dl->AddRect(previewPos, previewPos + previewSize, alphaOverride(ImGui::GetColorU32(ImGuiCol_Border), 0.55f), scaled(9.0f));
	if (!draw_game_info_image_contained(selectedPath, previewSize, ImVec2(std::max(1.f, previewSize.x - scaled(14.f)), std::max(1.f, previewSize.y - scaled(14.f)))))
	{
		const std::string missingText = std::string(selectedLabel) + " missing";
		const char *missing = missingText.c_str();
		const ImVec2 textSize = ImGui::CalcTextSize(missing);
		dl->AddCircle(previewPos + previewSize * 0.5f - ImVec2(0.f, scaled(22.f)), scaled(14.0f),
				alphaOverride(ImGui::GetColorU32(ImGuiCol_TextDisabled), 0.86f), 32, scaled(2.0f));
		dl->AddText(previewPos + (previewSize - textSize) * 0.5f + ImVec2(0.f, scaled(18.f)),
				ImGui::GetColorU32(ImGuiCol_TextDisabled), missing);
	}

	ImGui::Spacing();
	ImGui::Separator();
	ImGui::Spacing();
	ImGui::PushFont(game_info_body_font(), scaled(17.f));
	ImGui::TextColored(blendThemeColor(ImGuiCol_TextDisabled, ImGuiCol_HeaderActive, 0.35f), "%s", T("Current Media"));
	ImGui::SameLine(scaled(128.0f));
	ImGui::TextColored(ImGui::GetStyle().Colors[ImGuiCol_Text], "%s", selectedLabel);
	ImGui::TextColored(blendThemeColor(ImGuiCol_TextDisabled, ImGuiCol_HeaderActive, 0.35f), "%s", T("Status"));
	ImGui::SameLine(scaled(128.0f));
	ImGui::TextColored(found ? themeStatusColor("success", ImVec4(0.20f, 0.76f, 0.38f, 1.0f))
			: CustomTheme::roleColor("warning", ImGui::GetStyle().Colors[ImGuiCol_TextDisabled], "media.status"),
			"%s", found ? T("Found") : T("Missing"));

	ImGui::PopFont();
	ImGui::EndChild();
}

static void draw_library_hover_description_card(const GameMedia& game, float height, float scale)
{
	if (!ImGui::BeginChild("##libraryHoverDetails", ImVec2(0.0f, height), true, ImGuiWindowFlags_DragScrolling))
	{
		ImGui::EndChild();
		return;
	}
	scrollWindowFromTouch();

	ImGui::PushFont(game_info_body_font(), 17.f * scale);
	ImGui::TextColored(blendThemeColor(ImGuiCol_TextDisabled, ImGuiCol_HeaderActive, 0.4f), "%s", T("Details"));
	ImGui::Spacing();
	// Wrap metadata values so a long developer/publisher cannot leave the panel.
	for (const auto& row : {std::pair{T("Players"), game.players},
			std::pair{T("Released"), format_game_info_release_date(game.releaseDate)},
			std::pair{T("Genre"), game.genre}, std::pair{T("Developer"), game.developer},
			std::pair{T("Publisher"), game.publisher}})
	{
		ImGui::TextColored(blendThemeColor(ImGuiCol_TextDisabled, ImGuiCol_HeaderActive, 0.35f), "%s", row.first);
		ImGui::SameLine(100.f * scale);
		ImGui::TextWrapped("%s", game_info_value(row.second));
	}

	ImGui::Spacing();
	ImGui::Separator();
	ImGui::Spacing();
	ImGui::TextColored(blendThemeColor(ImGuiCol_TextDisabled, ImGuiCol_HeaderActive, 0.4f), "%s", T("Description"));
	ImGui::Spacing();
	const float wrapWidth = std::min(ImGui::GetContentRegionAvail().x, 760.f * scale);
	if (ImGui::BeginChild("##libraryHoverDescriptionText", ImVec2(0.0f, 0.0f), false, ImGuiWindowFlags_DragScrolling))
	{
		scrollWindowFromTouch();
		ImGui::PushFont(game_info_body_font(), 17.f * scale);
		ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrapWidth);
		if (game.desc.empty())
			ImGui::TextDisabled("%s", T("No description available."));
		else
			ImGui::TextUnformatted(game.desc.c_str());
		ImGui::PopTextWrapPos();
		ImGui::PopFont();
	}
	ImGui::EndChild();
	ImGui::PopFont();
	ImGui::EndChild();
}

static int draw_library_hover_status_strip(const std::vector<GameInfoMediaEntry>& mediaEntries, float height, float scale, bool& popupOpen)
{
	if (!ImGui::BeginChild("##libraryHoverMediaStatus", ImVec2(0.f, height), true,
			ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
	{
		ImGui::EndChild();
		return -1;
	}
	ImGui::PushFont(game_info_body_font(), 16.f * scale);
	const int foundCount = static_cast<int>(std::count_if(mediaEntries.begin(), mediaEntries.end(),
			[](const auto& media) { return !media.path.empty(); }));
	ImGui::Text(T("Media: %d / %d available"), foundCount, static_cast<int>(mediaEntries.size()));
	ImGui::SameLine();
	const auto* selected = selected_game_info_media(mediaEntries);
	ImGui::SetNextItemWidth(std::max(1.f, ImGui::GetContentRegionAvail().x));
	int clicked = -1;
	popupOpen = ImGui::BeginCombo("##hoverMedia", selected ? selected->label : T("Media"));
	if (popupOpen)
	{
		for (size_t i = 0; i < mediaEntries.size(); ++i)
		{
			const auto& entry = mediaEntries[i];
			const std::string label = std::string(entry.label) + (entry.path.empty() ? " (not available yet)" : "");
			if (ImGui::Selectable(label.c_str(), entry.selected)) clicked = static_cast<int>(i);
		}
		ImGui::EndCombo();
	}
	ImGui::PopFont();
	ImGui::EndChild();
	return clicked;
}

static void draw_library_game_info_hover(const GameMedia& game, const GameBoxart* displayArt = nullptr)
{
#if defined(__ANDROID__)
	(void)game;
	(void)displayArt;
#else
	static std::string hoveredGameId;
	static double hoverStartTime = 0.0;
	static ImVec2 hoverStartMousePos;
	static HoverGameInfoCache hoverCache;
	static ImVec2 hoverPanelPos;
	static ImVec2 hoverPanelMin;
	static ImVec2 hoverPanelMax;
	static bool hasHoverPanelPos = false;
	static int previousHoverDelay = 0;

	const int hoverDelay = std::clamp(config::LibraryGameInfoHoverDelay.get(), 1, 11);
	// Restart the timer and discard cached panel state when the preference changes.
	if (resetLibraryGameInfoHoverState || previousHoverDelay != hoverDelay)
	{
		hoveredGameId.clear();
		hoverStartTime = 0.0;
		hoverStartMousePos = ImVec2();
		hoverCache = {};
		hasHoverPanelPos = false;
		hoverPanelMin = ImVec2();
		hoverPanelMax = ImVec2();
		resetLibraryGameInfoHoverState = false;
		previousHoverDelay = hoverDelay;
	}
	if (hoverDelay == 11)
		return;

	const std::string gameId = !game.path.empty() ? game.path : (!game.fileName.empty() ? game.fileName : game.name);
	const ImVec2 mousePos = ImGui::GetMousePos();
	const ImGuiHoveredFlags hoverFlags = ImGuiHoveredFlags_RectOnly | ImGuiHoveredFlags_NoNavOverride;
	const bool itemHovered = ImGui::IsItemHovered(hoverFlags) && !ImGui::IsMouseDown(ImGuiMouseButton_Left);
	const bool panelHovered = hoveredGameId == gameId
			&& mousePos.x >= hoverPanelMin.x && mousePos.x <= hoverPanelMax.x
			&& mousePos.y >= hoverPanelMin.y && mousePos.y <= hoverPanelMax.y;
	if (!itemHovered && !panelHovered && !(hoverCache.gameId == gameId && hoverCache.mediaPopupOpen))
		return;

	const float mouseDeltaX = mousePos.x - hoverStartMousePos.x;
	const float mouseDeltaY = mousePos.y - hoverStartMousePos.y;
	const float movementThreshold = uiScaled(6.0f);
	if (itemHovered && (hoveredGameId != gameId || mouseDeltaX * mouseDeltaX + mouseDeltaY * mouseDeltaY > movementThreshold * movementThreshold))
	{
		hoveredGameId = gameId;
		hoverStartTime = ImGui::GetTime();
		hoverStartMousePos = mousePos;
		hoverCache = {};
		hasHoverPanelPos = false;
	}
	const double hoverElapsed = ImGui::GetTime() - hoverStartTime;
	if (hoverElapsed < hoverDelay)
		return;
	if (!hoverCache.ready || hoverCache.gameId != gameId)
	{
		hoverCache.gameId = gameId;
		hoverCache.art = displayArt != nullptr ? *displayArt : getLibraryDisplayArtwork(game, 0.0);
		hoverCache.media = load_game_info_media(game);
		GameMedia details = game;
		hoverCache.art.applyMetadata(details);
		hoverCache.title = game_info_title(details);
		hoverCache.selectedMediaIndex = default_game_info_media_index(hoverCache);
		hoverCache.ready = true;
	}

	const ImGuiViewport *viewport = ImGui::GetMainViewport();
	const ImVec2 displaySize = viewport->Size;
	// Fit the complete panel to the viewport before assigning child heights. A
	// minimum child size must never force the media controls below the window.
	const float scale = std::min(uiScaled(1.f), std::max(0.65f,
			std::min(displaySize.x / 760.f, displaySize.y / 620.f)));
	const float margin = 12.f * scale;
	const float hoverWidth = std::max(1.f, std::min(displaySize.x - margin * 2.f, 1180.f * scale));
	const float hoverHeight = std::max(1.f, std::min(displaySize.y - margin * 2.f, 720.f * scale));
	if (itemHovered || !hasHoverPanelPos)
	{
		hoverPanelPos = ImGui::GetMousePos() + ScaledVec2(18.0f, 18.0f);
		if (hoverPanelPos.x + hoverWidth > viewport->Pos.x + displaySize.x - uiScaled(12.0f))
			hoverPanelPos.x = ImGui::GetMousePos().x - hoverWidth - uiScaled(18.0f);
		if (hoverPanelPos.y + hoverHeight > viewport->Pos.y + displaySize.y - uiScaled(12.0f))
			hoverPanelPos.y = viewport->Pos.y + displaySize.y - hoverHeight - uiScaled(12.0f);
		hoverPanelPos.x = std::max(viewport->Pos.x + uiScaled(12.0f), hoverPanelPos.x);
		hoverPanelPos.y = std::max(viewport->Pos.y + uiScaled(12.0f), hoverPanelPos.y);
		hasHoverPanelPos = true;
	}
	hoverPanelPos.x = std::clamp(hoverPanelPos.x, viewport->Pos.x + margin,
			viewport->Pos.x + std::max(margin, displaySize.x - hoverWidth - margin));
	hoverPanelPos.y = std::clamp(hoverPanelPos.y, viewport->Pos.y + margin,
			viewport->Pos.y + std::max(margin, displaySize.y - hoverHeight - margin));
	hoverPanelMin = hoverPanelPos;
	hoverPanelMax = hoverPanelPos + ImVec2(hoverWidth, hoverHeight);

	ImGui::GetBackgroundDrawList()->AddRectFilled(viewport->Pos, viewport->Pos + viewport->Size,
			alphaOverride(ImGui::GetColorU32(ImGuiCol_WindowBg), 0.58f));
	ImGui::SetNextWindowPos(hoverPanelPos, ImGuiCond_Always);
	ImGui::SetNextWindowSize(ImVec2(hoverWidth, hoverHeight), ImGuiCond_Always);
	ImguiStyleVar windowPadding(ImGuiStyleVar_WindowPadding, ImVec2(18.f * scale, 16.f * scale));
	ImguiStyleVar framePadding(ImGuiStyleVar_FramePadding, ImVec2(10.f * scale, 6.f * scale));
	ImguiStyleVar itemSpacing(ImGuiStyleVar_ItemSpacing, ImVec2(12.f * scale, 8.f * scale));
	ImguiStyleVar windowRounding(ImGuiStyleVar_WindowRounding, uiScaled(12.0f));
	ImguiStyleVar childRounding(ImGuiStyleVar_ChildRounding, uiScaled(10.0f));
	ImguiStyleVar frameRounding(ImGuiStyleVar_FrameRounding, uiScaled(8.0f));
	ImguiStyleVar borderSize(ImGuiStyleVar_WindowBorderSize, 0.0f);
	ImguiStyleColor borderColor(ImGuiCol_Border, blendThemeColor(ImGuiCol_Border, ImGuiCol_HeaderActive, 0.35f, 0.65f));
	ImguiStyleColor childBgColor(ImGuiCol_ChildBg, blendThemeColor(ImGuiCol_WindowBg, ImGuiCol_ChildBg, 0.45f, 0.96f));
	ImguiStyleColor windowBgColor(ImGuiCol_WindowBg, ImGui::GetStyle().Colors[ImGuiCol_WindowBg]);
	const ImGuiWindowFlags windowFlags = ImGuiWindowFlags_NoDecoration
			| ImGuiWindowFlags_NoSavedSettings
			| ImGuiWindowFlags_NoNav
			| ImGuiWindowFlags_NoMove;
	if (!ImGui::Begin("##libraryGameInfoHover", nullptr, windowFlags))
	{
		ImGui::End();
		return;
	}

	const float width = ImGui::GetContentRegionAvail().x;
	const std::vector<GameInfoMediaEntry> mediaEntries = make_game_info_media_entries(hoverCache);
	GameMedia details = game;
	hoverCache.art.applyMetadata(details);
	ImGui::PushFont(game_info_body_font(), 17.f * scale);
	const float contentHeight = ImGui::GetContentRegionAvail().y;
	const float heroHeight = std::min(144.f * scale, contentHeight * 0.28f);
	const float statusHeight = std::min(54.f * scale, contentHeight * 0.14f);
	const float gap = ImGui::GetStyle().ItemSpacing.y;
	draw_library_hover_hero(hoverCache, details, width, heroHeight, scale);

	const bool stacked = width < 600.f * scale;
	const float mainHeight = std::max(1.f, ImGui::GetContentRegionAvail().y - statusHeight - gap * 2.f);
	if (stacked)
	{
		const float mediaHeight = mainHeight * 0.42f;
		draw_library_hover_media_card(mediaEntries, width, mediaHeight, scale);
		draw_library_hover_description_card(details, std::max(1.f, mainHeight - mediaHeight - gap), scale);
	}
	else
	{
		const float mediaWidth = width * 0.36f;
		draw_library_hover_media_card(mediaEntries, mediaWidth, mainHeight, scale);
		ImGui::SameLine(0.f, 14.f * scale);
		draw_library_hover_description_card(details, mainHeight, scale);
	}
	const int clickedMediaIndex = draw_library_hover_status_strip(mediaEntries, statusHeight, scale, hoverCache.mediaPopupOpen);
	ImGui::PopFont();
	if (clickedMediaIndex >= 0)
		hoverCache.selectedMediaIndex = clickedMediaIndex;
	ImGui::End();
#endif
}

#ifdef USE_GGPO
static bool canPlayOnline(const GameMedia& game)
{
	return heldNetplayPath.empty() && !pendingRackLaunch && !game.device && !game.arcade
			&& game.system == "Dreamcast" && !game.path.empty()
			&& discimage::supportsExtension(get_file_extension(game.fileName));
}

static void drawPlayOnlineAction(const GameMedia& game, bool themed = false)
{
	if (gui_state != GuiState::Main)
		return;
	if (ImGui::IsItemFocused() && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceUp, false) && canPlayOnline(game))
		netplayLobby.open(game);
	if (themed || (!ImGui::IsMouseReleased(ImGuiMouseButton_Right) && !ImGui::IsPopupOpen("##online"))
			|| !canPlayOnline(game) || !ImGui::BeginPopupContextItem("##online"))
		return;
	if (ImGui::MenuItem(T("Play Online")))
		netplayLobby.open(game);
	ImGui::EndPopup();
}
#endif

static bool openLibraryNetplay(const GameMedia& game)
{
#ifdef USE_GGPO
	if (gui_state == GuiState::Main && config::GGPOEnable && canPlayOnline(game))
	{
		netplayLobby.open(game);
		return true;
	}
#endif
	return false;
}

static void gui_display_game_info()
{
	GameMedia game = selectedGameForInfo;
	const GameBoxart art = getLibraryDisplayArtwork(game, 0.0);
	art.applyMetadata(game);
	const GameInfoMedia media = load_game_info_media(game);

	ImVec2 windowPos(static_cast<float>(insetLeft), static_cast<float>(insetTop));
	const ImVec2 displaySize = ImGui::GetIO().DisplaySize;
	ImVec2 windowSize(std::max(0.f, displaySize.x - insetLeft - insetRight),
			std::max(0.f, displaySize.y - insetTop - insetBottom));
	ImGui::SetNextWindowPos(windowPos);
	ImGui::SetNextWindowSize(windowSize);
	ImguiStyleVar _1(ImGuiStyleVar_WindowRounding, 0);
	ImguiStyleVar _2(ImGuiStyleVar_WindowBorderSize, 0);

	if (ImGui::Begin("##gameInfo", nullptr, ImGuiWindowFlags_NoDecoration))
	{
		ImguiStyleVar _3(ImGuiStyleVar_FramePadding, ScaledVec2(18, 12));
		ImguiStyleVar _4(ImGuiStyleVar_ItemSpacing, ScaledVec2(0, 10));

		if (ImGui::Button(T("Close")))
			gui_setState(GuiState::Main);
#ifdef USE_GGPO
		if (canPlayOnline(game))
		{
			ImGui::SameLine(0, uiScaled(10.f));
			if (ImGui::Button(T("Play Online")))
			{
				netplayLobby.open(game);
				gui_setState(GuiState::Main);
			}
		}
#endif
		if (ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight))
			gui_setState(GuiState::Main);

		ImGui::Dummy(ScaledVec2(0, 4));
		if (!media.titleImagePath.empty())
		{
			const float headerWidth = std::min(windowSize.x - ImGui::GetStyle().WindowPadding.x * 2.0f, uiScaled(520.0f));
			draw_game_info_image(media.titleImagePath, ImVec2(headerWidth, uiScaled(92.0f)));
		}
		else
		{
			ImGui::PushFont(nullptr, uiLargeFontSize());
			ImGui::TextWrapped("%s", game_info_title(game).c_str());
			ImGui::PopFont();
		}
		ImGui::Separator();

		const float contentWidth = ImGui::GetContentRegionAvail().x;
		const float leftWidth = std::min(contentWidth * 0.42f, uiScaled(430.0f));
		const float rightWidth = std::max(uiScaled(260.0f), contentWidth - leftWidth - ImGui::GetStyle().ItemSpacing.x);
		const float panelHeight = ImGui::GetContentRegionAvail().y - uiScaled(8.0f);

		if (ImGui::BeginChild("##gameInfoMedia", ImVec2(leftWidth, panelHeight), false, ImGuiWindowFlags_DragScrolling))
		{
			scrollWindowFromTouch();
			const float previewSize = std::min(leftWidth, panelHeight * 0.78f);
			if (!draw_game_info_image(media.mixImagePath.empty() ? art.boxartPath : media.mixImagePath, ImVec2(previewSize, previewSize)))
			{
				ImGui::Dummy(ImVec2(previewSize, previewSize * 0.6f));
				ImGui::TextDisabled("%s", T("No media preview"));
			}
		}
		ImGui::EndChild();

		ImGui::SameLine();

		if (ImGui::BeginChild("##gameInfoDetails", ImVec2(rightWidth, panelHeight), false, ImGuiWindowFlags_DragScrolling))
		{
			scrollWindowFromTouch();
			if (ImGui::BeginTable("##gameInfoStats", 2, ImGuiTableFlags_SizingStretchSame))
			{
				ImGui::TableNextColumn();
				draw_game_info_stat("Players", game.players);
				ImGui::TableNextColumn();
				draw_game_info_stat("Released", format_game_info_release_date(game.releaseDate));
				ImGui::TableNextColumn();
				draw_game_info_stat("Genre", game.genre);
				ImGui::TableNextColumn();
				draw_game_info_stat("Developer", game.developer);
				ImGui::TableNextColumn();
				draw_game_info_stat("Publisher", game.publisher);
				ImGui::EndTable();
			}

			ImGui::Separator();
			ImGui::TextDisabled("%s", T("Description"));
			if (game.desc.empty())
				ImGui::TextDisabled("%s", T("No description available."));
			else
				ImGui::TextWrapped("%s", game.desc.c_str());

			ImGui::Separator();
			ImGui::TextDisabled("%s", T("MEDIA:"));
			ImGui::SameLine(0.0f, uiScaled(10.0f));
			draw_game_info_media_label("Mix", !media.mixImagePath.empty());
			draw_game_info_media_label("Cover", !media.coverPath.empty());
			draw_game_info_media_label("Case", !media.casePath.empty());
			draw_game_info_media_label("Screenshot", !media.screenshotPath.empty());
			draw_game_info_media_label("Marquee", !media.titleImagePath.empty());
			draw_game_info_media_label("Title Screen", !media.titleScreenPath.empty());
			draw_game_info_media_label("Fan Art", !media.fanArtPath.empty());
			draw_game_info_media_label("Physical", !media.physicalPath.empty());
			draw_game_info_media_label("Manual", !media.manualPath.empty());
			ImGui::NewLine();

			if (!media.manualPath.empty())
			{
				ImGui::TextDisabled("%s", T("Manual"));
				ImGui::TextWrapped("%s", media.manualPath.c_str());
			}
		}
		ImGui::EndChild();
	}
	ImGui::End();
}

static void gui_set_library_game_info(const GameMedia& game)
{
	selectedGameForInfo = game;
	gui_setState(GuiState::GameInfo);
}

static void resetLibraryLongPress()
{
	libraryLongPress = {};
	touchedLibraryItemThisFrame = false;
}

static void resetLibraryGameInfoHover()
{
	resetLibraryGameInfoHoverState = true;
}

static void updateLibraryLongPress(const GameMedia& game, const std::string& gameId, bool itemActive)
{
#if defined(__ANDROID__)
	if (!mouseTouchscreen || gui_state != GuiState::Main)
		return;
#else
	(void)game;
	(void)gameId;
	(void)itemActive;
#endif

#if defined(__ANDROID__)
	if (ImGui::IsMouseDragging(ImGuiMouseButton_Left))
	{
		resetLibraryLongPress();
		return;
	}
	if (!itemActive)
		return;

	touchedLibraryItemThisFrame = true;
	if (!libraryLongPress.tracking || libraryLongPress.gameId != gameId)
	{
		libraryLongPress = {};
		libraryLongPress.tracking = true;
		libraryLongPress.startTime = ImGui::GetTime();
		libraryLongPress.gameId = gameId;
		libraryLongPress.game = game;
		return;
	}

	if (!libraryLongPress.opened && (ImGui::GetTime() - libraryLongPress.startTime >= GAME_INFO_LONG_PRESS_SECONDS))
	{
		libraryLongPress.opened = true;
		libraryLongPress.tracking = false;
		gui_set_library_game_info(game);
	}
#endif
}

static bool gameImageButton(ImguiTexture& texture, const std::string& tooltip, ImVec2 size,
		const std::string& gameName, float fallbackTitleSize = 0.0f)
{
	(void)tooltip;
	// Library artwork keeps a two-pixel highlight border regardless of the
	// general UI scale. ImageButton otherwise inherits scaled FramePadding,
	// which makes the artwork shrink inside an unchanged library card.
	ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.0f, 2.0f));
	const float radius = CustomTheme::activeLayout().artworkCornerRadius;
	bool pressed = texture.button("##imagebutton", size, gameName, ImVec4(0, 0, 0, 0), ImVec4(1, 1, 1, 1),
			fallbackTitleSize, radius < 0.0f ? 0.0f : uiScaled(radius));
	ImGui::PopStyleVar();

    return pressed;
}

static double getLibraryIconAnimationClock()
{
	static double animationStart = 0.0;
	static bool libraryWasOpen = false;
	const bool libraryOpen = gui_state == GuiState::Main || gui_state == GuiState::SelectDisk;

	if (libraryOpen && !libraryWasOpen)
		animationStart = ImGui::GetTime();
	libraryWasOpen = libraryOpen;
	return std::max(0.0, ImGui::GetTime() - animationStart);
}

static GameBoxart getLibraryDisplayArtwork(const GameMedia& game, double animationClock)
{
	GameBoxart art;
	if (game.device)
		return art;

	// Automatic Dreamcast downloads are inventoried once by the library batch.
	// Rendering tiles must not repeat queue/file checks every frame. Keep the
	// standalone path for arcade scraping and local-only disc-header discovery.
	art = game.arcade || !config::FetchBoxart
		? boxart.getBoxartAndLoad(game, false) : boxart.getBoxart(game);
#ifdef USE_HIKARU
	// Cached artwork can retain a title from an older scanner. Use the
	// current library title while keeping the cached artwork and metadata.
	if (game.arcade && !game.name.empty() && hikaru::findGame(get_file_basename(game.fileName)))
		art.name = game.name;
#endif
	const std::string localCoverOverride = boxart.getLibraryCoverMediaPath(game);
	if (!localCoverOverride.empty())
		art.boxartPath = localCoverOverride;
	const auto source = static_cast<config::LibraryImageSourceMode>(config::LibraryImageSource.get());
	switch (source)
	{
	case config::LibraryImageSourceMode::CurrentArtwork:
		return art;

	case config::LibraryImageSourceMode::VmuSaveIcon:
	case config::LibraryImageSourceMode::VmuThenCurrentArtwork: {
		const bool animate = config::VmuIconMode.get() == static_cast<int>(config::VmuIconPlaybackMode::Active);
		const std::string vmuIconPath = getCachedVmuIconPath(game, art.uniqueId, animate, animationClock);
		if (!vmuIconPath.empty())
			art.boxartPath = vmuIconPath;
		return art;
	}

	case config::LibraryImageSourceMode::CurrentArtworkThenVmu:
		if (art.boxartPath.empty())
		{
			const bool animate = config::VmuIconMode.get() == static_cast<int>(config::VmuIconPlaybackMode::Active);
			const std::string vmuIconPath = getCachedVmuIconPath(game, art.uniqueId, animate, animationClock);
			if (!vmuIconPath.empty())
				art.boxartPath = vmuIconPath;
		}
		return art;
	}

	return art;
}

static std::string formatLibrarySize(size_t size)
{
	if (size == 0)
		return "";

	constexpr size_t KiB = 1024;
	constexpr size_t MiB = KiB * 1024;
	if (size < MiB)
		return std::to_string((size + KiB - 1) / KiB) + " KB";
	return std::to_string((size + MiB - 1) / MiB) + " MB";
}

static std::string formatLibraryPlaytime(u64 seconds)
{
	constexpr u64 secondsPerMinute = 60;
	constexpr u64 secondsPerHour = secondsPerMinute * 60;
	constexpr u64 secondsPerDay = secondsPerHour * 24;
	const auto value = static_cast<unsigned long long>(seconds);
	if (seconds >= secondsPerDay)
		return strprintf(T("%llud %lluh"), value / secondsPerDay, (seconds % secondsPerDay) / secondsPerHour);
	if (seconds >= secondsPerHour)
		return strprintf(T("%lluh %llum"), value / secondsPerHour, (seconds % secondsPerHour) / secondsPerMinute);
	if (seconds >= secondsPerMinute)
		return strprintf(T("%llum"), value / secondsPerMinute);
	return strprintf(T("%llus"), value);
}

static bool drawLibraryFavouriteButton(const GameMedia& game, bool coverOverlay = false, const ImVec2& size = ImVec2(0.0f, 0.0f))
{
	if (gui_state == GuiState::SelectDisk || game.device || game.path.empty())
		return false;
	const bool favourite = library::isFavourite(game.path, config::LibraryFavourites.get());
	const char *label = favourite ? T("Remove from favourites") : T("Add to favourites");
	const ImVec4 favouriteColor = ImGui::GetStyle().Colors[ImGuiCol_ButtonActive];
	if (coverOverlay)
	{
		const float scale = size.x / uiScaled(34.0f);
		ImVec4 buttonColor = ImGui::GetStyle().Colors[ImGuiCol_FrameBg];
		ImVec4 hoveredColor = ImGui::GetStyle().Colors[ImGuiCol_FrameBgHovered];
		ImVec4 activeColor = ImGui::GetStyle().Colors[ImGuiCol_FrameBgActive];
		ImVec4 borderColor = ImGui::GetStyle().Colors[ImGuiCol_TextDisabled];
		buttonColor.w = 0.92f;
		hoveredColor.w = 0.98f;
		activeColor.w = 1.0f;
		borderColor.w = 0.48f;
		ImGui::PushStyleColor(ImGuiCol_Button, buttonColor);
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hoveredColor);
		ImGui::PushStyleColor(ImGuiCol_ButtonActive, activeColor);
		ImGui::PushStyleColor(ImGuiCol_Border, borderColor);
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, uiScaled(5.0f) * scale);
		ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, scale);
		ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * scale);
	}
	ImGui::PushStyleColor(ImGuiCol_Text, favourite ? favouriteColor : ImGui::GetStyle().Colors[ImGuiCol_Text]);
	const bool pressed = ImGui::Button((std::string(ICON_FA_STAR) + "##favourite_" + game.path).c_str(), size);
	ImGui::PopStyleColor();
	if (coverOverlay)
		ImGui::PopFont();
	gameTooltip(label);
	if (coverOverlay)
	{
		ImGui::PopStyleVar(3);
		ImGui::PopStyleColor(4);
	}
	if (!pressed)
		return false;
	std::vector<std::string> favourites = config::LibraryFavourites.get();
	library::setFavourite(game.path, !favourite, favourites);
	config::LibraryFavourites.set(favourites);
	config::LibraryFavourites.save();
	return true;
}

static bool drawLibraryCoverButton(ImguiTexture& texture, const std::string& tooltip, const ImVec2& size,
		const std::string& title, float fallbackTitleSize, const GameMedia& game, const GameBoxart *art,
		float overlayScale, bool& favouritePressed)
{
	if (gui_state == GuiState::SelectDisk || game.device || game.path.empty())
	{
		const bool pressed = gameImageButton(texture, tooltip, size, title, fallbackTitleSize);
		updateLibraryLongPress(game, game.path.empty() ? "bios" : game.path, ImGui::IsItemActive());
		if (ImGui::IsItemHovered())
			draw_library_game_info_hover(game, art);
		return pressed;
	}

	const ImVec2 coverMin = ImGui::GetCursorScreenPos();
	const ImVec2 buttonSize(uiScaled(34.0f) * overlayScale, uiScaled(34.0f) * overlayScale);
	const float inset = uiScaled(6.0f) * overlayScale;
	const ImVec2 starMin(coverMin.x + size.x - buttonSize.x - inset, coverMin.y + inset);
	ImDrawList *drawList = ImGui::GetWindowDrawList();
	ImDrawListSplitter splitter;
	splitter.Split(drawList, 2);
	splitter.SetCurrentChannel(drawList, 1);
	ImGui::SetCursorScreenPos(starMin);
	favouritePressed = drawLibraryFavouriteButton(game, true, buttonSize);
	splitter.SetCurrentChannel(drawList, 0);
	ImGui::SetCursorScreenPos(coverMin);
	const bool pressed = gameImageButton(texture, tooltip, size, title, fallbackTitleSize);
	const ImVec2 mouse = ImGui::GetIO().MousePos;
	const bool mouseOverStar = mouse.x >= starMin.x && mouse.x <= starMin.x + buttonSize.x
			&& mouse.y >= starMin.y && mouse.y <= starMin.y + buttonSize.y;
	splitter.Merge(drawList);
	updateLibraryLongPress(game, game.path, ImGui::IsItemActive() && !mouseOverStar);
#ifdef USE_GGPO
	if (!mouseOverStar)
		drawPlayOnlineAction(game);
#endif
	if (!mouseOverStar)
		draw_library_game_info_hover(game, art);
	return pressed;
}

static void startLibraryGame(const GameMedia& game, const GameBoxart& art, bool resume)
{
	if (openLibraryNetplay(game))
		return;
	librarySavestateCacheInvalidated = true;
	// Recheck on activation: another save may have been written since the card was rendered.
	const SavestateInfo state = resume ? dc_getLatestStateForGame(game.path) : SavestateInfo{};
	if (resume && state.path.empty())
	{
		gui_error(T("No save state is available for this game. Choose Start Fresh to play."));
		return;
	}
	settings.content.title = art.name;
	if (settings.content.title.empty() || settings.content.title == game.fileName)
		settings.content.title = get_file_basename(game.fileName);
	const std::string path = game.path;
	scanner.get_mutex().unlock();
	gui_start_library_game(path, resume, state.path);
	scanner.get_mutex().lock();
}

class LibraryStateThumbnail : public ImguiTexture
{
public:
	LibraryStateThumbnail(const SavestateInfo& state) : path(state.path), modified(state.creationDate) {}

	ImTextureID getId() override
	{
		if (path.empty() || modified == 0 || imguiDriver == nullptr)
			return {};
		const std::string textureName = "library_state_thumbnail:" + path;
		static std::vector<Entry> cache;
		if (libraryStateThumbnailCacheInvalidated)
		{
			for (const Entry& entry : cache)
				imguiDriver->deleteTexture("library_state_thumbnail:" + entry.path);
			cache.clear();
			libraryStateThumbnailCacheInvalidated = false;
		}
		auto found = std::find_if(cache.begin(), cache.end(), [this](const Entry& entry) { return entry.path == path; });
		if (found != cache.end())
		{
			if (found->modified == modified)
			{
				// Keep failed previews cached; retry only when a previously uploaded texture was lost.
				if (found->id == ImTextureID{})
					return {};
				found->id = imguiDriver->getTexture(textureName);
				if (found->id != ImTextureID{})
					return found->id;
				cache.erase(found);
			}
			else
			{
				imguiDriver->deleteTexture(textureName);
				cache.erase(found);
			}
		}
		if (cache.size() >= 16)
		{
			imguiDriver->deleteTexture("library_state_thumbnail:" + cache.front().path);
			cache.erase(cache.begin());
		}

		Entry entry { path, modified, {} };
		StateScreenshot image(path);
		if (image.pixels)
		{
			try {
				entry.id = imguiDriver->updateTextureAndAspectRatio(textureName, image.pixels.get(), image.width, image.height, false);
			} catch (...) {
				// Keep artwork visible if the renderer cannot upload the preview.
			}
		}
		cache.push_back(entry);
		return entry.id;
	}

private:
	struct Entry { std::string path; time_t modified; ImTextureID id; };
	std::string path;
	time_t modified;
};

static void drawLibraryStatePreview(const SavestateInfo& state)
{
	if (!ImGui::IsItemHovered())
		return;
	LibraryStateThumbnail texture(state);
	if (texture.getId() != ImTextureID{})
	{
		ImGui::BeginTooltip();
		texture.draw(ImVec2(uiScaled(240.0f), uiScaled(135.0f)));
		ImGui::EndTooltip();
	}
}

static void centerTableCellCursor(const ImVec2& contentSize, float rowContentHeight, bool centerX)
{
	ImVec2 pos = ImGui::GetCursorScreenPos();
	pos.y += std::max(0.0f, (rowContentHeight - contentSize.y) * 0.5f);
	if (centerX)
		pos.x += std::max(0.0f, (ImGui::GetContentRegionAvail().x - contentSize.x) * 0.5f);
	ImGui::SetCursorScreenPos(pos);
}

static void textTableCellCentered(const std::string& text, float rowContentHeight, bool centerX = true)
{
	if (text.empty())
		return;
	centerTableCellCursor(ImGui::CalcTextSize(text.c_str()), rowContentHeight, centerX);
	ImGui::TextUnformatted(text.c_str());
}

static bool prepareThemedLibraryItem(const GameMedia& source, library::View view,
		const SettingsUI::TextFilter& filter, const std::vector<std::string>& mediaSources,
		double animationClock, GameMedia& game, GameBoxart& art, themes::LibraryItem& item, bool showSystemEntries)
{
	if (!showSystemEntries && (source.device || source.path.empty())) return false;
	game = source;
	art = getLibraryDisplayArtwork(game, animationClock);
	art.applyMetadata(game);
	std::string title = art.name.empty() ? game.name : art.name;
	if (view == library::View::ContinuePlaying)
	{
		if (!art.name.empty())
			title = art.name;
		if (!art.searchName.empty() && (title.empty() || title == game.fileName
				|| title == get_file_basename(game.fileName)))
			title = art.searchName;
	}
	const std::string searchable = title + '\n' + game.name;
	if (!filter.PassFilter(searchable.c_str()))
		return false;

	item.id = game.path.empty() ? "bios" : game.path;
	item.title = title;
	item.image = art.boxartPath;
	item.canFavourite = !game.device && !game.path.empty();
	item.favourite = item.canFavourite && library::isFavourite(game.path, config::LibraryFavourites.get());
	item.isGame = item.canFavourite;
	const SavestateInfo& latestState = librarySavestateCache.peek(game.path);
	item.canResume = item.isGame && !latestState.path.empty();
	item.playTimeSeconds = art.playTimeSeconds.value_or(0);
	item.metadata = {
		{"title", title}, {"description", game.desc},
		{"developer", game.developer}, {"publisher", game.publisher}, {"genre", game.genre},
		{"players", game.players}, {"system", game.system}, {"releaseDate", format_game_info_release_date(game.releaseDate.empty() ? art.releaseDate : game.releaseDate)},
		{"productId", art.uniqueId}, {"region", art.region == 0 ? std::string() : library::regionLabel(art.region)},
		{"format", game.path.empty() ? "BIOS" : get_file_extension(game.path)},
		{"playTime", art.playTimeSeconds.has_value() ? formatLibraryPlaytime(*art.playTimeSeconds) : std::string()},
		{"lastPlayed", ""}, {"saveDate", item.canResume ? formatShortDateTime(latestState.creationDate) : std::string()},
		{"size", formatLibrarySize(game.size)}
	};
	const time_t lastPlayed = getLibraryGameLastBooted(game, art.uniqueId);
	item.lastPlayed = lastPlayed;
	if (lastPlayed != 0)
		item.metadata["lastPlayed"] = formatShortDateTime(lastPlayed);

	for (const std::string& sourceMedia : mediaSources)
	{
		if (sourceMedia == "disc")
		{
			// The virtual BIOS disc is bundled, so resolve it before the theme checks
			// preview availability. Real disc-image reads remain visible-item work.
			item.metadata["artwork.disc"] = !game.device && !game.arcade && game.path.empty() && game.fileName.empty()
					? boxart.getDiscArtPath(game) : std::string();
			continue;
		}
		for (const auto& media : artwork::mediaTypes)
			if (sourceMedia == media.name)
			{
				item.metadata["artwork." + sourceMedia] = boxart.getCustomMediaPath(game, media.mode);
				break;
			}
	}
	return true;
}

#ifdef TARGET_UWP
void gui_load_game()
{
	using namespace Windows::Storage;
	using namespace Concurrency;

	auto picker = ref new Pickers::FileOpenPicker();
	picker->ViewMode = Pickers::PickerViewMode::List;

	for (auto extension : discimage::extensions)
	{
		std::wstring filter = L".";
		filter.append(extension.begin(), extension.end());
		picker->FileTypeFilter->Append(ref new Platform::String(filter.c_str()));
	}
	picker->FileTypeFilter->Append(".zip");
	picker->FileTypeFilter->Append(".7z");
	picker->FileTypeFilter->Append(".elf");
	if (!config::HideLegacyNaomiRoms)
	{
		picker->FileTypeFilter->Append(".bin");
		picker->FileTypeFilter->Append(".lst");
		picker->FileTypeFilter->Append(".dat");
	}
	picker->SuggestedStartLocation = Pickers::PickerLocationId::DocumentsLibrary;

	create_task(picker->PickSingleFileAsync()).then([](StorageFile ^file) {
		if (file)
		{
			NOTICE_LOG(COMMON, "Picked file: %S", file->Path->Data());
			nowide::stackstring path;
			if (path.convert(file->Path->Data()))
				gui_start_game(path.get());
		}
	});
}
#endif

static void drawThemedLibrary(const themes::Theme& theme, const themes::Layout& requestedLayout,
		const SettingsUI::TextFilter& filter, library::View view, const themes::LibraryActions& actions = {},
		const themes::Layout* pageLayout = nullptr, const std::function<void()>& drawContent = {})
{
	const ImVec2 available = ImGui::GetContentRegionAvail();
	const themes::Layout& layout = themes::responsiveLayout(theme, pageLayout ? *pageLayout : requestedLayout,
			available.x / std::max(1.f, available.y));
	const std::string layoutKey = theme.directory + '/' + layout.id;
	if (pendingRackLaunch && (layout.mode != "rack" || pendingRackLaunch->layoutKey != layoutKey))
		pendingRackLaunch.reset();
	if (pendingRackLaunch && !pendingRackLaunch->visual.texture.empty())
	{
		// Give the selected case priority over other shelf textures in the per-frame load budget.
		ImguiFileTexture(pendingRackLaunch->visual.texture).getId();
	}
	// Scrolling changes the viewport, not the metadata of every game. Retain the
	// prepared cards until their inputs change instead of copying descriptions,
	// formatting history and resolving every artwork path on every rendered frame.
	static std::vector<GameMedia> games, visibleGames;
	static std::vector<GameBoxart> artwork;
	static std::vector<themes::LibraryItem> items;
	static std::vector<size_t> candidateIndices, visibleGameIndices;
	static std::vector<bool> candidateFlags;
	static std::vector<library::Entry> libraryEntries;
	static std::unordered_map<std::string, std::vector<size_t>> gameIndicesByPath;
	static bool prepared = false;
	static int previousFrame = -2;
	static u64 preparedStateRevision = 0;
	static u64 preparedArtworkRevision = 0;
	size_t gameCount;
	u64 scannerGeneration;
	{
		std::lock_guard<std::mutex> lock(scanner.get_mutex());
		gameCount = scanner.get_game_list().size();
		scannerGeneration = scanner.get_generation();
	}
	const bool needsSaveStates = std::any_of(layout.elements.begin(), layout.elements.end(), [](const themes::Element& element) {
		return element.action == "resume" || element.source == "savestate" || element.source == "saveDate"
				|| element.when == "saved" || element.when == "unsaved"
				|| std::find(element.fields.begin(), element.fields.end(), "saveDate") != element.fields.end();
	});
	if (view == library::View::ContinuePlaying || needsSaveStates)
		advanceLibrarySavestates();
	const auto stateFolders = hostfs::getSavestateFolders();
	const LibrarySavestateCache::StateChanges stateChanges = librarySavestateCache.changesSince(preparedStateRevision);
	const Boxart::ArtworkChanges artworkChanges = boxart.artworkChangesSince(preparedArtworkRevision);
	const auto iconSource = themes::iconArtworkSource(config::ThemeIconMedia.get());
	const std::string& browserSource = iconSource ? *iconSource : layout.artworkSource;
	// Resolve each requested media type once per game, including explicit fallbacks.
	std::vector<std::string> mediaSources;
	if (layout.mode == "rack")
		mediaSources.insert(mediaSources.end(), {"cover", "spine"});
	if (!browserSource.empty())
		mediaSources.push_back(browserSource);
	for (const auto& element : layout.elements)
		if (element.type == "artwork")
		{
			if (!element.source.empty())
				mediaSources.push_back(element.source == "preview" ? layout.previewSource : element.source);
			if (element.fallback != "default" && element.fallback != "none")
				mediaSources.push_back(element.fallback);
			if (!element.requiresArtwork.empty())
				mediaSources.push_back(element.requiresArtwork);
		}
	for (const auto& element : layout.elements)
		if (element.type == "button" && element.action == "artwork")
			mediaSources.push_back(element.source);
	std::sort(mediaSources.begin(), mediaSources.end());
	mediaSources.erase(std::unique(mediaSources.begin(), mediaSources.end()), mediaSources.end());
	static library::View lastLibraryView = view;
	if (lastLibraryView != view)
	{
		resetLibraryGameInfoHover();
		lastLibraryView = view;
	}
	const auto key = std::make_tuple(scannerGeneration, gameCount,
			layoutKey, mediaSources, view, std::string(filter.InputBuf), config::LibraryFavourites.get(),
			config::BoxartSourceMode.get(), config::LibraryCoverMedia.get(), config::ArtworkProvider.get(),
			config::FetchBoxart.get(), config::LibraryImageSource.get(), config::ContentPath.get(),
			get_writable_data_path(""), stateFolders.custom, stateFolders.data);
	static auto preparedKey = key;
	const int frame = ImGui::GetFrameCount();
	const bool needsDiscArtwork = std::find(mediaSources.begin(), mediaSources.end(), "disc") != mediaSources.end();
	const bool liveIcons = config::LibraryImageSource.get()
			!= static_cast<int>(config::LibraryImageSourceMode::CurrentArtwork);
	const double animationClock = getLibraryIconAnimationClock();
	const bool fullStateRefresh = (view == library::View::ContinuePlaying || needsSaveStates) && stateChanges.fullRefresh;
	if (!prepared || key != preparedKey || frame != previousFrame + 1 || fullStateRefresh || artworkChanges.fullRefresh)
	{
		prepared = false;
		libraryEntries.clear();
		{
			std::lock_guard<std::mutex> lock(scanner.get_mutex());
			games = scanner.get_game_list();
			// Firmware/device entries must not hide the game-folder prompt.
			if (config::ContentPath.get().empty()) games.clear();

			libraryEntries.reserve(games.size());
			gameIndicesByPath.clear();
			for (size_t i = 0; i < games.size(); ++i)
				if (!games[i].path.empty())
					gameIndicesByPath[games[i].path].push_back(i);
			for (const GameMedia& game : games)
			{
				const time_t latestStateDate = view == library::View::ContinuePlaying && !game.device
						? librarySavestateCache.peek(game.path).creationDate : 0;
				libraryEntries.push_back({game.path, game.name, latestStateDate, game.device, library::systemView(game.system)});
			}
		}

		candidateIndices = library::selectGames(libraryEntries, view,
				config::LibraryFavourites.get());
		candidateFlags.assign(games.size(), false);
		for (size_t gameIndex : candidateIndices)
			candidateFlags[gameIndex] = true;
		visibleGames.clear();
		visibleGameIndices.clear();
		artwork.clear();
		items.clear();
		visibleGames.reserve(candidateIndices.size());
		visibleGameIndices.reserve(candidateIndices.size());
		artwork.reserve(candidateIndices.size());
		items.reserve(candidateIndices.size());
		for (size_t gameIndex : candidateIndices)
		{
			GameMedia game;
			GameBoxart art;
			themes::LibraryItem item;
			if (!prepareThemedLibraryItem(games[gameIndex], view, filter, mediaSources, animationClock,
					game, art, item, layout.showSystemEntries))
				continue;
			items.push_back(std::move(item));
			artwork.push_back(std::move(art));
			visibleGames.push_back(std::move(game));
			visibleGameIndices.push_back(gameIndex);
		}

		// Store the revision captured before preparation. If a worker publishes
		// during this pass, the next frame must pick up that newer result too.
		preparedKey = key;
		preparedStateRevision = stateChanges.revision;
		preparedArtworkRevision = artworkChanges.revision;
		prepared = true;
	}
	else if (!stateChanges.paths.empty() || !artworkChanges.gamePaths.empty())
	{
		std::vector<std::string> changedPaths;
		std::unordered_set<std::string> uniquePaths;
		for (const std::string& path : stateChanges.paths)
			if (uniquePaths.insert(path).second)
				changedPaths.push_back(path);
		for (const std::string& path : artworkChanges.gamePaths)
			if (uniquePaths.insert(path).second)
				changedPaths.push_back(path);

		for (const std::string& path : stateChanges.paths)
		{
			auto found = gameIndicesByPath.find(path);
			if (found == gameIndicesByPath.end())
				continue;
			const time_t stateDate = librarySavestateCache.peek(path).creationDate;
			for (size_t gameIndex : found->second)
			{
				libraryEntries[gameIndex].latestStateDate = stateDate;
				if (view == library::View::ContinuePlaying && stateDate > 0 && !candidateFlags[gameIndex])
				{
					auto position = std::lower_bound(candidateIndices.begin(), candidateIndices.end(), gameIndex,
							[&](size_t left, size_t right) { return library::entryBefore(left, right, libraryEntries, view); });
					candidateIndices.insert(position, gameIndex);
					candidateFlags[gameIndex] = true;
				}
			}
		}

		auto updateCandidateRow = [&](size_t gameIndex) {
			if (!candidateFlags[gameIndex])
				return;
			auto position = std::lower_bound(visibleGameIndices.begin(), visibleGameIndices.end(), gameIndex,
					[&](size_t left, size_t right) { return library::entryBefore(left, right, libraryEntries, view); });
			const size_t row = static_cast<size_t>(position - visibleGameIndices.begin());
			const bool wasVisible = position != visibleGameIndices.end() && *position == gameIndex;
			GameMedia game;
			GameBoxart art;
			themes::LibraryItem item;
			const bool matches = prepareThemedLibraryItem(games[gameIndex], view, filter, mediaSources,
					animationClock, game, art, item, layout.showSystemEntries);
			if (matches)
			{
				if (wasVisible)
				{
					visibleGames[row] = std::move(game);
					artwork[row] = std::move(art);
					items[row] = std::move(item);
				}
				else
				{
					visibleGameIndices.insert(position, gameIndex);
					visibleGames.insert(visibleGames.begin() + row, std::move(game));
					artwork.insert(artwork.begin() + row, std::move(art));
					items.insert(items.begin() + row, std::move(item));
				}
			}
			else if (wasVisible)
			{
				visibleGameIndices.erase(position);
				visibleGames.erase(visibleGames.begin() + row);
				artwork.erase(artwork.begin() + row);
				items.erase(items.begin() + row);
			}
		};

		for (const std::string& path : changedPaths)
		{
			auto found = gameIndicesByPath.find(path);
			if (found == gameIndicesByPath.end())
				continue;
			for (size_t gameIndex : found->second)
				updateCandidateRow(gameIndex);
		}
		preparedStateRevision = stateChanges.revision;
		preparedArtworkRevision = artworkChanges.revision;
	}
	previousFrame = frame;

	int contextAction = -1;
	int favouriteAction = -1;
	bool contextResume = false;
	themes::LibraryLaunch themeLaunch = themes::LibraryLaunch::Default;
	const ImVec2 origin = ImGui::GetCursorScreenPos();
	const ImVec2 canvasSize = ImGui::GetContentRegionAvail();
	std::vector<ImVec4> itemBounds(items.size());
	bool addFolder = false;
	std::function<void()> drawEmptyBrowser;
	if (games.empty()) drawEmptyBrowser = [&] {
		addFolder = drawEmptyLibraryPrompt(!config::ContentPath.get().empty(), scanner.is_scanning());
	};
	const int activated = themes::renderLibrary(layout, theme.directory, items, [&](size_t index) {
		const GameMedia& game = visibleGames[index];
		if (liveIcons && items[index].isGame)
		{
			// Animate/recheck VMU artwork only for clipped or selected items. Its
			// metadata is unchanged, so it must not rebuild every card each frame.
			artwork[index] = getLibraryDisplayArtwork(game, animationClock);
			items[index].image = artwork[index].boxartPath;
		}
		// The browser clips its items before this callback and includes the selected
		// row. Keep asynchronous disc labels current without opening every game.
		if (needsDiscArtwork && !game.device)
			items[index].metadata["artwork.disc"] = boxart.getDiscArtPath(game);
		const ImVec2 itemMin = ImGui::GetItemRectMin();
		const ImVec2 itemMax = ImGui::GetItemRectMax();
		itemBounds[index] = ImVec4(itemMin.x, itemMin.y, itemMax.x, itemMax.y);
		const ImVec2 nextCursor = ImGui::GetCursorScreenPos();
		const bool itemActive = ImGui::IsItemActive();
		const bool itemHovered = ImGui::IsItemHovered(ImGuiHoveredFlags_RectOnly | ImGuiHoveredFlags_NoNavOverride);
		const bool itemFocused = ImGui::GetIO().NavVisible && ImGui::IsItemFocused();

		// Keep per-game actions available when a theme replaces the stock table/cards.
#ifdef USE_GGPO
		drawPlayOnlineAction(game, true);
#endif
		const bool contextOpen = ImGui::BeginPopupContextItem();
		if (contextOpen)
		{
			ImGui::TextUnformatted(items[index].title.c_str());
			ImGui::Separator();
#ifdef USE_GGPO
			if (canPlayOnline(game) && ImGui::MenuItem(T("Play Online")))
				netplayLobby.open(game);
#endif
			if (view == library::View::ContinuePlaying && !game.device && !game.path.empty())
			{
				const SavestateInfo& state = librarySavestateCache.get(game.path, game.fileName);
				const bool canResume = !state.path.empty();
				if (ImGui::MenuItem(T("Resume"), nullptr, false, canResume))
				{
					contextAction = static_cast<int>(index);
					contextResume = true;
				}
				drawLibraryStatePreview(state);
				if (ImGui::MenuItem(T("Start Fresh")))
				{
					contextAction = static_cast<int>(index);
					contextResume = false;
				}
			}
			if (!game.device && !game.path.empty())
			{
				const bool favourite = library::isFavourite(game.path, config::LibraryFavourites.get());
				if (ImGui::MenuItem(favourite ? T("Remove from favourites") : T("Add to favourites")))
				{
					std::vector<std::string> favourites = config::LibraryFavourites.get();
					library::setFavourite(game.path, !favourite, favourites);
					config::LibraryFavourites.set(favourites);
					config::LibraryFavourites.save();
					resetLibraryGameInfoHover();
				}
			}
			ImGui::EndPopup();
		}

		const bool showFavourite = layout.showItemActions && (!layout.compactControls || itemHovered || itemFocused
				|| library::isFavourite(game.path, config::LibraryFavourites.get()));
		const float favouriteSide = std::max(1.f, std::min({uiScaled(32.f), itemMax.y - itemMin.y - uiScaled(8.f),
				itemMax.x - itemMin.x - uiScaled(8.f)}));
		const ImVec2 favouriteSize(favouriteSide, favouriteSide);
		const ImVec2 favouriteMin(itemMax.x - favouriteSize.x - uiScaled(6.0f),
				itemMin.y + (layout.mode == "list" ? (itemMax.y - itemMin.y - favouriteSide) * 0.5f : uiScaled(4.f)));
		const ImVec2 mouse = ImGui::GetIO().MousePos;
		const bool mouseOverFavourite = showFavourite && mouse.x >= favouriteMin.x && mouse.x <= favouriteMin.x + favouriteSize.x
				&& mouse.y >= favouriteMin.y && mouse.y <= favouriteMin.y + favouriteSize.y;
		updateLibraryLongPress(game, items[index].id, itemActive && !mouseOverFavourite);
		if (layout.showInfoTooltip && layout.hoverDetails && !contextOpen && itemHovered && !mouseOverFavourite && !ImGui::GetIO().NavVisible)
			draw_library_game_info_hover(game, !game.device ? &artwork[index] : nullptr);
		if (showFavourite && !contextOpen && !game.device && !game.path.empty())
		{
			ImGui::SetCursorScreenPos(favouriteMin);
			if (drawLibraryFavouriteButton(game, true, favouriteSize))
			{
				favouriteAction = static_cast<int>(index);
				resetLibraryGameInfoHover();
			}
			ImGui::SetCursorScreenPos(nextCursor);
		}
	}, iconSource, std::clamp(config::LibraryIconScale.get(), 50, 200) / 100.f, requestedLayout.id,
		[&](size_t index) {
			const GameMedia& game = visibleGames[index];
			std::vector<std::string> favourites = config::LibraryFavourites.get();
			library::setFavourite(game.path, !library::isFavourite(game.path, favourites), favourites);
			config::LibraryFavourites.set(favourites); config::LibraryFavourites.save();
			favouriteAction = static_cast<int>(index); resetLibraryGameInfoHover();
		}, [](const std::string& sound) { playUiSound(sound); },
		pendingRackLaunch ? pendingRackLaunch->itemId : std::string(), drawEmptyBrowser, &themeLaunch,
		[&](size_t index) {
			return LibraryStateThumbnail(librarySavestateCache.peek(visibleGames[index].path)).getId();
		}, actions, drawContent);

	auto startThemedGame = [&](size_t index, bool resume, bool fromContextMenu) {
		const GameMedia& game = visibleGames[index];
		if (openLibraryNetplay(game))
			return;
		const GameBoxart& art = artwork[index];
		std::string statePath;
		if (resume)
		{
			const SavestateInfo state = dc_getLatestStateForGame(game.path);
			if (state.path.empty())
			{
				gui_error(T("No save state is available for this game. Choose Start Fresh to play."));
				return;
			}
			statePath = state.path;
		}
		std::string title = art.name;
		if (title.empty() || title == game.fileName)
			title = get_file_basename(game.fileName);
		const ImVec4 bounds = itemBounds[index];
		if (layout.mode == "rack" && bounds.z > bounds.x && bounds.w > bounds.y)
		{
			const auto media = [&](const char* source) {
				const auto found = items[index].metadata.find(std::string("artwork.") + source);
				return found == items[index].metadata.end() ? std::string() : found->second;
			};
			PendingRackLaunch launch;
			launch.layoutKey = layoutKey;
			launch.itemId = items[index].id;
			launch.path = game.path;
			launch.title = title;
			launch.statePath = statePath;
			launch.fromContextMenu = fromContextMenu;
			launch.resume = resume;
			launch.started = ImGui::GetTime();
			launch.visual = {bounds, ImVec4(origin.x, origin.y, origin.x + canvasSize.x, origin.y + canvasSize.y),
					items[index].title, boxart.getCustomMediaPath(game, config::LibraryCoverMediaMode::BoxTexture),
					media("cover"), media("spine"), boxart.getCustomMediaPath(game, config::LibraryCoverMediaMode::BackCover)};
			if (launch.visual.cover.empty()) launch.visual.cover = art.boxartPath;
			pendingRackLaunch = std::move(launch);
			resetLibraryGameInfoHover();
			return;
		}
		settings.content.title = title;
		librarySavestateCacheInvalidated = true;
		if (fromContextMenu) gui_start_library_game(game.path, resume, statePath);
		else gui_start_game(game.path);
	};

	if (contextAction >= 0)
		startThemedGame(static_cast<size_t>(contextAction), contextResume, true);
	else if (favouriteAction < 0 && activated >= 0)
		startThemedGame(static_cast<size_t>(activated), themeLaunch == themes::LibraryLaunch::Resume,
				themeLaunch != themes::LibraryLaunch::Default);
	if (pendingRackLaunch)
	{
		// Never wait for a download on launch. Render cached art, then run the usual
		// launch path once after the last animation frame.
		constexpr double duration = 0.9;
		const float progress = static_cast<float>((ImGui::GetTime() - pendingRackLaunch->started) / duration);
		themes::drawRackCasePullOut(pendingRackLaunch->visual, progress);
		if (progress >= 1.f)
		{
			PendingRackLaunch launch = std::move(*pendingRackLaunch);
			pendingRackLaunch.reset();
			settings.content.title = launch.title;
			librarySavestateCacheInvalidated = true;
			if (launch.fromContextMenu) gui_start_library_game(launch.path, launch.resume, launch.statePath);
			else gui_start_game(launch.path);
		}
	}
#if defined(__ANDROID__)
	if (!ImGui::GetIO().MouseDown[ImGuiMouseButton_Left] || !touchedLibraryItemThisFrame)
		resetLibraryLongPress();
#endif
	addContentPath(addFolder);
}

static void gui_display_content()
{
	// Use the last applied factor, rather than a pending Settings slider value.
	LibraryUiScope libraryUi(settings.display.uiScale / appliedUserUiScale);
#if defined(__ANDROID__)
	touchedLibraryItemThisFrame = false;
#endif
	const themes::Layout* customLayout = gui_state == GuiState::Main ? themes::currentLayout() : nullptr;
	const bool customChrome = customLayout != nullptr && customLayout->hidesToolbar();
	fullScreenWindow(false);
	if (libraryMediaRefreshPending || (libraryMediaBatch.progress.total && (!libraryMediaBatch.finishedAt || ImGui::GetTime() - libraryMediaBatch.finishedAt < 5)))
		gui_display_library_download_progress();
	ImguiStyleVar _(ImGuiStyleVar_WindowRounding, 0);
	ImguiStyleVar _1(ImGuiStyleVar_WindowBorderSize, 0);
	ImguiStyleVar contentPadding(ImGuiStyleVar_WindowPadding, customChrome ? ImVec2(0, 0) : ImGui::GetStyle().WindowPadding);

    ImGui::Begin("##main", nullptr, ImGuiWindowFlags_NoDecoration);
	static library::ViewSelection selection;
	const bool showSystemSelectors = config::LibraryShowSystemSelectors.get();
	library::View& libraryView = selection.active(showSystemSelectors);
	static bool themedDcnet = false;
	static SettingsUI::TextFilter filter;
	bool openSearch = false, openMenu = false;
	themes::LibraryActions themeActions;
	themeActions.selectedView = themedDcnet ? "dcnet" : libraryView == library::View::All ? "allGames"
			: libraryView == library::View::ContinuePlaying ? "continuePlaying" : libraryView == library::View::Favourites ? "favourites" : "";
	themeActions.dispatch = [&](const std::string& action) {
		if (action == "settings") gui_setState(GuiState::Settings);
		else if (action == "dcnet") themedDcnet = true;
		else if (action == "filter") openSearch = true;
		else if (action == "libraryMenu") openMenu = true;
		else
		{
			themedDcnet = false;
			libraryView = action == "allGames" ? library::View::All
					: action == "continuePlaying" ? library::View::ContinuePlaying : library::View::Favourites;
			librarySavestateCacheInvalidated = true;
		}
	};
	const auto drawThemePopups = [&] {
		if (openSearch) ImGui::OpenPopup("##themeLibrarySearch");
		if (ImGui::BeginPopup("##themeLibrarySearch"))
		{
			filter.Draw(T("Filter"), std::min(ImGui::GetIO().DisplaySize.x * 0.7f, uiScaled(400.f)));
			ImGui::EndPopup();
		}
		if (openMenu) ImGui::OpenPopup("##themeLibraryMenu");
		if (ImGui::BeginPopup("##themeLibraryMenu"))
		{
			if (ImGui::MenuItem("DCnet")) themedDcnet = true;
			if (ImGui::MenuItem(T("Settings"))) gui_setState(GuiState::Settings);
			ImGui::EndPopup();
		}
	};
	// Draw theme artwork first so all library controls remain above it. A dark
	// wash preserves contrast even when users choose a bright background.
	const std::string themeBackground = customLayout != nullptr && customLayout->themedChrome()
			? std::string() : CustomTheme::assetPath("background");
	bool libraryThemeBackgroundVisible = false;
	if (!themeBackground.empty()) {
		ImguiFileTexture background(themeBackground, true, true);
		ImTextureID id = background.getId();
		const bool hasThemeBackground = id != ImTextureID();
		libraryThemeBackgroundVisible = hasThemeBackground;
		if (hasThemeBackground) {
			const ImVec2 min = ImGui::GetWindowPos();
			const ImVec2 max(min.x + ImGui::GetWindowSize().x, min.y + ImGui::GetWindowSize().y);
			ImVec2 imageMin = min, imageMax = max;
			const float aspect = imguiDriver->getAspectRatio(id);
			const float windowAspect = (max.x - min.x) / std::max(1.f, max.y - min.y);
			const std::string fit = CustomTheme::backgroundFit();
			if (fit != "stretch" && aspect > 0.f) {
				const bool contain = fit == "contain";
				if ((aspect > windowAspect) == contain) {
					const float height = (max.x - min.x) / aspect;
					imageMin.y += ((max.y - min.y) - height) * 0.5f;
					imageMax.y = imageMin.y + height;
				} else {
					const float width = (max.y - min.y) * aspect;
					imageMin.x += ((max.x - min.x) - width) * 0.5f;
					imageMax.x = imageMin.x + width;
				}
			}
			ImGui::GetWindowDrawList()->AddImage(id, imageMin, imageMax,
					ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, (int)(CustomTheme::backgroundOpacity() * 255)));
			ImGui::GetWindowDrawList()->AddRectFilled(min, max, IM_COL32(0, 0, 0, 72));
		}
	}

	if (gui_state == GuiState::Main && !heldNetplayPath.empty())
	{
		ImGui::TextWrapped("%s", T("Netplay is paused."));
		const int remaining = ggpo::reconnectSecondsRemaining();
		if (remaining >= 0)
			ImGui::Text(T("Time remaining: %d s"), remaining);
		if (ImGui::Button(T("Resume Game")))
		{
			const std::string path = heldNetplayPath;
			gui_start_game(path);
			ImGui::End();
			return;
		}
		ImGui::SameLine();
		if (ImGui::Button(T("End Session")))
		{
			gui_stop_game("", false);
			ImGui::End();
			return;
		}
		ImGui::Separator();
	}

#ifdef USE_GGPO
	if (gui_state == GuiState::Main && !game_started && heldNetplayPath.empty())
		netplayLobby.drawRematch();
#endif
	bool showDcnet = false;
	if (!customChrome && gui_state == GuiState::Main && ImGui::BeginTabBar("mainTabs"))
	{
		if (ImGui::BeginTabItem(T("Games")))
			ImGui::EndTabItem();
		if (ImGui::BeginTabItem("DCnet"))
		{
			showDcnet = true;
			ImGui::EndTabItem();
		}
		ImGui::EndTabBar();
	}
	if (showDcnet || (customChrome && themedDcnet))
	{
		// Both tabs share GuiState::Main, so cancel the rack launch here.
		pendingRackLaunch.reset();
		resetLibraryGameInfoHover();
		const themes::Theme* theme = customChrome ? themes::current() : nullptr;
		const themes::Layout* networkLayout = nullptr;
		if (theme)
			for (const auto& layout : theme->layouts)
				if (layout.screen == "dcnet") { networkLayout = &layout; break; }
		if (networkLayout)
		{
			drawThemedLibrary(*theme, *customLayout, filter, libraryView, themeActions, networkLayout,
					[&] { gui_display_dcnet(scanner, boxart); });
			drawThemePopups();
		}
		else
		{
			if (customChrome && ImGui::Button(T("Back to Library"))) themedDcnet = false;
			gui_display_dcnet(scanner, boxart);
		}
		ImGui::End();
		return;
	}

	constexpr int generalFilterCount = 3;
	const struct LibraryFilter { const char* label; library::View view; } allFilters[] = {
		{T("All Games"), library::View::All},
		{T("Continue Playing"), library::View::ContinuePlaying},
		{T("Favourites"), library::View::Favourites},
		{"Dreamcast", library::View::Dreamcast},
		{"Naomi 1", library::View::Naomi},
		{"Naomi 2", library::View::Naomi2},
		{"Atomiswave", library::View::Atomiswave},
		{"System SP", library::View::SystemSP},
		{"Hikaru", library::View::Hikaru},
	};
	const ImSpan<const LibraryFilter> filters(allFilters, showSystemSelectors ? IM_COUNTOF(allFilters) : generalFilterCount);
	if (customLayout != nullptr && customLayout->themedChrome())
	{
		// Compact chrome is a shared layout option, independent of package identity.
		// A hidden toolbar draws no app chrome: the theme provides its own.
		const bool hideToolbar = customLayout->hidesToolbar();
		const ImVec2 toolbarArea = ImGui::GetContentRegionAvail();
		const themes::Layout& toolbarLayout = themes::responsiveLayout(*themes::current(), *customLayout,
				toolbarArea.x / std::max(1.f, toolbarArea.y));
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ScaledVec2(10, 6));
		ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, uiScaled(16));
		ImGui::PushFont(largeFont, uiScaled(15.f));
		if (!hideToolbar) {
		const float brandY = ImGui::GetCursorPosY();
		float brandHeight = ImGui::GetFrameHeight();
		ImTextureID brand = {};
		if (!toolbarLayout.toolbarLogoAsset.empty())
			brand = ImguiFileTexture(toolbarLayout.toolbarLogoAsset, true, true).getId();
		if (brand != ImTextureID{})
		{
			if (toolbarLayout.toolbarLogoHeight > 0) brandHeight = uiScaled(toolbarLayout.toolbarLogoHeight);
			ImGui::Image(brand, ImVec2(brandHeight * imguiDriver->getAspectRatio(brand), brandHeight));
		}
		else
		{
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted("Hollycast");
		}
		const float controlsY = brandY + std::max(0.f, (brandHeight - ImGui::GetFrameHeight()) * 0.5f);
		auto placeInline = [controlsY](const char* label) {
			const float width = ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2;
			if (ImGui::GetItemRectMax().x + width + ImGui::GetStyle().ItemSpacing.x
					< ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x)
			{
				ImGui::SameLine();
				ImGui::SetCursorPosY(std::max(ImGui::GetCursorPosY(), controlsY));
			}
		};
		const float spacing = ImGui::GetStyle().ItemSpacing.x;
		float controlsWidth = ImGui::CalcTextSize(ICON_FA_MAGNIFYING_GLASS).x + ImGui::CalcTextSize(ICON_FA_GEAR).x
				+ ImGui::GetStyle().FramePadding.x * 4 + spacing * 3;
		for (const auto& item : filters)
			controlsWidth += ImGui::CalcTextSize(item.label).x + ImGui::GetStyle().FramePadding.x * 2 + spacing;
		const float startX = ImGui::GetWindowContentRegionMax().x - controlsWidth;
		const bool alignRight = ImGui::GetItemRectMax().x + spacing < ImGui::GetWindowPos().x + startX;
		for (int i = 0; i < filters.size(); ++i)
		{
			if (i == 0 && alignRight) ImGui::SameLine(startX);
			else placeInline(filters[i].label);
			if (i == 0 && alignRight) ImGui::SetCursorPosY(controlsY);
			const bool selected = libraryView == filters[i].view;
			if (selected)
			{
				// The selected fill holds on hover: its text color was chosen to suit this fill alone.
				const ImVec4 selectedFill = ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive);
				ImGui::PushStyleColor(ImGuiCol_Button, selectedFill);
				ImGui::PushStyleColor(ImGuiCol_ButtonHovered, selectedFill);
				if (toolbarLayout.toolbarSelectedTextColor)
				{
					const uint32_t rgba = *toolbarLayout.toolbarSelectedTextColor;
					ImGui::PushStyleColor(ImGuiCol_Text, ImVec4((rgba >> 24) / 255.f, ((rgba >> 16) & 255) / 255.f,
							((rgba >> 8) & 255) / 255.f, (rgba & 255) / 255.f));
				}
			}
			const bool pressed = ImGui::Button(filters[i].label);
			if (selected) ImGui::PopStyleColor(toolbarLayout.toolbarSelectedTextColor ? 3 : 2);
			if (pressed) { libraryView = filters[i].view; librarySavestateCacheInvalidated = true; }
		}
		static bool showFilter = false;
		placeInline(ICON_FA_MAGNIFYING_GLASS);
		if (ImGui::Button(ICON_FA_MAGNIFYING_GLASS "##themeFilter")) showFilter = !showFilter;
		if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", T("Filter"));
		placeInline(ICON_FA_GEAR);
		if (ImGui::Button(ICON_FA_GEAR "##themeSettings")) gui_setState(GuiState::Settings);
		if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", T("Settings"));
		if (showFilter || filter.IsActive()) filter.Draw(T("Filter"), ImGui::GetContentRegionAvail().x - uiScaled(60));
		}
		ImGui::PopFont();
		ImGui::PopStyleVar(2);
		if (!hideToolbar)
			ImGui::Separator();
		boxart.refreshCustomBoxartIndex(false);
		drawThemedLibrary(*themes::current(), *customLayout, filter, libraryView, themeActions);
		drawThemePopups();
		const bool hasSettingsAction = std::any_of(toolbarLayout.elements.begin(), toolbarLayout.elements.end(), [](const themes::Element& element) {
			return element.type == "button" && element.action == "settings";
		});
		if (hideToolbar && !hasSettingsAction)
		{
			// The theme draws its own chrome, but view switching and Settings
			// must stay reachable: place them in the layout's navigation rect
			// when it provides one, else keep a lone Settings button.
			const ImVec2 windowPos = ImGui::GetWindowPos();
			const ImVec2 windowSize = ImGui::GetWindowSize();
			if (toolbarLayout.navigation)
			{
				const themes::Rect& rect = *toolbarLayout.navigation;
				const float navX = windowPos.x + rect.x * windowSize.x;
				const float navY = windowPos.y + rect.y * windowSize.y;
				const float navW = rect.w * windowSize.x;
				const float rowStep = ImGui::GetFrameHeight() + uiScaled(6);
				for (int i = 0; i < generalFilterCount; i++)
				{
					ImGui::SetCursorScreenPos(ImVec2(navX, navY + i * rowStep));
					const bool selected = libraryView == filters[i].view;
					if (selected) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyle().Colors[ImGuiCol_ButtonActive]);
					if (ImGui::Button(filters[i].label, ImVec2(navW, 0)))
					{
						libraryView = filters[i].view;
						librarySavestateCacheInvalidated = true;
					}
					if (selected) ImGui::PopStyleColor();
				}
				ImGui::SetCursorScreenPos(ImVec2(navX, navY + generalFilterCount * rowStep + uiScaled(6)));
				if (ImGui::Button(ICON_FA_GEAR "##themeSettingsHidden", ImVec2(navW, 0)))
					gui_setState(GuiState::Settings);
			}
			else
			{
				ImGui::SetCursorScreenPos(ImVec2(windowPos.x + windowSize.x - uiScaled(52), windowPos.y + uiScaled(8)));
				if (ImGui::Button(ICON_FA_GEAR "##themeSettingsHidden"))
					gui_setState(GuiState::Settings);
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", T("Settings"));
			}
		}
		ImGui::End();
		contentpath_warning_popup();
		return;
	}

	// Keep the library toolbar cohesive at a larger size without coupling it to
    // the user-configured global UI Scaling value.
    constexpr float libraryToolbarScale = 4.0f / 3.0f;
    const ImVec2 itemSpacing = ImGui::GetStyle().ItemSpacing;
    const ImVec2 itemInnerSpacing = ImGui::GetStyle().ItemInnerSpacing;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
            ImVec2(20.0f * libraryToolbarScale, 8.0f * libraryToolbarScale));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
            ImVec2(itemSpacing.x * libraryToolbarScale, itemSpacing.y * libraryToolbarScale));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemInnerSpacing,
            ImVec2(itemInnerSpacing.x * libraryToolbarScale, itemInnerSpacing.y * libraryToolbarScale));
	ImGui::PushFont(largeFont, 18.5f * libraryToolbarScale);
    ImGui::AlignTextToFramePadding();
    // Position "GAMES" text and search bar below the menu bar (window is already positioned below menu bar)
    ImGui::SetCursorPosY(std::max(ImGui::GetCursorPosY(), ImGui::GetStyle().FramePadding.y));
    ImGui::Indent(10.0f * libraryToolbarScale);
    ImGui::Text("%s", T("GAMES"));
    ImGui::Unindent(10.0f * libraryToolbarScale);

	if (gui_state != GuiState::SelectDisk)
	{
		for (const auto& item : filters)
		{
			ImGui::SameLine(0.0f, uiScaled(8.0f));
			const float width = ImGui::CalcTextSize(item.label).x + ImGui::GetStyle().FramePadding.x * 2.0f;
			if (ImGui::GetCursorPosX() + width > ImGui::GetWindowContentRegionMax().x)
			{
				ImGui::NewLine();
				ImGui::SetCursorPosX(ImGui::GetStyle().WindowPadding.x + uiScaled(10.0f));
			}
			const bool selected = libraryView == item.view;
			if (selected)
				ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyle().Colors[ImGuiCol_ButtonActive]);
			if (ImGui::Button(item.label))
			{
				libraryView = item.view;
				librarySavestateCacheInvalidated = true;
			}
			if (selected)
				ImGui::PopStyleColor();
		}
		ImGui::NewLine();
	}

	int libraryIconScale = std::clamp(config::LibraryIconScale.get(), 50, 200);
	static bool libraryHoverSettingsInitialized = false;
	static int lastLibraryIconScale = libraryIconScale;
	static int lastLibraryDisplayStyle = config::LibraryDisplayStyle.get();
	static int lastLibraryImageSource = config::LibraryImageSource.get();
	static int lastLibraryCoverMedia = config::LibraryCoverMedia.get();
	static bool lastBoxartDisplayMode = config::BoxartDisplayMode.get();
	const int currentLibraryDisplayStyle = config::LibraryDisplayStyle.get();
	const int currentLibraryImageSource = config::LibraryImageSource.get();
	const int currentLibraryCoverMedia = config::LibraryCoverMedia.get();
	const bool currentBoxartDisplayMode = config::BoxartDisplayMode.get();
	if (!libraryHoverSettingsInitialized)
	{
		libraryHoverSettingsInitialized = true;
		lastLibraryIconScale = libraryIconScale;
		lastLibraryDisplayStyle = currentLibraryDisplayStyle;
		lastLibraryImageSource = currentLibraryImageSource;
		lastLibraryCoverMedia = currentLibraryCoverMedia;
		lastBoxartDisplayMode = currentBoxartDisplayMode;
	}
	else if (lastLibraryIconScale != libraryIconScale
			|| lastLibraryDisplayStyle != currentLibraryDisplayStyle
			|| lastLibraryImageSource != currentLibraryImageSource
			|| lastLibraryCoverMedia != currentLibraryCoverMedia
			|| lastBoxartDisplayMode != currentBoxartDisplayMode)
	{
		resetLibraryGameInfoHover();
		lastLibraryIconScale = libraryIconScale;
		lastLibraryDisplayStyle = currentLibraryDisplayStyle;
		lastLibraryImageSource = currentLibraryImageSource;
		lastLibraryCoverMedia = currentLibraryCoverMedia;
		lastBoxartDisplayMode = currentBoxartDisplayMode;
	}
    IconButton settingsBtn(ICON_FA_GEAR, T("Settings"));
	ImGui::SameLine(0, 32.0f * libraryToolbarScale);
	const float iconScaleSliderWidth = 135.0f * libraryToolbarScale;
	const char* iconScaleLabel = T("Icon Size");
	float filterWidth = ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x
			- settingsBtn.width() - ImGui::GetStyle().ItemSpacing.x - ImGui::CalcTextSize(T("Filter")).x
			- ImGui::GetStyle().ItemSpacing.x - ImGui::CalcTextSize(iconScaleLabel).x
			- ImGui::GetStyle().ItemSpacing.x - iconScaleSliderWidth;
#ifdef TARGET_UWP
	filterWidth -= ImGui::CalcTextSize(T("Load...")).x + ImGui::GetStyle().FramePadding.x * 2
			+ ImGui::GetStyle().ItemSpacing.x;
#elif defined(__SWITCH__)
	IconButton exitBtn(ICON_FA_POWER_OFF, T("Exit"));
	filterWidth -= exitBtn.width() + ImGui::GetStyle().ItemSpacing.x;
#endif
	filter.Draw(T("Filter"), filterWidth);
	ImGui::SameLine(0, 24.0f * libraryToolbarScale);
	ImGui::SetNextItemWidth(iconScaleSliderWidth);
	if (ImGui::SliderInt(iconScaleLabel, &libraryIconScale, 50, 200, "%d%%")) {
		config::LibraryIconScale.set(libraryIconScale);
	}
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        config::LibraryIconScale.save();
    }
    if (gui_state != GuiState::SelectDisk)
    {
#ifdef TARGET_UWP
    	ImGui::SameLine();
		if (ImGui::Button(T("Load...")))
			gui_load_game();
		ImGui::SameLine();
#elif defined(__SWITCH__)
		ImGui::SameLine();
		if (exitBtn.realize())
			dc_exit();
		ImGui::SameLine();
#else
		ImGui::SameLine(ImGui::GetContentRegionMax().x - settingsBtn.width());
#endif
			const std::string settingsIcon = CustomTheme::assetPath("settings");
			ImTextureID settingsIconId{};
			if (!settingsIcon.empty()) {
				ImguiFileTexture icon(settingsIcon, true, true);
				settingsIconId = icon.getId();
			}
			const bool hasSettingsIcon = settingsIconId != ImTextureID();
			const bool settingsPressed = hasSettingsIcon
					? ImGui::Button("##LibrarySettings", ImVec2(settingsBtn.width(), 0))
					: settingsBtn.realize();
			if (hasSettingsIcon) {
			const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
			const float iconSize = std::min(max.y - min.y - 12.f, 24.f * libraryToolbarScale);
			const ImVec2 iconMin(min.x + 8.f, min.y + ((max.y - min.y) - iconSize) * 0.5f);
			ImGui::GetWindowDrawList()->AddImage(settingsIconId, iconMin, ImVec2(iconMin.x + iconSize, iconMin.y + iconSize));
			ImGui::GetWindowDrawList()->AddText(ImVec2(iconMin.x + iconSize + 8.f, min.y + ImGui::GetStyle().FramePadding.y),
					ImGui::GetColorU32(ImGuiCol_Text), T("Settings"));
			}
			if (settingsPressed)
			{
				gui_setState(GuiState::Settings);
			}
    }
    else
    {
    	IconButton cancelBtn(T("Cancel"));
		ImGui::SameLine(ImGui::GetContentRegionMax().x - cancelBtn.width());
		if (cancelBtn.realize())
			gui_setState(GuiState::Commands);
    }
	ImGui::PopFont();
    ImGui::PopStyleVar(3);

    boxart.refreshCustomBoxartIndex(false);
	// Themes draw this inside their own browser viewport; stock views share the
	// full library area. Firmware/device entries must not hide the folder action.
	if (customLayout == nullptr && gui_state != GuiState::SelectDisk && config::ContentPath.get().empty())
	{
		ImGui::BeginChild(ImGui::GetID("library"), ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened,
				ImGuiWindowFlags_DragScrolling);
		scrollWindowFromTouch();
		const bool addFolder = drawEmptyLibraryPrompt(!config::ContentPath.get().empty(), scanner.is_scanning());
		ImGui::EndChild();
		addContentPath(addFolder);
		ImGui::End();
		contentpath_warning_popup();
		return;
	}
	if (customLayout != nullptr)
	{
		drawThemedLibrary(*themes::current(), *customLayout, filter, libraryView);
		ImGui::End();
		contentpath_warning_popup();
		return;
	}

	// Only if Filter and Settings aren't focused... ImGui::SetNextWindowFocus();
	if (libraryThemeBackgroundVisible) ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
	ImGui::BeginChild(ImGui::GetID("library"), ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_DragScrolling);
	scrollWindowFromTouch();
	if (libraryThemeBackgroundVisible) ImGui::PopStyleColor();
    {
		const bool useListStyle = config::LibraryDisplayStyle.get() == static_cast<int>(config::LibraryDisplayStyleMode::List);
		const float totalWidth = ImGui::GetContentRegionMax().x - (!ImGui::GetCurrentWindow()->ScrollbarY ? ImGui::GetStyle().ScrollbarSize : 0);
#if defined(__ANDROID__)
		constexpr float libraryPlatformFactor = 0.85f;
#else
		constexpr float libraryPlatformFactor = 1.0f;
#endif
		// 100% icon scale corresponds to 1.18 inches based on display DPI.
		constexpr float libraryIconBaseInches = 1.18f * libraryPlatformFactor;
		constexpr float libraryListIconBaseInches = 0.34f * libraryPlatformFactor;
		const float iconScaleMultiplier = libraryIconScale / 100.0f;
		const float gridBoxBaseSize = libraryIconBaseInches * settings.display.dpi * iconScaleMultiplier;
		const float libraryTextScaleFactor = iconScaleMultiplier;
		const float listIconPixels = libraryListIconBaseInches * settings.display.dpi * iconScaleMultiplier;
		const ImVec2 iconSize(listIconPixels, listIconPixels);
		const double iconAnimationClock = getLibraryIconAnimationClock();

		if (useListStyle)
			ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(5, 4));
		else {
			const auto& layout = CustomTheme::activeLayout();
			const float density = layout.density;
			const float currentSpacingX = ImGui::GetStyle().ItemSpacing.x;
			const float currentSpacingY = ImGui::GetStyle().ItemSpacing.y;
			const float spacingX = layout.libraryCoverSpacing >= 0.0f
					? uiScaled(layout.libraryCoverSpacing) : (config::BoxartDisplayMode ? currentSpacingX : 8.0f);
			const float spacingY = config::BoxartDisplayMode ? currentSpacingY : 20.0f;
			ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(spacingX * density, spacingY * density));
			if (config::BoxartDisplayMode)
				ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0.5f, 0.5f));
		}
		const float tableTextSize = std::clamp(18.5f * libraryTextScaleFactor, 18.5f, 46.0f);
		const bool showContinueActions = gui_state != GuiState::SelectDisk && libraryView == library::View::ContinuePlaying;
		const float tableRowContentHeight = std::max(std::max(iconSize.y, tableTextSize),
				showContinueActions ? ImGui::GetTextLineHeight() + ImGui::GetStyle().FramePadding.y * 2.0f : 0.0f);
		const float tableRowHeight = tableRowContentHeight + ImGui::GetStyle().CellPadding.y * 2.0f;
		auto calcLibraryTextWidth = [&](const char *text) {
			return largeFont != nullptr ? largeFont->CalcTextSizeA(tableTextSize, FLT_MAX, -1.0f, text).x
					: ImGui::CalcTextSize(text).x;
		};
		const float iconColumnWidth = std::max(iconSize.x, calcLibraryTextWidth("Icon"))
				+ ImGui::GetStyle().CellPadding.x * 2.0f;
		auto calcLibraryColumnWidth = [&](const char *header, const char *sample) {
			// A sortable header also reserves room for its direction arrow.
			return std::max(calcLibraryTextWidth(header) + tableTextSize, calcLibraryTextWidth(sample))
					+ ImGui::GetStyle().CellPadding.x * 2.0f;
		};
		const char* iconLabel = T("Icon");
		const char* productIdLabel = T("Product ID");
		const float productIdColumnWidth = calcLibraryColumnWidth(productIdLabel, "T-12345M-50");
		const char* titleLabel = T("Title");
		const char* regionLabel = T("Region");
		const float regionColumnWidth = calcLibraryColumnWidth(regionLabel, "JP/US/EU");
		const char* formatLabel = T("Format");
		const char* timePlayedLabel = T("Time Played");
		const char* dateLabel = showContinueActions ? T("Latest Save") : T("Last Booted");
		const float formatColumnWidth = calcLibraryColumnWidth(formatLabel, "Unknown");
		const float dateColumnWidth = calcLibraryColumnWidth(dateLabel, "12/31/2026 12:59:59 PM");
		const float timePlayedColumnWidth = calcLibraryColumnWidth(timePlayedLabel, "999h 59m");
		const char* sizeLabel = T("Size");
		const float sizeColumnWidth = calcLibraryColumnWidth(sizeLabel, "99999 MB");

		int counter = 0;
		bool gameListEmpty = false;
		bool libraryViewEmpty = false;
		bool noFilteredResults = false;
		const library::View visibleView = gui_state == GuiState::SelectDisk ? library::View::Discs : libraryView;
		if (visibleView == library::View::ContinuePlaying)
			advanceLibrarySavestates();
		{
			scanner.get_mutex().lock();
			const auto& gameList = scanner.get_game_list();
			gameListEmpty = gameList.empty();
			const u64 scannerGeneration = scanner.get_generation();
			static bool selectionCacheValid = false;
			static std::tuple<u64, library::View, std::vector<std::string>, u64> previousSelectionKey;
			static std::vector<library::Entry> libraryEntries;
			static std::vector<size_t> visibleGames;
			const auto& favourites = config::LibraryFavourites.get();
			// Keep this key in sync with selectGames inputs: scanner contents, view,
			// favourites, and (for Continue Playing) the savestate ordering revision.
			const u64 stateRevision = visibleView == library::View::ContinuePlaying
					? librarySavestateCache.getRevision() : 0;
			const auto selectionKey = std::tie(scannerGeneration, visibleView, favourites, stateRevision);
			if (!selectionCacheValid || selectionKey != previousSelectionKey)
			{
				libraryEntries.clear();
				libraryEntries.reserve(gameList.size());
				for (const GameMedia& game : gameList)
					libraryEntries.push_back({ game.path, game.name,
							visibleView == library::View::ContinuePlaying && !game.device
									? librarySavestateCache.peek(game.path).creationDate : 0, game.device, library::systemView(game.system) });
				visibleGames = library::selectGames(libraryEntries, visibleView, favourites);
				previousSelectionKey = selectionKey;
				selectionCacheValid = true;
			}
			libraryViewEmpty = visibleGames.empty();
			int displayedGameCount = 0;
			static bool filteredRowsValid = false;
			static u64 filteredArtworkRevision = 0;
			static u64 filteredStateRevision = 0;
			static library::FilteredGames filteredGames;
			const auto filteredRowsKey = std::make_tuple(scannerGeneration, gameList.size(),
					std::string(filter.InputBuf), visibleView,
					config::LibraryFavourites.get(),
					config::BoxartSourceMode.get(),
					config::LibraryCoverMedia.get(), config::ArtworkProvider.get(), config::FetchBoxart.get(),
					config::LibraryImageSource.get(), config::ContentPath.get(), get_writable_data_path(""));
			static auto previousFilteredRowsKey = filteredRowsKey;
			Boxart::ArtworkChanges artworkChanges;
			LibrarySavestateCache::StateChanges stateChanges;
			if (useListStyle && filter.IsActive())
			{
				artworkChanges = boxart.artworkChangesSince(filteredArtworkRevision);
				if (visibleView == library::View::ContinuePlaying)
					stateChanges = librarySavestateCache.changesSince(filteredStateRevision);
			}
			const auto matchesFilter = [&](size_t gameIndex) {
				const GameMedia& game = gameList[gameIndex];
				if (filter.PassFilter(game.name.c_str()))
					return true;
				if (game.device)
					return false;
				const GameBoxart art = getLibraryDisplayArtwork(game, iconAnimationClock);
				return !art.name.empty() && filter.PassFilter(art.name.c_str());
			};
			if (useListStyle && filter.IsActive())
			{
				if (!filteredRowsValid || filteredRowsKey != previousFilteredRowsKey
						|| artworkChanges.fullRefresh || stateChanges.fullRefresh)
				{
					filteredGames.rebuild(libraryEntries, visibleView, config::LibraryFavourites.get(), matchesFilter);
					previousFilteredRowsKey = filteredRowsKey;
					filteredRowsValid = true;
				}
				else if (!artworkChanges.gamePaths.empty() || !stateChanges.paths.empty())
				{
					// Save batches add candidates without invalidating matches for existing rows.
					std::vector<std::string> changedPaths = std::move(artworkChanges.gamePaths);
					changedPaths.insert(changedPaths.end(), stateChanges.paths.begin(), stateChanges.paths.end());
					filteredGames.update(libraryEntries, changedPaths, matchesFilter);
				}
				filteredArtworkRevision = artworkChanges.revision;
				filteredStateRevision = stateChanges.revision;
			}
			const auto& filteredRows = filteredGames.getRows();
			if (useListStyle)
			{
				ImGui::PushFont(largeFont, tableTextSize);
				const int columnCount = gui_state == GuiState::SelectDisk ? 8 : showContinueActions ? 11 : 9;
				if (ImGui::BeginTable("libraryTable", columnCount, ImGuiTableFlags_NoSavedSettings | ImGuiTableFlags_Borders
						| ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingFixedFit
						| ImGuiTableFlags_ScrollY | ImGuiTableFlags_Sortable | ImGuiTableFlags_SortTristate, ImVec2(0.0f, 0.0f)))
				{
					// ScrollY tables create their own child; the outer library cannot
					// capture a swipe that starts over one of these rows.
					ImGui::GetCurrentWindow()->Flags |= ImGuiWindowFlags_DragScrolling;
					scrollWindowFromTouch();
					ImGui::TableSetupColumn(iconLabel, ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize | ImGuiTableColumnFlags_NoSort, iconColumnWidth);
					ImGui::TableSetupColumn(productIdLabel, ImGuiTableColumnFlags_WidthFixed, productIdColumnWidth, static_cast<ImGuiID>(library::SortColumn::ProductId));
					ImGui::TableSetupColumn(titleLabel, ImGuiTableColumnFlags_WidthStretch, 0.0f, static_cast<ImGuiID>(library::SortColumn::Title));
					ImGui::TableSetupColumn(regionLabel, ImGuiTableColumnFlags_WidthFixed, regionColumnWidth, static_cast<ImGuiID>(library::SortColumn::Region));
					ImGui::TableSetupColumn(formatLabel, ImGuiTableColumnFlags_WidthFixed, formatColumnWidth, static_cast<ImGuiID>(library::SortColumn::Format));
					ImGui::TableSetupColumn(timePlayedLabel, ImGuiTableColumnFlags_WidthFixed, timePlayedColumnWidth, static_cast<ImGuiID>(library::SortColumn::TimePlayed));
					ImGui::TableSetupColumn(dateLabel, ImGuiTableColumnFlags_WidthFixed, dateColumnWidth, static_cast<ImGuiID>(library::SortColumn::Date));
					ImGui::TableSetupColumn(sizeLabel, ImGuiTableColumnFlags_WidthFixed, sizeColumnWidth, static_cast<ImGuiID>(library::SortColumn::Size));
					if (gui_state != GuiState::SelectDisk)
						ImGui::TableSetupColumn(T("Favourite"), ImGuiTableColumnFlags_WidthFixed, calcLibraryColumnWidth(T("Favourite"), ""), static_cast<ImGuiID>(library::SortColumn::Favourite));
					if (showContinueActions)
					{
						ImGui::TableSetupColumn(T("Resume"), ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoSort, calcLibraryTextWidth(T("Resume")) + ImGui::GetStyle().CellPadding.x * 2.0f);
						ImGui::TableSetupColumn(T("Start Fresh"), ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoSort, calcLibraryTextWidth(T("Start Fresh")) + ImGui::GetStyle().CellPadding.x * 2.0f);
					}
					ImGui::TableSetupScrollFreeze(0, 1);
					ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
					for (int column = 0; column < columnCount; ++column)
					{
						if (!ImGui::TableSetColumnIndex(column))
							continue;
						const char* label = ImGui::TableGetColumnName(column);
						if (ImGui::TableGetColumnFlags(column) & ImGuiTableColumnFlags_NoSort)
							textTableCellCentered(label, tableTextSize);
						else
						{
							ImGui::PushID(column);
							ImGui::TableHeader(label);
							ImGui::PopID();
						}
					}

					const auto& sourceRows = filter.IsActive() ? filteredRows : visibleGames;
					const std::vector<size_t>* tableRows = &sourceRows;
					ImGuiTableSortSpecs* sortSpecs = ImGui::TableGetSortSpecs();
					if (sortSpecs != nullptr && sortSpecs->SpecsCount > 0)
					{
						const auto column = static_cast<library::SortColumn>(sortSpecs->Specs[0].ColumnUserID);
						const bool descending = sortSpecs->Specs[0].SortDirection == ImGuiSortDirection_Descending;
						const auto* latestSaves = showContinueActions ? &librarySavestateCache : nullptr;
						const i18n::locale locale;
						const auto sortKey = std::make_tuple(column, descending, locale, library::sortRevisions(column, boxart, latestSaves));
						static auto previousSortKey = sortKey;
						static auto previousRowSettings = filteredRowsKey;
						static bool sortedRowsValid = false;
						static std::vector<size_t> previousSourceRows, sortedRows;
						if (!sortedRowsValid || sortKey != previousSortKey || filteredRowsKey != previousRowSettings
								|| sourceRows != previousSourceRows)
						{
							sortedRows = sourceRows;
							library::sortRows(sortedRows, gameList, column, descending, locale, boxart, latestSaves);
							previousSourceRows = sourceRows;
							previousRowSettings = filteredRowsKey;
							previousSortKey = sortKey;
							sortedRowsValid = true;
						}
						tableRows = &sortedRows;
					}
					if (sortSpecs != nullptr)
						sortSpecs->SpecsDirty = false;

					auto drawTableGame = [&](const GameMedia& game, int rowIndex) -> bool
					{
						std::string gameName = game.name;
						GameBoxart art;
						if (!game.device)
						{
							art = getLibraryDisplayArtwork(game, iconAnimationClock);
							if (!art.name.empty())
								gameName = art.name;
						}

						ImguiID _(game.path.empty() ? "bios" : (game.path + "_row"));
						ImGui::TableNextRow(ImGuiTableRowFlags_None, tableRowHeight);
						ImGui::TableSetColumnIndex(0);
						const ImVec2 iconCellPos = ImGui::GetCursorScreenPos();
						const bool rowPressed = ImGui::Selectable(("##row_" + std::to_string(rowIndex)).c_str(),
								false, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap, ImVec2(0.0f, tableRowContentHeight));
						updateLibraryLongPress(game, game.path, ImGui::IsItemActive());
#ifdef USE_GGPO
						drawPlayOnlineAction(game);
#endif
						ImGui::SetCursorScreenPos(iconCellPos);
						if (!game.device && !art.boxartPath.empty())
						{
							ImguiFileTexture tex(art.boxartPath);
							centerTableCellCursor(iconSize, tableRowContentHeight, true);
							tex.draw(iconSize);
						}

						ImGui::TableSetColumnIndex(1);
						textTableCellCentered(art.uniqueId, tableRowContentHeight);
						ImGui::TableSetColumnIndex(2);
						textTableCellCentered(gameName, tableRowContentHeight, false);
						ImGui::TableSetColumnIndex(3);
						textTableCellCentered(library::regionLabel(art.region), tableRowContentHeight);
						ImGui::TableSetColumnIndex(4);
						textTableCellCentered(library::mediaFormat(game), tableRowContentHeight);
						ImGui::TableSetColumnIndex(5);
						const std::string timePlayed = art.playTimeSeconds.has_value()
								? formatLibraryPlaytime(*art.playTimeSeconds) : std::string();
						textTableCellCentered(timePlayed, tableRowContentHeight);
						ImGui::TableSetColumnIndex(6);
						const time_t date = showContinueActions ? librarySavestateCache.get(game.path, game.fileName).creationDate
								: getLibraryGameLastBooted(game, art.uniqueId);
						const std::string dateText = date == 0 ? std::string() : formatShortDateTime(date);
						textTableCellCentered(dateText, tableRowContentHeight);
						ImGui::TableSetColumnIndex(7);
						const std::string size = formatLibrarySize(game.size);
						textTableCellCentered(size, tableRowContentHeight);
						bool favouritePressed = false;
						if (gui_state != GuiState::SelectDisk)
						{
							ImGui::TableSetColumnIndex(8);
							favouritePressed = drawLibraryFavouriteButton(game);
						}
						if (showContinueActions && !game.device && !game.path.empty())
						{
							const SavestateInfo& stateInfo = librarySavestateCache.get(game.path, game.fileName);
							ImGui::TableSetColumnIndex(9);
							const bool resumePressed = ImGui::Button((std::string(T("Resume")) + "##resume_" + game.path).c_str());
							drawLibraryStatePreview(stateInfo);
							if (resumePressed)
							{
								startLibraryGame(game, art, true);
								return true;
							}
							ImGui::TableSetColumnIndex(10);
							if (ImGui::Button((std::string(T("Start Fresh")) + "##fresh_" + game.path).c_str()))
							{
								startLibraryGame(game, art, false);
								return true;
							}
						}

						if (rowPressed && !favouritePressed)
						{
							if (openLibraryNetplay(game))
								return true;
							if (gui_state == GuiState::SelectDisk)
							{
								try {
									emu.insertGdrom(game.path);
									gui_resume_game();
								} catch (const FlycastException& e) {
									gui_error(e.what());
								}
							}
							else
							{
								librarySavestateCacheInvalidated = true;
								settings.content.title = art.name;
								if (settings.content.title.empty() || settings.content.title == game.fileName)
									settings.content.title = get_file_basename(game.fileName);
								std::string gamePath(game.path);
								scanner.get_mutex().unlock();
								gui_start_game(gamePath);
								scanner.get_mutex().lock();
								return true;
							}
						}
						return false;
					};

					displayedGameCount = static_cast<int>(tableRows->size());
					ImGuiListClipper clipper;
					clipper.Begin(displayedGameCount, tableRowHeight);
					bool gameStartedFromRow = false;
					while (clipper.Step() && !gameStartedFromRow)
						for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
						{
							const size_t gameIndex = (*tableRows)[i];
							if (drawTableGame(gameList[gameIndex], static_cast<int>(gameIndex)))
							{
								gameStartedFromRow = true;
								break;
							}
						}
					ImGui::EndTable();
				}
				ImGui::PopFont();
			}
			else
			{
				const bool clipCoverGrid = visibleView != library::View::ContinuePlaying && config::BoxartDisplayMode;
				const int itemsPerLine = std::max<int>(totalWidth / (gridBoxBaseSize + ImGui::GetStyle().ItemSpacing.x), 1);
				const float scaledBoxSize = totalWidth / itemsPerLine - ImGui::GetStyle().FramePadding.x * 2;
				const float responsiveBoxSize = clipCoverGrid ? std::max(1.0f, std::floor(scaledBoxSize)) : scaledBoxSize;
				const ImVec2 responsiveBoxVec2 = ImVec2(responsiveBoxSize, responsiveBoxSize);
				// Keep the current star size at 200%, then follow the actual cover size as columns change.
				const float maxGridBoxBaseSize = libraryIconBaseInches * settings.display.dpi * 2.0f;
				const int maxScaleItemsPerLine = std::max<int>(totalWidth / (maxGridBoxBaseSize + ImGui::GetStyle().ItemSpacing.x), 1);
				const float maxScaleBoxSize = std::max(1.0f, totalWidth / maxScaleItemsPerLine - ImGui::GetStyle().FramePadding.x * 2);
				const float overlayScale = std::max(1.0f, responsiveBoxSize) / maxScaleBoxSize;
				const float gridTextSize = std::clamp(13.0f * libraryTextScaleFactor, 13.0f, 38.0f);
				const std::vector<size_t>* gridGameIndices = &visibleGames;
				static bool gridFilterRowsValid = false;
				static auto previousGridFilterKey = std::make_tuple(filteredRowsKey, config::BoxartDisplayMode.get());
				static u64 gridFilterArtworkRevision = 0;
				static std::vector<size_t> filteredGridGames;
				if (clipCoverGrid && filter.IsActive())
				{
					const auto gridFilterKey = std::make_tuple(filteredRowsKey, config::BoxartDisplayMode.get());
					const Boxart::ArtworkChanges artworkChanges = boxart.artworkChangesSince(gridFilterArtworkRevision);
					if (!gridFilterRowsValid || gridFilterKey != previousGridFilterKey
							|| artworkChanges.fullRefresh || !artworkChanges.gamePaths.empty())
					{
						filteredGridGames.clear();
						for (size_t visibleIndex : visibleGames)
						{
							const GameMedia& game = gameList[visibleIndex];
							bool passFilter = filter.PassFilter(game.name.c_str());
							if (!game.device)
							{
								const GameBoxart art = getLibraryDisplayArtwork(game, iconAnimationClock);
								passFilter = passFilter || filter.PassFilter(art.name.c_str());
							}
							if (passFilter)
								filteredGridGames.push_back(visibleIndex);
						}
						previousGridFilterKey = gridFilterKey;
						gridFilterRowsValid = true;
						// Capture the prior revision so any publication during this pass is
						// picked up on the next frame.
						gridFilterArtworkRevision = artworkChanges.revision;
					}
					gridGameIndices = &filteredGridGames;
				}

				if (clipCoverGrid)
				{
					// Preserve one-time local/arcade artwork discovery formerly reached by
					// visiting every tile each frame. Dreamcast downloads are inventoried
					// by the library batch.
					static bool gridArtworkWarm = false;
					static auto previousGridArtworkWarmKey = std::make_tuple(scannerGeneration, visibleView, config::LibraryFavourites.get(),
							config::FetchBoxart.get(), config::BoxartSourceMode.get(),
							config::LibraryCoverMedia.get(), config::ArtworkProvider.get(),
							config::LibraryImageSource.get(), config::ContentPath.get(), get_writable_data_path(""));
					const auto gridArtworkWarmKey = std::make_tuple(scannerGeneration, visibleView, config::LibraryFavourites.get(),
							config::FetchBoxart.get(), config::BoxartSourceMode.get(),
							config::LibraryCoverMedia.get(), config::ArtworkProvider.get(),
							config::LibraryImageSource.get(), config::ContentPath.get(), get_writable_data_path(""));
					if (!gridArtworkWarm || gridArtworkWarmKey != previousGridArtworkWarmKey)
					{
						for (size_t visibleIndex : visibleGames)
						{
							const GameMedia& game = gameList[visibleIndex];
							if (!game.device && (game.arcade || !config::FetchBoxart))
								getLibraryDisplayArtwork(game, iconAnimationClock);
						}
						previousGridArtworkWarmKey = gridArtworkWarmKey;
						gridArtworkWarm = true;
					}
				}

				if (clipCoverGrid)
					// Count filter matches before clipping so off-screen matches do not
					// produce a false "No games match this filter" state.
					displayedGameCount = static_cast<int>(gridGameIndices->size());

				auto drawGridGame = [&](size_t visibleIndex) {
					const GameMedia& game = gameList[visibleIndex];
					std::string gameName = game.name;
					// The clipped grid draws from this frame's matching index list.
					bool passFilter = clipCoverGrid || filter.PassFilter(gameName.c_str());
					GameBoxart art;
					if ((config::BoxartDisplayMode || visibleView == library::View::ContinuePlaying) && !game.device)
					{
						art = getLibraryDisplayArtwork(game, iconAnimationClock);
						if (visibleView == library::View::ContinuePlaying)
						{
							if (!art.name.empty())
								gameName = art.name;
							if (!art.searchName.empty() && (gameName.empty() || gameName == game.fileName
									|| gameName == get_file_basename(game.fileName)))
								gameName = art.searchName;
						}
						else
							gameName = art.name;
						passFilter = passFilter || filter.PassFilter(gameName.c_str());
					}
					if (passFilter)
					{
						if (!clipCoverGrid)
							displayedGameCount++;
						ImguiID _(game.path.empty() ? "bios" : game.path);
						bool pressed = false;
						bool favouritePressed = false;
						bool libraryActionPressed = false;
						bool resumeRequested = false;
						if (visibleView == library::View::ContinuePlaying)
						{
							if (counter % itemsPerLine != 0)
								ImGui::SameLine();
							counter++;
							ImGui::BeginGroup();
							ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
							if (ImGui::BeginChild("libraryCard", ImVec2(responsiveBoxSize, 0.0f), ImGuiChildFlags_AutoResizeY,
									ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
							{
								// Preview the same newest state used to include and order this card.
								const SavestateInfo& stateInfo = librarySavestateCache.get(game.path, game.fileName);
								ImguiFileTexture artTexture(art.boxartPath);
								pressed = drawLibraryCoverButton(artTexture, game.name, responsiveBoxVec2, gameName, gridTextSize,
										game, &art, overlayScale, favouritePressed);
								ImguiStyleVar compactSpacing(ImGuiStyleVar_ItemSpacing, ScaledVec2(6.0f, 6.0f));
								ImguiStyleVar compactPadding(ImGuiStyleVar_FramePadding, ScaledVec2(8.0f, 4.0f));
								ImGui::PushFont(largeFont, uiScaled(14.0f));
								ImGui::PushFont(largeFont, std::clamp(uiScaled(18.0f * libraryTextScaleFactor), uiScaled(18.0f), uiScaled(28.0f)));
								ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + responsiveBoxSize);
								ImGui::TextWrapped("%s", gameName.c_str());
								ImGui::PopTextWrapPos();
								ImGui::PopFont();
								const time_t savedAt = stateInfo.creationDate;
								if (savedAt != 0)
								{
									const std::string savedAtLabel = formatShortDateTime(savedAt);
									ImGui::PushFont(nullptr, std::clamp(uiScaled(12.0f * libraryTextScaleFactor), uiScaled(12.0f), uiScaled(18.0f)));
									ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + responsiveBoxSize);
									ImGui::TextDisabled("%s: %s", T("Saved"), savedAtLabel.c_str());
									ImGui::PopTextWrapPos();
									ImGui::PopFont();
								}

								const float actionGap = ImGui::GetStyle().ItemSpacing.x;
								const float framePad = ImGui::GetStyle().FramePadding.x * 2.0f;
								const float requiredWidth = ImGui::CalcTextSize(T("Resume")).x
										+ ImGui::CalcTextSize(T("Start Fresh")).x + framePad * 2.0f + actionGap;
								const bool sideBySide = responsiveBoxSize >= requiredWidth;
								const float actionWidth = sideBySide ? (responsiveBoxSize - actionGap) / 2.0f : responsiveBoxSize;
								if (ImGui::Button((std::string(T("Resume")) + "##resume_" + game.path).c_str(), ImVec2(actionWidth, 0.0f)))
								{
									resumeRequested = true;
									libraryActionPressed = true;
								}
								drawLibraryStatePreview(stateInfo);
								if (sideBySide)
									ImGui::SameLine(0.0f, actionGap);
								ImguiStyleColor secondaryAction(ImGuiCol_Button, ImGui::GetStyle().Colors[ImGuiCol_FrameBg]);
								if (ImGui::Button((std::string(T("Start Fresh")) + "##fresh_" + game.path).c_str(), ImVec2(actionWidth, 0.0f)))
								{
									resumeRequested = false;
									libraryActionPressed = true;
								}
								ImGui::PopFont();
							}
							ImGui::EndChild();
							ImGui::PopStyleVar();
							ImGui::EndGroup();
						}
						else
						{
							if (config::BoxartDisplayMode)
							{
								if (counter % itemsPerLine != 0)
									ImGui::SameLine();
								counter++;
							}
							ImGui::BeginGroup();
							if (config::BoxartDisplayMode)
							{
								// A fixed child height gives every square cover card the same
								// row geometry, including cards using the title fallback.
								if (ImGui::BeginChild("img", ImVec2(0, responsiveBoxSize), ImGuiChildFlags_AutoResizeX | ImGuiChildFlags_NavFlattened))
								{
									ImguiFileTexture artTexture(art.boxartPath);
									pressed = drawLibraryCoverButton(artTexture, game.name, responsiveBoxVec2, gameName, gridTextSize,
											game, &art, overlayScale, favouritePressed);
								}
								ImGui::EndChild();
							}
							else
							{
								ImGui::PushFont(largeFont, gridTextSize);
								pressed = ImGui::Selectable(gameName.c_str());
								ImGui::PopFont();
								updateLibraryLongPress(game, game.path.empty() ? "bios" : game.path, ImGui::IsItemActive());
#ifdef USE_GGPO
								drawPlayOnlineAction(game);
#endif
								draw_library_game_info_hover(game);
							}
							if (!config::BoxartDisplayMode)
								favouritePressed = drawLibraryFavouriteButton(game);
							ImGui::EndGroup();
						}
						if (libraryActionPressed)
						{
							startLibraryGame(game, art, resumeRequested);
							return true;
						}
						if (pressed && !favouritePressed)
						{
							if (openLibraryNetplay(game))
								return true;
							if (!config::BoxartDisplayMode)
								art = boxart.getBoxart(game);
							settings.content.title = art.name;
							if (settings.content.title.empty() || settings.content.title == game.fileName)
								settings.content.title = get_file_basename(game.fileName);
							if (gui_state == GuiState::SelectDisk)
							{
								try {
									emu.insertGdrom(game.path);
									gui_resume_game();
								} catch (const FlycastException& e) {
									gui_error(e.what());
								}
							}
							else
							{
								librarySavestateCacheInvalidated = true;
								std::string gamePath(game.path);
								scanner.get_mutex().unlock();
								gui_start_game(gamePath);
								scanner.get_mutex().lock();
								return true;
							}
						}
					}
					return false;
				};

				if (clipCoverGrid)
				{
					const int rowCount = static_cast<int>((gridGameIndices->size() + itemsPerLine - 1) / itemsPerLine);
					const float rowHeight = std::floor(responsiveBoxSize + ImGui::GetStyle().ItemSpacing.y);
					ImGuiListClipper clipper;
					clipper.Begin(rowCount, rowHeight);
					bool gameStartedFromGrid = false;
					while (!gameStartedFromGrid && clipper.Step())
						for (int row = clipper.DisplayStart; row < clipper.DisplayEnd && !gameStartedFromGrid; ++row)
							for (size_t item = static_cast<size_t>(row) * itemsPerLine;
									item < std::min(gridGameIndices->size(), (static_cast<size_t>(row) + 1) * itemsPerLine); ++item)
								if (drawGridGame((*gridGameIndices)[item]))
								{
									gameStartedFromGrid = true;
									break;
								}
				}
				else
				{
					for (size_t visibleIndex : visibleGames)
						if (drawGridGame(visibleIndex))
							break;
				}
			}
			noFilteredResults = filter.IsActive() && !visibleGames.empty() && displayedGameCount == 0;
			scanner.get_mutex().unlock();
		}

#if defined(__ANDROID__)
		if (gui_state == GuiState::Main && (!ImGui::GetIO().MouseDown[ImGuiMouseButton_Left] || !touchedLibraryItemThisFrame))
			resetLibraryLongPress();
#endif
		bool addContent = false;
#if !defined(TARGET_IPHONE)
		if (gameListEmpty && gui_state != GuiState::SelectDisk)
		{
			addContent = drawEmptyLibraryPrompt(!config::ContentPath.get().empty(), scanner.is_scanning());
		}
		if (!gameListEmpty && (libraryViewEmpty || noFilteredResults) && gui_state != GuiState::SelectDisk)
		{
			const bool scanningStates = libraryView == library::View::ContinuePlaying && librarySavestateCache.busy();
			const char *label = scanningStates ? T("Checking saved games...")
					: filter.IsActive() ? T("No games match this filter") : libraryView == library::View::ContinuePlaying
					? T("No saved games yet") : libraryView == library::View::Favourites
					? T("No favourites yet") : T("No games match this filter");
			const char *detail = scanningStates || filter.IsActive() ? "" : libraryView == library::View::ContinuePlaying
					? T("Games with a save state or autosave will appear here.") : libraryView == library::View::Favourites
					? T("Use the star on a game to add it to Favourites.") : "";
			ImGui::PushFont(nullptr, uiLargeFontSize());
			ImGui::SetCursorPosY(ImGui::GetCursorPosY() + uiScaled(24.0f));
			ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), (ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(label).x) * 0.5f));
			ImGui::TextWrapped("%s", label);
			if (detail[0] != '\0')
				ImGui::TextWrapped("%s", detail);
			ImGui::PopFont();
		}
#endif
		ImGui::PopStyleVar(useListStyle || !config::BoxartDisplayMode ? 1 : 2);
        addContentPath(addContent);
    }
	if (ImGui::GetIO().MouseSource != ImGuiMouseSource_TouchScreen)
	{
		scrollWhenDraggingOnVoid();
		windowDragScroll();
	}
	ImGui::EndChild();
	ImGui::End();

    contentpath_warning_popup();
}

static bool systemdir_selected_callback(bool cancelled, std::string selection)
{
	if (cancelled)
	{
		gui_setState(GuiState::Main);
		return true;
	}
	selection += "/";

	std::string data_path = selection + "data/";
	if (!file_exists(data_path))
	{
		if (!make_directory(data_path))
		{
			WARN_LOG(BOOT, "Cannot create 'data' directory: %s", data_path.c_str());
			gui_error(Ts("Invalid selection:") + '\n' + Ts("Hollycast cannot write to this folder."));
			return false;
		}
	}
	// We might be able to create a directory but not a file. Because ... android
	// So let's test to be sure.
	std::string testPath = data_path + "writetest.txt";
	FILE *file = fopen(testPath.c_str(), "w");
	if (file == nullptr)
	{
		WARN_LOG(BOOT, "Cannot write in the 'data' directory");
		gui_error(Ts("Invalid selection:") + '\n' + Ts("Hollycast cannot write to this folder."));
		return false;
	}
	fclose(file);
	unlink(testPath.c_str());

	set_user_config_dir(selection);
	add_system_data_dir(selection);
	set_user_data_dir(data_path);

	if (config::open())
	{
		// Imported settings replace the scan's captured paths, even if an earlier
		// scan completed before the home folder was selected.
		scanner.refresh();
		config::Settings::instance().load(false);
		gui_requestStyleReload();
		// Make sure the renderer type doesn't change mid-flight
		config::RendererType = RenderType::OpenGL;
		gui_setState(GuiState::Main);
		if (config::ContentPath.get().empty())
		{
			config::ContentPath.get().push_back(selection);
		}
		SaveSettings();
	}
	return true;
}

static void gui_display_onboarding()
{
	const char *title = T("Select Hollycast Home Folder");
	ImGui::OpenPopup(title);
	select_file_popup(title, &systemdir_selected_callback);
}

void gui_open_setup_checklist()
{
	setupChecklist.requestManual();
}

static void gui_display_setup_checklist()
{
	const char* title = T("Ready to Play Checklist");
	static bool biosChecked = false;
	static bool bios = false;
	static std::vector<std::string> checkedContentPaths, checkedBiosPaths;
	if (openSetupChecklistIfUnblocked(setupChecklist, title))
		biosChecked = false;
	ImguiStyleVar windowPadding(ImGuiStyleVar_WindowPadding, ScaledVec2(22.f, 18.f));
	ImguiStyleVar itemSpacing(ImGuiStyleVar_ItemSpacing, ScaledVec2(10.f, 8.f));
	ImguiStyleVar cellPadding(ImGuiStyleVar_CellPadding, ScaledVec2(8.f, 6.f));
	ImguiStyleVar framePadding(ImGuiStyleVar_FramePadding, ScaledVec2(12.f, 7.f));
	centerNextWindow();
	const ImVec2 display = ImGui::GetIO().DisplaySize;
	ImGui::SetNextWindowSize(ImVec2(std::min(uiScaled(620.f), display.x * 0.95f),
		std::min(uiScaled(680.f), display.y * 0.90f)), ImGuiCond_Appearing);
	if (ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoTitleBar))
	{
		if (setupChecklist.takeAutomaticCloseRequest())
		{
			ImGui::CloseCurrentPopup();
			ImGui::EndPopup();
			return;
		}
		// Use the regular Roboto face for readable body copy; section labels use
		// the existing bold face instead of inheriting the surrounding UI font.
		ImGui::PushFont(largeFont, uiScaled(18.f));
		const float footerHeight = uiScaled(42.f) + ImGui::GetStyle().ItemSpacing.y * 2.f + 1.f;
		ImGui::BeginChild("##setup-checklist-content", ImVec2(0, -footerHeight),
			false, ImGuiWindowFlags_DragScrolling);
		scrollWindowFromTouch();
		auto sectionHeading = [](const char* label) {
			ImGui::Dummy(ScaledVec2(0.f, 10.f));
			ImGui::PushFont(boldFont, uiScaled(20.f));
			ImGui::TextWrapped("%s", label);
			ImGui::PopFont();
			ImGui::Separator();
		};
		auto firmwareRow = [](const char* system, const char* filename) {
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::PushFont(boldFont, uiScaled(18.f));
			ImGui::TextWrapped("%s", system);
			ImGui::PopFont();
			ImGui::TableNextColumn();
			ImGui::TextWrapped("%s", filename);
		};
		bool controller = false, keyboard = false;
		for (int i = 0; i < GamepadDevice::GetGamepadCount(); ++i)
		{
			auto device = GamepadDevice::GetGamepad(i);
			if (!device) continue;
			if (dynamic_cast<KeyboardDevice*>(device.get())) keyboard = true;
			else if (!dynamic_cast<Mouse*>(device.get()) && !device->is_virtual_gamepad()) controller = true;
		}
#if defined(__ANDROID__) || defined(TARGET_IPHONE)
		const bool touch = true;
#else
		const bool touch = false;
#endif
		if (!biosChecked || checkedContentPaths != config::ContentPath.get() || checkedBiosPaths != config::BiosPath.get())
		{
			checkedContentPaths = config::ContentPath.get();
			checkedBiosPaths = config::BiosPath.get();
			bios = !hostfs::findFlash("dc_", "%bios.bin;%boot.bin").empty();
			biosChecked = true;
		}
		const auto checklist = readiness::evaluate({ !config::ContentPath.get().empty(), bios, controller, keyboard, touch });
		ImGui::PushFont(boldFont, uiScaled(25.f));
		ImGui::TextWrapped("%s", T("Ready to Play"));
		ImGui::PopFont();
		ImGui::TextWrapped("%s", T("Optional setup for games, library themes, firmware and controls. Reopen this checklist from General settings."));
		sectionHeading(T("1. Game folder"));
		ImGui::TextWrapped("%s", checklist.games == readiness::Status::Ready
			? T("A folder is configured. If your games are elsewhere, choose their folder below.")
			: T("Choose a folder containing your games to add them to the library."));
		bool addFolder = ImGui::Button(T("Choose Game Folder"));
		addContentPath(addFolder);
		sectionHeading(T("2. Library theme"));
		ImGui::TextWrapped("%s", T("Use the original icon or list view, or choose one of the included library themes. Demo Disc is the default. You can change this later in Library settings."));
		if (drawSetupThemePicker())
		{
			SaveSettings();
			// Theme metrics/fonts change before the next frame, outside popup style scopes.
			gui_requestStyleReload();
		}
		sectionHeading(T("3. BIOS and firmware"));
		ImGui::PushFont(boldFont, uiScaled(18.f));
		ImGui::TextUnformatted(T("Dreamcast"));
		ImGui::PopFont();
		ImGui::TextWrapped("%s", T("Place dc_boot.bin and dc_flash.bin in Hollycast's data folder, unless you have specified a custom BIOS folder."));
		ImGui::TextWrapped("%s", bios
			? T("A BIOS filename was found. Its contents have not been verified.")
			: T("No original BIOS was found. Built-in HLE supports many games; some need an original BIOS."));
		ImGui::Spacing();
		ImGui::PushFont(boldFont, uiScaled(18.f));
		ImGui::TextUnformatted(T("Arcade systems"));
		ImGui::PopFont();
		const ImGuiTableFlags tableFlags = ImGuiTableFlags_SizingStretchSame
			| ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_NoSavedSettings;
		if (ImGui::BeginTable("##setup-arcade-bios", 2, tableFlags))
		{
			firmwareRow(T("NAOMI / GD-ROM"), "naomi.zip");
			firmwareRow(T("NAOMI 2"), "naomi2.zip");
			firmwareRow(T("Atomiswave"), "awbios.zip");
			firmwareRow(T("System SP"), "segasp.zip");
			ImGui::EndTable();
		}
		// Archive names and title-specific ROM selections follow naomi_roms.cpp
		// and loadBios(); the naomi-jp-d and naomi-ko-h sets both use naomi.zip.
		ImGui::PushFont(boldFont, uiScaled(18.f));
		const bool showTitleBios = ImGui::TreeNodeEx(T("Title-specific BIOS requirements"), ImGuiTreeNodeFlags_SpanAvailWidth);
		ImGui::PopFont();
		if (showTitleBios)
		{
			if (ImGui::BeginTable("##setup-title-bios", 2, tableFlags))
			{
				firmwareRow(T("Airline Pilots"), "airlbios.zip");
				firmwareRow(T("The House of the Dead 2"), "hod2bios.zip");
				firmwareRow(T("F355 Challenge (twin) / Challenge 2"), "f355bios.zip");
				firmwareRow(T("F355 Challenge (deluxe)"), "f355dlx.zip");
				firmwareRow(T("Kasei Channel Mars TV"), T("naomi.zip containing epr-21576d.ic27"));
				firmwareRow(T("Mushiking II / III / III+ (Korea)"), T("naomi.zip containing epr-21576h_multi.ic27"));
				ImGui::EndTable();
			}
			ImGui::TreePop();
		}
		ImGui::TextWrapped("%s", T("Use the archive for your system or game. Keep ZIP or 7z archives packed; the matching BIOS data may already be included in your game or parent ROM set."));
		ImGui::Spacing();
		ImGui::PushFont(boldFont, uiScaled(18.f));
		ImGui::TextUnformatted(T("BIOS location"));
		ImGui::PopFont();
		ImGui::TextWrapped("%s", T("Default location: Hollycast's data folder."));
		ImGui::TextWrapped("%s", T("To use a custom folder instead, add it in General > Custom Paths > BIOS Folders."));
		sectionHeading(T("4. Controls"));
		ImGui::TextWrapped("%s", controller ? T("A controller is detected. Configure its mapping in Controls settings.")
			: touch ? T("No controller detected. Touch controls are available; you can also connect a controller.")
			: keyboard ? T("No controller detected. A keyboard is available; you can also connect a controller.")
			: T("No controller detected. Connect a controller and configure it in Controls settings."));
		ImGui::Spacing();
		ImGui::TextWrapped("%s", checklist.games == readiness::Status::Ready
			? T("Next: return to the library and select a game. If none appear, check your game folder.")
			: T("Next: choose a game folder, then select a game in the library."));
		ImGui::EndChild();
		ImGui::Separator();
		ImGui::PushFont(boldFont, uiScaled(18.f));
		if (ImGui::Button(T("Done"), ImVec2(-FLT_MIN, uiScaled(42.f))))
		{
			setupChecklist.dismissed([](bool pending) {
				config::saveBool("hollycast", "SetupChecklistPending", pending);
			});
			ImGui::CloseCurrentPopup();
		}
		ImGui::PopFont();
		ImGui::PopFont();
		ImGui::EndPopup();
	}
}

static void drawBoxartBackground()
{
	GameMedia game;
	game.path = settings.content.path;
	game.fileName = settings.content.fileName;
	game.arcade = settings.platform.isArcade();
	GameBoxart art = boxart.getBoxart(game);
	ImguiFileTexture tex(art.boxartPath);
	ImDrawList *dl = ImGui::GetBackgroundDrawList();
	tex.draw(dl, ImVec2(0, 0), ImGui::GetIO().DisplaySize, 1.f);
}

static void gui_network_start()
{
	drawBoxartBackground();
	centerNextWindow();
	const ImVec2 viewport = ImGui::GetMainViewport()->WorkSize;
	const float width = std::min(viewport.x * 0.94f, uiScaled(360.f));
	ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0), ImVec2(width, viewport.y * 0.93f));
	ImGui::SetNextWindowBgAlpha(0.8f);
	ImguiStyleVar _1(ImGuiStyleVar_WindowPadding, ScaledVec2(20, 20));

	if (ImGui::Begin("##network", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize))
	{
		ImguiStyleVar _(ImGuiStyleVar_FramePadding, ScaledVec2(20, 10));
		ImGui::AlignTextToFramePadding();
		ImGui::SetCursorPosX(uiScaled(20.f));

		if (networkStatus.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready)
		{
			ImGui::Text("%s", T("Starting..."));
			try {
				const bool connected = networkStatus.get();
#ifdef USE_GGPO
				if (ggpo::quickSession.active())
					netplayLobby.finishStartup(connected);
#endif
				if (connected)
					gui_resume_game();
				else
					gui_stop_game();
			} catch (const FlycastException& e) {
				gui_stop_game(e.what());
			}
		}
		else
		{
			ImGui::Text("%s", T("Starting Network..."));
#ifdef USE_GGPO
			if (config::GGPOEnable)
			{
				const auto share = ggpo::startupAddress();
				if (share.gameplayPort > 0)
				{
					netplayLobby.advertise(share.gameplayPort);
					SettingsNew::renderGgpoLocalAddresses(share.gameplayPort);
				}
				if (!share.status.empty())
					ImGui::TextWrapped("%s", share.status.c_str());
				if (!share.internetEndpoint.empty())
				{
					ImGui::TextUnformatted(T("Internet address to share"));
					ImGui::TextUnformatted(share.internetEndpoint.c_str());
					ImGui::SameLine();
					if (ImGui::Button(T("Copy address")))
					{
#ifdef __ANDROID__
						os_CopySensitiveTextToClipboard(share.internetEndpoint.c_str());
#else
						ImGui::SetClipboardText(share.internetEndpoint.c_str());
#endif
					}
				}
			}
#endif
			if (NetworkHandshake::instance->canStartNow())
				ImGui::TextWrapped("%s", T("Press Start to start the game now."));
		}
		ImGui::Text("%s", get_notification().c_str());

		float currentwidth = ImGui::GetContentRegionAvail().x;
		float buttonWidth = ImGui::CalcTextSize(T("Cancel")).x + ImGui::GetStyle().FramePadding.x * 2;
		if (NetworkHandshake::instance != nullptr && NetworkHandshake::instance->canStartNow() && gui_state != GuiState::Closed)
		{
			float startWidth = ImGui::CalcTextSize(T("Start Now")).x + ImGui::GetStyle().FramePadding.x * 2;
			buttonWidth = std::max(buttonWidth, startWidth);
			ImGui::SetCursorPosX((currentwidth - buttonWidth * 2 - ImGui::GetStyle().ItemSpacing.x) / 2.f + ImGui::GetStyle().WindowPadding.x);
			if (ImGui::Button(T("Start Now"), ScaledVec2(buttonWidth, 0)) && NetworkHandshake::instance != nullptr)
				NetworkHandshake::instance->startNow();
			ImGui::SameLine();
		}
		else {
			ImGui::SetCursorPosX((currentwidth - buttonWidth) / 2.f + ImGui::GetStyle().WindowPadding.x);
		}
		if (ImGui::Button(T("Cancel"), ScaledVec2(buttonWidth, 0)) && NetworkHandshake::instance != nullptr)
		{
			NetworkHandshake::instance->stop();
			try {
				networkStatus.get();
			}
			catch (const FlycastException&) {
			}
			gui_stop_game();
		}
	}
	ImGui::End();

	if ((kcode[0] & DC_BTN_START) == 0 && NetworkHandshake::instance != nullptr)
		NetworkHandshake::instance->startNow();
}

#ifdef TARGET_UWP
#include "oslib/http_client.h"

static bool checkUWPProtocolActivation()
{
	// Check for UWP protocol-activated ROM path
	static int checkCount = 90; // Try many times - OnAppActivated may not be called yet
	if (checkCount == 0)
		return false;
	checkCount--;
	char* activationUri = SDL_WinRTGetProtocolActivationURI();
	if (activationUri == nullptr)
		return false;

	std::string uri(activationUri);
	SDL_free(activationUri);
	INFO_LOG(BOOT, "Protocol activation URI: %s", uri.c_str());
	size_t qpos = uri.find('?');
	if (qpos != std::string::npos)
	{
		uri = uri.substr(qpos + 1);
		// Parse launchOnExit parameter
		size_t exitPos = uri.find("launchOnExit=");
		if (exitPos != std::string::npos) {
			exitPos += 13; // Skip "launchOnExit="
			size_t exitEnd = uri.find('&', exitPos);
			if (exitEnd == std::string::npos)
				exitEnd = uri.size();
			std::string exitUri = uri.substr(exitPos, exitEnd - exitPos);
			launchOnExitUri = http::urlDecode(exitUri);
			INFO_LOG(BOOT, "LaunchOnExit URI: %s", launchOnExitUri.c_str());
			// SDL WinRT will automatically handle launchOnExit from the protocol URI
		}

		uri = http::urlDecode(uri);

		// Parse ROM path (first quoted string)
		size_t s = uri.find('"');
		if (s != std::string::npos)
		{
			size_t e = uri.find('"', s + 1);
			if (e != std::string::npos)
			{
				std::string romPath = uri.substr(s + 1, e - (s + 1));
				commandLineStart = true;
				gui_start_game(romPath);
				return true;
			}
		}
	}
	return false;
}
#endif

static bool gui_display_launch_screen()
{
	static std::chrono::steady_clock::time_point started;
	static bool startedAnimation = false;
	static constexpr const char *textureName = "picture/hollycast-launch.png";
#ifdef TEST_AUTOMATION
	launchScreenPending = false;
#endif
	if (!launchScreenPending)
		return false;

	// Launching a game directly should not be delayed by the library intro.
	if (!settings.content.path.empty() || settings.naomi.slave || !error_msg.empty()
			|| (gui_state != GuiState::Main && gui_state != GuiState::Onboarding))
	{
		if (startedAnimation)
			imguiDriver->deleteTexture(textureName);
		launchScreenPending = false;
		startedAnimation = false;
		return false;
	}

	if (!startedAnimation)
	{
		started = std::chrono::steady_clock::now();
		startedAnimation = true;
	}
	const float elapsed = std::chrono::duration<float>(std::chrono::steady_clock::now() - started).count();
	constexpr float fadeStart = 2.05f;
	constexpr float duration = 2.55f;
	if (elapsed >= duration)
	{
		launchScreenPending = false;
		startedAnimation = false;
		imguiDriver->deleteTexture(textureName);
		return false;
	}

	ImTextureID logo = imguiDriver->getTexture(textureName);
	if (logo == ImTextureID())
	{
		size_t size = 0;
		std::unique_ptr<u8[]> data = resource::load(textureName, size);
		int width, height, channels;
		stbi_set_flip_vertically_on_load_thread(0);
		u8 *pixels = data && size <= static_cast<size_t>(std::numeric_limits<int>::max())
				? stbi_load_from_memory(data.get(), static_cast<int>(size), &width, &height, &channels, STBI_rgb_alpha)
				: nullptr;
		if (pixels == nullptr)
		{
			launchScreenPending = false;
			startedAnimation = false;
			return false;
		}
		try {
			logo = imguiDriver->updateTexture(textureName, pixels, width, height, false);
		} catch (...) {
			stbi_image_free(pixels);
			throw;
		}
		stbi_image_free(pixels);
		if (logo == ImTextureID())
		{
			// Vulkan defers uploads until its first frame has finished. Retry while
			// the intro is pending; the duration above also bounds persistent failures.
			return true;
		}
	}

	auto smooth = [](float value) {
		value = std::clamp(value, 0.f, 1.f);
		return value * value * (3.f - 2.f * value);
	};
	const float emblemReveal = smooth(elapsed / .8f);
	const float wordmarkReveal = smooth((elapsed - .38f) / .75f);
	const float fade = 1.f - smooth((elapsed - fadeStart) / (duration - fadeStart));
	const ImVec2 display = ImGui::GetIO().DisplaySize;
	ImDrawList *draw = ImGui::GetForegroundDrawList();
	const int bgAlpha = static_cast<int>(255.f * fade);
	draw->AddRectFilledMultiColor(ImVec2(0, 0), display, IM_COL32(9, 20, 30, bgAlpha),
			IM_COL32(14, 26, 39, bgAlpha), IM_COL32(7, 13, 24, bgAlpha), IM_COL32(6, 19, 25, bgAlpha));

	// The green spiral in the emblem becomes the centre of the whole sequence.
	const float logoWidth = std::min(display.x * .82f, std::min(1000.f, display.y * 2.5f));
	const float logoHeight = logoWidth * 226.f / 800.f;
	const ImVec2 topLeft((display.x - logoWidth) * .5f, (display.y - logoHeight) * .5f);
	const ImVec2 orbit(topLeft.x + logoWidth * .145f, topLeft.y + logoHeight * .43f);
	const float unit = logoWidth / 800.f;
	const float energy = smooth(elapsed / .55f) * fade;

	// Layered transparent discs make a quiet pool of light, without an image asset.
	for (int i = 12; i > 0; --i)
	{
		const float radius = unit * (72.f + i * 23.f);
		draw->AddCircleFilled(orbit, radius, IM_COL32(28, 145, 116, static_cast<int>(2.f * energy)), 64);
	}
	constexpr float pi = 3.14159265f;
	const float orbitAngle = elapsed * 1.15f - pi * .8f;
	const float arcReveal = smooth(elapsed / .9f);
	for (int i = 0; i < 3; ++i)
	{
		const float radius = unit * (112.f + 17.f * i);
		const float start = orbitAngle + i * 1.65f;
		draw->PathArcTo(orbit, radius, start, start + (1.25f - i * .22f) * arcReveal, 32);
		draw->PathStroke(IM_COL32(85, 213, 166, static_cast<int>((70 - i * 16) * energy)), 0, std::max(1.f, unit));
	}
	const float sparkRadius = unit * 112.f;
	const float sparkAngle = orbitAngle + 1.25f * arcReveal;
	const ImVec2 spark(orbit.x + std::cos(sparkAngle) * sparkRadius, orbit.y + std::sin(sparkAngle) * sparkRadius);
	for (int i = 5; i > 0; --i)
	{
		const float angle = sparkAngle - i * .065f;
		const ImVec2 trail(orbit.x + std::cos(angle) * sparkRadius, orbit.y + std::sin(angle) * sparkRadius);
		draw->AddCircleFilled(trail, unit * (2.2f - i * .25f),
				IM_COL32(118, 255, 194, static_cast<int>((55 - i * 8) * energy)), 12);
	}
	draw->AddCircleFilled(spark, 4.f * unit, IM_COL32(118, 255, 194, static_cast<int>(95.f * energy)), 16);
	draw->AddCircleFilled(spark, 1.8f * unit, IM_COL32(224, 255, 235, static_cast<int>(220.f * energy)), 12);

	// Four colored lights spiral into the matching buttons in the emblem.
	const int colors[4][3] = {{30, 235, 186}, {255, 197, 61}, {48, 145, 255}, {255, 78, 64}};
	const ImVec2 buttonCenters[4] = {
		ImVec2(topLeft.x + 213.f * unit, topLeft.y + 136.f * unit),
		ImVec2(topLeft.x + 183.f * unit, topLeft.y + 161.f * unit),
		ImVec2(topLeft.x + 237.f * unit, topLeft.y + 166.f * unit),
		ImVec2(topLeft.x + 207.f * unit, topLeft.y + 187.f * unit)
	};
	auto particlePosition = [&](int i, float time) {
		const float converge = smooth((time - .08f - i * .06f) / 1.f);
		const float angle = i * pi * .5f - pi * .5f + time * 2.2f;
		const float radius = unit * (210.f - 40.f * converge);
		const ImVec2 start(orbit.x + std::cos(angle) * radius, orbit.y + std::sin(angle) * radius);
		return ImVec2(start.x + (buttonCenters[i].x - start.x) * converge,
				start.y + (buttonCenters[i].y - start.y) * converge);
	};
	for (int i = 0; i < 4; ++i)
	{
		const float particlesAlpha = smooth(elapsed / .22f)
				* (1.f - smooth((elapsed - .92f - i * .06f) / .3f)) * fade;
		for (int tail = 4; tail >= 0; --tail)
		{
			const ImVec2 tailPoint = particlePosition(i, std::max(0.f, elapsed - tail * .035f));
			const int opacity = static_cast<int>((tail == 0 ? 220.f : 55.f - tail * 10.f) * particlesAlpha);
			draw->AddCircleFilled(tailPoint, unit * (tail == 0 ? 3.5f : 2.f),
					IM_COL32(colors[i][0], colors[i][1], colors[i][2], opacity), 12);
		}
	}

	// Reveal the emblem first, then let the wordmark settle alongside it.
	const float split = .375f;
	const float emblemScale = .88f + .12f * emblemReveal;
	const ImVec2 emblemCenter(topLeft.x + logoWidth * split * .5f, topLeft.y + logoHeight * .5f);
	const ImVec2 emblemHalf(logoWidth * split * .5f * emblemScale, logoHeight * .5f * emblemScale);
	draw->AddImage(logo, ImVec2(emblemCenter.x - emblemHalf.x, emblemCenter.y - emblemHalf.y),
			ImVec2(emblemCenter.x + emblemHalf.x, emblemCenter.y + emblemHalf.y), ImVec2(0, 0), ImVec2(split, 1),
			IM_COL32(255, 255, 255, static_cast<int>(255.f * emblemReveal * fade)));
	const float wordOffset = (1.f - wordmarkReveal) * 28.f * unit;
	draw->AddImage(logo, ImVec2(topLeft.x + logoWidth * split - wordOffset, topLeft.y),
			ImVec2(topLeft.x + logoWidth - wordOffset, topLeft.y + logoHeight), ImVec2(split, 0), ImVec2(1, 1),
			IM_COL32(255, 255, 255, static_cast<int>(255.f * wordmarkReveal * fade)));
	for (int i = 0; i < 4; ++i)
	{
		const float impact = smooth((elapsed - .94f - i * .06f) / .12f)
				* (1.f - smooth((elapsed - 1.06f - i * .06f) / .28f)) * fade;
		draw->AddCircleFilled(buttonCenters[i], 13.f * unit,
				IM_COL32(colors[i][0], colors[i][1], colors[i][2], static_cast<int>(45.f * impact)), 24);
		draw->AddCircleFilled(buttonCenters[i], 3.f * unit,
				IM_COL32(255, 255, 255, static_cast<int>(150.f * impact)), 16);
	}

	// In the last half-second, render the real UI underneath the fading artwork.
	return elapsed < fadeStart;
}

static void gui_display_loadscreen()
{
	drawBoxartBackground();
	centerNextWindow();
	ImGui::SetNextWindowSize(ScaledVec2(330, 0));
	ImGui::SetNextWindowBgAlpha(0.8f);
	ImguiStyleVar _(ImGuiStyleVar_WindowPadding, ScaledVec2(20, 20));

    if (ImGui::Begin("##loading", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize))
    {
		ImguiStyleVar _(ImGuiStyleVar_FramePadding, ScaledVec2(20, 10));
		ImGui::AlignTextToFramePadding();
		ImGui::SetCursorPosX(uiScaled(20.f));
		try {
			const bool gameReady = gameLoader.ready();
			if (gameReady)
			{
				if (custom_texture.needsRefresh())
				{
					custom_texture.refresh();
				}
				else
					custom_texture.init();
			}
			const char *label = gameLoader.getProgress().label;
			if (label == nullptr)
			{
				if (gameReady)
					label = T("Starting...");
				else
					label = T("Loading...");
			}

			const bool customTexPreloading = custom_texture.isPreloading();
			if (gameReady && !customTexPreloading)
			{
				gui_request_initial_auto_load();
				ImGui::Text("%s", label);
			}
			else
			{
				int texLoaded = 0;
				int texTotal = 0;
				size_t loaded_size_b = 0;
				custom_texture.getPreloadProgress(texLoaded, texTotal, loaded_size_b);

				ImGui::Text("%s", label);
				float progress = 0;
				char overlay[64] = "";

				if (!gameReady)
				{
					progress = gameLoader.getProgress().progress;
				}
				else if (customTexPreloading)
				{
					ImGui::Spacing();
					ImGui::Text("%s", T("Preloading custom textures"));
					progress = (texTotal == -1 || texTotal == 0) ? 0.f : (float)texLoaded / (float)texTotal;
					if (texTotal == -1)
						snprintf(overlay, sizeof(overlay), "%s", T("Preparing..."));
					else
					{
						float loaded_size_mb = (float)loaded_size_b / (1024 * 1024);
						snprintf(overlay, sizeof(overlay), "%d / %d (%.1f MB)", texLoaded, texTotal, loaded_size_mb);
					}
				}

				ImguiStyleColor _(ImGuiCol_PlotHistogram, ImGui::GetStyle().Colors[ImGuiCol_HeaderActive]);
				ImGui::ProgressBar(progress, ImVec2(-1, uiScaled(20.f)), overlay);

				float currentwidth = ImGui::GetContentRegionAvail().x;
				ImGui::SetCursorPosX((currentwidth - uiScaled(100.f)) / 2.f + ImGui::GetStyle().WindowPadding.x);
				if (ImGui::Button(T("Cancel"), ScaledVec2(100.f, 0)))
					gameLoader.cancel();
			}
		} catch (const FlycastException& ex) {
			ERROR_LOG(BOOT, "%s", ex.what());
#ifdef TEST_AUTOMATION
			die("Game load failed");
#endif
			gui_stop_game(ex.what());
			if (!commandLineStart && !error_msg.empty())
			{
				gui_error(Ts("Unable to start game.") + "\n\n" + ex.what());
				launch_error_help = true;
			}
		}
    }
    ImGui::End();
}

#ifdef HOLLYCAST_HAVE_STEREO_SBS
static void drawStereoPointer(bool active)
{
	const ImGuiIO& io = ImGui::GetIO();
	const ImGuiMouseCursor cursor = ImGui::GetMouseCursor();
	const bool visible = active && imguiDriver->isStereoMenu() && !mouseTouchscreen
			&& ImGui::IsMousePosValid() && cursor != ImGuiMouseCursor_None;
	if (visible)
		ImGui::RenderMouseCursor(io.MousePos, ImGui::GetStyle().MouseCursorScale,
				cursor, IM_COL32_WHITE, IM_COL32_BLACK, IM_COL32(0, 0, 0, 48));
	stereoPointerVisible.store(visible, std::memory_order_relaxed);
}
#endif

void gui_display_ui()
{
	FC_PROFILE_SCOPE;
	const LockGuard lock(guiMutex);

	if (gui_state == GuiState::Closed)
	{
#ifdef HOLLYCAST_HAVE_STEREO_SBS
		stereoPointerVisible.store(false, std::memory_order_relaxed);
#endif
		boxart.setMediaBatchPending(false);
		return;
	}
	// Reconcile the completed library scan with the selected manifest. Adding a theme
	// or a named media type must not add another automatic scraping path here.
	static std::string queuedMediaKey;
	const auto* selectedTheme = themes::current();
	const auto* selectedLayout = themes::currentLayout();
	const u32 requirements = requiredLibraryMedia(selectedTheme, selectedLayout);
	const bool enabled = config::FetchBoxart && config::BoxartSourceMode.get() != static_cast<int>(BoxartSourceMode::PhysicalMediaOnly);
	const u64 generation = scanner.get_generation();
	const std::string key = std::to_string(generation) + "/" + std::to_string(requirements) + "/"
		+ std::to_string(config::ArtworkProvider.get()) + "/" + config::BoxartPath.get() + "/"
		+ (selectedTheme ? selectedTheme->id : "basic") + "/" + (selectedLayout ? selectedLayout->id : "")
		+ (enabled ? "/on" : "/off");
	if (enabled && generation && !scanner.is_scanning() && key != queuedMediaKey)
	{
		rebuildLibraryMedia(requirements, selectedTheme ? selectedTheme->name : T("Basic library media"));
		queuedMediaKey = key;
	}
	else if (!enabled) queuedMediaKey.clear();
	updateLibraryMediaProgress();
	// Account and quota changes resume already queued work without re-enqueuing it.
	boxart.startFetch();

	// Initialize ImGui frame BEFORE any early returns
	// This ensures the menu bar is always visible, even during auto-start
	if (styleReloadRequested)
		gui_updateStyle();
	gui_newFrame();
#ifdef __ANDROID__
	const bool settingsAlreadyOpen = gui_state == GuiState::Settings;
#endif
	if (gui_state == GuiState::Settings)
		SettingsNew::prepareControllerNavigation();
	ImGui::NewFrame();
	error_msg_shown = false;
	bool gui_open = gui_is_open();
	auto finishFrame = [&]() {
		SettingsNew::renderShaderLoadingOverlay();
#ifdef USE_RACHIEVEMENTS
		achievements::notifier.draw(true);
#endif
#ifdef HOLLYCAST_HAVE_STEREO_SBS
		drawStereoPointer(gui_open);
#endif
		ImGui::Render();
		gui_endFrame(gui_open);
		ImguiFileTexture::resetLoadCount();
	};

#ifdef TARGET_UWP
	// Resolve protocol-launched games before the intro can defer activation.
	const bool protocolActivated = gui_state == GuiState::Main && checkUWPProtocolActivation();
#endif

	// Scan library paths during the intro, but keep direct launches free of a
	// worker that gui_start_game would have to join before loading the game.
	if (gui_state == GuiState::SelectDisk || (gui_state == GuiState::Main
			&& (settings.content.path.empty() || !heldNetplayPath.empty()) && !settings.naomi.slave))
		scanner.fetch_game_list();

	if (gui_display_launch_screen())
	{
		finishFrame();
		return;
	}
	// The UI renders during the final fade, so wait until the splash is fully cleared.
	if (!launchScreenPending)
		app_updates::draw(!game_started && (gui_state == GuiState::Main || gui_state == GuiState::Settings));

	// Render menu bar BEFORE any early returns.
	// Hide it for the full-screen GameInfo screen on Android.
	if (gui_state != GuiState::GameInfo)
	{
		std::optional<LibraryUiScope> libraryMenuUi;
		if (gui_state == GuiState::Main || gui_state == GuiState::SelectDisk)
			libraryMenuUi.emplace(settings.display.uiScale / appliedUserUiScale);
		GuiMenu::renderMainMenuBar();
	}
#ifdef TARGET_MAC
	renderSaveStatePopup();
#endif

#ifdef TARGET_UWP
	if (protocolActivated)
	{
		finishFrame();
		return;
	}
#endif

	// Check for auto-start after menu bar is rendered
	if (gui_state == GuiState::Main && heldNetplayPath.empty())
	{
		if (!settings.content.path.empty() || settings.naomi.slave)
		{
#ifndef __ANDROID__
			commandLineStart = true;
#endif
			if (settings.content.path.substr(0, 7) == "dc_bios")
				gui_start_game("");
			else
				gui_start_game(settings.content.path);
			finishFrame();
			return;
		}
	}

	// Render modal dialogs BEFORE window management
	// This ensures modals are not affected by window stack operations
	render_modal_dialogs();

	switch (gui_state)
	{
	case GuiState::Settings:
#ifdef __ANDROID__
		// A menu item can open Settings on release before this frame draws the panel.
		// Consume that release here so the next touch can still interact immediately.
		if (!settingsAlreadyOpen && ImGui::GetIO().MouseSource == ImGuiMouseSource_TouchScreen
				&& ImGui::IsMouseReleased(ImGuiMouseButton_Left))
			ImGui::SetKeyOwner(ImGuiKey_MouseLeft, ImGuiKeyOwner_NoOwner, ImGuiInputFlags_LockThisFrame);
#endif
		// Settings now always use the new UI through the compatibility facade.
		gui_display_settings();
		break;
	case GuiState::Commands:
		if (graphics_compare::active())
			graphics_compare::draw();
		else
			gui_display_commands();
		break;
	case GuiState::Pause:
		toast.draw();
		drawPauseIcon();
		break;
	case GuiState::Main:
		//gui_display_demo();
		gui_display_content();
#ifdef USE_GGPO
		// Start only after the library has released the game scanner lock.
		if (gui_state == GuiState::Main && netplayLobby.draw())
		{
			settings.content.title = netplayLobby.title;
			startGame(netplayLobby.path, netplayLobby.session);
			netplayLobby.session.room.reset();
		}
#endif
		break;
	case GuiState::GameInfo:
		gui_display_game_info();
		break;
	case GuiState::Closed:
		break;
	case GuiState::Onboarding:
		gui_display_onboarding();
		break;
	case GuiState::VJoyEditCommands:
		vgamepad::displayCommands();
		break;
	case GuiState::SelectDisk:
		gui_display_content();
		break;
	case GuiState::Loading:
		gui_display_loadscreen();
		rend_process_custom_texture_preloads();
		break;
	case GuiState::NetworkStart:
		gui_network_start();
		break;
	case GuiState::Cheats:
		gui_cheats();
		break;
	case GuiState::Debugger:
		gui_display_debugger();
		break;
	case GuiState::Achievements:
#ifdef USE_RACHIEVEMENTS
		achievements::achievementList();
		break;
#endif
	default:
		die("Unknown UI state");
		break;
	}

	if (gui_state == GuiState::Main)
		setupChecklist.libraryReady(config::loadBool("hollycast", "SetupChecklistPending", false));
	if (gui_state == GuiState::Main || gui_state == GuiState::Settings)
		gui_display_setup_checklist();
	if (!game_started && (gui_state == GuiState::Main || gui_state == GuiState::Settings))
	{
		const auto transferGeneration = save_transfer::generation();
		const auto vmuGeneration = vmu_editor::ui::generation();
		vmu_editor::ui::draw();
		save_transfer::draw();
		if (transferGeneration != save_transfer::generation() || vmuGeneration != vmu_editor::ui::generation())
			librarySavestateCacheInvalidated = true;
	}

	finishFrame();

	if (gui_state == GuiState::Closed)
		emu.start();
}

static u64 LastFPSTime;
static int lastFrameCount = 0;
static float fps = -1;

static std::string getFPSNotification()
{
	// Minimal and Full own the frame-rate presentation while active. Keeping
	// the lightweight counter exclusive to Off avoids overlapping OSDs; the
	// settings screen exposes the corresponding FPS control for each mode.
	const bool showLightweightFps = config::ShowFPS && performance_overlay::mode() == 0;
	if (showLightweightFps)
	{
		u64 now = getTimeMs();
		if (now - LastFPSTime >= 1000) {
			fps = ((float)MainFrameCount - lastFrameCount) * 1000.f / (now - LastFPSTime);
			LastFPSTime = now;
			lastFrameCount = MainFrameCount;
		}
		if (fps >= 0.f && fps < 9999.f) {
			char text[32];
			snprintf(text, sizeof(text), "F:%4.1f%s", fps, settings.input.fastForwardMode ? " >>" : "");

			return std::string(text);
		}
	}
	return std::string(settings.input.fastForwardMode ? ">>" : "");
}

void gui_draw_osd()
{
	gui_newFrame();
	ImGui::NewFrame();
	if (graphics_compare::replaying())
	{
		graphics_compare::draw();
		SettingsNew::renderShaderLoadingOverlay();
		ImGui::Render();
		return;
	}

	if (emu.steppingFrame())
	{
		toast.draw();
		drawPauseIcon();
		ImGui::Render();
		return;
	}

#ifdef USE_RACHIEVEMENTS
	const bool showingAchievement = achievements::notifier.draw();
#else
	constexpr bool showingAchievement = false;
#endif
	if (gui_state == GuiState::Closed && !showingAchievement && cheatAvailabilityPending.exchange(false)
			&& config::ShowBootGameFeatures)
		toast.show(cheatManager.availabilityMessage(), "", 3500);
	if (!showingAchievement)
		if (!toast.draw())
		{
			std::string message = getFPSNotification();
			if (!message.empty())
			{
				const float maxW = uiScaled(640.f);
				ImDrawList *dl = ImGui::GetForegroundDrawList();
				const ScaledVec2 padding(5.f, 5.f);
				const ImVec2 size = ImGui::GetFont()->CalcTextSizeA(uiLargeFontSize(), FLT_MAX, maxW, &message.front(), &message.back() + 1)
						+ padding * 2.f;
				ImVec2 pos(insetLeft, ImGui::GetIO().DisplaySize.y - size.y);
				constexpr float alpha = 0.7f;
				const ImU32 bg_col = alphaOverride(0x00202020, alpha / 2.f);
				dl->AddRectFilled(pos, pos + size, bg_col, 0.f);
				pos += padding;
				const ImU32 col = alphaOverride(0x0000FFFF, alpha);
				dl->AddText(nullptr, uiLargeFontSize(), pos, col, &message.front(), &message.back() + 1, maxW);
			}
		}

	if (ggpo::active())
	{
		if (config::NetworkStats)
			ggpo::displayStats();
		chat.display();
	}
	else if (config::NetworkStats) {
		ice::displayStats();
	}
	if (!settings.raHardcoreMode)
		lua::overlay();
	SettingsNew::renderTextureFilterLiveTuneOverlay();
	if (!SettingsNew::liveTuneActive())
		vgamepad::draw();
	SettingsNew::renderShaderLiveTuneOverlay();
	// Render menu bar on top during gameplay
	GuiMenu::renderMainMenuBar();
#ifdef TARGET_MAC
	renderSaveStatePopup();
#endif
	app_updates::draw(false);
	// Use this frame's effective bar height, including fullscreen auto-hide.
	gui_display_debugger();
	performance_overlay::draw();
#if defined(__ANDROID__) && defined(HAVE_MOVABLE_VMUS)
	vmu_window::drawInApp();
#endif

	SettingsNew::renderShaderLoadingOverlay();
	// Render modal dialogs (exit dialog, error popups)
	render_modal_dialogs();
	if (openingHeldNetplayLibrary && ggpo::sessionHeldForLibrary())
	{
		openingHeldNetplayLibrary = false;
		gui_setState(GuiState::Main);
	}

#ifdef HOLLYCAST_HAVE_STEREO_SBS
	const ImGuiIO& io = ImGui::GetIO();
	const float menuHeight = GuiMenu::mainMenuBarHeight();
	drawStereoPointer(io.WantCaptureMouse || (menuHeight > 0.f && io.MousePos.y <= menuHeight));
#endif
	ImGui::Render();
}

void gui_display_osd(bool redrawGame) {
	gui_draw_osd();
	gui_endFrame(gui_is_open() || redrawGame);
}

void gui_display_profiler()
{
#if FC_PROFILER
	gui_newFrame();
	ImGui::NewFrame();

	const std::string profilerWindowTitle = std::string(T("Profiler")) + "###Profiler";
	ImGui::Begin(profilerWindowTitle.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoBackground);

	{
		ImguiStyleColor _(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);

		std::unique_lock<std::recursive_mutex> lock(fc_profiler::ProfileThread::s_allThreadsLock);

		for(const fc_profiler::ProfileThread* profileThread : fc_profiler::ProfileThread::s_allThreads)
		{
			char text[256];
			std::snprintf(text, 256, "%.3f : Thread %s", (float)profileThread->cachedTime, profileThread->threadName.c_str());
			ImGui::TreeNode(text);

			ImGui::Indent();
			fc_profiler::drawGUI(profileThread->cachedResultTree);
			ImGui::Unindent();
		}
	}

	for (const fc_profiler::ProfileThread* profileThread : fc_profiler::ProfileThread::s_allThreads)
	{
		fc_profiler::drawGraph(*profileThread);
	}

	ImGui::End();
    ImGui::Render();
	gui_endFrame(true);
#endif
}

void gui_open_onboarding() {
	gui_setState(GuiState::Onboarding);
}

void gui_cancel_load() {
	gameLoader.cancel();
}

void gui_term()
{
	SettingsNew::shutdownChdConversionWorker();
	save_transfer::stop();
#ifdef USE_GGPO
	netplayLobby = {};
#endif
#ifdef HOLLYCAST_HAVE_REMOTE_PLAY
	remoteplay::phoneServerStop();
	remoteplay::serverStop();
#endif
	app_updates::stop();
#ifdef HAVE_PHONE_VMU
	phone_vmu::stop();
#endif
	if (inited)
	{
		inited = false;
		gui_term_dcnet();
		themes::stopBrowser();
		scanner.stop();
		librarySavestateCache.stop();
		pauseSlotCache.stop();
		ImguiFileTexture::stopImageLoader();
		clearThumbnailCache();
		gui_resetFontReferences();
		ImGui::DestroyContext();
	    EventManager::unlisten(Event::Resume, emuEventCallback);
		EventManager::unlisten(Event::Pause, emuEventCallback);
	    EventManager::unlisten(Event::Start, emuEventCallback);
	    EventManager::unlisten(Event::Terminate, emuEventCallback);
	    EventManager::unlisten(Event::DiskChange, emuEventCallback);
	    EventManager::unlisten(Event::LoadState, emuEventCallback);
	    EventManager::unlisten(Event::VBlank, emuEventCallback);
	    clearVmuIconLookups();
	    boxart.term();
	}
}

void fatal_error(const char* text, ...)
{
    va_list args;

    char temp[2048];
    va_start(args, text);
    vsnprintf(temp, sizeof(temp), text, args);
    va_end(args);
    ERROR_LOG(COMMON, "%s", temp);

    os_notify(T("Fatal Error"), 20000, temp);
}

extern bool subfolders_read;

void gui_refresh_files(bool invalidateArtwork) {
	librarySavestateCacheInvalidated = true;
	if (invalidateArtwork)
	{
		boxart.invalidateOfflineArtwork();
		boxart.refreshCustomBoxartIndex(true);
		ImguiFileTexture::invalidateFileImages();
	}
	scanner.refresh();
	subfolders_read = false;
}

void reset_vmus() {
	for (u32 i = 0; i < std::size(vmu_lcd_status); i++)
	{
		vmu_lcd_status[i] = false;
#ifdef HAVE_MOVABLE_VMUS
		vmu_window::publishScreen(i, nullptr, false);
#endif
#ifdef HAVE_PHONE_VMU
		phone_vmu::publishScreen(i, nullptr, false);
#endif
	}
}

void gui_error(const std::string& what) {
	launch_error_help = false;
	error_msg = what;
}

static void pauseForQuickState()
{
	emu.stop(/*preserveFastForwardHold=*/true);
#ifdef __ANDROID__
	// Complete render-thread pauses before serializing guest state.
	if (os_IsRenderThread() && (settings.platform.isHikaru() || emu.usesSharedRendering()))
		emu.finishPendingPause();
#endif
}

void gui_loadState(int slot, const std::string& statePath, bool resume)
{
	const LockGuard lock(guiMutex);

	// Loading resumes emulation, including while Compare has hidden its UI to capture frames.
	if (graphics_compare::ownsConfig())
		return;

	if (dc_savestateAllowed())
	{
		try {
			// Lua can load a state while paused and manage resuming separately.
			if (resume && gui_state != GuiState::Closed)
				gui_setState(GuiState::Closed);

			pauseForQuickState();
			const StateLoadResult result = statePath.empty()
					? dc_loadstateResult(slot) : dc_loadstateForPathResult(statePath);
			if (result == StateLoadResult::PartialApplyFailure)
				gui_stop_game("", false);
			else if (resume)
				emu.start();
		} catch (const FlycastException& e) {
			gui_stop_game(e.what());
		}
	}
	else
	{
		// User feedback when load not allowed
		WARN_LOG(COMMON, "Load state not allowed: network=%d, multiboard=%d",
				 settings.network.online.load(), settings.naomi.multiboard);
		os_notify(T("Cannot load state during online play"), 3000);
	}
}

void gui_loadState(bool inRam)
{
	gui_loadState(inRam ? -2 : config::SavestateSlot);
}

void gui_saveState(int slot, bool stopRestart)
{
	const LockGuard lock(guiMutex);
	if ((gui_state == GuiState::Closed || !stopRestart) && dc_savestateAllowed())
	{
		try {
			if (stopRestart)
				pauseForQuickState();

			savestate(slot);

			if (stopRestart)
				emu.start();
		} catch (const FlycastException& e) {
			if (stopRestart)
				gui_stop_game(e.what());
			else
				WARN_LOG(COMMON, "gui_saveState: %s", e.what());
		}
	}
}

void gui_saveState(bool stopRestart, bool inRam)
{
	if (inRam)
	{
		const LockGuard lock(guiMutex);
		if ((gui_state == GuiState::Closed || !stopRestart) && dc_savestateAllowed())
		{
			try {
				if (stopRestart)
					pauseForQuickState();
				dc_savestate(-2);
				if (stopRestart)
					emu.start();
			} catch (const FlycastException& e) {
				if (stopRestart)
					gui_stop_game(e.what());
				else
					WARN_LOG(COMMON, "gui_saveState: %s", e.what());
			}
		}
		return;
	}
	gui_saveState(config::SavestateSlot, stopRestart);
}

void gui_cycleSaveStateSlot(int step)
{
	config::SavestateSlot = (config::SavestateSlot + (step % NUM_SAVE_SLOTS) + NUM_SAVE_SLOTS) % NUM_SAVE_SLOTS;
	SaveSettings();
	os_notify(strprintf(T("Save state slot %d"), config::SavestateSlot + 1).c_str(), 2000);
}

void gui_togglePause()
{
	const LockGuard lock(guiMutex);
	if (settings.network.online || settings.naomi.multiboard)
		return;

	try {
		if (gui_state == GuiState::Closed)
		{
			if (!achievements::canPause())
				return;
			vgamepad::hide();
			emu.stop();
			gui_setState(GuiState::Pause);
		}
		else if (gui_state == GuiState::Pause)
		{
			GamepadDevice::load_system_mappings();
			if (gui_resume_game())
				emu.start();
		}
	} catch (const FlycastException& e) {
		gui_stop_game(e.what());
	}
}

bool gui_poll_frame_step()
{
	if (!GamepadDevice::ConsumeFrameStep(std::chrono::steady_clock::now()))
		return false;

	const LockGuard lock(guiMutex);
	if (!game_started || showAutoLoadDialog || showExitSaveDialog || pendingRestart != PendingRestart::Idle
			|| graphics_compare::ownsConfig() || graphics_compare::needsImage()
			|| settings.raHardcoreMode || settings.network.online || config::GGPOEnable || ggpo::active()
			|| config::BattleCableEnable || NetworkHandshake::instance != nullptr || ice::getState() != ice::Offline
			|| net::modbba::isCapcomDirectActive() || settings.naomi.multiboard || settings.naomi.slave
			|| settings.naomi.drivingSimSlave
			|| assembly_debugger::active() || debugger::isRegistered())
	{
		GamepadDevice::ClearFrameStep();
		return false;
	}
	if (gui_state == GuiState::Closed && emu.running())
		gui_togglePause();
	if (gui_state != GuiState::Pause)
	{
		GamepadDevice::ClearFrameStep();
		return false;
	}

	// Some video intervals reuse the previous image. In that case the main
	// loop still needs to draw the pause UI on the last complete frame.
	const int uiFrame = ImGui::GetFrameCount();
	emu.stepFrame();
	return ImGui::GetFrameCount() != uiFrame;
}

void gui_setState(GuiState newState)
{
	if (newState != GuiState::Pause)
		GamepadDevice::ClearFrameStep();
	if (newState != GuiState::Closed)
	{
		rewind_state::setButtonInputAllowed(false);
		GamepadDevice::SetFastForwardHoldAllowed(false);
	}
	if (newState != GuiState::Main)
		pendingRackLaunch.reset();
	if (gui_state != newState)
	{
		if (newState == GuiState::Commands)
			refreshPauseSlot = true;
		if (gui_state == GuiState::VJoyEditCommands)
			// Menu navigation cancels unsaved edits; Done has already ended the session.
			vgamepad::stopEditing(true);
		if (newState == GuiState::Main && gui_state == GuiState::Closed)
			clearVmuIconLookups();
		resetLibraryLongPress();
		resetLibraryGameInfoHover();
	}
	{
		std::lock_guard lock(menuInputMutex);
		if (gui_state != newState)
		{
			menuInputOpen = newState != GuiState::Closed;
			mouseButtonEdges.clear();
			padButtonEdges.clear();
			discardMenuEdges = true;
			// Neither queued clicks nor held buttons should activate the next screen.
			suppressedMouseButtons = mouseButtons;
			suppressedPadButtons = heldPadButtons;
			wakeMenu();
		}
		gui_state = newState;
		settingsTouchInputActive.store(newState == GuiState::Settings, std::memory_order_relaxed);
	}
	if (newState != GuiState::Closed && newState != GuiState::Loading)
		SettingsNew::closeShaderLiveTune();
	if (newState == GuiState::Closed)
	{
		rewind_state::setButtonInputAllowed(true);
		GamepadDevice::SetFastForwardHoldAllowed(true);
		clearThumbnailCache();
		// If the game isn't rendering any frame, these flags won't be updated and keyboard/mouse input will be ignored.
		// So we force them false here. They will be set in the next ImGUI::NewFrame() anyway
		ImGuiIO& io = ImGui::GetIO();
		io.WantCaptureKeyboard = false;
		io.WantCaptureMouse = false;
	}
}

std::string gui_getCurGameBoxartUrl()
{
	GameMedia game;
	game.fileName = settings.content.fileName;
	game.path = settings.content.path;
	game.arcade = settings.platform.isArcade();
	GameBoxart art = boxart.getBoxart(game);
	return art.boxartUrl;
}

void gui_refresh_custom_boxart(bool force)
{
	ImguiFileTexture::invalidateFileImages();
	boxart.invalidateOfflineArtwork();
	boxart.refreshLibraryPlaytimeDatabase();
	boxart.refreshCustomBoxartIndex(force);
	// Invalidation cancels pending source revisions; rebuild their requests through
	// the same bounded inventory path rather than depending on visible tiles.
	refreshLibraryMedia();
}

void gui_refresh_boxart_cache()
{
	ImguiFileTexture::invalidateFileImages();
	clearVmuIconLookups();
	boxart.refreshCache();
	// Reviewing artwork does not change the ROM inventory or require a blocking rescan.
	libraryMediaRefreshPending = true;
}

void gui_display_library_download_progress()
{
	if (libraryMediaRefreshPending)
	{
		ImGui::TextWrapped("%s", T("Reviewing artwork..."));
		return;
	}
	const auto& batch = libraryMediaBatch;
	if (boxart.theGamesDbAuthorizationRejected())
		ImGui::TextWrapped("%s", T("TheGamesDB rejected this build's API credentials. Use Retry Unmatched / Unavailable Media to try again."));
	if (!batch.progress.total) return;
	ImGui::TextWrapped("%s", batch.label.c_str());
	const auto& p = batch.progress;
	const float fraction = batch.checked ? float(p.ready + p.unavailable) / p.total
		: float(batch.cursor) / std::max(size_t(1), batch.games.size());
	ImGui::ProgressBar(std::clamp(fraction, 0.f, 1.f), ImVec2(-1, uiScaled(14.f)),
		batch.checked ? T("Media checked") : T("Checking existing media..."));
	ImGui::Text(T("Ready: %llu | Pending: %llu | Unavailable: %llu"),
		static_cast<unsigned long long>(p.ready), static_cast<unsigned long long>(p.pending), static_cast<unsigned long long>(p.unavailable));
	if (p.unavailable) ImGui::TextWrapped("%s", T("Some media is not available from this provider or no matching game was found. Existing artwork remains available."));
	if (p.pending)
	{
		if (!config::FetchBoxart || config::BoxartSourceMode.get() == static_cast<int>(BoxartSourceMode::PhysicalMediaOnly))
			ImGui::TextWrapped("%s", T("Downloads paused. Enable Fetch Box Art and an online artwork source to continue."));
		else if (boxart.customMediaFailed())
			ImGui::TextWrapped("%s", T("Downloads paused: the local artwork folder could not be read. Check its path and refresh the artwork index."));
		else if (!batch.checked && !boxart.customMediaReady())
			ImGui::TextWrapped("%s", T("Checking the local artwork folder before downloading missing media..."));
		else if (config::ArtworkProvider.get() == 1)
		{
			const int phase = boxart.activeMediaProvider();
			if (phase >= 0) ImGui::Text(T("Current provider: %s"), phase == 1 ? "ScreenScraper" : phase == 2 ? "LaunchBox" : "TheGamesDB");
			const auto account = screenscraper::status();
			if (phase == 1 && !account.message.empty()) ImGui::TextWrapped("%s", account.message.c_str());
		}
	}
}

static void rebuildLibraryMedia(u32 automaticMedia, const std::string& label,
		u32 manualMedia, bool retryUnavailable)
{
	if (retryUnavailable && boxart.refreshPending())
		libraryMediaRetryPending = true;
	else if (retryUnavailable)
		boxart.retryArtworkMedia();
	std::vector<GameMedia> games;
	{
		std::lock_guard<std::mutex> guard(scanner.get_mutex());
		std::unordered_set<std::string> paths;
		for (const auto& game : scanner.get_game_list())
			if (!game.device && !game.path.empty() && !game.arcade && paths.insert(game.path).second)
				games.push_back(game);
	}
	libraryMediaBatch.rebuild(std::move(games), automaticMedia, label, manualMedia, T("Queued library media"));
	boxart.startFetch();
}

void gui_download_library_media(u32 requestedMedia, bool retryUnavailable, const std::string& label)
{
	rebuildLibraryMedia(requiredLibraryMedia(themes::current(), themes::currentLayout()),
			label, requestedMedia, retryUnavailable);
}

void gui_download_all_theme_media()
{
	gui_download_library_media(themes::allThemeMedia(), false, T("All installed themes"));
}

void gui_runOnUiThread(std::function<void()> function) {
	// Immediate tasks run in submission order before timed device requests.
	gui_runOnUiThread(std::chrono::steady_clock::time_point::min(), std::move(function));
}

void gui_runOnUiThread(const std::chrono::steady_clock::time_point& tp, std::function<void()> function) {
	const std::lock_guard lock(uiTasksMutex);
	uiTasks.emplace(tp, std::move(function));
}

void gui_processUiTasks()
{
	// A pause callback can request a resume. Leave new requests for the next
	// loop so the current transition finishes before another one starts.
	std::vector<std::function<void()>> ready;
	{
		const std::lock_guard lock(uiTasksMutex);
		const auto now = std::chrono::steady_clock::now();
		while (!uiTasks.empty() && uiTasks.begin()->first <= now)
		{
			ready.push_back(std::move(uiTasks.begin()->second));
			uiTasks.erase(uiTasks.begin());
		}
	}
	for (auto& task : ready)
		task();
}

void gui_takeScreenshot()
{
	if (!game_started)
		return;
	gui_runOnUiThread([]() {
		std::string date = timeToISO8601(time(nullptr));
		std::replace(date.begin(), date.end(), '/', '-');
		std::replace(date.begin(), date.end(), ':', '-');
		std::string name = "Hollycast-" + date + ".png";

		std::vector<u8> data;
		getScreenshot(data);
		if (data.empty()) {
			os_notify(T("No screenshot available"), 2000);
		}
		else
		{
			try {
				hostfs::saveScreenshot(name, data);
				os_notify(T("Screenshot saved"), 2000, name.c_str());
			} catch (const FlycastException& e) {
				os_notify(T("Error saving screenshot"), 5000, e.what());
			}
		}
	});
}

bool gui_saveScreenshot(const std::string& path)
{
	std::vector<u8> data;
	getScreenshot(data);
	if (data.empty())
		return false;
	FILE *f = nowide::fopen(path.c_str(), "wb");
	if (f == nullptr)
		return false;
	bool success = std::fwrite(data.data(), data.size(), 1, f) == 1;
	if (std::fclose(f) != 0)
		success = false;
	if (!success)
		nowide::remove(path.c_str());
	return success;
}

struct SaveMenuSlot
{
	std::string path;
	std::string label;
	std::string texture;
	bool missing = false;

	ImTextureID thumbnail(int width, int height)
	{
		if (texture.empty() || missing || !imguiDriver)
			return {};
		if (const auto id = imguiDriver->getTexture(texture))
			return id;

		StateScreenshot image(path);
		if (!image.pixels)
		{
			missing = true;
			return {};
		}
		const float aspect = static_cast<float>(image.width) / image.height;
		image.downsample(width, height);
		try {
			const auto id = imguiDriver->updateTexture(texture, image.pixels.get(), image.width, image.height, false);
			imguiDriver->updateAspectRatio(id, aspect);
			return id;
		} catch (...) {
			// Retry on the next frame if the renderer is resizing.
			return {};
		}
	}
};

static struct
{
	std::array<SaveMenuSlot, 2 * NUM_SAVE_SLOTS> slots;
	std::string game;
	u64 revision = 0;
	int lastFrame = -1;
	int width = 0, height = 0;
	bool saving = false;
} saveMenu;

static void clearThumbnailCache()
{
	if (imguiDriver)
		for (const auto& slot : saveMenu.slots)
			if (!slot.texture.empty())
			{
				try {
					imguiDriver->deleteTextureAndAspectRatio(slot.texture);
				} catch (...) {
					// The renderer may already be shutting down.
				}
			}
	saveMenu = {};
}

static std::string format_save_state_menu_time(time_t timestamp)
{
	if (timestamp <= 0)
		return T("Unknown");

	struct tm tmInfo {};
#ifdef _WIN32
	if (localtime_s(&tmInfo, &timestamp) != 0)
		return T("Unknown");
#else
	if (localtime_r(&timestamp, &tmInfo) == nullptr)
		return T("Unknown");
#endif

	char timeStr[64];
	if (strftime(timeStr, sizeof(timeStr), "%m/%d/%Y %I:%M %p", &tmInfo) == 0)
		return T("Unknown");

	return timeStr;
}

static void draw_save_state_menu_thumbnail(ImTextureID thumbnail, bool outline)
{
	const ImVec2 box(uiScaled(36.0f), uiScaled(24.0f));
	ImGui::Dummy(box);
	const ImVec2 origin = ImGui::GetItemRectMin();
	if (thumbnail != ImTextureID_Invalid)
	{
		const float aspect = std::max(0.01f, imguiDriver->getAspectRatio(thumbnail));
		const float width = std::min(box.x, box.y * aspect);
		const float height = width / aspect;
		const ImVec2 start(origin.x + (box.x - width) / 2, origin.y + (box.y - height) / 2);
		ImGui::GetWindowDrawList()->AddImage(thumbnail, start, ImVec2(start.x + width, start.y + height));
	}
	else if (outline)
		ImGui::GetWindowDrawList()->AddRect(origin, ImGui::GetItemRectMax(), ImGui::GetColorU32(ImGuiCol_Border));
}

void render_save_state_slots(bool isSaving)
{
	const ImVec2 scale = ImGui::GetIO().DisplayFramebufferScale;
	const int width = std::max(1, static_cast<int>(std::ceil(uiScaled(36.f) * scale.x)));
	const int height = std::max(1, static_cast<int>(std::ceil(uiScaled(24.f) * scale.y)));
	const int frame = ImGui::GetFrameCount();
	const u64 revision = dc_getSavestateGeneration();
	// Resolve files and format labels once per open menu. Reopening also
	// picks up external saves and deletes without polling the filesystem.
	if ((saveMenu.lastFrame != frame && (ImGui::IsWindowAppearing() || saveMenu.lastFrame != frame - 1))
			|| saveMenu.game != settings.content.fileName || saveMenu.revision != revision
			|| saveMenu.saving != isSaving || saveMenu.width != width || saveMenu.height != height)
	{
		clearThumbnailCache();
		saveMenu.game = settings.content.fileName;
		saveMenu.revision = revision;
		saveMenu.saving = isSaving;
		saveMenu.width = width;
		saveMenu.height = height;
		for (int i = 0; i < NUM_SAVE_SLOTS; ++i)
		{
			auto& slot = saveMenu.slots[i];
			slot.path = hostfs::getSavestatePath(i, false);
			const time_t timestamp = dc_getStateCreationDateForPath(slot.path);
			if (timestamp > 0)
				slot.texture = "savestate_" + std::to_string(i);
			const std::string date = timestamp > 0 ? format_save_state_menu_time(timestamp) : T("Empty");
			slot.label = isSaving ? strprintf(T("Save Slot %d (%s)"), i + 1, date.c_str())
					: strprintf(T("Load Slot %d (%s)"), i + 1, date.c_str());
			if (!isSaving)
			{
				auto& backup = saveMenu.slots[NUM_SAVE_SLOTS + i];
				backup.path = hostfs::getSavestatePath(i, false, true);
				const time_t backupDate = dc_getStateCreationDateForPath(backup.path);
				if (backupDate > 0)
				{
					backup.texture = "savestate_" + std::to_string(NUM_SAVE_SLOTS + i);
					backup.label = strprintf(T("Load Slot %d (BKP, %s)"), i + 1,
							format_save_state_menu_time(backupDate).c_str());
				}
			}
		}
	}
	saveMenu.lastFrame = frame;

	const bool allowed = dc_savestateAllowed()
			&& (isSaving ? !emu.isGgpoGuestGame() : !settings.raHardcoreMode);
	for (int i = 0; i < NUM_SAVE_SLOTS; ++i)
	{
		auto& slot = saveMenu.slots[i];
		draw_save_state_menu_thumbnail(slot.thumbnail(width, height), !isSaving);
		ImGui::SameLine(0, uiScaled(6.f));
		if (ImGui::MenuItem(slot.label.c_str(), nullptr, false, allowed && (isSaving || !slot.texture.empty())))
		{
			config::SavestateSlot = i;
			if (isSaving)
				gui_saveState(i, emu.running());
			else
				gui_loadState();
			return;
		}
		auto& backup = saveMenu.slots[NUM_SAVE_SLOTS + i];
		if (!backup.label.empty())
		{
			draw_save_state_menu_thumbnail(backup.thumbnail(width, height), true);
			ImGui::SameLine(0, uiScaled(6.f));
			if (ImGui::MenuItem(backup.label.c_str(), nullptr, false, allowed))
			{
				config::SavestateSlot = i;
				// Closing the menu in gui_loadState clears the slot cache.
				const std::string path = backup.path;
				gui_loadState(i, path);
				return;
			}
		}
	}
}

#ifdef TARGET_MAC
void gui_open_save_state_popup(bool saving)
{
	if (game_started && dc_savestateAllowed())
		saveStatePopup = saving;
}

static void renderSaveStatePopup()
{
	static bool saving = false;
	constexpr const char* popupId = "##nativeSaveStateSlots";
	if (saveStatePopup.has_value())
	{
		saving = *saveStatePopup;
		saveStatePopup.reset();
		const ImGuiViewport* viewport = ImGui::GetMainViewport();
		ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
				viewport->WorkPos.y + uiScaled(8.f)), ImGuiCond_Appearing, ImVec2(0.5f, 0.f));
		ImGui::OpenPopup(popupId);
	}
	if (ImGui::BeginPopup(popupId))
	{
		if (game_started)
		{
			ImGui::TextUnformatted(saving ? T("Save State") : T("Load State"));
			ImGui::Separator();
			render_save_state_slots(saving);
		}
		else
			ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
	}
}
#endif

#ifdef TARGET_UWP
// Ugly but a good workaround for MS stupidity
// UWP doesn't allow the UI thread to wait on a thread/task. When an std::future is ready, it is possible
// that the task has not yet completed. Calling std::future::get() at this point will throw an exception
// AND destroy the std::future at the same time, rendering it invalid and discarding the future result.
bool __cdecl Concurrency::details::_Task_impl_base::_IsNonBlockingThread() {
	return false;
}
#endif
