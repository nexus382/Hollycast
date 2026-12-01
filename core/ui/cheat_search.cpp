/*
	Portions Copyright 2026 The Hollycast Authors
	SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "gui_util.h"
#include "cheats.h"
#include "cfg/option.h"
#include "emulator.h"
#include "hw/sh4/sh4_mem.h"
#include "oslib/i18n.h"

#include <array>
#include <atomic>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <optional>
#include <vector>

namespace {

constexpr size_t cheatSearchDisplayLimit = 200;
constexpr u32 cheatSearchRamBase = 0x8c000000;
constexpr u32 cheatSearchWidths[] = { 1, 2, 4 };

struct CheatSearch
{
	int widthIndex = 0;
	char searchText[16] {};
	char name[64] {};
	char writeText[16] {};
	std::optional<u32> selected;
	std::vector<u64> candidates;
	std::array<u32, cheatSearchDisplayLimit> visible {};
	size_t count = 0;
	u32 lastValue = 0;
	std::string error;

	void clearResults()
	{
		candidates.clear();
		count = 0;
		selected.reset();
		error.clear();
	}

	void scan(u32 value, bool refine)
	{
		const u32 width = cheatSearchWidths[widthIndex];
		const u32 slots = RAM_SIZE / width;
		// A common 8-bit value can match nearly all RAM. Keep one bit per address so
		// the display limit never discards candidates that could match a later scan.
		if (!refine)
			candidates.assign((slots + 63) / 64, ~u64{0});
		count = 0;
		selected.reset();
		lastValue = value;
		error.clear();
		for (u32 slot = 0; slot < slots; ++slot)
		{
			u64& word = candidates[slot / 64];
			const u64 mask = u64{1} << (slot % 64);
			if ((word & mask) == 0)
				continue;
			const u32 offset = slot * width;
			// SH-4 values are little-endian. Read only aligned locations in main RAM.
			u32 current = mem_b[offset];
			if (width >= 2)
				current |= u32{mem_b[offset + 1]} << 8;
			if (width == 4)
				current |= (u32{mem_b[offset + 2]} << 16) | (u32{mem_b[offset + 3]} << 24);
			if (current == value)
			{
				if (count < visible.size())
					visible[count] = offset;
				++count;
			}
			else
				word &= ~mask;
		}
	}

	std::optional<u32> parseValue(const char *text) const
	{
		u32 value = 0;
		const char *end = text + std::strlen(text);
		const auto result = std::from_chars(text, end, value);
		if (result.ec != std::errc{} || result.ptr != end)
			return std::nullopt;
		const u32 width = cheatSearchWidths[widthIndex];
		if (width < 4 && value >= (u32{1} << (width * 8)))
			return std::nullopt;
		return value;
	}
};

} // namespace

void drawCheatSearch()
{
	using namespace i18n;

	static std::atomic<unsigned> generation { 0 };
	static const auto eventsRegistered = [] {
		const auto invalidate = [](Event, void *) { generation.fetch_add(1, std::memory_order_relaxed); };
		for (Event event : { Event::Start, Event::Terminate, Event::DiskChange, Event::Reset, Event::LoadState, Event::Network })
			EventManager::listen(event, invalidate);
		return true;
	}();
	(void)eventsRegistered;
	static CheatSearch search;
	static unsigned lastGeneration = 0;
	const unsigned currentGeneration = generation.load(std::memory_order_relaxed);
	const bool allowed = EventManager::isGameRunning() && emu.paused()
			&& !settings.raHardcoreMode && !settings.network.online
			&& !config::GGPOEnable && !config::BattleCableEnable;
	if (lastGeneration != currentGeneration || !allowed)
	{
		search = CheatSearch{};
		lastGeneration = currentGeneration;
	}
	if (allowed && ImGui::Button(T("Find in RAM")))
		ImGui::OpenPopup("cheatSearch");

	centerNextWindow();
	ImGui::SetNextWindowSize(min(ImGui::GetIO().DisplaySize, ScaledVec2(580.f, 540.f)), ImGuiCond_Appearing);
	if (!ImGui::BeginPopupModal("cheatSearch", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoTitleBar))
		return;
	if (!allowed || ImGui::Button(T("Close")))
	{
		ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
		return;
	}

	ImGui::SameLine();
	ImGui::TextUnformatted(T("Find in RAM"));
	ImGui::Separator();
	const char *widthNames[] = { T("8-bit"), T("16-bit"), T("32-bit") };
	if (ImGui::Combo(T("Value size"), &search.widthIndex, widthNames, IM_ARRAYSIZE(widthNames)))
		search.clearResults();
	InputText(T("Search value (decimal)"), search.searchText, sizeof(search.searchText), ImGuiInputTextFlags_CharsDecimal);
	const auto value = search.parseValue(search.searchText);
	{
		DisabledScope disabled { !value };
		if (ImGui::Button(T("New search")) && value)
			search.scan(*value, false);
	}
	ImGui::SameLine();
	{
		DisabledScope disabled { !value || search.count == 0 };
		if (ImGui::Button(T("Refine search")) && value && search.count != 0)
			search.scan(*value, true);
	}
	ImGui::TextWrapped("%s", T("Resume the game, change the value, then pause and refine the search."));
	if (!search.candidates.empty())
		ImGui::Text("%s %zu  (%s %zu)", T("Matches"), search.count, T("Showing"),
				std::min(search.count, search.visible.size()));

	if (search.selected)
	{
		ImGui::Text("%s 0x%08X", T("Selected address"), static_cast<unsigned>(cheatSearchRamBase + *search.selected));
		InputText(T("Cheat name"), search.name, sizeof(search.name));
		InputText(T("Write value"), search.writeText, sizeof(search.writeText), ImGuiInputTextFlags_CharsDecimal);
		const auto writeValue = search.parseValue(search.writeText);
		const auto name = trim_ws(search.name);
		DisabledScope disabled { !writeValue || name.empty() };
		if (ImGui::Button(T("Create cheat")) && writeValue && !name.empty())
		{
			try {
				const u32 bits = cheatSearchWidths[search.widthIndex] * 8;
				cheatManager.addLocalCheats(name, { { Cheat::Type::setValue, name, false, bits, *search.selected, *writeValue } });
				search.name[0] = '\0';
				search.error.clear();
				ImGui::CloseCurrentPopup();
			} catch (const FlycastException& e) {
				search.error = e.what();
			}
		}
	}
	if (!search.error.empty())
		ImGui::TextWrapped("%s", search.error.c_str());

	if (search.count != 0)
	{
		if (ImGui::BeginChild("addresses", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_DragScrolling))
		{
			const size_t visibleCount = std::min(search.count, search.visible.size());
			for (size_t i = 0; i < visibleCount; ++i)
			{
				const u32 offset = search.visible[i];
				char address[11];
				std::snprintf(address, sizeof(address), "0x%08X", static_cast<unsigned>(cheatSearchRamBase + offset));
				if (ImGui::Selectable(address, search.selected == offset, ImGuiSelectableFlags_NoAutoClosePopups)
						&& search.selected != offset)
				{
					search.selected = offset;
					search.error.clear();
					std::snprintf(search.writeText, sizeof(search.writeText), "%u", static_cast<unsigned>(search.lastValue));
				}
			}
			windowDragScroll();
		}
		ImGui::EndChild();
	}
	ImGui::EndPopup();
}
