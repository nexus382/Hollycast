/*
	Portions Copyright 2026 The Hollycast Authors
	SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "gui_util.h"
#include "gui.h"
#include "cheats.h"
#include "inspector_bookmarks.h"
#include "inspector_notes.h"
#include "cfg/option.h"
#include "emulator.h"
#include "hw/sh4/dyna/ngen.h"
#include "hw/sh4/sh4_mem.h"
#include "oslib/i18n.h"

#ifdef HOLLYCAST_TEST_HARNESS
#include "test_harness_research_memory.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstdio>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace {

constexpr size_t resultsPerPage = 200;
constexpr size_t maxSearchStates = 8;
constexpr size_t searchHistoryBudget = 40 * 1024 * 1024;
constexpr size_t continuousCandidateLimit = 4096;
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

s64 asNumber(u32 value, u64 range, bool signedValues)
{
	if (signedValues && value >= range / 2)
		return static_cast<s64>(value) - static_cast<s64>(range);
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

struct SearchRange
{
	u32 first = 0;
	u32 stride = 1;
	u32 slots = 0;

	u32 offset(u32 slot) const { return first + slot * stride; }
};

struct SearchState
{
	std::vector<u64> candidates;
	std::shared_ptr<const std::vector<u8>> snapshot;
	// One slot per page keeps every result reachable without storing each address.
	std::vector<u32> pageStarts;
	size_t count = 0;

	void addMatch(u32 slot)
	{
		if (count % resultsPerPage == 0)
			pageStarts.push_back(slot);
		++count;
	}

	template<typename F>
	void forEachCandidate(F&& visit) const
	{
		for (size_t index = 0; index < candidates.size(); ++index)
		{
			u32 slot = static_cast<u32>(index * 64);
			for (u64 word = candidates[index]; word != 0; word >>= 1, ++slot)
				if ((word & 1) != 0)
					visit(slot);
		}
	}
};

struct ContinuousOptions
{
	Comparison comparison;
	u32 value;
	u32 interval;
};

struct ContinuousSearch
{
	struct Candidate
	{
		u32 slot;
		u32 previous;
	};

	SearchRange range;
	std::array<Candidate, continuousCandidateLimit> candidates {};
	size_t count = 0;
	u32 width = 0;
	bool signedValues = false;
	Comparison comparison = Comparison::Equal;
	u32 value = 0;
	u32 interval = 1;
	u32 frames = 0;
	u64 samples = 0;

	void sample(const u8 *ram)
	{
		if (count == 0 || ++frames < interval)
			return;
		frames = 0;
		++samples;
		const u64 valueRange = u64{1} << (width * 8);
		const s64 entered = asNumber(value, valueRange, signedValues);
		const bool comparePrevious = comparison >= Comparison::Changed;
		size_t kept = 0;
		for (size_t i = 0; i < count; ++i)
		{
			const Candidate& candidate = candidates[i];
			const u32 current = readValue(ram + range.offset(candidate.slot), width);
			const s64 previous = comparePrevious ? asNumber(candidate.previous, valueRange, signedValues) : 0;
			if (matches(comparison, asNumber(current, valueRange, signedValues), entered, previous, value))
				candidates[kept++] = { candidate.slot, current };
		}
		count = kept;
	}
};

struct CheatSearch
{
	u32 ramSize = 0;
	int widthIndex = 0;
	int valueFormat = 0;
	bool signedValues = false;
	bool unaligned = false;
	int initialMode = 0;
	int refinement = 0;
	int continuousInterval = 1;
	char searchText[16] {};
	char amountText[16] {};
	char rangeStart[16] {};
	char rangeEnd[16] {};
	char addressText[16] {};
	char name[64] {};
	char writeText[16] {};
	std::optional<u32> selected;
	SearchRange activeRange;
	std::vector<SearchState> history;
	size_t historyIndex = 0;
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
		return asNumber(value, valueRange(), signedValues);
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
		history.clear();
		historyIndex = 0;
		resetResultView();
	}

	void resetResultView(size_t page = 0)
	{
		resultPage = page;
		displayedPage.reset();
		selected.reset();
		error.clear();
	}

	bool fitsInRam(u32 offset) const
	{
		return offset < ramSize && width() <= ramSize - offset;
	}

	void select(u32 offset, const u8 *ram)
	{
		selected = offset;
		error.clear();
		if (fitsInRam(offset))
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

	std::optional<SearchRange> searchRange() const
	{
		if (ramSize == 0)
			return std::nullopt;
		const u32 lastAddress = ramBase + ramSize - 1;
		const auto start = rangeStart[0] == '\0' ? std::optional<u32>(ramBase) : parseUnsigned(rangeStart, true);
		const auto end = rangeEnd[0] == '\0' ? std::optional<u32>(lastAddress) : parseUnsigned(rangeEnd, true);
		if (!start || !end || *start < ramBase || *end > lastAddress || *start > *end)
			return std::nullopt;
		const u32 stride = unaligned ? 1 : width();
		const u32 first = (*start - ramBase + stride - 1) & ~(stride - 1);
		const u32 endOffset = *end - ramBase + 1;
		if (first >= endOffset || width() > endOffset - first)
			return std::nullopt;
		return SearchRange{first, stride, (endOffset - first - width()) / stride + 1};
	}

	SearchState buildSearch(const u8 *ram, Comparison comparison, u32 value, SearchRange range,
			const SearchState *previous = nullptr) const
	{
		SearchState next;
		if (previous != nullptr)
			next.candidates = previous->candidates;
		else
		{
			next.candidates.assign((range.slots + 63) / 64, ~u64{0});
			if (const u32 tail = range.slots % 64; tail != 0)
				next.candidates.back() = (u64{1} << tail) - 1;
		}
		if (previous == nullptr && comparison == Comparison::Unknown)
		{
			next.count = range.slots;
			next.pageStarts.reserve((range.slots + resultsPerPage - 1) / resultsPerPage);
			for (u32 slot = 0; slot < range.slots; slot += resultsPerPage)
				next.pageStarts.push_back(slot);
		}
		else
		{
			const s64 entered = numericValue(value);
			const bool comparePrevious = previous != nullptr && comparison >= Comparison::Changed;
			next.forEachCandidate([&](u32 slot) {
				const u32 offset = range.offset(slot);
				const s64 current = numericValue(readValue(ram + offset, width()));
				const s64 baseline = comparePrevious
						? numericValue(readValue(previous->snapshot->data() + (offset - range.first), width())) : 0;
				if (matches(comparison, current, entered, baseline, value))
					next.addMatch(slot);
				else
					next.candidates[slot / 64] &= ~(u64{1} << (slot % 64));
			});
		}
		// A state with zero matches can be restored without keeping a comparison baseline.
		if (next.count != 0)
			next.snapshot = std::make_shared<const std::vector<u8>>(
					ram + range.first, ram + range.offset(range.slots - 1) + width());
		return next;
	}

	void scan(const u8 *ram, Comparison comparison, u32 value, SearchRange range)
	{
		// Stage the new search before replacing a valid search or its history.
		history.reserve(maxSearchStates + 1);
		SearchState next = buildSearch(ram, comparison, value, range);
		history.clear();
		history.push_back(std::move(next));
		historyIndex = 0;
		activeRange = range;
		resetResultView();
	}

	void pushSearchState(SearchState next)
	{
		history.erase(history.begin() + historyIndex + 1, history.end());
		history.push_back(std::move(next));
		size_t bytes = 0;
		size_t keepFrom = history.size() - 1;
		while (keepFrom > 0 && history.size() - keepFrom < maxSearchStates)
		{
			const SearchState& state = history[keepFrom - 1];
			const size_t stateBytes = state.candidates.capacity() * sizeof(u64)
					+ state.pageStarts.capacity() * sizeof(u32)
					+ (state.snapshot && state.snapshot != history[keepFrom].snapshot ? state.snapshot->capacity() : 0);
			if (stateBytes > searchHistoryBudget - bytes)
				break;
			bytes += stateBytes;
			--keepFrom;
		}
		history.erase(history.begin(), history.begin() + keepFrom);
		historyIndex = history.size() - 1;
	}

	void refine(const u8 *ram, Comparison comparison, u32 value)
	{
		if (history.empty() || history[historyIndex].count == 0)
			return;
		pushSearchState(buildSearch(ram, comparison, value, activeRange, &history[historyIndex]));
		resetResultView();
	}

	void undoSearch()
	{
		if (historyIndex != 0)
		{
			--historyIndex;
			resetResultView();
		}
	}

	void redoSearch()
	{
		if (historyIndex + 1 < history.size())
		{
			++historyIndex;
			resetResultView();
		}
	}

	std::optional<u32> selectedCandidateSlot() const
	{
		if (!selected || history.empty() || *selected < activeRange.first)
			return std::nullopt;
		const u32 relative = *selected - activeRange.first;
		const u32 slot = relative / activeRange.stride;
		if (relative % activeRange.stride != 0 || slot >= activeRange.slots
				|| (history[historyIndex].candidates[slot / 64] & (u64{1} << (slot % 64))) == 0)
			return std::nullopt;
		return slot;
	}

	void removeSelectedCandidate()
	{
		const auto slot = selectedCandidateSlot();
		if (!slot)
			return;
		const SearchState& current = history[historyIndex];
		SearchState next;
		next.candidates = current.candidates;
		next.snapshot = current.snapshot;
		next.candidates[*slot / 64] &= ~(u64{1} << (*slot % 64));
		next.pageStarts.reserve(current.pageStarts.size());
		next.forEachCandidate([&](u32 slot) { next.addMatch(slot); });
		const size_t page = next.pageStarts.empty() ? 0 : std::min(resultPage, next.pageStarts.size() - 1);
		pushSearchState(std::move(next));
		resetResultView(page);
	}

	bool prepareContinuous(ContinuousSearch& job, const u8 *ram, Comparison comparison, u32 value, u32 interval) const
	{
		if (history.empty() || comparison == Comparison::Unknown || interval == 0)
			return false;
		const SearchState& current = history[historyIndex];
		if (current.count == 0 || current.count > continuousCandidateLimit)
			return false;
		job.range = activeRange;
		job.width = width();
		job.signedValues = signedValues;
		job.comparison = comparison;
		job.value = value;
		job.interval = interval;
		job.frames = 0;
		job.samples = 0;
		job.count = 0;
		current.forEachCandidate([&](u32 slot) {
			job.candidates[job.count++] = { slot, readValue(ram + activeRange.offset(slot), job.width) };
		});
		return true;
	}

	SearchState buildContinuousResult(const ContinuousSearch& job) const
	{
		const SearchState& current = history[historyIndex];
		SearchState next;
		next.candidates.resize(current.candidates.size());
		if (job.count == 0)
			return next;
		auto snapshot = std::make_shared<std::vector<u8>>(current.snapshot->size());
		for (size_t i = 0; i < job.count; ++i)
		{
			const auto& candidate = job.candidates[i];
			next.candidates[candidate.slot / 64] |= u64{1} << (candidate.slot % 64);
			next.addMatch(candidate.slot);
			const u32 offset = job.range.offset(candidate.slot) - job.range.first;
			// Only retained candidates read this baseline. Overlapping lanes were sampled on the same frame.
			for (u32 byte = 0; byte < job.width; ++byte)
				(*snapshot)[offset + byte] = static_cast<u8>(candidate.previous >> (byte * 8));
		}
		next.snapshot = std::move(snapshot);
		return next;
	}

	void placeAction(const char *label) const
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		const float width = ImGui::CalcTextSize(label, nullptr, true).x + style.FramePadding.x * 2;
		const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
		if (ImGui::GetItemRectMax().x + style.ItemSpacing.x + width <= right)
			ImGui::SameLine();
	}

	void drawCreateCheat(const u8 *ram, bool fromSearch = false)
	{
		using namespace i18n;
		if (!selected)
			return;
		const u32 offset = *selected;
		ImGui::Text("%s 0x%08X", T("Selected address"), static_cast<unsigned>(ramBase + offset));
		if (!fitsInRam(offset))
		{
			ImGui::TextWrapped("%s", T("The selected value would extend past the end of RAM."));
			return;
		}
		char shown[16];
		formatValue(shown, readValue(ram + offset, width()));
		ImGui::Text("%s %s", T("Current value"), shown);
		InputText(T("Value to write"), writeText, sizeof(writeText));
		const auto value = parseValue(writeText);
		const bool aligned = offset % width() == 0;
		if (aligned)
			InputText(T("Cheat or bookmark name"), name, sizeof(name));
		{
			DisabledScope disabled { !value };
			if (ImGui::Button(T("Write value")) && value && emu.paused() && inspectorMemoryAllowed())
			{
				try {
					// Invalidate compiled code even if the interpreter is currently active.
					// Byte writes use the physical RAM mapping and its write barriers.
#if FEAT_SHREC != DYNAREC_NONE
					Sh4Recompiler::Instance->ResetCache();
#endif
					if (!emu.paused() || !inspectorMemoryAllowed())
						return;
					for (u32 byte = 0; byte < width(); ++byte)
						WriteMem8_nommu(ramBase + offset + byte, static_cast<u8>(*value >> (byte * 8)));
					error = T("Value written to RAM.");
				} catch (const std::bad_alloc&) {
					error = T("Not enough memory to write the value.");
				}
			}
		}
		if (aligned)
		{
			const auto cheatName = trim_ws(name);
			placeAction(T("Create cheat"));
			{
				DisabledScope disabled { !value || cheatName.empty() };
				if (ImGui::Button(T("Create cheat")) && value && !cheatName.empty())
				{
					try {
						cheatManager.addLocalCheats(cheatName, { { Cheat::Type::setValue, cheatName, false, bits(), offset, *value } });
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
			placeAction(T("Bookmark"));
			if (ImGui::Button(T("Bookmark")))
			{
				try {
					if (addInspectorBookmark(offset, width(), cheatName))
					{
						name[0] = '\0';
						error = T("Bookmark added.");
					}
					else
						error = T("Could not add this bookmark.");
				} catch (const std::bad_alloc&) {
					error = T("Not enough memory to add a bookmark.");
				}
			}
		}
		else
			ImGui::TextWrapped("%s", T("Cheats and bookmarks require an address aligned to the value size."));

		if (fromSearch && selectedCandidateSlot())
		{
			if (aligned)
				placeAction(T("Remove candidate"));
			if (!ImGui::Button(T("Remove candidate")))
				return;
			try {
				removeSelectedCandidate();
			} catch (const std::bad_alloc&) {
				error = T("Not enough memory to remove the candidate.");
			}
		}
	}

	void drawResults(const u8 *ram)
	{
		using namespace i18n;
		if (history.empty())
			return;
		if (history.size() > 1)
		{
			{
				DisabledScope disabled { historyIndex == 0 };
				if (ImGui::Button(T("Undo search")))
					undoSearch();
			}
			placeAction(T("Redo search"));
			{
				DisabledScope disabled { historyIndex + 1 >= history.size() };
				if (ImGui::Button(T("Redo search")))
					redoSearch();
			}
		}
		const SearchState& current = history[historyIndex];
		const auto& candidates = current.candidates;
		const auto& pageStarts = current.pageStarts;
		const size_t count = current.count;
		char matchCount[128];
		std::snprintf(matchCount, sizeof(matchCount), "%s %zu", T("Matches"), count);
		if (history.size() > 1)
			placeAction(matchCount);
		ImGui::TextUnformatted(matchCount);
		if (count == 0)
			return;
		{
			DisabledScope disabled { resultPage == 0 };
			if (ImGui::Button(T("Previous page")))
				--resultPage;
		}
		placeAction(T("Next page"));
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
			for (u32 slot = pageStarts[resultPage]; slot < activeRange.slots && filled < visible;)
			{
				const u64 word = candidates[slot / 64];
				if (word == 0)
				{
					slot = (slot / 64 + 1) * 64;
					continue;
				}
				if ((word & (u64{1} << (slot % 64))) != 0)
					displayedOffsets[filled++] = activeRange.offset(slot);
				++slot;
			}
			displayedPage = resultPage;
		}
		ImGui::PushID(static_cast<int>(resultPage));
		const float resultHeight = std::max(ImGui::GetContentRegionAvail().y, uiScaled(112));
		if (ImGui::BeginChild("addresses", ImVec2(0, resultHeight), ImGuiChildFlags_Borders, ImGuiWindowFlags_DragScrolling))
		{
			if (pageChanged)
				ImGui::SetScrollY(0);
			ImGuiListClipper clipper;
			clipper.Begin(static_cast<int>(visible));
			while (clipper.Step())
				for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
				{
					const u32 offset = displayedOffsets[row];
					char value[16];
					formatValue(value, readValue(ram + offset, width()));
					char label[48];
					std::snprintf(label, sizeof(label), "0x%08X   %s###candidate", static_cast<unsigned>(ramBase + offset), value);
					ImGui::PushID(static_cast<int>(offset));
					if (ImGui::Selectable(label, selected == offset, ImGuiSelectableFlags_NoAutoClosePopups))
						select(offset, ram);
					ImGui::PopID();
				}
			windowDragScroll();
		}
		ImGui::EndChild();
		ImGui::PopID();
	}

	std::optional<ContinuousOptions> drawSearch(const u8 *ram)
	{
		using namespace i18n;
		const char *initialModes[] = { T("Exact value"), T("Unknown initial value") };
		const char *refinements[] = {
			T("Equal to value"), T("Not equal to value"), T("Less than value"),
			T("Less than or equal to value"), T("Greater than value"), T("Greater than or equal to value"),
			T("Changed"), T("Unchanged"), T("Increased"), T("Decreased"), T("Increased by"), T("Decreased by")
		};
		const bool hasMatches = !history.empty() && history[historyIndex].count != 0;
		ImGui::SetNextItemWidth(-1);
		ImGui::Combo("##initialSearch", &initialMode, initialModes, IM_ARRAYSIZE(initialModes));
		if (hasMatches)
		{
			ImGui::SetNextItemWidth(-1);
			ImGui::Combo("##refineSearch", &refinement, refinements, IM_ARRAYSIZE(refinements));
		}
		const auto comparison = static_cast<Comparison>(refinement);
		const bool amountNeeded = comparison == Comparison::IncreasedBy || comparison == Comparison::DecreasedBy;
		const bool inputNeeded = initialMode == 0 || (hasMatches && comparison <= Comparison::GreaterOrEqual);
		if (inputNeeded)
			InputText(T("Search value"), searchText, sizeof(searchText));
		if (hasMatches && amountNeeded)
			InputText(T("Search amount"), amountText, sizeof(amountText));
		const bool advancedOpen = ImGui::CollapsingHeader(T("Advanced search"), ImGuiTreeNodeFlags_None);
		if (advancedOpen)
		{
			if (width() > 1)
				ImGui::Checkbox(T("Include unaligned addresses"), &unaligned);
			ImGui::SetNextItemWidth(uiScaled(140));
			InputText(T("Start address (hex)"), rangeStart, sizeof(rangeStart));
			ImGui::SetNextItemWidth(uiScaled(140));
			InputText(T("End address (hex)"), rangeEnd, sizeof(rangeEnd));
			ImGui::TextWrapped("%s", T("Bounds are inclusive. Leave either blank to use that end of RAM."));
			if (!history.empty())
				ImGui::TextWrapped("%s", T("These settings apply to the next new search."));
		}
		const auto range = searchRange();
		if (!range)
			ImGui::TextWrapped("%s", T("Enter a main RAM range that fits the selected value size."));
		const auto value = parseValue(searchText);
		const auto refineValue = amountNeeded ? parseValue(amountText, true) : value;
		const bool canRefine = hasMatches
				&& (comparison <= Comparison::GreaterOrEqual ? value.has_value()
					: !amountNeeded || (refineValue && *refineValue != 0));
		try {
			{
				DisabledScope disabled { !range || (initialMode == 0 && !value) };
				if (ImGui::Button(T("New search")) && range)
					scan(ram, initialMode == 0 ? Comparison::Equal : Comparison::Unknown, value.value_or(0), *range);
			}
			placeAction(T("Refine search"));
			{
				DisabledScope disabled { !canRefine };
				if (ImGui::Button(T("Refine search")))
					refine(ram, comparison, refineValue.value_or(0));
			}
		} catch (const std::bad_alloc&) {
			error = T("Not enough memory to search RAM.");
		}

		if (ImGui::CollapsingHeader(T("Filter while playing")))
		{
			const char *intervalNames[] = { T("Every frame"), T("Every 15 frames"), T("Every 60 frames") };
			constexpr u32 intervals[] = { 1, 15, 60 };
			ImGui::Combo(T("Sample interval"), &continuousInterval, intervalNames, IM_ARRAYSIZE(intervalNames));
			ImGui::TextWrapped("%s", T("Candidates must pass the selected refinement at each sample. Pause and reopen the inspector to apply the results."));
			if (comparison >= Comparison::Changed)
				ImGui::TextWrapped("%s", T("Relative comparisons use the previous sample, starting with the paused value."));
			const size_t currentCount = history.empty() ? 0 : history[historyIndex].count;
			const bool narrowed = currentCount != 0 && currentCount <= continuousCandidateLimit;
			if (!narrowed)
				ImGui::TextWrapped(T("Search manually until there are 1 to %zu matches."), continuousCandidateLimit);
			DisabledScope disabled { !canRefine || !narrowed };
			if (ImGui::Button(T("Resume and filter")) && canRefine && narrowed)
				return ContinuousOptions{comparison, refineValue.value_or(0), intervals[continuousInterval]};
		}
		else
			ImGui::TextWrapped("%s", T("Resume the game, then pause again to compare with the previous search."));
		drawCreateCheat(ram, true);
		if (!error.empty())
			ImGui::TextWrapped("%s", error.c_str());
		drawResults(ram);
		return std::nullopt;
	}

	void drawBrowse(const u8 *ram)
	{
		using namespace i18n;
		ImGui::Text("0x%08X - 0x%08X", static_cast<unsigned>(ramBase), static_cast<unsigned>(ramBase + ramSize - 1));
		ImGui::SetNextItemWidth(uiScaled(140));
		const bool enter = InputText("##ramAddress", addressText, sizeof(addressText), ImGuiInputTextFlags_EnterReturnsTrue);
		placeAction(T("Go to address"));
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
		placeAction(T("Next page"));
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

constexpr Event inspectorSearchEvents[] = { Event::Start, Event::Terminate, Event::DiskChange,
		Event::Reset, Event::LoadState, Event::Network, Event::Pause, Event::VBlank };

std::atomic<unsigned> generation { 0 };
CheatSearch search;
unsigned lastGeneration = 0;

struct ContinuousSession
{
	std::mutex mutex;
	// The flag avoids taking the lock on ordinary VBlanks. The job and its metadata use the mutex.
	std::atomic<bool> available { false };
	ContinuousSearch job;
	unsigned armedGeneration = 0;
	u32 ramSize = 0;
	bool sealed = false;
} continuousSession;

bool startContinuous(const u8 *ram, const ContinuousOptions& options, unsigned currentGeneration)
{
	std::lock_guard lock(continuousSession.mutex);
	if (currentGeneration != generation || !inspectorMemoryAllowed() || !emu.paused()
			|| !search.prepareContinuous(continuousSession.job, ram, options.comparison, options.value, options.interval))
		return false;
	continuousSession.armedGeneration = currentGeneration;
	continuousSession.ramSize = search.ramSize;
	continuousSession.sealed = false;
	continuousSession.available = true;
	return true;
}

void cancelContinuous()
{
	std::lock_guard lock(continuousSession.mutex);
	continuousSession.available = false;
}

void applyFinishedContinuous(unsigned currentGeneration)
{
	using namespace i18n;
	if (!continuousSession.available)
		return;
	ContinuousSearch job;
	{
		std::lock_guard lock(continuousSession.mutex);
		if (!continuousSession.available || currentGeneration != continuousSession.armedGeneration
				|| currentGeneration != generation || !inspectorMemoryAllowed() || !emu.paused())
			return;
		continuousSession.available = false;
		if (search.history.empty() || continuousSession.ramSize != search.ramSize)
			return;
		job = continuousSession.job;
	}
	if (job.samples == 0)
	{
		search.error = T("The filter stopped before the first sample.");
		return;
	}

	try {
		SearchState next = search.buildContinuousResult(job);
		std::lock_guard lock(continuousSession.mutex);
		if (currentGeneration != generation || !inspectorMemoryAllowed() || !emu.paused())
			return;
		search.pushSearchState(std::move(next));
		search.resetResultView();
		search.error = T("Continuous filter applied.");
	} catch (const std::bad_alloc&) {
		search.error = T("Not enough memory to apply the continuous filter.");
	}
}

void inspectorSearchEvent(Event event, void *)
{
	if (event == Event::VBlank || event == Event::Pause)
	{
		if (!continuousSession.available)
			return;
		std::lock_guard lock(continuousSession.mutex);
		if (!continuousSession.available)
			return;
		if (!inspectorMemoryAllowed() || RAM_SIZE != continuousSession.ramSize
				|| mem_b.getSize() != continuousSession.ramSize)
		{
			continuousSession.available = false;
			return;
		}
		if (event == Event::Pause)
			continuousSession.sealed = true;
		else if (!continuousSession.sealed && emu.running())
			continuousSession.job.sample(&mem_b[0]);
		return;
	}

	{
		std::lock_guard lock(continuousSession.mutex);
		++generation;
		continuousSession.available = false;
	}
	if (event == Event::Terminate)
		gui_runOnUiThread([] {
			// Release paused snapshots even when the inspector stays closed.
			if (lastGeneration != generation)
				search = CheatSearch{};
		});
}

} // namespace

#ifdef HOLLYCAST_TEST_HARNESS
namespace test_harness::research {
namespace {

struct InspectorScan
{
	SearchRange range;
	u32 width;
	unsigned generation;
	SearchState state;
};

std::optional<InspectorScan> inspectorScan;

Comparison inspectorComparison(ScanComparison comparison)
{
	switch (comparison)
	{
	case ScanComparison::Unknown:   return Comparison::Unknown;
	case ScanComparison::Equal:     return Comparison::Equal;
	case ScanComparison::Changed:   return Comparison::Changed;
	case ScanComparison::Unchanged: return Comparison::Unchanged;
	case ScanComparison::Increased: return Comparison::Increased;
	case ScanComparison::Decreased: return Comparison::Decreased;
	case ScanComparison::IncreasedBy: return Comparison::IncreasedBy;
	case ScanComparison::DecreasedBy: return Comparison::DecreasedBy;
	}
	throw std::runtime_error("Unknown scan comparison");
}

} // namespace

Json scanInspectorMemory(const InspectorScanRequest& request)
{
	const unsigned currentGeneration = generation;
	const bool refine = request.length == 0;
	const SearchState *previous = nullptr;
	SearchRange range;
	u32 width;
	if (refine)
	{
		require(inspectorScan && inspectorScan->generation == currentGeneration, "Start a scan before refining it");
		range = inspectorScan->range;
		width = inspectorScan->width;
		previous = &inspectorScan->state;
	}
	else
	{
		width = request.width;
		range = {request.offset, width, request.length / width};
	}

	// Share the Inspector's comparison engine while leaving the interactive search and undo history intact.
	CheatSearch engine;
	engine.widthIndex = static_cast<int>(std::find(std::begin(widths), std::end(widths), width) - std::begin(widths));
	require(request.value < engine.valueRange(), "Value outside supported width");
	const u8 *ram = &mem_b[0];
	SearchState next;
	if (!request.resultsOnly)
		next = engine.buildSearch(ram, inspectorComparison(request.comparison), request.value, range, previous);
	const SearchState& currentState = request.resultsOnly ? *previous : next;

	Json matches = Json::array();
	u32 index = 0;
	currentState.forEachCandidate([&](u32 slot) {
		if (index++ < request.skip || matches.size() >= request.limit)
			return;
		const u32 offset = range.offset(slot);
		const u32 current = readValue(ram + offset, width);
		const u32 baseline = refine ? readValue(previous->snapshot->data() + (offset - range.first), width) : current;
		matches.push_back({{"address", ramBase + offset}, {"previous", baseline}, {"value", current}});
	});
	const char *action = request.resultsOnly ? "scan_results" : refine ? "scan_refine" : "scan_start";
	Json response = {{"action", action}, {"width", width}, {"total", currentState.count}, {"skip", request.skip},
			{"truncated", currentState.count > request.skip + matches.size()}, {"matches", std::move(matches)}};
	require(currentGeneration == generation, "Memory Inspector session changed during scan");
	if (!request.resultsOnly)
		inspectorScan = InspectorScan{range, width, currentGeneration, std::move(next)};
	return response;
}

void clearMemorySearch()
{
	inspectorScan.reset();
}

} // namespace test_harness::research
#endif

void initInspectorSearch()
{
	for (Event event : inspectorSearchEvents)
		EventManager::listen(event, inspectorSearchEvent);
}

void termInspectorSearch()
{
	for (Event event : inspectorSearchEvents)
		EventManager::unlisten(event, inspectorSearchEvent);
	cancelContinuous();
	openRequested = false;
	search = CheatSearch{};
	lastGeneration = generation;
}

void gui_request_memory_inspector()
{
	openRequested.store(true, std::memory_order_relaxed);
}

void drawCheatSearch()
{
	using namespace i18n;
	const unsigned currentGeneration = generation;
	const bool eligible = inspectorMemoryAllowed();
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
		if (!eligible)
			cancelContinuous();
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
	applyFinishedContinuous(currentGeneration);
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

	std::optional<ContinuousOptions> continuousOptions;
	if (ImGui::BeginTabBar("memoryInspectorTabs"))
	{
		if (ImGui::BeginTabItem(T("Search")))
		{
			continuousOptions = search.drawSearch(ram);
			ImGui::EndTabItem();
		}
		if (ImGui::BeginTabItem(T("Browse RAM"), nullptr, search.browseRequested ? ImGuiTabItemFlags_SetSelected : 0))
		{
			search.browseRequested = false;
			search.drawBrowse(ram);
			ImGui::EndTabItem();
		}
		std::optional<u32> browseOffset;
		if (ImGui::BeginTabItem(T("Code Notes")))
		{
			browseOffset = drawInspectorNotes(currentGeneration, search.selected, ramSize);
			ImGui::EndTabItem();
		}
		if (ImGui::BeginTabItem(T("Bookmarks")))
		{
			browseOffset = drawInspectorBookmarks();
			ImGui::EndTabItem();
		}
		if (browseOffset && *browseOffset < ramSize)
		{
			search.selectBrowseAddress(*browseOffset, ram);
			std::snprintf(search.addressText, sizeof(search.addressText), "0x%08X",
					static_cast<unsigned>(ramBase + *browseOffset));
			search.browseRequested = true;
		}
		ImGui::EndTabBar();
	}
	if (continuousOptions && startContinuous(ram, *continuousOptions, currentGeneration))
	{
		ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
		// A texture refresh briefly enters Loading before gameplay resumes.
		if (!gui_resume_game() && gui_state != GuiState::Loading)
			cancelContinuous();
		return;
	}
	ImGui::EndPopup();
}
