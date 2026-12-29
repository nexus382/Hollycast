// SPDX-License-Identifier: GPL-2.0-or-later
#include "manager.h"
#include "formats.h"
#include "host_store.h"
#include "cfg/option.h"
#include "ui/boxart/vmu_icon.h"
#include "ui/gui_util.h"
#include "hw/maple/maple_devs.h"
#include "oslib/storage.h"
#include "imgui_stdlib.h"
#include <algorithm>
#include <array>
#include <optional>
#include <utility>

namespace vmu_editor::ui
{
using namespace i18n;
using detail::require;

namespace
{
enum class Action { Idle, New, Restore, Copy, Move, Delete, Import, Export };
enum class Picker { Idle, Card, Import, Folder, BackupFolder };

bool editsCard(Action op)
{
	return op == Action::Copy || op == Action::Move || op == Action::Delete || op == Action::Import;
}

struct Pane
{
	std::string path, label;
	Bytes bytes;
	Index index;
	bool showPath = false;
	bool resetScroll = true;
	std::size_t selected = 0;
};

struct Pending
{
	Action op = Action::Idle;
	int side = 0;
	std::string path, extension, name, folder, backupFolder, err;
	std::vector<hostfs::FileInfo> backups;
	std::optional<File> package;
	Bytes raw;
	bool game = false, pair = false;
};

std::array<Pane, 2> panes;
Pending action;
std::vector<hostfs::FileInfo> choices;
bool requested = false, requestReview = false;
std::string initial, status;
std::vector<std::string> lastBackups;
int pickSide = 0;
Picker picker = Picker::Idle, openPicker = Picker::Idle;
unsigned revision = 0;

const char* mainTitle()
{
	return T("VMU Save Manager");
}

const char* reviewTitle()
{
	return T("Review save operation");
}

const char* pickerTitle(Picker p)
{
	if (p == Picker::Card)
		return T("Choose a VMU image");
	if (p == Picker::Import)
		return T("Choose a save package");
	if (p == Picker::BackupFolder)
		return T("Choose a backup folder");
	return T("Choose an output folder");
}

std::string root()
{
	auto s = config::VMUPath.get();
	if (s.empty())
		s = get_writable_data_path("");
	return s.empty() ? "." : s;
}

std::string join(const std::string& folder, const std::string& s)
{
	return hostfs::storage().getSubPath(folder, s);
}

void scan()
{
	choices.clear();
	try {
		for (auto& f : hostfs::storage().listContent(root()))
			if (!f.isDirectory && isCardName(f.name) && (!f.size || f.size == CardBytes))
				choices.push_back(std::move(f));
		std::sort(choices.begin(), choices.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
	} catch (const std::exception& e) {
		status = e.what();
	}
}

const Entry* selected(const Pane& p)
{
	return p.selected < p.index.entries.size() ? &p.index.entries[p.selected] : nullptr;
}

void load(int n, std::string path)
{
	require(!hostStore().busy(), "Close the game and finish save transfers before opening a card.");
	const auto& other = panes[1 - n];
	require(other.path.empty() || !hostStore().same(path, other.path),
	        "That card is already open in the other pane.");
	Pane p;
	p.path = std::move(path);
	const auto info = hostfs::storage().getFileInfo(p.path);
	require(!info.isDirectory && (!info.size || info.size == CardBytes),
	        "Only standard 128 KiB VMU images are supported.");
	p.label = info.name;
	require(isCardName(p.label), "Choose a VMU image with a non-reserved .bin or .vmu filename.");
	p.bytes = hostStore().read(p.path, CardBytes);
	p.index = listCard(p.bytes);
	panes[n] = std::move(p);
}

void reload(int n)
{
	if (panes[n].path.empty())
		return;
	std::string path = panes[n].path;
	try {
		load(n, path);
	} catch (const std::exception& e) {
		panes[n] = {};
		status += " Reload failed: " + path + " (" + e.what() + ").";
	}
}

void drawIcon(const Preview& p, ImVec2 pos, float size)
{
	const auto* pixels = p.frameAt(ImGui::GetTime());
	if (!pixels)
		return;
	const float step = size / 32.f;
	auto* dl = ImGui::GetWindowDrawList();
	for (unsigned y = 0; y < 32; ++y)
		for (unsigned x = 0; x < 32;) {
			unsigned end = x + 1;
			const auto v = pixels[y * 32 + x];
			while (end < 32 && pixels[y * 32 + end] == v)
				++end;
			if (v >> 24)
				dl->AddRectFilled({pos.x + x * step, pos.y + y * step},
				                  {pos.x + end * step, pos.y + (y + 1) * step},
				                  IM_COL32(v & 255, (v >> 8) & 255, (v >> 16) & 255, v >> 24));
			x = end;
		}
}

bool beginHint()
{
	if (!ImGui::BeginItemTooltip())
		return false;
	ImGui::PushTextWrapPos(std::min(ImGui::GetFontSize() * 24, ImGui::GetIO().DisplaySize.x * .82f));
	return true;
}

void endHint()
{
	ImGui::PopTextWrapPos();
	ImGui::EndTooltip();
}

void hint(const char* text, const char* path = nullptr)
{
	if (beginHint()) {
		ImGui::TextUnformatted(text);
		if (path && *path)
			ImGui::TextUnformatted(path);
		endHint();
	}
}

// Keep the explanation available on disabled controls, including when navigating by controller.
bool button(const char* label, const char* help, const char* blocked = nullptr, ImVec2 size = {})
{
	ImGui::BeginDisabled(blocked != nullptr);
	const bool clicked = ImGui::Button(label, size);
	hint(blocked ? blocked : help);
	ImGui::EndDisabled();
	return clicked;
}

void sameLineIfFits(const char* label, float extraWidth = 0)
{
	const auto& style = ImGui::GetStyle();
	const float needed = ImGui::CalcTextSize(label).x + 2 * style.FramePadding.x + style.ItemSpacing.x + extraWidth;
	if (ImGui::GetItemRectMax().x + needed <= ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x)
		ImGui::SameLine();
}

const char* busyReason(bool busy)
{
	return busy ? T("Close the game, unmount VMUs and finish save transfers first.") : nullptr;
}

const char* protection(const Entry& e)
{
	if (e.record[1] != 0 && e.record[1] != 0xff)
		return T("Unknown protection flag");
	return e.copyProtected() ? T("Copy protected") : T("Not copy protected");
}

void entryHint(const Entry& e)
{
	if (!beginHint())
		return;
	ImGui::TextUnformatted(e.name.empty() ? T("(unnamed)") : e.name.c_str());
	if (!e.details.title.empty())
		ImGui::TextUnformatted(e.details.title.c_str());
	if (!e.details.description.empty())
		ImGui::TextUnformatted(e.details.description.c_str());
	ImGui::Text("%u %s  |  %s", e.blocks(), e.blocks() == 1 ? T("block") : T("blocks"), protection(e));
	if (!e.timestamp.empty())
		ImGui::TextUnformatted(e.timestamp.c_str());
	if (!e.issue.empty())
		ImGui::TextUnformatted(e.issue.c_str());
	endHint();
}

void renderEntries(Pane& p)
{
	const float side = std::max(24.f, uiScaled(28));
	const float rowHeight = std::max(side, ImGui::GetTextLineHeight()) + uiScaled(6);
	const float stride = rowHeight + ImGui::GetStyle().ItemSpacing.y;
	const float height = std::clamp(ImGui::GetIO().DisplaySize.y * .20f, 2 * stride, 4 * stride) +
	                     2 * ImGui::GetStyle().WindowPadding.y;
	if (p.resetScroll) {
		ImGui::SetNextWindowScroll({0, 0});
		p.resetScroll = false;
	}
	if (ImGui::BeginChild("entries", {-1, height}, true)) {
		scrollWindowFromTouch();
		if (p.index.entries.empty()) {
			ImGui::TextDisabled("%s", T("No entries found"));
			hint(p.index.editable() ? T("Choose Import to add a save, or copy one from the other card.")
			                        : p.index.issue.c_str());
		}
		auto* draw = ImGui::GetWindowDrawList();
		ImGuiListClipper clipper;
		clipper.Begin(static_cast<int>(p.index.entries.size()));
		while (clipper.Step()) {
			for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
				const auto& e = p.index.entries[i];
				ImGui::PushID(static_cast<int>(e.offset));
				const auto pos = ImGui::GetCursorScreenPos();
				if (ImGui::Selectable("##entry", selected(p) == &e, 0, {0, rowHeight}))
					p.selected = i;
				const float right = ImGui::GetItemRectMax().x - ImGui::GetStyle().ItemSpacing.x * .5f;
				if (i > 0) {
					const float top = ImGui::GetItemRectMin().y;
					draw->AddLine({pos.x, top}, {right, top}, ImGui::GetColorU32(IM_COL32(128, 128, 128, 135)));
				}
				drawIcon(e.details, {pos.x, pos.y + (rowHeight - side) * .5f}, side);
				const ImVec2 textPos(pos.x + side + ImGui::GetStyle().ItemSpacing.x,
				                     pos.y + (rowHeight - ImGui::GetTextLineHeight()) * .5f);
				const char* name = e.name.empty() ? T("(unnamed)") : e.name.c_str();
				const auto label = std::string(name) + (e.issue.empty() ? "" : "  !");
				draw->AddText(textPos, ImGui::GetColorU32(ImGuiCol_Text), label.c_str());
				entryHint(e);
				ImGui::PopID();
			}
		}
		scrollWhenDraggingOnVoid();
	}
	ImGui::EndChild();
}

std::string fallbackName(const std::string& s)
{
	std::string out;
	for (char c : s)
		if (out.size() < 8 &&
		    ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
			out += c;
	return safeLeaf(out, 8) ? out : "SAVE";
}

void start(Action op, int side)
{
	action = {};
	action.op = op;
	action.side = side;
	const auto* e = selected(panes[side]);
	action.name = op == Action::Export && e ? fallbackName(e->name) : "CARD";
	action.folder = root();
	requestReview = true;
}

void scanBackups(Pending& pending, const std::string& folder)
{
	auto entries = hostfs::storage().listContent(folder);
	std::vector<hostfs::FileInfo> found;
	for (auto& entry : entries)
		if (!entry.isDirectory && isBackupName(entry.name))
			found.push_back(std::move(entry));
	std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
	pending.backupFolder = folder;
	pending.backups = std::move(found);
	pending.path = pending.backups.empty() ? std::string() : pending.backups.front().path;
	pending.err.clear();
}

void pick(Picker op, int side)
{
	pickSide = side;
	openPicker = op;
}

File importFile(const Pending& a);

bool adopt(Picker kind, bool cancelled, const std::string& path)
{
	if (cancelled)
		return true;
	try {
		if (kind == Picker::Card) {
			load(pickSide, path);
			status.clear();
		} else if (kind == Picker::Folder) {
			require(hostfs::storage().getFileInfo(path).isDirectory, "Not a folder.");
			action.folder = path;
		} else if (kind == Picker::BackupFolder) {
			require(hostfs::storage().getFileInfo(path).isDirectory, "Not a folder.");
			scanBackups(action, path);
		} else {
			const auto info = hostfs::storage().getFileInfo(path);
			const auto extension = get_file_extension(info.name);
			require(!info.isDirectory && (extension == "dci" || extension == "vmi" || extension == "vms"),
			        "Choose DCI, VMI or VMS.");
			start(Action::Import, pickSide);
			action.path = path;
			action.extension = extension;
			try {
				if (action.extension == "vms")
					action.raw = hostStore().read(path, MaxSaveBytes);
				else
					action.package = importFile(action);
			} catch (...) {
				action = {};
				requestReview = false;
				throw;
			}
			// A raw filename is not necessarily the VMU directory name. Require an explicit choice.
			action.name.clear();
		}
	} catch (const std::exception& e) {
		status = e.what();
		if (action.op != Action::Idle)
			action.err = e.what();
	}
	return true;
}

void renderPicker()
{
	if (openPicker != Picker::Idle) {
		picker = openPicker;
		openPicker = Picker::Idle;
		ImGui::OpenPopup(pickerTitle(picker));
	}
	if (picker == Picker::Idle)
		return;
	const auto kind = picker;
	select_file_popup(
	        pickerTitle(kind), [kind](bool cancelled, const std::string& p) { return adopt(kind, cancelled, p); },
	        kind != Picker::Folder && kind != Picker::BackupFolder,
	        kind == Picker::Card     ? ";bin;vmu;"
			: kind == Picker::Import ? ";vmi;vms;dci;"
			                         : "");
	if (!ImGui::IsPopupOpen(pickerTitle(kind)))
		picker = Picker::Idle;
}

File importFile(const Pending& a)
{
	auto& s = hostStore();
	if (a.package)
		return *a.package;
	const auto& ext = a.extension;
	if (ext == "dci")
		return readDci(s.read(a.path, MaxSaveBytes + 32));
	if (ext == "vms")
		return readVms(a.raw, a.name, a.game);
	require(ext == "vmi", "Unsupported extension.");
	const auto d = readVmi(s.read(a.path, 108));
	return readPair(d, s.read(companionPath(a.path, d.resource), MaxSaveBytes));
}

void perform()
{
	auto& a = action;
	auto& p = panes[a.side];
	auto& other = panes[1 - a.side];
	auto& s = hostStore();
	require(!s.busy(), "A game, mounted VMU or save transfer is active; offline operations are disabled.");
	const Entry* e = selected(p);
	const auto backup = config::VmuEditorAutoBackup.get() ? AutoBackup::On : AutoBackup::Off;
	std::vector<std::string> backups;
	std::string completed;
	if (a.op == Action::New || a.op == Action::Restore) {
		require(safeLeaf(a.name, 48), "Use a 1-48 character basename: letters, digits, dash or underscore.");
		require(isCardName(a.name + ".bin"), "That name is reserved for a system file. Choose another card name.");
		const auto file = join(a.folder, a.name + ".bin");
		if (a.op == Action::Restore) {
			require(!a.path.empty(), "Choose a backup first.");
			restoreBackup(s, a.path, file);
			completed = "Restored backup to " + file + ".";
		} else {
			Bytes blank(CardBytes);
			require(buildDefaultVmuImage(blank.data(), blank.size()), "Could not construct the default card.");
			const auto i = inspect(blank);
			require(i.editable() && i.entries.empty(), "The blank VMU template failed validation.");
			createNew(s, file, blank);
			completed = "Created " + file + ".";
		}
		++revision;
		scan();
		try {
			load(a.side, file);
		} catch (const std::exception& ex) {
			completed += " Created, but reopen failed: ";
			completed += ex.what();
		}
	} else if (a.op == Action::Import) {
		auto f = importFile(a);
		backups = commit(s, {p.path, p.bytes, insert(p.bytes, f)}, backup);
		completed = "Imported " + detail::displayField(f.record.data() + 4, 12) + ".";
	} else {
		require(e && e->issue.empty(), "Select a valid save.");
		if (a.op == Action::Delete) {
			backups = commit(s, {p.path, p.bytes, vmu_editor::erase(p.bytes, e->offset)}, backup);
			completed = "Deleted " + e->name + ".";
		} else if (a.op == Action::Copy || a.op == Action::Move) {
			require(!s.same(p.path, other.path), "Choose two different cards.");
			const Change dest{other.path, other.bytes, copyTo(p.bytes, e->offset, other.bytes)};
			if (a.op == Action::Copy) {
				const Snapshot source{p.path, p.bytes};
				backups = commit(s, dest, backup, nullptr, &source);
				completed = "Copied " + e->name + ".";
			} else {
				const Change src{p.path, p.bytes, vmu_editor::erase(p.bytes, e->offset)};
				backups = commit(s, dest, backup, &src);
				completed = "Moved " + e->name + ".";
			}
		} else if (a.op == Action::Export) {
			require(s.read(p.path, CardBytes) == p.bytes, "The card changed. Reload it first.");
			auto f = extract(p.bytes, e->offset);
			require(safeLeaf(a.name, a.pair ? 8 : 48), "Invalid output basename.");
			if (a.pair) {
				auto bytes = writePair(f, a.name);
				const auto vmi = join(a.folder, a.name + ".vmi"), vms = join(a.folder, a.name + ".vms");
				createPair(s, vmi, bytes.vmi, vms, bytes.vms);
				completed = "Exported " + vmi + " and " + vms + ".";
			} else {
				const auto out = join(a.folder, a.name + ".dci");
				createNew(s, out, writeDci(f));
				completed = "Exported " + out + ".";
			}
		}
	}
	if (editsCard(a.op)) {
		++revision;
		clearVmuIconLookups();
		lastBackups = std::move(backups);
		status = completed;
		reload(0);
		reload(1);
	} else
		status = completed;
}

void cardControls(int n, bool busy)
{
	Pane& p = panes[n];
	const char* offline = busyReason(busy);
	const char* viewingOnly = WritesSupported ? nullptr : T("This platform supports viewing cards only.");
	ImGui::AlignTextToFramePadding();
	ImGui::TextUnformatted(n ? T("Card B") : T("Card A"));
	hint(T("Choose a different VMU image in each pane to transfer saves."), p.path.c_str());
	if (p.index.fat) {
		if (ImGui::GetContentRegionAvail().x >= uiScaled(260))
			ImGui::SameLine();
		ImGui::TextDisabled("%u %s  |  %zu %s", p.index.freeBlocks, T("free blocks"), p.index.entries.size(),
		                    p.index.entries.size() == 1 ? T("entry") : T("entries"));
		hint(T("A standard VMU has 200 user blocks of 512 bytes each. Each save uses one directory entry."));
	}
	ImGui::BeginDisabled(busy);
	ImGui::SetNextItemWidth(-1);
	if (ImGui::BeginCombo("##card", p.label.empty() ? T("Choose a card") : p.label.c_str())) {
		for (std::size_t k = 0; k < choices.size(); ++k) {
			const auto& f = choices[k];
			ImGui::PushID(static_cast<int>(k));
			if (ImGui::Selectable(f.name.c_str(), p.path == f.path)) {
				try {
					load(n, f.path);
					status.clear();
				} catch (const std::exception& e) {
					status = e.what();
				}
			}
			hint(T("Open this VMU image."), f.path.c_str());
			ImGui::PopID();
		}
		ImGui::EndCombo();
	} else
		hint(offline ? offline : T("Choose a shared or per-game card from your VMU folder."), p.path.c_str());
	ImGui::EndDisabled();

	if (button(T("Browse"), T("Open a 128 KiB .bin or .vmu image from another folder."), offline))
		pick(Picker::Card, n);
	sameLineIfFits(T("New card"));
	if (button(T("New card"), T("Create a blank VMU in a folder you choose."), offline ? offline : viewingOnly))
		start(Action::New, n);
	if (p.path.empty())
		return;
	sameLineIfFits(T("Path"));
	if (ImGui::Button(T("Path")))
		p.showPath = !p.showPath;
	hint(T("Show or hide the full location of this card."), p.path.c_str());

	sameLineIfFits(T("Back up card"));
	const bool local = nativeWritePath(p.path);
	const char* blocked = offline;
	if (!blocked && !local)
		blocked = T("Backups require a local folder that supports creating files beside the card.");
	if (!blocked && p.bytes.size() != CardBytes)
		blocked = T("Only complete 128 KiB cards can be backed up.");
	if (button(T("Back up card"),
	           T("Save a verified copy of the entire card beside the original. Existing backups are kept."),
	           blocked)) {
		try {
			lastBackups = {backupCard(hostStore(), p.path, p.bytes)};
			status = n ? T("Card B backed up. See Last backups for the location.")
			           : T("Card A backed up. See Last backups for the location.");
		} catch (const std::exception& e) {
			status = e.what();
		}
	}
	if (p.showPath) {
		ImGui::TextWrapped("%s", p.path.c_str());
		hint(T("This is the file used by this pane."));
	}
	if (!local) {
		ImGui::TextDisabled("%s", T("Read-only storage"));
		hint(T("Open a local copy to edit this card."));
	}
	if (!p.index.issue.empty()) {
		ImGui::TextWrapped("%s", p.index.issue.c_str());
		hint(T("Editing is disabled. You can still back up a complete image in a local folder."));
	}
}

void saveActions(int n, bool busy)
{
	const auto& p = panes[n];
	const auto& other = panes[1 - n];
	const Entry* e = selected(p);
	const char* offline = busyReason(busy);
	const char* unavailable = offline;
	if (!unavailable && !p.index.editable())
		unavailable = p.index.issue.c_str();
	const char* readOnly = unavailable;
	if (!readOnly && !nativeWritePath(p.path))
		readOnly = T("Open a writable local copy of this card first.");
	if (!unavailable) {
		if (!e)
			unavailable = T("Select a save on this card first.");
		else if (!e->issue.empty())
			unavailable = e->issue.c_str();
	}

	const char* transfer = unavailable;
	if (!transfer && other.path.empty())
		transfer = n ? T("Choose a destination in Card A first.") : T("Choose a destination in Card B first.");
	if (!transfer && (!nativeWritePath(other.path) || !other.index.editable() || p.path == other.path))
		transfer = T("Choose a different, writable card in the other pane.");
	const char* exportBlocked = unavailable;
	if (!exportBlocked && !WritesSupported)
		exportBlocked = T("This platform supports viewing cards only.");
	if (!exportBlocked && e && e->copyProtected())
		exportBlocked =
		        T("Use Copy or Move to transfer a protected save between cards. Individual export is disabled.");

	const float width = ImGui::GetContentRegionAvail().x;
	const float spacing = ImGui::GetStyle().ItemSpacing.x;
	const ImVec2 half((width - spacing) / 2, 0);
	const ImVec2 third((width - 2 * spacing) / 3, 0);
	if (button(n ? T("Copy to A") : T("Copy to B"),
	           T("Copy the selected save to the other card and keep the original."), transfer, half))
		start(Action::Copy, n);
	ImGui::SameLine();
	if (button(n ? T("Move to A") : T("Move to B"),
	           T("Remove the original only after verifying the copy on the other card."),
	           transfer ? transfer : readOnly, half))
		start(Action::Move, n);
	if (button(T("Import"), T("Add a DCI, VMI with its VMS, or standalone VMS save to this card."), readOnly,
	           third))
		pick(Picker::Import, n);
	ImGui::SameLine();
	if (button(T("Export"), T("Save this entry as a DCI file or a VMI and VMS pair."), exportBlocked, third))
		start(Action::Export, n);
	ImGui::SameLine();
	if (button(T("Delete"), T("Review and confirm removal of this save from this card."),
	           readOnly ? readOnly : unavailable, third))
		start(Action::Delete, n);
}

void saveDetails(const Entry& e)
{
	ImGui::Separator();
	if (!e.details.icon.empty()) {
		const float side = std::max(32.f, uiScaled(48));
		const auto pos = ImGui::GetCursorScreenPos();
		ImGui::Dummy({side, side});
		if (ImGui::IsItemVisible())
			drawIcon(e.details, pos, side);
		entryHint(e);
		ImGui::SameLine();
	}
	ImGui::BeginGroup();
	ImGui::TextWrapped("%s", e.name.empty() ? T("(unnamed)") : e.name.c_str());
	hint(T("The exact directory name that the game uses to find this save."));
	if (!e.details.title.empty()) {
		ImGui::TextWrapped("%s", e.details.title.c_str());
		hint(T("The short title stored in the VMU header."));
	}
	ImGui::EndGroup();
	const char* type = e.record[0] == DataFile   ? T("Data")
	                   : e.record[0] == GameFile ? T("Mini-game")
	                                             : T("Unknown type");
	ImGui::TextWrapped("%s  |  %u %s  |  %u %s", type, e.blocks(), e.blocks() == 1 ? T("block") : T("blocks"),
	                   e.blocks() * BlockSize, T("bytes"));
	hint(T("Allocated space includes the header, artwork and padding. A mini-game must start at block zero."));
	ImGui::TextUnformatted(protection(e));
	hint(T("The manager preserves the original protection flag when copying or moving a save between cards."));
	if (!e.timestamp.empty()) {
		ImGui::TextUnformatted(e.timestamp.c_str());
		hint(T("The date and time recorded in the VMU directory."));
	}
	if (!e.issue.empty()) {
		ImGui::TextWrapped("%s", e.issue.c_str());
		hint(T("This directory entry cannot be safely transferred."));
	}
	if (!e.details.description.empty()) {
		ImGui::TextWrapped("%s", e.details.description.c_str());
		hint(T("The description supplied by the game."));
	}
	if (!e.details.app.empty()) {
		ImGui::TextWrapped("%s", e.details.app.c_str());
		hint(T("The application identifier stored in the save header."));
	}
}

void renderPane(int n, bool busy)
{
	Pane& p = panes[n];
	ImGui::PushID(n);
	cardControls(n, busy);
	if (!p.path.empty()) {
		renderEntries(p);
		saveActions(n, busy);
		if (const auto* e = selected(p))
			saveDetails(*e);
	}
	ImGui::PopID();
}

void review()
{
	if (requestReview) {
		ImGui::OpenPopup(reviewTitle());
		requestReview = false;
	}
	const auto display = ImGui::GetIO().DisplaySize;
	ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, {0.5f, 0.5f});
	ImGui::SetNextWindowSize({std::min(uiScaled(520), display.x * .94f), 0}, ImGuiCond_Always);
	ImGui::SetNextWindowSizeConstraints({0, 0}, {display.x * .94f, display.y * .94f});
	if (!ImGui::BeginPopupModal(reviewTitle(), nullptr, ImGuiWindowFlags_AlwaysAutoResize))
		return;
	const auto op = action.op;
	const auto& p = panes[action.side];
	const auto* e = selected(p);
	const char* label = op == Action::New       ? T("Create a blank VMU")
	                    : op == Action::Restore ? T("Restore a backup as a new card")
	                    : op == Action::Copy    ? T("Copy selected save")
	                    : op == Action::Move    ? T("Move selected save")
	                    : op == Action::Delete  ? T("Delete selected save")
	                    : op == Action::Export  ? T("Export selected save")
	                                            : T("Import save");
	ImGui::TextUnformatted(label);
	if (op != Action::New && op != Action::Restore) {
		ImGui::TextWrapped("%s: %s", T("Card"), p.path.c_str());
		hint(T("This is the card you selected in the manager."));
	}
	if (e && op != Action::New && op != Action::Restore && op != Action::Import) {
		ImGui::TextWrapped("%s: %s", T("Save"), e->name.c_str());
		entryHint(*e);
	}
	if (op == Action::Move || op == Action::Copy) {
		ImGui::TextWrapped("%s: %s", T("Destination"), panes[1 - action.side].path.c_str());
		hint(T("An existing entry with the same VMU name will stop the transfer."));
		if (e && e->copyProtected())
			ImGui::TextWrapped("%s", T("The destination keeps the original copy protection flag."));
	}
	if (op == Action::Import) {
		ImGui::TextWrapped("%s: %s", T("Package"), action.path.c_str());
		hint(T("The original package stays in place after import."));
		if (action.package) {
			const auto& f = *action.package;
			ImGui::TextWrapped("%s: %s (%u %s)", T("VMU name"),
			                   detail::displayField(f.record.data() + 4, 12).c_str(),
			                   detail::le16(f.record.data() + 24), T("blocks"));
			ImGui::TextUnformatted(f.record[0] == GameFile ? T("Mini-game") : T("Data"));
			if (f.record[1])
				ImGui::TextUnformatted(T("Copy protected"));
		}
		if (action.extension == "vms") {
			ImGui::InputText(T("Exact VMU directory name"), &action.name);
			hint(T("Enter the 1 to 12 character name expected by the game. A raw VMS file lacks this name."));
			ImGui::Checkbox(T("VMU mini-game (header in block 1)"), &action.game);
			hint(T("Enable only for a VMU executable. Leave this off for ordinary game saves."));
		}
	}
	if (op == Action::Restore) {
		ImGui::TextWrapped("%s: %s", T("Backup folder"), action.backupFolder.c_str());
		hint(T("Backups in this folder are listed below."));
		if (button(T("Choose backup folder"), T("Find backups in another folder.")))
			pick(Picker::BackupFolder, action.side);
		const auto it = std::find_if(action.backups.begin(), action.backups.end(),
		                             [](const auto& f) { return f.path == action.path; });
		const char* selectedName = it == action.backups.end() ? T("No backups found") : it->name.c_str();
		ImGui::TextUnformatted(T("Backup"));
		hint(T("Select an automatic or manual VMU backup. The backup is kept."));
		ImGui::SetNextItemWidth(-1);
		if (ImGui::BeginCombo("##backup", selectedName)) {
			for (const auto& f : action.backups) {
				if (ImGui::Selectable(f.name.c_str(), f.path == action.path))
					action.path = f.path;
				hint(T("Open this backup as a separate card."), f.path.c_str());
			}
			ImGui::EndCombo();
		}
		hint(T("Select an automatic or manual VMU backup. The backup is kept."));
	}
	if (op == Action::New || op == Action::Restore || op == Action::Export) {
		if (op == Action::Export) {
			ImGui::Checkbox(T("Export VMI + VMS instead of DCI"), &action.pair);
			hint(T("DCI preserves the complete directory record. VMI describes the matching VMS file."));
		}
		ImGui::InputText(T("Output basename"), &action.name);
		hint(action.pair
		             ? T("Use 1 to 8 letters, digits, dashes or underscores. The extensions are added for you.")
					 : T("Use 1 to 48 letters, digits, dashes or underscores. The extension is added for you."));
		ImGui::TextWrapped("%s: %s", T("Output folder"), action.folder.c_str());
		hint(T("New files will be created in this folder."));
		if (button(T("Choose folder"), T("Choose where to write the new files.")))
			pick(Picker::Folder, action.side);
		if (!nativeWritePath(action.folder))
			ImGui::TextWrapped("%s", T("Choose a writable local folder. This storage provider is read-only."));
		else if (op == Action::Restore)
			ImGui::TextWrapped("%s", T("A separate card will be created. The backup and original stay unchanged."));
		else
			ImGui::TextWrapped("%s", T("Existing outputs will never be overwritten."));
	}
	if (editsCard(op)) {
		const char* notice = config::VmuEditorAutoBackup.get()
		                             ? T("Each card you change will be backed up first. This replaces its previous "
		                                 "automatic backup.")
		                             : T("Automatic backups are off. This edit will be saved without a backup.");
		ImGui::TextWrapped("%s", notice);
	}
	if (op == Action::Delete || op == Action::Move)
		ImGui::TextWrapped("%s", T("Confirm removal of this entry from the source card."));
	if (!action.err.empty())
		ImGui::TextWrapped("%s", action.err.c_str());
	if (button(T("Cancel"), T("Return to the manager without changing any files."))) {
		action = {};
		ImGui::CloseCurrentPopup();
	} else {
		ImGui::SameLine();
		const bool readOnlyFolder = (op == Action::New || op == Action::Restore || op == Action::Export) &&
		                            !nativeWritePath(action.folder);
		const char* blocked = readOnlyFolder ? T("Choose a writable local folder first.")
		                      : op == Action::Restore && action.path.empty() ? T("Choose a backup first.")
		                                                                     : busyReason(hostStore().busy());
		if (button(T("Confirm"), T("Apply the operation shown above."), blocked)) {
			try {
				perform();
				action = {};
				ImGui::CloseCurrentPopup();
			} catch (const std::exception& ex) {
				action.err = ex.what();
				status = action.err;
			}
		}
	}
	if (openPicker == Picker::Folder || picker == Picker::Folder || openPicker == Picker::BackupFolder ||
	    picker == Picker::BackupFolder)
		renderPicker();
	ImGui::EndPopup();
}
} // namespace

unsigned generation()
{
	return revision;
}

void open(const std::string& path)
{
	initial = path;
	requested = true;
}

void draw()
{
	if (requested) {
		requested = false;
		action = {};
		panes = {};
		lastBackups.clear();
		status.clear();
		picker = openPicker = Picker::Idle;
		requestReview = false;
		scan();
		if (!initial.empty()) {
			try {
				load(0, initial);
			} catch (const std::exception& e) {
				status = e.what();
			}
		}
		initial.clear();
		ImGui::OpenPopup(mainTitle());
	}
	const auto size = ImGui::GetIO().DisplaySize;
	ImGui::SetNextWindowSize({std::min(uiScaled(810), size.x * .94f), std::min(uiScaled(665), size.y * .92f)},
	                         ImGuiCond_Appearing);
	if (!ImGui::BeginPopupModal(mainTitle(), nullptr, ImGuiWindowFlags_NoSavedSettings))
		return;
	const bool busy = hostStore().busy();
	if (busy)
		ImGui::TextWrapped("%s", T("A game, mounted VMU or save transfer is active. Editing is disabled."));
	ImGui::TextWrapped("%s", T("Close games and other programs using these cards before editing."));
	if (!WritesSupported)
		ImGui::TextWrapped("%s", T("This platform supports viewing cards only."));
	if (button(T("Refresh cards"), T("Rescan your VMU folder and reload both cards from disk."),
	           busyReason(busy))) {
		status.clear();
		scan();
		reload(0);
		reload(1);
	}
	ImGui::SameLine();
	if (button(T("Close"), T("Close the manager. Completed changes are already saved."))) {
		panes = {};
		lastBackups.clear();
		status.clear();
		ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
		return;
	}
	if (WritesSupported) {
		const char* label = T("Back up on edit");
		sameLineIfFits(label, ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x);
		auto& setting = config::VmuEditorAutoBackup;
		ImGui::BeginDisabled(setting.isReadOnly());
		if (ImGui::Checkbox(label, &setting.get()))
			setting.save();
		hint(setting.isReadOnly()
		             ? T("This setting is locked by a configuration override.")
					 : T("Keep one automatic backup beside each edited card. Manual backups stay separate."));
		ImGui::EndDisabled();
		sameLineIfFits(T("Restore backup"));
		if (button(T("Restore backup"), T("Create a separate card from an automatic or manual backup."),
		           busyReason(busy))) {
			start(Action::Restore, 0);
			action.name = "RESTORED";
			try {
				scanBackups(action, root());
			} catch (const std::exception& e) {
				action.backupFolder = root();
				action.err = e.what();
			}
		}
	}
	if (!lastBackups.empty()) {
		sameLineIfFits(T("Last backups"));
		if (button(T("Last backups"), T("Show the files created by the most recent backup or card edit.")))
			ImGui::OpenPopup("##backups");
		if (ImGui::BeginPopup("##backups")) {
			ImGui::PushTextWrapPos(std::min(uiScaled(480), size.x * .8f));
			for (const auto& backup : lastBackups) {
				ImGui::TextUnformatted(backup.c_str());
				hint(T("To restore, copy this file to a new .bin name and open that copy with Browse."));
			}
			ImGui::PopTextWrapPos();
			ImGui::EndPopup();
		}
	}
	if (!status.empty())
		ImGui::TextWrapped("%s", status.c_str());
	if (ImGui::GetContentRegionAvail().x >= uiScaled(600)) {
		if (ImGui::BeginTable("panes", 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_BordersInnerV)) {
			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			renderPane(0, busy);
			ImGui::TableSetColumnIndex(1);
			renderPane(1, busy);
			ImGui::EndTable();
		}
	} else if (ImGui::BeginTabBar("cards")) {
		for (int n = 0; n < 2; ++n) {
			const bool active = ImGui::BeginTabItem(n ? T("Card B") : T("Card A"));
			hint(T("Switch cards without losing your selection."), panes[n].path.c_str());
			if (active) {
				renderPane(n, busy);
				ImGui::EndTabItem();
			}
		}
		ImGui::EndTabBar();
	}

	if ((openPicker != Picker::Idle && openPicker != Picker::Folder && openPicker != Picker::BackupFolder) ||
	    (picker != Picker::Idle && picker != Picker::Folder && picker != Picker::BackupFolder))
		renderPicker();
	review();
	ImGui::EndPopup();
}
} // namespace vmu_editor::ui
