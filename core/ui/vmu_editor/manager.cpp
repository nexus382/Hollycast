// SPDX-License-Identifier: GPL-2.0-or-later
#include "manager.h"
#include "formats.h"
#include "host_store.h"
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
enum class Action { Idle, New, Copy, Move, Delete, Import, Export };
enum class Picker { Idle, Card, Import, Folder };

struct Pane
{
	std::string path, label;
	Bytes bytes;
	Index index;
	bool showPath = false;
	std::optional<unsigned> selected;
	Preview detail;
};

struct Pending
{
	Action op = Action::Idle;
	int side = 0;
	std::string path, extension, name, folder, err;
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
	if (!p.selected)
		return nullptr;
	for (const auto& e : p.index.entries)
		if (e.offset == *p.selected)
			return &e;
	return nullptr;
}

void select(Pane& p, const Entry& e)
{
	p.selected = e.offset;
	p.detail = {};
	if (e.issue.empty())
		p.detail = preview(extract(p.bytes, e.offset));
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
	p.index = inspect(p.bytes);
	if (!p.index.entries.empty())
		select(p, p.index.entries.front());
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

void icon(const Preview& p)
{
	const auto* pixels = p.frameAt(ImGui::GetTime());
	if (!pixels)
		return;
	const float step = std::max(1.f, uiScaled(1.5f));
	const auto pos = ImGui::GetCursorScreenPos();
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
	ImGui::Dummy({32 * step, 32 * step});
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
	        kind != Picker::Folder,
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
	std::vector<std::string> backups;
	std::string completed;
	if (a.op == Action::New) {
		require(safeLeaf(a.name, 48), "Use a 1-48 character basename: letters, digits, dash or underscore.");
		require(isCardName(a.name + ".bin"), "That name is reserved for a system file. Choose another card name.");
		const auto file = join(a.folder, a.name + ".bin");
		Bytes blank(CardBytes);
		require(buildDefaultVmuImage(blank.data(), blank.size()), "Could not construct the default card.");
		const auto i = inspect(blank);
		require(i.editable() && i.entries.empty(), "The blank VMU template failed validation.");
		createNew(s, file, blank);
		completed = "Created " + file + ".";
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
		backups = commit(s, {p.path, p.bytes, insert(p.bytes, f)});
		completed = "Imported " + detail::displayField(f.record.data() + 4, 12) + ".";
	} else {
		require(e && e->issue.empty(), "Select a valid save.");
		if (a.op == Action::Delete) {
			backups = commit(s, {p.path, p.bytes, erase(p.bytes, e->offset)});
			completed = "Deleted " + e->name + ".";
		} else if (a.op == Action::Copy || a.op == Action::Move) {
			require(!s.same(p.path, other.path), "Choose two different cards.");
			const Change dest{other.path, other.bytes, copyTo(p.bytes, e->offset, other.bytes)};
			if (a.op == Action::Copy) {
				const Snapshot source{p.path, p.bytes};
				backups = commit(s, dest, nullptr, &source);
				completed = "Copied " + e->name + ".";
			} else {
				const Change src{p.path, p.bytes, erase(p.bytes, e->offset)};
				backups = commit(s, dest, &src);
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
	if (!backups.empty()) {
		++revision;
		clearVmuIconLookups();
		lastBackups = std::move(backups);
		status = completed;
		reload(0);
		reload(1);
	} else
		status = completed;
}

void renderPane(int n, bool busy)
{
	Pane& p = panes[n];
	ImGui::PushID(n);
	ImGui::AlignTextToFramePadding();
	ImGui::TextUnformatted(n ? T("Card B") : T("Card A"));
	if (p.index.fat) {
		if (ImGui::GetContentRegionAvail().x >= uiScaled(260))
			ImGui::SameLine();
		ImGui::TextDisabled("%u %s  |  %zu %s", p.index.freeBlocks, T("free blocks"), p.index.entries.size(),
		                    p.index.entries.size() == 1 ? T("entry") : T("entries"));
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
			ImGui::PopID();
		}
		ImGui::EndCombo();
	}
	if (ImGui::Button(T("Browse")))
		pick(Picker::Card, n);
	ImGui::EndDisabled();
	ImGui::SameLine();
	ImGui::BeginDisabled(busy || !WritesSupported);
	if (ImGui::Button(T("New card")))
		start(Action::New, n);
	ImGui::EndDisabled();
	if (p.path.empty()) {
		ImGui::PopID();
		return;
	}
	ImGui::SameLine();
	if (ImGui::Button(T("Path")))
		p.showPath = !p.showPath;
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("%s", p.path.c_str());
	if (p.showPath)
		ImGui::TextWrapped("%s", p.path.c_str());
	if (!nativeWritePath(p.path))
		ImGui::TextDisabled("%s", T("Read-only storage"));
	if (!p.index.issue.empty())
		ImGui::TextWrapped("%s", p.index.issue.c_str());
	const float listHeight = std::clamp(ImGui::GetIO().DisplaySize.y * .16f, uiScaled(72), uiScaled(145));
	ImGui::BeginChild("entries", ImVec2(-1, listHeight), true);
	scrollWindowFromTouch();
	for (const auto& e : p.index.entries) {
		ImGui::PushID(static_cast<int>(e.offset));
		const auto pos = ImGui::GetCursorScreenPos();
		if (ImGui::Selectable("##entry", p.selected && *p.selected == e.offset, 0,
		                      ImVec2(0, ImGui::GetTextLineHeight())))
			select(p, e);
		const auto label = (e.name.empty() ? std::string("(unnamed)") : e.name) + (e.issue.empty() ? "" : "  !");
		ImGui::GetWindowDrawList()->AddText(pos, ImGui::GetColorU32(ImGuiCol_Text), label.c_str());
		ImGui::PopID();
	}
	if (p.index.entries.empty())
		ImGui::TextDisabled("%s", T("No entries found"));
	scrollWhenDraggingOnVoid();
	ImGui::EndChild();
	const Entry* e = selected(p);
	const bool sourceOk = e && e->issue.empty() && p.index.editable();
	const bool selfWritable = nativeWritePath(p.path) && p.index.editable();
	const auto& other = panes[1 - n];
	const bool destOk =
	        !other.path.empty() && nativeWritePath(other.path) && other.index.editable() && p.path != other.path;
	const bool transferable = sourceOk && !e->copyProtected();
	const float width = ImGui::GetContentRegionAvail().x;
	const float spacing = ImGui::GetStyle().ItemSpacing.x;
	const ImVec2 half((width - spacing) / 2, 0);
	const ImVec2 third((width - 2 * spacing) / 3, 0);
	ImGui::BeginDisabled(busy || !transferable || !destOk);
	if (ImGui::Button(n ? T("Copy to A") : T("Copy to B"), half))
		start(Action::Copy, n);
	ImGui::SameLine();
	ImGui::BeginDisabled(!selfWritable);
	if (ImGui::Button(n ? T("Move to A") : T("Move to B"), half))
		start(Action::Move, n);
	ImGui::EndDisabled();
	ImGui::EndDisabled();

	ImGui::BeginDisabled(busy || !selfWritable);
	if (ImGui::Button(T("Import"), third))
		pick(Picker::Import, n);
	ImGui::EndDisabled();
	ImGui::SameLine();
	ImGui::BeginDisabled(busy || !WritesSupported || !transferable);
	if (ImGui::Button(T("Export"), third))
		start(Action::Export, n);
	ImGui::EndDisabled();
	ImGui::SameLine();
	ImGui::BeginDisabled(busy || !selfWritable || !sourceOk);
	if (ImGui::Button(T("Delete"), third))
		start(Action::Delete, n);
	ImGui::EndDisabled();

	if (e) {
		ImGui::Separator();
		if (!p.detail.icon.empty()) {
			icon(p.detail);
			ImGui::SameLine();
		}
		ImGui::BeginGroup();
		ImGui::TextWrapped("%s", e->name.c_str());
		if (!p.detail.title.empty())
			ImGui::TextWrapped("%s", p.detail.title.c_str());
		ImGui::EndGroup();
		const char* type = e->record[0] == DataFile   ? T("Data")
		                   : e->record[0] == GameFile ? T("Mini-game")
		                                              : T("Unknown type");
		ImGui::TextWrapped("%s  |  %u %s  |  %u %s", type, e->blocks(), e->blocks() == 1 ? T("block") : T("blocks"),
		                   e->blocks() * BlockSize, T("bytes"));
		ImGui::TextUnformatted(e->copyProtected() ? T("Copy protected") : T("Not copy protected"));
		if (!e->timestamp.empty())
			ImGui::TextUnformatted(e->timestamp.c_str());
		if (!e->issue.empty())
			ImGui::TextWrapped("%s", e->issue.c_str());
		for (const auto* field : {&p.detail.description, &p.detail.app})
			if (!field->empty())
				ImGui::TextWrapped("%s", field->c_str());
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
	const char* label = op == Action::New      ? T("Create a blank VMU")
	                    : op == Action::Copy   ? T("Copy selected save")
	                    : op == Action::Move   ? T("Move selected save")
	                    : op == Action::Delete ? T("Delete selected save")
	                    : op == Action::Export ? T("Export selected save")
	                                           : T("Import save");
	ImGui::TextUnformatted(label);
	if (op != Action::New)
		ImGui::TextWrapped("%s: %s", T("Card"), p.path.c_str());
	if (e && op != Action::New && op != Action::Import)
		ImGui::TextWrapped("%s: %s", T("Save"), e->name.c_str());
	if (op == Action::Move || op == Action::Copy)
		ImGui::TextWrapped("%s: %s", T("Destination"), panes[1 - action.side].path.c_str());
	if (op == Action::Import) {
		ImGui::TextWrapped("%s: %s", T("Package"), action.path.c_str());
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
			ImGui::Checkbox(T("VMU mini-game (header in block 1)"), &action.game);
		}
	}
	if (op == Action::New || op == Action::Export) {
		if (op == Action::Export)
			ImGui::Checkbox(T("Export VMI + VMS instead of DCI"), &action.pair);
		ImGui::InputText(T("Output basename"), &action.name);
		ImGui::TextWrapped("%s: %s", T("Output folder"), action.folder.c_str());
		if (ImGui::Button(T("Choose folder")))
			pick(Picker::Folder, action.side);
		if (!nativeWritePath(action.folder))
			ImGui::TextWrapped("%s", T("Choose a writable local folder. This storage provider is read-only."));
		else
			ImGui::TextWrapped("%s", T("Existing outputs will never be overwritten."));
	}
	if (op == Action::Delete || op == Action::Move || op == Action::Copy || op == Action::Import)
		ImGui::TextWrapped("%s", T("Original cards that change are backed up beside the image before saving."));
	if (op == Action::Delete || op == Action::Move)
		ImGui::TextWrapped("%s", T("Confirm removal of this entry from the source card."));
	if (!action.err.empty())
		ImGui::TextWrapped("%s", action.err.c_str());
	if (ImGui::Button(T("Cancel"))) {
		action = {};
		ImGui::CloseCurrentPopup();
	} else {
		ImGui::SameLine();
		const bool readOnlyFolder = (op == Action::New || op == Action::Export) && !nativeWritePath(action.folder);
		ImGui::BeginDisabled(hostStore().busy() || readOnlyFolder);
		if (ImGui::Button(T("Confirm"))) {
			try {
				perform();
				action = {};
				ImGui::CloseCurrentPopup();
			} catch (const std::exception& ex) {
				action.err = ex.what();
				status = action.err;
			}
		}
		ImGui::EndDisabled();
	}
	if (openPicker == Picker::Folder || picker == Picker::Folder)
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
	ImGui::BeginDisabled(busy);
	if (ImGui::Button(T("Refresh cards"))) {
		status.clear();
		scan();
		reload(0);
		reload(1);
	}
	ImGui::EndDisabled();
	ImGui::SameLine();
	if (ImGui::Button(T("Close"))) {
		panes = {};
		lastBackups.clear();
		status.clear();
		ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
		return;
	}
	if (!lastBackups.empty()) {
		ImGui::SameLine();
		if (ImGui::Button(T("Last backups")))
			ImGui::OpenPopup("##backups");
		if (ImGui::BeginPopup("##backups")) {
			ImGui::PushTextWrapPos(std::min(uiScaled(480), size.x * .8f));
			for (const auto& backup : lastBackups)
				ImGui::TextUnformatted(backup.c_str());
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
		if (ImGui::BeginTabItem(T("Card A"))) {
			renderPane(0, busy);
			ImGui::EndTabItem();
		}
		if (ImGui::BeginTabItem(T("Card B"))) {
			renderPane(1, busy);
			ImGui::EndTabItem();
		}
		ImGui::EndTabBar();
	}

	if ((openPicker != Picker::Idle && openPicker != Picker::Folder) ||
	    (picker != Picker::Idle && picker != Picker::Folder))
		renderPicker();
	review();
	ImGui::EndPopup();
}
} // namespace vmu_editor::ui
