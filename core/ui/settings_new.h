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

#pragma once

#include "network/phone_vmu.h"

namespace SettingsNew {

// Settings tabs enumeration
enum class SettingsTab
{
	General,
	Library,
	Video,
	Shader,
	OnScreenDisplay,
	Audio,
	Controls,
#if defined(HAVE_PHONE_VMU) || defined(HOLLYCAST_HAVE_REMOTE_PLAY)
	PhoneAccessories,
#endif
	Network,
#ifdef USE_RACHIEVEMENTS
	RetroAchievements,
#endif
	Advanced,
	ChdSystem,
	About,
	Count  // Sentinel value for iteration
};

// Settings UI state structure
struct SettingsUIState
{
	SettingsTab currentTab = SettingsTab::General;
};

// Global state instance
extern SettingsUIState g_state;

// Main entry point for the new settings UI
// Renders the full-screen settings interface with navigation rail and content area
void renderSettingsNew();

// Reserve controller navigation before ImGui consumes its default navigation keys.
void prepareControllerNavigation();

// Reset state when entering settings screen
void resetState();

// Get display name for each tab
const char* getTabName(SettingsTab tab);

// Individual tab renderers
void renderGeneralTab();
void renderLibraryTab();
void renderVideoTab();
void renderShaderTab();
// Draws the lightweight in-game controls while normal gameplay continues.
// The same parameter editor is shared with the Shader settings page.
void renderShaderLiveTuneOverlay();
// Loading work runs only after its notice has reached a preceding frame.
void processShaderLoading();
void renderShaderLoadingOverlay();
// Presenters reserve the same unobscured game pane as the live editor.
bool shaderLiveTuneActive();
void closeShaderLiveTune();
void renderOnScreenDisplayTab();
void renderAudioTab();
void renderControlsTab();
#ifdef HAVE_PHONE_VMU
void renderPhoneVmuSettings();
#endif
#ifdef HOLLYCAST_HAVE_REMOTE_PLAY
void renderPhoneControllerSections();
#endif
void renderNetworkTab();
void renderGgpoLocalAddresses(int port = 0);
void renderGgpoInternetAddress(bool host);
void renderAdvancedTab();
void renderChdSystemTab();
void shutdownChdConversionWorker();
void renderAboutTab();
void focusBoxArtSection();
void openTab(SettingsTab tab);

// Either tuning panel owns gameplay input while its controls are open.
bool liveTuneActive();
bool textureFilterLiveTuneActive();
void stopTextureFilterLiveTune();
void renderTextureFilterControls();
void renderTextureFilterLiveTuneOverlay();

} // namespace SettingsNew
