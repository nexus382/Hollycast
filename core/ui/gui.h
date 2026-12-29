/*
	Copyright 2019 flyinghead
	Portions Copyright 2026 The Hollycast Authors

	This file is part of reicast.

    reicast is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    reicast is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with reicast.  If not, see <https://www.gnu.org/licenses/>.
 */
#pragma once
#include "types.h"

#include <string>
#include <functional>
#include <chrono>
#include <vector>

void gui_init();
void gui_updateStyle();
void gui_requestStyleReload();
void gui_open_settings();
void gui_open_shader_settings();
void gui_open_texture_filter_settings();
// Selects Loading when custom textures need refreshing; otherwise closes the UI.
bool gui_resume_game();
void gui_display_ui();
void gui_draw_osd();
// Redraw the completed game background when no new game image was rendered.
void gui_display_osd(bool redrawGame = false);
void gui_display_profiler();
void gui_open_onboarding();
void gui_open_setup_checklist();
void gui_term();
void gui_cancel_load();
void gui_refresh_files(bool invalidateArtwork = true);
void gui_cheats();
void gui_keyboard_input(u32 wc);
void gui_keyboard_inputUTF8(const std::string& s);
void gui_keyboard_key(u8 keyCode, bool pressed);
bool gui_keyboard_captured();
bool gui_mouse_captured();
#ifdef HOLLYCAST_HAVE_STEREO_SBS
bool gui_uses_stereo_pointer();
#endif
void gui_set_mouse_position(int x, int y, bool touchscreen, bool harnessInput = false);
bool gui_is_menu_touch_target(float x, float y);
// 0: left, 1: right, 2: middle/wheel, 3: button 4
void gui_set_mouse_button(int button, bool pressed, bool touchscreen, bool harnessInput = false);
void gui_set_mouse_wheel(float delta);
void gui_cancel_mouse_input();
void gui_gamepad_button(u32 button, bool pressed);
void gui_wait_for_menu_input(std::chrono::steady_clock::time_point deadline);
void gui_set_insets(int left, int right, int top, int bottom);
void gui_stop_game(const std::string& message = "", bool allowAutoSave = true);
void gui_request_exit_to_library();
void gui_request_exit_emulator();
void gui_request_restart_game();
void gui_set_restart_suspended(bool suspended);
void gui_apply_pending_restart();
void gui_request_initial_auto_load();
void gui_start_game(const std::string& path);
void gui_error(const std::string& what);
void gui_setOnScreenKeyboardCallback(void (*callback)(bool show));
void gui_loadState(int slot, const std::string& statePath = {}, bool resume = true);
void gui_loadState(bool inRam = false);
#ifdef TARGET_MAC
void gui_open_save_state_popup(bool saving);
#endif
void gui_saveState(int slot, bool stopRestart);
void gui_captureStateThumbnail(std::vector<u8>& pngData);
void gui_saveState(bool stopRestart = true, bool inRam = false);
void gui_cycleSaveStateSlot(int step);
void gui_togglePause();
bool gui_poll_frame_step();
std::string gui_getCurGameBoxartUrl();
void gui_refresh_boxart_cache();
void gui_download_library_media(u32 requestedMedia, bool retryUnavailable = false, const std::string& label = "Selected library media");
void gui_download_all_theme_media();
void gui_display_library_download_progress();
void gui_refresh_custom_boxart(bool force = true);
void gui_takeScreenshot();
// Writes the last frame to path as a PNG. UI thread only.
bool gui_saveScreenshot(const std::string& path);
// Always defer to the main loop, even on the UI thread during shared rendering.
void gui_runOnUiThread(std::function<void()> function);
void gui_runOnUiThread(const std::chrono::steady_clock::time_point& tp, std::function<void()> function);
void gui_processUiTasks();

template <typename Rep, typename Period>
void gui_runOnUiThread(std::chrono::duration<Rep, Period> duration, const std::function<void()>& function) {
	gui_runOnUiThread(std::chrono::steady_clock::now() + duration, function);
}

enum class GuiState {
	Closed,
	Commands,
	Pause,
	Settings,
	Main,
	Onboarding,
	VJoyEditCommands,
	SelectDisk,
	Loading,
	NetworkStart,
	Cheats,
	Debugger,
	Achievements,
	GameInfo,
};
extern GuiState gui_state;

// Exit save dialog flag
extern bool showExitSaveDialog;

void gui_setState(GuiState newState);

bool gui_has_held_netplay_session();
bool gui_hold_netplay();

static inline bool gui_is_open()
{
	return gui_state != GuiState::Closed;
}
static inline bool gui_is_content_browser()
{
	return gui_state == GuiState::Main;
}
