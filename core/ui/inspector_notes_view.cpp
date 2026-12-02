/*
	Portions Copyright 2026 The Hollycast Authors
	SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "inspector_notes.h"
#include "gui_util.h"
#include "oslib/i18n.h"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <charconv>
#include <cstdio>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using i18n::T;

constexpr u32 ramBase = 0x8c000000;
constexpr size_t notesPerPage = 20;
constexpr size_t maxNoteTextSize = 1024;

enum class Page { List, Note, Draft };
enum class DraftKind { New, Correction, Edit };

struct NoteRow
{
	u32 offset = 0;
	const CommunityCodeNote *shared = nullptr;
	std::string_view text;
	std::string_view author;

	const char *source() const { return shared ? "HollyCast" : "RetroAchievements"; }
};

struct Selection
{
	u32 offset;
	std::optional<CommunityCodeNote> shared;
	std::string text;
	std::string author;
};

struct Draft
{
	DraftKind kind = DraftKind::New;
	CommunityCodeNote note;
	char address[16] {};
	char text[maxNoteTextSize + 1] {};
	std::optional<bool> issueOpened;
};

struct NotesView
{
	unsigned generation = 0;
	size_t resultPage = 0;
	Page page = Page::List;
	bool scrollToTop = false;
	std::string filter;
	std::optional<Selection> selection;
	std::optional<Draft> draft;

	void show(Page nextPage)
	{
		page = nextPage;
		scrollToTop = true;
	}
};

std::optional<u32> parseOffset(std::string_view text, u32 ramSize)
{
	if (text.substr(0, 2) == "0x" || text.substr(0, 2) == "0X")
		text.remove_prefix(2);
	u32 address = 0;
	const auto end = text.data() + text.size();
	const auto result = std::from_chars(text.data(), end, address, 16);
	if (result.ec != std::errc{} || result.ptr != end)
		return std::nullopt;
	const u32 offset = address < ramBase ? address : address - ramBase;
	return offset < ramSize ? std::optional<u32>(offset) : std::nullopt;
}

bool contains(std::string_view text, std::string_view filter)
{
	return !text.empty() && std::search(text.begin(), text.end(), filter.begin(), filter.end(),
			[](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); }) != text.end();
}

void startDraft(NotesView& view, DraftKind kind, const GameIdentity& release,
		std::optional<u32> offset, const CommunityCodeNote *original = nullptr)
{
	Draft& draft = view.draft.emplace();
	draft.kind = kind;
	draft.note.identity = release;
	if (offset)
	{
		draft.note.address = *offset;
		std::snprintf(draft.address, sizeof(draft.address), "0x%08X", static_cast<unsigned>(ramBase + *offset));
	}
	if (original)
	{
		draft.note = *original;
		std::snprintf(draft.text, sizeof(draft.text), "%s", original->text.c_str());
	}
	view.show(Page::Draft);
}

void drawList(NotesView& view, const InspectorNotes& notes, u32 ramSize)
{
	ImGui::TextUnformatted(T("Search notes"));
	ImGui::SetNextItemWidth(-FLT_MIN);
	if (InputText("##noteFilter", &view.filter))
		view.resultPage = 0;

	if (notes.loading)
		ImGui::TextUnformatted(T("Loading code notes..."));
	if (!notes.raError.empty())
		ImGui::TextWrapped("RetroAchievements: %s", notes.raError.c_str());
	if (!notes.hollycastError.empty())
		ImGui::TextWrapped("HollyCast: %s", notes.hollycastError.c_str());

	const auto matchesFilter = [&](const NoteRow& row) {
		if (view.filter.empty())
			return true;
		char offset[11];
		char address[11];
		std::snprintf(offset, sizeof(offset), "0x%08X", static_cast<unsigned>(row.offset));
		if (row.offset < ramSize)
			std::snprintf(address, sizeof(address), "0x%08X", static_cast<unsigned>(ramBase + row.offset));
		return contains(row.text, view.filter) || contains(row.author, view.filter)
				|| contains(row.source(), view.filter) || contains(offset, view.filter)
				|| (row.offset < ramSize && contains(address, view.filter));
	};
	std::vector<NoteRow> rows;
	rows.reserve(notesPerPage);
	auto shared = notes.hollycast.begin();
	auto ra = notes.ra.begin();
	size_t page = 0;
	size_t pageCount = 0;
	u32 previousOffset = 0;
	while (shared != notes.hollycast.end() || ra != notes.ra.end())
	{
		NoteRow row;
		if (shared != notes.hollycast.end() && (ra == notes.ra.end() || shared->address <= ra->address))
		{
			row = { shared->address, &*shared, shared->text, {} };
			++shared;
		}
		else
		{
			row = { ra->address, nullptr, ra->text, ra->author };
			++ra;
		}
		if (!matchesFilter(row))
			continue;
		// Keep all matching notes at one address on the same page.
		if (pageCount >= notesPerPage && row.offset != previousOffset)
		{
			if (++page > view.resultPage)
				break;
			pageCount = 0;
		}
		++pageCount;
		previousOffset = row.offset;
		if (page == view.resultPage)
			rows.push_back(row);
	}

	if (rows.empty())
	{
		if (view.resultPage > 0)
			view.resultPage = 0;
		else if (!notes.loading && (!view.filter.empty() || (notes.raError.empty() && notes.hollycastError.empty())))
			ImGui::TextWrapped("%s", view.filter.empty() ? T("No code notes for this game.") : T("No notes match your search."));
		return;
	}

	const bool hasNext = page > view.resultPage;
	if (view.resultPage > 0 || hasNext)
	{
		{
			DisabledScope disabled { view.resultPage == 0 };
			if (ImGui::Button(T("Previous page")))
			{
				--view.resultPage;
				view.scrollToTop = true;
			}
		}
		ImGui::SameLine();
		{
			DisabledScope disabled { !hasNext };
			if (ImGui::Button(T("Next page")))
			{
				++view.resultPage;
				view.scrollToTop = true;
			}
		}
	}
	for (size_t i = 0; i < rows.size(); ++i)
	{
		const NoteRow& row = rows[i];
		char label[48];
		std::snprintf(label, sizeof(label), "0x%08X  %s",
				static_cast<unsigned>(row.offset < ramSize ? ramBase + row.offset : row.offset), row.source());
		ImGui::PushID(static_cast<int>(i));
		if (ImGui::Selectable(label, false, ImGuiSelectableFlags_NoAutoClosePopups))
		{
			view.selection = Selection{ row.offset, row.shared ? std::optional<CommunityCodeNote>(*row.shared) : std::nullopt,
					std::string(row.text), row.author.empty() ? std::string() : std::string(row.author) };
			view.show(Page::Note);
		}
		ImGui::PopID();
		const size_t end = std::min(row.text.find_first_of("\r\n"), row.text.size());
		if (end != 0)
			ImGui::TextUnformatted(row.text.data(), row.text.data() + end);
	}
}

std::optional<u32> drawNote(NotesView& view, const GameIdentity& release, bool identified, u32 ramSize)
{
	const Selection& note = *view.selection;
	const bool mapped = note.offset < ramSize;
	const char *source = note.shared ? "HollyCast" : "RetroAchievements";
	ImGui::TextUnformatted(source);
	if (!note.author.empty())
		ImGui::TextWrapped("%s %s", T("Author"), note.author.c_str());
	if (mapped)
		ImGui::Text("0x%08X", static_cast<unsigned>(ramBase + note.offset));
	else
		ImGui::TextWrapped("%s 0x%08X", T("Offset outside system RAM"), static_cast<unsigned>(note.offset));

	if (mapped && ImGui::Button(T("Browse RAM")))
		return note.offset;
	if (view.draft)
	{
		if (ImGui::Button(T("Continue draft")))
			view.show(Page::Draft);
	}
	else if (mapped && identified && (!note.shared || identityMatchesExact(note.shared->identity, release)))
	{
		if (ImGui::Button(note.shared ? T("Propose edit on HollyCast") : T("Propose a HollyCast correction")))
			startDraft(view, note.shared ? DraftKind::Edit : DraftKind::Correction,
					release, note.offset, note.shared ? &*note.shared : nullptr);
	}

	ImGui::Separator();
	ImGui::PushTextWrapPos(0);
	ImGui::TextUnformatted(note.text.data(), note.text.data() + note.text.size());
	ImGui::PopTextWrapPos();
	return std::nullopt;
}

void drawDraft(NotesView& view, const GameIdentity& release, u32 ramSize)
{
	Draft& draft = *view.draft;
	const char *title = T("New HollyCast note");
	if (draft.kind == DraftKind::Edit)
		title = T("Edit HollyCast note");
	else if (draft.kind == DraftKind::Correction)
		title = T("New HollyCast correction");
	ImGui::TextUnformatted(title);
	const GameIdentity& identity = draft.note.identity;
	ImGui::TextWrapped("%s (%s)", identity.title.c_str(), identity.gameId.c_str());
	if (!identity.region.empty() || !identity.version.empty())
		ImGui::TextWrapped("%s %s", identity.region.c_str(), identity.version.c_str());

	const bool editableAddress = draft.kind == DraftKind::New;
	bool changed = false;
	if (editableAddress)
	{
		ImGui::TextWrapped("%s", T("Hexadecimal RAM address or offset"));
		ImGui::SetNextItemWidth(-FLT_MIN);
		changed = InputText("##noteAddress", draft.address, sizeof(draft.address));
	}
	else
		ImGui::TextUnformatted(draft.address);

	const auto offset = parseOffset(draft.address, ramSize);
	if (!offset && draft.address[0] != '\0')
		ImGui::TextWrapped("%s", T("Enter an address within system RAM."));

	ImGui::TextUnformatted(T("Note text"));
	if (InputTextMultiline("##noteText", draft.text, sizeof(draft.text),
			ImVec2(-FLT_MIN, ImGui::GetTextLineHeightWithSpacing() * 5)) || changed)
		draft.issueOpened.reset();

	const bool exact = identityMatchesExact(identity, release);
	if (!exact)
		ImGui::TextWrapped("%s", T("This draft belongs to a different release."));
	ImGui::TextWrapped("%s", T("Proposals open a HollyCast GitHub issue draft for manual review."));
	{
		const bool hasText = std::string_view(draft.text).find_first_not_of(" \t\r\n") != std::string_view::npos;
		DisabledScope disabled { !exact || !offset || !hasText };
		if (ImGui::Button(T("Open GitHub issue draft")))
		{
			draft.note.address = *offset;
			draft.note.text = draft.text;
			draft.issueOpened = submitInspectorNote(draft.note);
		}
	}
	if (draft.issueOpened.has_value())
		ImGui::TextWrapped("%s", *draft.issueOpened ? T("Review and submit the issue in your browser.")
				: T("Couldn't open the GitHub issue draft."));
	if (ImGui::Button(T("Discard draft")))
	{
		view.draft.reset();
		view.show(Page::List);
	}
}

} // namespace

std::optional<u32> drawInspectorNotes(unsigned generation, std::optional<u32> selected, u32 ramSize)
{
	static NotesView view;
	const auto& currentNotes = inspectCodeNotes(generation, false);
	const auto& release = inspectorNotesRelease();
	if (view.generation != generation)
	{
		NotesView next;
		next.generation = generation;
		// Reset and load-state invalidate RAM selection even when the loaded release is unchanged.
		if (view.draft && identityMatchesExact(view.draft->note.identity, release))
		{
			next.draft = std::move(view.draft);
			if (view.page == Page::Draft)
				next.page = Page::Draft;
		}
		next.scrollToTop = true;
		view = std::move(next);
	}
	if (view.scrollToTop)
	{
		ImGui::SetNextWindowScroll(ImVec2(-1, 0));
		view.scrollToTop = false;
	}
	std::optional<u32> jump;
	if (ImGui::BeginChild("codeNotes", ImVec2(0, 0), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_DragScrolling))
	{
		const Page page = view.page;
		const bool refresh = page == Page::List && ImGui::Button(T("Refresh notes"));
		const auto& notes = refresh ? inspectCodeNotes(generation, true) : currentNotes;
		const bool identified = identityMatchesExact(release, release);
		if (page != Page::List && ImGui::Button(T("Back to notes")))
			view.show(Page::List);

		switch (page)
		{
		case Page::List:
			if (refresh)
				view.resultPage = 0;
			if (view.draft)
			{
				if (ImGui::Button(T("Continue draft")))
					view.show(Page::Draft);
			}
			else
			{
				DisabledScope disabled { !identified };
				if (ImGui::Button(T("New HollyCast note")))
					startDraft(view, DraftKind::New, release, selected);
			}
			if (!identified)
				ImGui::TextWrapped("%s", T("HollyCast submissions require an identified release."));
			drawList(view, notes, ramSize);
			break;
		case Page::Note:
			jump = drawNote(view, release, identified, ramSize);
			break;
		case Page::Draft:
			drawDraft(view, release, ramSize);
			break;
		}
		windowDragScroll(false);
	}
	ImGui::EndChild();
	return jump;
}
