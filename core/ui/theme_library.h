// Copyright 2026 The Hollycast Authors
// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "theme.h"
#include "imgui.h"
#include <functional>

namespace themes
{
struct LibraryItem
{
	std::string id, title, image;
	std::map<std::string, std::string> metadata;
	bool favourite = false, canFavourite = false;
	bool isGame = true; // BIOS/device entries are excluded from play-history statistics.
	double playTimeSeconds = 0;
	int64_t lastPlayed = 0; // Unix seconds; zero means no recorded launch.
	bool canResume = false; // Supplied by the shared asynchronous save-state cache.
};
bool hasPlayed(const LibraryItem& item);
// Numeric bindings use raw play history, never parse localized display strings.
std::optional<double> libraryStat(const std::string& source, const std::vector<LibraryItem>& items,
		int selected, int pageSize, int64_t now);
struct RackCaseAnimation
{
	ImVec4 slot, viewport;
	std::string title, texture, cover, spine, back;
};
// Draw a projected case at progress 0..1 using the selected game's cached art.
void drawRackCasePullOut(const RackCaseAnimation& animation, float progress);
// Media IDs follow LibraryCoverMediaMode; manuals and invalid values use the theme default.
std::optional<std::string> iconArtworkSource(int mediaMode);
// A game's rail tags, in manifest order. A tag with no value for this game is left out.
std::vector<std::string> railBadges(const Rail& rail, const LibraryItem& item);
// A metadata element's text: its field values joined, or its fallback when none has a value.
std::string metadataText(const Element& element, const LibraryItem& item);
struct DiscVertex { float x, y, u, v; };
enum class LibraryLaunch { Default, Resume, Fresh };
struct LibraryActions
{
	std::string selectedView; // allGames, continuePlaying, or favourites.
	std::function<void(const std::string&)> dispatch;
};
// A ring showing an image cut to a circle and turned by angle. Each of the segments + 1 spokes
// holds its outer vertex, then its inner one. The texture turns, so the outline stays round.
std::vector<DiscVertex> discRing(float centerX, float centerY, float radius, float hole, float angle, int segments);
// Draws within the current ImGui content area. Returns activated item index or -1.
// afterItem runs immediately after each item's widget for existing context menus.
// stateLayoutId preserves selection across responsive layouts.
// iconScale applies to game browser entries; the theme canvas fits the available window.
// drawEmptyBrowser replaces the empty-list label inside the themed game viewport.
int renderLibrary(const Layout& layout, const std::string& themeDirectory,
		const std::vector<LibraryItem>& items, const std::function<void(size_t)>& afterItem,
		const std::optional<std::string>& iconSource = std::nullopt, float iconScale = 1.f,
		const std::string& stateLayoutId = {},
		const std::function<void(size_t)>& toggleFavourite = {},
		const std::function<void(const std::string&)>& playSound = {},
		const std::string& pulledItemId = {},
		const std::function<void()>& drawEmptyBrowser = {},
		LibraryLaunch* launch = nullptr,
		const std::function<ImTextureID(size_t)>& saveThumbnail = {},
		const LibraryActions& actions = {},
		const std::function<void()>& drawContent = {});
}
