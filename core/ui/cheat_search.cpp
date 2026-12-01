/*
	Portions Copyright 2026 The Hollycast Authors
	SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "gui_util.h"
#include "gui.h"
#include "cheats.h"
#include "inspector_notes.h"
#include "cfg/option.h"
#include "emulator.h"
#include "hw/sh4/sh4_mem.h"
#include "oslib/i18n.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <new>
#include <optional>
#include <string_view>
#include <vector>

namespace {

constexpr size_t resultsPerPage = 200;
constexpr u32 ramBase = 0x8c000000;
constexpr u32 browsePageBytes = 4096;
constexpr u32 bytesPerRow = 16;
constexpr u32 widths[] = { 1, 2, 4 };
std::atomic<bool> openRequested { false };

enum class Comparison {
	Equal, NotEqual, Less, LessOrEqual, Greater, GreaterOrEqual,
	Changed, Unchanged, Increased, Decreased, IncreasedBy, DecreasedBy, Unknown
};

std::optional<u32> parseUnsigned(std::string_view text, bool hex)
{
	if (hex && (text.substr(0, 2) == "0x" || text.substr(0, 2) == "0X"))
		text.remove_prefix(2);
	if (text.empty())
		return std::nullopt;
	u32 value = 0;
	const char *end = text.data() + text.size();
	const auto result = std::from_chars(text.data(), end, value, hex ? 16 : 10);
	if (result.ec != std::errc{} || result.ptr != end)
		return std::nullopt;
	return value;
}

u32 readValue(const u8 *bytes, u32 width)
{
	// SH-4 values are little-endian. Read bytes without host alignment assumptions.
	u32 value = bytes[0];
	if (width >= 2)
		value |= u32{bytes[1]} << 8;
	if (width == 4)
		value |= (u32{bytes[2]} << 16) | (u32{bytes[3]} << 24);
	return value;
}

bool matches(Comparison comparison, s64 current, s64 entered, s64 previous, u32 amount)
{
	switch (comparison)
	{
	case Comparison::Equal:          return current == entered;
	case Comparison::NotEqual:       return current != entered;
	case Comparison::Less:           return current < entered;
	case Comparison::LessOrEqual:    return current <= entered;
	case Comparison::Greater:        return current > entered;
	case Comparison::GreaterOrEqual: return current >= entered;
	case Comparison::Changed:        return current != previous;
	case Comparison::Unchanged:      return current == previous;
	case Comparison::Increased:      return current > previous;
	case Comparison::Decreased:      return current < previous;
	case Comparison::IncreasedBy:    return current - previous == amount;
	case Comparison::DecreasedBy:    return previous - current == amount;
	case Comparison::Unknown:        return true;
	}
	return false;
}

struct CheatSearch
{
	u32 ramSize = 0;
	int widthIndex = 0;
	int valueFormat = 0;
	bool signedValues = false;
	int initialMode = 0;
	int refinement = 0;
	char searchText[16] {};
	char amountText[16] {};
	char addressText[16] {};
	char name[64] {};
	char writeText[16] {};
	std::optional<u32> selected;
	std::vector<u64> candidates;
	std::vector<u8> snapshot;
	// Store just the first slot per page so any page is reachable without storing every match.
	std::vector<u32> pageStarts;
	size_t count = 0;
	size_t resultPage = 0;
	std::optional<size_t> displayedPage;
	std::array<u32, resultsPerPage> displayedOffsets {};
	u32 browsePage = 0;
	std::optional<u32> browseScroll;
	bool browseRequested = false;
	bool addressError = false;
	std::string error;

	u32 width() const { return widths[widthIndex]; }
	u32 bits() const { return width() * 8; }
	u64 valueRange() const { return u64{1} << bits(); }

	s64 numericValue(u32 value) const
	{
		const u64 range = valueRange();
		if (signedValues && value >= range / 2)
			return static_cast<s64>(value) - static_cast<s64>(range);
		return value;
	}

	std::optional<u32> parseValue(const char *input, bool amount = false) const
	{
		std::string_view text(input);
		const bool negative = !text.empty() && text.front() == '-';
		if (negative)
			text.remove_prefix(1);
		const auto value = parseUnsigned(text, valueFormat != 0);
		if (!value || *value >= valueRange())
			return std::nullopt;
		if (negative)
		{
			if (amount || !signedValues || *value > valueRange() / 2)
				return std::nullopt;
			return static_cast<u32>((valueRange() - *value) % valueRange());
		}
		if (!amount && signedValues && valueFormat == 0 && *value >= valueRange() / 2)
			return std::nullopt;
		return value;
	}

	void formatValue(char (&buffer)[16], u32 value) const
	{
		if (valueFormat != 0)
			std::snprintf(buffer, sizeof(buffer), "0x%0*X", static_cast<int>(width() * 2), static_cast<unsigned>(value));
		else
			std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(numericValue(value)));
	}

	void clearMatches()
	{
		std::vector<u8>().swap(snapshot);
		std::vector<u64>().swap(candidates);
		std::vector<u32>().swap(pageStarts);
		count = 0;
		resultPage = 0;
		displayedPage.reset();
		selected.reset();
		error.clear();
	}

	void select(u32 offset, const u8 *ram)
	{
		selected = offset;
		error.clear();
		if (offset % width() == 0 && width() <= ramSize - offset)
			formatValue(writeText, readValue(ram + offset, width()));
		else
			writeText[0] = '\0';
	}

	void selectBrowseAddress(u32 offset, const u8 *ram)
	{
		browsePage = offset / browsePageBytes * browsePageBytes;
		browseScroll = offset - browsePage;
		addressError = false;
		select(offset, ram);
	}

	void scan(const u8 *ram, Comparison comparison, u32 value, bool refine)
	{
		const u32 slots = ramSize / width();
		if (!refine && snapshot.empty())
		{
			// Allocate first so an out-of-memory error leaves any existing search usable.
			std::vector<u64> nextCandidates((slots + 63) / 64, ~u64{0});
			std::vector<u8> nextSnapshot(ramSize);
			std::vector<u32> nextPages;
			nextPages.reserve((slots + resultsPerPage - 1) / resultsPerPage);
			candidates.swap(nextCandidates);
			snapshot.swap(nextSnapshot);
			pageStarts.swap(nextPages);
		}
		else if (!refine)
			std::fill(candidates.begin(), candidates.end(), ~u64{0});
		pageStarts.clear();
		count = 0;
		resultPage = 0;
		displayedPage.reset();
		selected.reset();
		error.clear();

		if (comparison == Comparison::Unknown)
		{
			count = slots;
			for (u32 slot = 0; slot < slots; slot += resultsPerPage)
				pageStarts.push_back(slot);
		}
		else
		{
			const s64 entered = numericValue(value);
			const bool comparePrevious = comparison >= Comparison::Changed;
			const u32 stride = width();
			for (size_t index = 0; index < candidates.size(); ++index)
			{
				u64& word = candidates[index];
				if (word == 0)
					continue;
				for (unsigned bit = 0; bit < 64; ++bit)
				{
					const u64 mask = u64{1} << bit;
					if ((word & mask) == 0)
						continue;
					const u32 slot = static_cast<u32>(index * 64 + bit);
					if (slot >= slots)
						break;
					const u32 offset = slot * stride;
					const s64 current = numericValue(readValue(ram + offset, stride));
					const s64 previous = comparePrevious ? numericValue(readValue(snapshot.data() + offset, stride)) : 0;
					if (matches(comparison, current, entered, previous, value))
					{
						if (count % resultsPerPage == 0)
							pageStarts.push_back(slot);
						++count;
					}
					else
						word &= ~mask;
				}
			}
		}
		// Comparison uses the previous paused frame. Replace it only after the scan completes.
		std::memcpy(snapshot.data(), ram, ramSize);
	}

	void drawCreateCheat(const u8 *ram)
	{
		using namespace i18n;
		if (!selected)
			return;
		const u32 offset = *selected;
		ImGui::Text("%s 0x%08X", T("Selected address"), static_cast<unsigned>(ramBase + offset));
		if (offset % width() != 0 || width() > ramSize - offset)
		{
			ImGui::TextWrapped("%s", T("Select an address aligned to the value size."));
			return;
		}
		char shown[16];
		formatValue(shown, readValue(ram + offset, width()));
		ImGui::Text("%s %s", T("Current value"), shown);
		InputText(T("Cheat name"), name, sizeof(name));
		InputText(T("Write value"), writeText, sizeof(writeText));
		const auto writeValue = parseValue(writeText);
		const auto cheatName = trim_ws(name);
		DisabledScope disabled { !writeValue || cheatName.empty() };
		if (ImGui::Button(T("Create cheat")) && writeValue && !cheatName.empty())
		{
			try {
				cheatManager.addLocalCheats(cheatName, { { Cheat::Type::setValue, cheatName, false, bits(), offset, *writeValue } });
				name[0] = '\0';
				error.clear();
				ImGui::CloseCurrentPopup();
			} catch (const FlycastException& e) {
				error = e.what();
			} catch (const std::bad_alloc&) {
				error = T("Not enough memory to create a cheat.");
			}
		}
	}

	void drawResults(const u8 *ram)
	{
		using namespace i18n;
		if (snapshot.empty())
			return;
		ImGui::Text("%s %zu", T("Matches"), count);
		if (count == 0)
			return;
		{
			DisabledScope disabled { resultPage == 0 };
			if (ImGui::Button(T("Previous page")))
				--resultPage;
		}
		ImGui::SameLine();
		{
			DisabledScope disabled { resultPage + 1 >= pageStarts.size() };
			if (ImGui::Button(T("Next page")))
				++resultPage;
		}
		if (pageStarts.size() > 1)
		{
			int page = static_cast<int>(resultPage + 1);
			if (ImGui::SliderInt(T("Result page"), &page, 1, static_cast<int>(pageStarts.size())))
				resultPage = static_cast<size_t>(page - 1);
		}
		const size_t first = resultPage * resultsPerPage;
		const size_t visible = std::min(resultsPerPage, count - first);
		ImGui::Text("%s %zu-%zu", T("Showing"), first + 1, first + visible);
		const bool pageChanged = displayedPage != resultPage;
		if (pageChanged)
		{
			size_t filled = 0;
			const u32 slots = ramSize / width();
			for (u32 slot = pageStarts[resultPage]; slot < slots && filled < visible;)
			{
				const u64 word = candidates[slot / 64];
				if (word == 0)
				{
					slot = (slot / 64 + 1) * 64;
					continue;
				}
				if ((word & (u64{1} << (slot % 64))) != 0)
					displayedOffsets[filled++] = slot * width();
				++slot;
			}
			displayedPage = resultPage;
		}
		ImGui::PushID(static_cast<int>(resultPage));
		if (ImGui::BeginChild("addresses", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_DragScrolling))
		{
			if (pageChanged)
				ImGui::SetScrollY(0);
			for (size_t row = 0; row < visible; ++row)
			{
				const u32 offset = displayedOffsets[row];
				char value[16];
				formatValue(value, readValue(ram + offset, width()));
				char label[32];
				std::snprintf(label, sizeof(label), "0x%08X   %s", static_cast<unsigned>(ramBase + offset), value);
				if (ImGui::Selectable(label, selected == offset, ImGuiSelectableFlags_NoAutoClosePopups))
					select(offset, ram);
			}
			windowDragScroll();
		}
		ImGui::EndChild();
		ImGui::PopID();
	}

	void drawSearch(const u8 *ram)
	{
		using namespace i18n;
		const char *initialModes[] = { T("Exact value"), T("Unknown initial value") };
		const char *refinements[] = {
			T("Equal to value"), T("Not equal to value"), T("Less than value"),
			T("Less than or equal to value"), T("Greater than value"), T("Greater than or equal to value"),
			T("Changed"), T("Unchanged"), T("Increased"), T("Decreased"), T("Increased by"), T("Decreased by")
		};
		ImGui::SetNextItemWidth(-1);
		ImGui::Combo("##initialSearch", &initialMode, initialModes, IM_ARRAYSIZE(initialModes));
		if (count != 0)
		{
			ImGui::SetNextItemWidth(-1);
			ImGui::Combo("##refineSearch", &refinement, refinements, IM_ARRAYSIZE(refinements));
		}
		const auto comparison = static_cast<Comparison>(refinement);
		const bool amountNeeded = comparison == Comparison::IncreasedBy || comparison == Comparison::DecreasedBy;
		const bool inputNeeded = initialMode == 0 || (count != 0 && comparison <= Comparison::GreaterOrEqual);
		if (inputNeeded)
			InputText(T("Search value"), searchText, sizeof(searchText));
		if (count != 0 && amountNeeded)
			InputText(T("Search amount"), amountText, sizeof(amountText));
		const auto value = parseValue(searchText);
		const auto refineValue = amountNeeded ? parseValue(amountText, true) : value;
		const bool canRefine = count != 0
				&& (comparison <= Comparison::GreaterOrEqual ? value.has_value()
					: !amountNeeded || (refineValue && *refineValue != 0));
		try {
			{
				DisabledScope disabled { initialMode == 0 && !value };
				if (ImGui::Button(T("New search")))
					scan(ram, initialMode == 0 ? Comparison::Equal : Comparison::Unknown, value.value_or(0), false);
			}
			ImGui::SameLine();
			{
				DisabledScope disabled { !canRefine };
				if (ImGui::Button(T("Refine search")))
					scan(ram, comparison, refineValue.value_or(0), true);
			}
		} catch (const std::bad_alloc&) {
			error = T("Not enough memory to search RAM.");
		}

		ImGui::TextWrapped("%s", T("Resume the game, then pause again to compare with the previous search."));
		drawCreateCheat(ram);
		if (!error.empty())
			ImGui::TextWrapped("%s", error.c_str());
		drawResults(ram);
	}

	void drawBrowse(const u8 *ram)
	{
		using namespace i18n;
		ImGui::Text("0x%08X - 0x%08X", static_cast<unsigned>(ramBase), static_cast<unsigned>(ramBase + ramSize - 1));
		ImGui::SetNextItemWidth(uiScaled(140));
		const bool enter = InputText("##ramAddress", addressText, sizeof(addressText), ImGuiInputTextFlags_EnterReturnsTrue);
		ImGui::SameLine();
		if (ImGui::Button(T("Go to address")) || enter)
		{
			const auto address = parseUnsigned(addressText, true);
			addressError = !address || *address < ramBase || *address - ramBase >= ramSize;
			if (!addressError)
				selectBrowseAddress(*address - ramBase, ram);
		}
		{
			DisabledScope disabled { browsePage == 0 };
			if (ImGui::Button(T("Previous page")))
			{
				browsePage -= browsePageBytes;
				browseScroll = 0;
			}
		}
		ImGui::SameLine();
		{
			DisabledScope disabled { browsePage + browsePageBytes >= ramSize };
			if (ImGui::Button(T("Next page")))
			{
				browsePage += browsePageBytes;
				browseScroll = 0;
			}
		}
		if (addressError)
			ImGui::TextWrapped("%s", T("Enter a hexadecimal address in the RAM range shown above."));
		drawCreateCheat(ram);
		if (!error.empty())
			ImGui::TextWrapped("%s", error.c_str());

		const u32 pageSize = std::min(browsePageBytes, ramSize - browsePage);
		ImGui::Text("%08X - %08X", static_cast<unsigned>(ramBase + browsePage),
				static_cast<unsigned>(ramBase + browsePage + pageSize - 1));
		if (ImGui::BeginChild("memory", ImVec2(0, 0), ImGuiChildFlags_Borders,
				ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_DragScrolling))
		{
			const float rowHeight = ImGui::GetTextLineHeightWithSpacing();
			if (browseScroll)
			{
				ImGui::SetScrollY((*browseScroll / bytesPerRow) * rowHeight);
				browseScroll.reset();
			}
			const float cellWidth = ImGui::CalcTextSize("WW").x + ImGui::GetStyle().ItemSpacing.x;
			const float firstCell = ImGui::GetCursorPosX() + ImGui::CalcTextSize("WWWWWWWW").x + ImGui::GetStyle().ItemSpacing.x * 2;
			ImGuiListClipper clipper;
			clipper.Begin(static_cast<int>(pageSize / bytesPerRow), rowHeight);
			while (clipper.Step())
				for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
				{
					const u32 offset = browsePage + row * bytesPerRow;
					ImGui::Text("%08X", static_cast<unsigned>(ramBase + offset));
					char ascii[bytesPerRow + 1] {};
					for (u32 column = 0; column < bytesPerRow; ++column)
					{
						const u32 index = offset + column;
						const u8 byte = ram[index];
						char hex[3];
						std::snprintf(hex, sizeof(hex), "%02X", static_cast<unsigned>(byte));
						ImGui::SameLine(firstCell + column * cellWidth);
						ImGui::PushID(static_cast<int>(index));
						if (ImGui::Selectable(hex, selected == index, ImGuiSelectableFlags_NoAutoClosePopups,
								ImVec2(cellWidth - ImGui::GetStyle().ItemSpacing.x, 0)))
							select(index, ram);
						ImGui::PopID();
						ascii[column] = byte >= 32 && byte <= 126 ? static_cast<char>(byte) : '.';
					}
					ImGui::SameLine(firstCell + bytesPerRow * cellWidth + ImGui::GetStyle().ItemSpacing.x);
					ImGui::TextUnformatted(ascii);
				}
			windowDragScroll();
		}
		ImGui::EndChild();
	}
};

} // namespace

void gui_request_memory_inspector()
{
	openRequested.store(true, std::memory_order_relaxed);
}

void drawCheatSearch()
{
	using namespace i18n;
	static std::atomic<unsigned> generation { 0 };
	static CheatSearch search;
	static unsigned lastGeneration = 0;
	static const auto eventsRegistered = [] {
		const auto invalidate = [](Event event, void *) {
			generation.fetch_add(1, std::memory_order_relaxed);
			if (event == Event::Terminate)
				gui_runOnUiThread([] {
					// Release the RAM snapshot at game exit, even if Cheats is never reopened.
					if (lastGeneration != generation.load(std::memory_order_relaxed))
						search = CheatSearch{};
				});
		};
		for (Event event : { Event::Start, Event::Terminate, Event::DiskChange, Event::Reset, Event::LoadState, Event::Network })
			EventManager::listen(event, invalidate);
		return true;
	}();
	(void)eventsRegistered;
	const unsigned currentGeneration = generation.load(std::memory_order_relaxed);
	const bool eligible = EventManager::isGameRunning() && !settings.platform.isHikaru()
			&& !settings.raHardcoreMode && !settings.network.online
			&& !config::GGPOEnable && !config::BattleCableEnable && !settings.naomi.multiboard;
	// Commands opens after the SH-4 worker stops; Android completes a pending
	// shared-thread pause in mainui before drawing this menu on the render thread.
	const bool paused = eligible && emu.paused();
	const u32 ramSize = paused && (RAM_SIZE == 16_MB || RAM_SIZE == 32_MB) && mem_b.getSize() == RAM_SIZE
			? RAM_SIZE : 0;
	if (lastGeneration != currentGeneration || !eligible || (paused && search.ramSize != ramSize))
	{
		search = CheatSearch{};
		search.ramSize = ramSize;
		lastGeneration = currentGeneration;
	}
	const bool requested = openRequested.exchange(false, std::memory_order_relaxed);
	if (ramSize != 0)
	{
		const bool clicked = ImGui::Button(T("Memory Inspector"));
		if (clicked || requested)
			ImGui::OpenPopup("cheatSearch");
	}

	centerNextWindow();
	ImGui::SetNextWindowSize(min(ImGui::GetIO().DisplaySize, ScaledVec2(790.f, 650.f)), ImGuiCond_Appearing);
	if (!ImGui::BeginPopupModal("cheatSearch", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoTitleBar))
		return;
	if (ramSize == 0 || ImGui::Button(T("Close")))
	{
		ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
		return;
	}

	ImGui::SameLine();
	if (ImGui::Button(T("Resume game")))
	{
		ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
		gui_resume_game();
		return;
	}
	ImGui::TextUnformatted(T("Memory Inspector"));
	ImGui::Separator();
	const char *widthNames[] = { T("8-bit"), T("16-bit"), T("32-bit") };
	if (ImGui::Combo(T("Value size"), &search.widthIndex, widthNames, IM_ARRAYSIZE(widthNames)))
		search.clearMatches();
	const char *formats[] = { T("Decimal"), T("Hexadecimal") };
	const bool formatChanged = ImGui::Combo(T("Number format"), &search.valueFormat, formats, IM_ARRAYSIZE(formats));
	const bool signedChanged = ImGui::Checkbox(T("Signed values"), &search.signedValues);
	const u8 *ram = &mem_b[0];
	if (formatChanged || signedChanged)
	{
		search.searchText[0] = '\0';
		search.amountText[0] = '\0';
		if (search.selected)
			search.select(*search.selected, ram);
	}

	if (ImGui::BeginTabBar("memoryInspectorTabs"))
	{
		if (ImGui::BeginTabItem(T("Search")))
		{
			search.drawSearch(ram);
			ImGui::EndTabItem();
		}
		if (ImGui::BeginTabItem(T("Browse RAM"), nullptr, search.browseRequested ? ImGuiTabItemFlags_SetSelected : 0))
		{
			search.browseRequested = false;
			search.drawBrowse(ram);
			ImGui::EndTabItem();
		}
		if (ImGui::BeginTabItem(T("Code Notes")))
		{
			if (const auto offset = drawInspectorNotes(currentGeneration, search.selected, ramSize);
					offset && *offset < ramSize)
			{
				search.selectBrowseAddress(*offset, ram);
				std::snprintf(search.addressText, sizeof(search.addressText), "0x%08X",
						static_cast<unsigned>(ramBase + *offset));
				search.browseRequested = true;
			}
			ImGui::EndTabItem();
		}
		ImGui::EndTabBar();
	}
	ImGui::EndPopup();
}
