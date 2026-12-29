/*
	Copyright 2024 flyinghead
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
#include "gui_util.h"
#include "graphics_help.h"
#include "imgread/disc_image.h"
#include "theme_artwork.h"
#include "types.h"
#include "stdclass.h"
#include "oslib/oslib.h"
#include "oslib/directory.h"
#include "oslib/storage.h"
#include "oslib/http_client.h"
#include "oslib/i18n.h"
#include "gui_menu.h"
#include "imgui_driver.h"
#include "imgui.h"
#include "imgui_internal.h"
#ifdef HOLLYCAST_TEST_HARNESS
#include "test_harness_ui.h"
#endif
#include "misc/freetype/imgui_text_shaping.h"
#include "imgui_stdlib.h"
#include "gui_font.h"
#include "IconsFontAwesome6.h"
#include "rend/osd.h"
#include "stbi.h"
#include "util/worker_thread.h"
#include <limits>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace i18n;

namespace {
ImGuiStyle libraryBaseStyle;
}

void LibraryUiScope::setBaseStyle(const ImGuiStyle& style)
{
	libraryBaseStyle = style;
}

LibraryUiScope::LibraryUiScope(float baselineScale)
	: previousStyle(ImGui::GetStyle()), previousScale(settings.display.uiScale)
{
	settings.display.uiScale = std::max(0.01f, baselineScale);
	ImGui::GetStyle() = libraryBaseStyle;
	ImGui::GetStyle().ScaleAllSizes(settings.display.uiScale);
	ImGui::PushFont(nullptr, uiScaled(17.f));
}

LibraryUiScope::~LibraryUiScope()
{
	ImGui::PopFont();
	ImGui::GetStyle() = previousStyle;
	settings.display.uiScale = previousScale;
}

static std::string select_current_directory = "**home**";
static std::vector<hostfs::FileInfo> subfolders;

struct PickerFile
{
	hostfs::FileInfo info;
	std::string sizeText;

	// Some directory listings omit metadata. Cache it only for visible rows
	// so opening a large library doesn't require a stat for every file.
	void loadMetadata()
	{
		if (!sizeText.empty())
			return;
		try {
			if (info.size == 0 && info.updateTime == 0)
			{
				const auto metadata = hostfs::storage().getFileInfo(info.path);
				info.size = metadata.size;
				info.updateTime = metadata.updateTime;
			}
			static constexpr const char* units[] = { "B", "KiB", "MiB", "GiB", "TiB" };
			double size = static_cast<double>(info.size);
			size_t unit = 0;
			while (size >= 1024 && unit + 1 < std::size(units))
			{
				size /= 1024;
				++unit;
			}
			sizeText = strprintf(unit == 0 ? "%.0f %s" : "%.2f %s", size, units[unit]);
		} catch (const hostfs::StorageException&) {
			sizeText = "---";
		}
	}
};
static std::vector<PickerFile> folderFiles;
bool subfolders_read;
static char fileInputText[1024] = {};
static bool fileInputIsDirectory;
static char filePathText[1024] = {};
static char fileSearchText[128] = {};
static std::vector<std::string> select_back_history;
static std::vector<std::string> select_forward_history;
static bool select_pathbox_text_mode;
static std::mutex g_storageCallbackMutex;
static StringCallback g_storageCallback;

extern int insetLeft, insetRight, insetTop, insetBottom;
void error_popup();

static void storage_popup_callback(bool cancelled, std::string selectedPath)
{
	StringCallback callback;

	{
		std::lock_guard<std::mutex> lock(g_storageCallbackMutex);
		callback = g_storageCallback;
		g_storageCallback = {};
	}

	if (callback)
		callback(cancelled, selectedPath);
}

static ImFont* SettingsDescriptionFont()
{
	return settingsTitleFont != nullptr ? settingsTitleFont : largeFont;
}

static ImFont* PopupEmphasisFont()
{
	return settingsValueFont != nullptr ? settingsValueFont : largeFont;
}

static ImFont* SettingsRightValueFont()
{
	return settingsRightValueFont != nullptr ? settingsRightValueFont : largeFont;
}

namespace hostfs
{
	bool operator<(const FileInfo& a, const FileInfo& b) {
		return locale()(a.name, b.name);
	}
}

// An empty filter is the ROM picker. Other callers specify a single
// extension or a semicolon-delimited list, e.g. ";gdi;cue;bin;iso;".
static bool acceptsPickerFile(const std::string& extension, const std::string& filter)
{
	if (filter.empty())
		return extension == "zip" || extension == "7z" || discimage::supportsExtension(extension)
				|| (!config::HideLegacyNaomiRoms
					&& (extension == "bin" || extension == "lst" || extension == "dat"));
	return !extension.empty() && extension.find(';') == std::string::npos
			&& (extension == filter || filter.find(";" + extension + ";") != std::string::npos);
}

void select_file_popup(const char *prompt, const StringCallback& callback,
		bool selectFile, const std::string& selectExtension)
{
	const float windowInset = uiScaled(8.0f);
	const ImVec2 parentPos = ImGui::GetWindowPos();
	const ImVec2 parentSize = ImGui::GetWindowSize();
	const ImVec2 popupPos(parentPos.x + windowInset, parentPos.y + windowInset);
	const ImVec2 displaySize = ImGui::GetIO().DisplaySize;
	const ImVec2 desiredSize(parentSize.x - windowInset * 2.0f, parentSize.y - windowInset * 2.0f);
	const ImVec2 minSize(uiScaled(320.0f), uiScaled(240.0f));
	const ImVec2 maxSize(
			std::max(minSize.x, displaySize.x - popupPos.x - windowInset),
			std::max(minSize.y, displaySize.y - popupPos.y - windowInset));
	ImGui::SetNextWindowPos(popupPos, ImGuiCond_Always);
	ImGui::SetNextWindowSize(ImClamp(desiredSize, minSize, maxSize), ImGuiCond_Always);
	ImguiStyleVar _(ImGuiStyleVar_WindowRounding, 0);
	ImguiStyleVar _1(ImGuiStyleVar_FramePadding, ImVec2(4, 3)); // default

	if (ImGui::BeginPopup(prompt, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize
			| ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
			| ImGuiWindowFlags_NoSavedSettings))
	{
		static std::string error_message;

		if (select_current_directory == "**home**")
			select_current_directory = hostfs::storage().getDefaultDirectory();

		auto setInputText = [](const std::string& text) {
			std::strncpy(fileInputText, text.c_str(), sizeof(fileInputText) - 1);
			fileInputText[sizeof(fileInputText) - 1] = '\0';
		};

		auto setPathText = [](const std::string& text) {
			std::strncpy(filePathText, text.c_str(), sizeof(filePathText) - 1);
			filePathText[sizeof(filePathText) - 1] = '\0';
		};

		auto setCurrentFolderInput = [&]() {
			if (selectFile)
				fileInputText[0] = '\0';
			else
				setInputText(select_current_directory);
			fileInputIsDirectory = false;
			setPathText(select_current_directory);
		};

		auto navigateToDirectory = [&](const std::string& path, bool addToHistory) {
			if (path == select_current_directory)
				return;
			if (addToHistory && !select_current_directory.empty())
			{
				select_back_history.push_back(select_current_directory);
				select_forward_history.clear();
			}
			select_current_directory = path;
			subfolders_read = false;
			setCurrentFolderInput();
		};

		if (ImGui::IsWindowAppearing())
		{
			subfolders_read = false;
			fileSearchText[0] = '\0';
			select_back_history.clear();
			select_forward_history.clear();
			select_pathbox_text_mode = false;
			setCurrentFolderInput();
		}

		auto finalizeSelection = [&](const std::string& selection) {
			bool success = false;
			if (selectFile)
			{
				if (!selection.empty())
				{
					const std::string path = isAbsolutePath(selection)
							? selection : hostfs::storage().getSubPath(select_current_directory, selection);
					// Browse all files. Apply the caller's format requirement equally to
					// typed paths and list selections, including double-clicks.
					if (!fileInputIsDirectory && !acceptsPickerFile(get_file_extension(path), selectExtension))
						error_message = T("Unsupported file type");
					else if (!fileInputIsDirectory)
						success = callback && callback(false, path);
				}
			}
			else
			{
				std::string path = select_current_directory;
				if (!selection.empty())
					path = isAbsolutePath(selection)
							? selection : hostfs::storage().getSubPath(select_current_directory, selection);
				success = callback && callback(false, path);
			}

#if defined(_WIN32) && !defined(TARGET_UWP)
			if (!success)
				MessageBeep(MB_ICONERROR);
#endif
			if (success)
			{
				subfolders_read = false;
				ImGui::CloseCurrentPopup();
			}
		};

		if (!subfolders_read)
		{
			subfolders.clear();
            folderFiles.clear();
			error_message.clear();

			try {
				for (auto& entry : hostfs::storage().listContent(select_current_directory))
				{
					if (entry.isDirectory)
						subfolders.push_back(std::move(entry));
					else
						folderFiles.push_back({ std::move(entry), {} });
				}
			} catch (const hostfs::StorageException& e) {
				error_message = e.what();
			}

			std::sort(subfolders.begin(), subfolders.end());
			std::sort(folderFiles.begin(), folderFiles.end(), [](const PickerFile& a, const PickerFile& b) {
				return a.info < b.info;
			});
			subfolders_read = true;
		}
		if (prompt != nullptr) {
			ImguiStyleVar _(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.f, 0.5f)); // Left
			ImguiStyleVar _1(ImGuiStyleVar_DisabledAlpha, 1.0f);
			ImGui::BeginDisabled();
			ImGui::PushFont(nullptr, uiLargeFontSize());
			ImGui::ButtonEx(prompt, ImVec2(-1, 0));
			ImGui::PopFont();
			ImGui::EndDisabled();
		}
		auto matchesSearch = [](const std::string& name) {
			if (fileSearchText[0] == '\0')
				return true;

			std::string haystack = name;
			std::string needle = fileSearchText;
			std::transform(haystack.begin(), haystack.end(), haystack.begin(),
					[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			std::transform(needle.begin(), needle.end(), needle.begin(),
					[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return haystack.find(needle) != std::string::npos;
		};

		const bool showError = !error_message.empty();
		if (showError)
			ImGui::TextUnformatted(error_message.c_str());

		// POSIX allows '\' inside filenames, so only treat it as a separator when
		// the current build is targeting Windows paths.
		auto isPathSeparator = [](char c) {
#ifdef _WIN32
			return c == '/' || c == '\\';
#else
			return c == '/';
#endif
		};

		auto trimTrailingPathSeparators = [&](std::string path) {
			while (path.size() > 1 && isPathSeparator(path.back()))
				path.pop_back();
			return path;
		};

		auto findLastPathSeparator = [&](const std::string& path) {
			for (size_t i = path.size(); i-- > 0;)
				if (isPathSeparator(path[i]))
					return i;
			return std::string::npos;
		};

		auto getPathLeaf = [&](const std::string& path) {
			if (path.empty())
				return std::string("/");
			std::string normalized = trimTrailingPathSeparators(path);
			const size_t pos = findLastPathSeparator(normalized);
			if (pos == std::string::npos)
				return normalized;
			return normalized.substr(pos + 1);
		};

		auto getNavigationChain = [](const std::string& startPath) {
			std::vector<std::string> chain;
			if (startPath.empty())
				return chain;

			std::string cursor = startPath;
			for (int guard = 0; guard < 64 && !cursor.empty(); ++guard)
			{
				if (chain.empty() || chain.back() != cursor)
					chain.push_back(cursor);

				std::string parent = hostfs::storage().getParentPath(cursor);
				if (parent.empty() || parent == cursor)
					break;
				cursor = parent;
			}
			std::reverse(chain.begin(), chain.end());
			return chain;
		};

		auto normalizePathForCompare = [&](std::string path) {
			path = trimTrailingPathSeparators(std::move(path));
#ifdef _WIN32
			std::transform(path.begin(), path.end(), path.begin(),
					[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#endif
			return path;
		};

		auto isSamePath = [&](const std::string& lhs, const std::string& rhs) {
			return normalizePathForCompare(lhs) == normalizePathForCompare(rhs);
		};

		const float navSize = ImGui::GetFrameHeight();
		auto formatTimestamp = [](u64 updateTime) {
			if (updateTime == 0)
				return std::string("---");
			std::time_t rawTime = static_cast<std::time_t>(updateTime);
			std::tm timeInfo {};
#ifdef _WIN32
			if (localtime_s(&timeInfo, &rawTime) != 0)
				return std::string("---");
#else
			if (localtime_r(&rawTime, &timeInfo) == nullptr)
				return std::string("---");
#endif
			char buffer[32];
			std::strftime(buffer, sizeof(buffer), "%m/%d/%Y %H:%M", &timeInfo);
			return std::string(buffer);
		};

		auto FavoriteButton = [&](bool enabled) {
			if (!enabled)
			{
				ImGui::BeginDisabled(true);
				ImGui::PushFont(settingsIconFont);
				ImGui::Button(ICON_FA_STAR, ImVec2(navSize, navSize));
				ImGui::PopFont();
				ImGui::EndDisabled();
				return false;
			}
			ImGui::PushFont(settingsIconFont);
			const bool pressed = ImGui::Button(ICON_FA_STAR, ImVec2(navSize, navSize));
			ImGui::PopFont();
			return pressed;
		};

		auto PathBox = [&](bool* editMode) {
			if (*editMode)
			{
				const bool submitted = ImGui::InputTextEx("##pathbox", T("Path"), filePathText, sizeof(filePathText),
						ImVec2(-uiScaled(220), navSize), ImGuiInputTextFlags_EnterReturnsTrue);
#ifdef HOLLYCAST_TEST_HARNESS
				if (test_harness::ui::collectingInspection())
					test_harness::ui::annotateItem(test_harness::ui::lastItemId(), {{"semantic_id", "file_picker.path"},
						{"semantic_label", "Current directory path"}, {"kind", "text"}, {"value", filePathText},
						{"password", false}, {"read_only", false}});
#endif
				if (submitted)
				{
					navigateToDirectory(filePathText, true);
					*editMode = false;
				}
				else if (ImGui::IsItemDeactivated())
					*editMode = false;
				return;
			}

			ImGui::BeginChild("##pathbox", ImVec2(-uiScaled(220), navSize),
					ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
			{
				const std::vector<std::string> chain = getNavigationChain(select_current_directory);
				if (ImGui::SmallButton(T("This PC")))
					navigateToDirectory("", true);
				bool first = true;
				for (size_t i = 0; i < chain.size(); ++i)
				{
					const std::string leaf = chain[i] == "/" ? "/" : getPathLeaf(chain[i]);
					if (first)
					{
						ImGui::SameLine(0.0f, 2.0f);
						ImGui::Text(">");
						ImGui::SameLine(0.0f, 2.0f);
					}
					if (!first)
					{
						ImGui::SameLine(0.0f, 2.0f);
						ImGui::Text(">");
						ImGui::SameLine(0.0f, 2.0f);
					}
					first = false;

					if (ImGui::SmallButton(leaf.c_str()))
						navigateToDirectory(chain[i], true);
					if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
					{
						setPathText(chain[i]);
						fileInputIsDirectory = true;
						*editMode = true;
					}
				}
			}
			ImGui::EndChild();
		};

		auto drawBrowserItemLabel = [&](const char* icon, const std::string& name, const ImVec2& pos,
				bool disabled, float indent) {
			ImFont* iconFont = settingsIconFont != nullptr ? settingsIconFont : ImGui::GetFont();
			ImFont* textFont = ImGui::GetFont();
			ImGuiStyle& style = ImGui::GetStyle();
			const float textHeight = ImGui::GetTextLineHeight();
			const float iconSize = ImGui::GetFontSize();
			const float iconWidth = uiScaled(18.0f);
			const ImU32 color = ImGui::GetColorU32(disabled ? ImGuiCol_TextDisabled : ImGuiCol_Text);
			const float itemX = pos.x + style.FramePadding.x + indent;
			const ImVec2 iconPos(itemX, pos.y + style.FramePadding.y);
			const ImVec2 textPos(itemX + iconWidth, pos.y + style.FramePadding.y);

			ImGui::GetWindowDrawList()->AddText(iconFont, iconSize, iconPos, color, icon);
			ImGui::GetWindowDrawList()->AddText(textFont, textHeight, textPos, color, name.c_str());
		};

		auto FolderNode = [&](const hostfs::FileInfo& entry, bool inContentPane, int treeDepth) {
			const bool selected = inContentPane
					? fileInputIsDirectory && std::strcmp(fileInputText, entry.path.c_str()) == 0
					: isSamePath(select_current_directory, entry.path);
			const char* icon = selected ? ICON_FA_FOLDER_OPEN : ICON_FA_FOLDER;
			const ImVec2 rowSize(0.0f, ImGui::GetTextLineHeightWithSpacing());
			if (inContentPane)
				ImGui::TableNextRow();
			if (inContentPane)
				ImGui::TableSetColumnIndex(0);
			ImGui::PushID(entry.path.empty() ? entry.name.c_str() : entry.path.c_str());
			const ImVec2 rowPos = ImGui::GetCursorScreenPos();
			if (ImGui::Selectable("##folder", selected,
					inContentPane
							? (ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick)
							: 0,
					rowSize))
			{
				setInputText(entry.path);
				fileInputIsDirectory = true;
				if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
					navigateToDirectory(entry.path, true);
				else if (!inContentPane)
					navigateToDirectory(entry.path, true);
			}
#ifdef HOLLYCAST_TEST_HARNESS
			if (test_harness::ui::collectingInspection())
				test_harness::ui::annotateItem(test_harness::ui::lastItemId(), {{"semantic_id", "file_picker.folder:" + entry.path},
					{"semantic_label", entry.name}, {"kind", "folder"}, {"value", entry.path}});
#endif
			drawBrowserItemLabel(icon, entry.name, rowPos, false,
					inContentPane ? 0.0f : uiScaled(14.0f) * treeDepth);
			ImGui::PopID();
			if (inContentPane)
			{
				ImGui::TableSetColumnIndex(1);
				ImGui::TextUnformatted(formatTimestamp(entry.updateTime).c_str());

				ImGui::TableSetColumnIndex(2);
				ImGui::TextUnformatted("");
			}
		};

		auto FileNode = [&](const hostfs::FileInfo& entry) {
			const bool selected = !fileInputIsDirectory && std::strcmp(fileInputText, entry.name.c_str()) == 0;
			const ImVec2 rowSize(0.0f, ImGui::GetTextLineHeightWithSpacing());
			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			ImGui::PushID(entry.name.c_str());
			const ImVec2 rowPos = ImGui::GetCursorScreenPos();
			if (ImGui::Selectable("##file", selected,
					ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick,
					rowSize))
			{
				setInputText(entry.name);
				fileInputIsDirectory = false;
				if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
					finalizeSelection(entry.name);
			}
#ifdef HOLLYCAST_TEST_HARNESS
			if (test_harness::ui::collectingInspection())
				test_harness::ui::annotateItem(test_harness::ui::lastItemId(), {{"semantic_id", "file_picker.file:" + entry.path},
					{"semantic_label", entry.name}, {"kind", "file"}, {"value", entry.path}});
#endif
			drawBrowserItemLabel(ICON_FA_FILE, entry.name, rowPos, false, 0.0f);
			ImGui::PopID();
		};

		ImGui::Separator();
		ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
		const bool canGoBack = !select_back_history.empty();
		if (!canGoBack)
			ImGui::BeginDisabled(true);
		if (ImGui::ArrowButton("##back", ImGuiDir_Left) && canGoBack)
		{
			select_forward_history.push_back(select_current_directory);
			const std::string path = select_back_history.back();
			select_back_history.pop_back();
			navigateToDirectory(path, false);
		}
		if (!canGoBack)
			ImGui::EndDisabled();
		ImGui::SameLine();
		const bool canGoForward = !select_forward_history.empty();
		if (!canGoForward)
			ImGui::BeginDisabled(true);
		if (ImGui::ArrowButton("##forward", ImGuiDir_Right) && canGoForward)
		{
			select_back_history.push_back(select_current_directory);
			const std::string path = select_forward_history.back();
			select_forward_history.pop_back();
			navigateToDirectory(path, false);
		}
		if (!canGoForward)
			ImGui::EndDisabled();
		ImGui::SameLine();
		if (ImGui::ArrowButton("##up", ImGuiDir_Up)
				&& !select_current_directory.empty() && select_current_directory != "/")
		{
			std::string parent = hostfs::storage().getParentPath(select_current_directory);
			if (parent == select_current_directory)
				parent.clear();
			navigateToDirectory(parent, true);
		}
		ImGui::SameLine();
		PathBox(&select_pathbox_text_mode);
		ImGui::SameLine();
		FavoriteButton(false);
		ImGui::SameLine();
		if (ImGui::InputTextEx("##searchTB", T("Search"), fileSearchText, sizeof(fileSearchText),
				ImVec2(-FLT_MIN, navSize), 0))
		{
		}
#ifdef HOLLYCAST_TEST_HARNESS
		if (test_harness::ui::collectingInspection())
			test_harness::ui::annotateItem(test_harness::ui::lastItemId(), {{"semantic_id", "file_picker.search"},
				{"semantic_label", "Search files"}, {"kind", "text"}, {"value", fileSearchText},
				{"password", false}, {"read_only", false}});
#endif
		ImGui::Separator();

		const ImGuiStyle& style = ImGui::GetStyle();
		const float bottomControlsHeight = ImGui::GetFrameHeightWithSpacing() * 2.0f
				+ style.ItemSpacing.y * 2.0f
				+ style.WindowPadding.y;
		const float browserHeight = std::max(uiScaled(120.0f),
				ImGui::GetContentRegionAvail().y - bottomControlsHeight);
		ImGui::BeginChild("##file_browser_region", ImVec2(0, browserHeight),
				ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
		if (ImGui::BeginTable("##file_dialog_layout", 2, ImGuiTableFlags_Resizable, ImVec2(0, 0)))
		{
			ImGui::TableSetupColumn("##tree", ImGuiTableColumnFlags_WidthFixed, uiScaled(170));
			ImGui::TableSetupColumn("##content", ImGuiTableColumnFlags_WidthStretch);
			ImGui::TableNextRow();

			ImGui::TableSetColumnIndex(0);
			ImGui::BeginChild("##treeContainer", ImVec2(0, 0),
					ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_DragScrolling);
			{
				ImguiStyleVar _(ImGuiStyleVar_ItemSpacing, ScaledVec2(8, 8));
				ImGui::TextDisabled("%s", T("Folders"));
				ImGui::Separator();

				hostfs::FileInfo rootEntry;
				rootEntry.name = T("This device");
				rootEntry.path = "";
				FolderNode(rootEntry, false, 0);

				std::vector<hostfs::FileInfo> roots;
				try {
					roots = hostfs::storage().listContent("");
					std::sort(roots.begin(), roots.end());
				} catch (const hostfs::StorageException&) {
				}

				const std::vector<std::string> navigationChain = getNavigationChain(select_current_directory);
				const std::string activeRoot = navigationChain.empty() ? std::string() : navigationChain.front();
				for (const auto& root : roots)
				{
					if (!root.isDirectory || !matchesSearch(root.name))
						continue;
					FolderNode(root, false, 1);

					if (!activeRoot.empty() && isSamePath(root.path, activeRoot))
					{
						for (size_t i = 1; i < navigationChain.size(); ++i)
						{
							const std::string& path = navigationChain[i];
							const std::string leafName = getPathLeaf(path);
							const std::string label = leafName.empty() ? path : leafName;
							hostfs::FileInfo breadcrumb;
							breadcrumb.name = label;
							breadcrumb.path = path;
							FolderNode(breadcrumb, false, static_cast<int>(i + 1));
						}
						for (const auto& entry : subfolders)
						{
							if (!matchesSearch(entry.name))
								continue;

							FolderNode(entry, false, static_cast<int>(navigationChain.size() + 1));
						}
					}
				}

				if (roots.empty())
				{
					for (const auto& entry : subfolders)
					{
						if (!matchesSearch(entry.name))
							continue;

						FolderNode(entry, false, 1);
					}
				}
				scrollWhenDraggingOnVoid();
				windowDragScroll();
			}
			ImGui::EndChild();

			ImGui::TableSetColumnIndex(1);
			ImGui::BeginChild("##contentContainer", ImVec2(0, 0),
					ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_DragScrolling);
			{
				if (ImGui::BeginTable("##contentTable", 3,
						ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_ScrollY))
				{
					ImGui::TableSetupColumn(T("Name"), ImGuiTableColumnFlags_WidthStretch);
					ImGui::TableSetupColumn(T("Date modified"), ImGuiTableColumnFlags_WidthFixed, uiScaled(170));
					ImGui::TableSetupColumn(T("Size"), ImGuiTableColumnFlags_WidthFixed, uiScaled(95));
					ImGui::TableHeadersRow();

					for (const auto& entry : subfolders)
					{
						if (!matchesSearch(entry.name))
							continue;
						FolderNode(entry, true, 0);
					}

					for (auto& file : folderFiles)
					{
						auto& entry = file.info;
						if (!matchesSearch(entry.name))
							continue;
						if (selectFile)
							FileNode(entry);
						else {
							ImGui::TableNextRow();
							ImGui::TableSetColumnIndex(0);
							drawBrowserItemLabel(ICON_FA_FILE, entry.name, ImGui::GetCursorScreenPos(), true, 0.0f);
							ImGui::Dummy(ImVec2(1.0f, ImGui::GetTextLineHeightWithSpacing()));
						}
						if (!ImGui::IsItemVisible())
							continue;
						file.loadMetadata();
						ImGui::TableSetColumnIndex(1);
						ImGui::TextUnformatted(formatTimestamp(entry.updateTime).c_str());
						ImGui::TableSetColumnIndex(2);
						ImGui::TextUnformatted(file.sizeText.c_str());
					}

					ImGui::EndTable();
				}
				scrollWhenDraggingOnVoid();
				windowDragScroll();
			}
			ImGui::EndChild();
			ImGui::EndTable();
		}
		ImGui::EndChild();
		ImGui::TextUnformatted(selectFile ? T("File name:") : T("Folder:"));
		ImGui::SameLine();
		const bool inputSubmitted = ImGui::InputTextEx("##file_input", T("Filename"), fileInputText, sizeof(fileInputText),
				ImVec2(-FLT_MIN, 0),
				ImGuiInputTextFlags_EnterReturnsTrue);
#ifdef HOLLYCAST_TEST_HARNESS
		if (test_harness::ui::collectingInspection())
			test_harness::ui::annotateItem(test_harness::ui::lastItemId(), {{"semantic_id", "file_picker.selection"},
				{"semantic_label", selectFile ? "File name" : "Folder"}, {"kind", "text"}, {"value", fileInputText},
				{"password", false}, {"read_only", false}});
#endif
		if (ImGui::IsItemEdited())
			fileInputIsDirectory = false;
		if (inputSubmitted)
			finalizeSelection(fileInputText);
		const float buttonWidth = std::max(ImGui::CalcTextSize(T("Open")).x, ImGui::CalcTextSize(T("Back")).x)
				+ ImGui::GetStyle().FramePadding.x * 2.f + uiScaled(32.f);
		const float ok_cancel_width = buttonWidth * 2.f + ImGui::GetStyle().ItemSpacing.x;
		ImGui::SetCursorPosX(ImGui::GetWindowWidth() - ok_cancel_width);
		if (ImGui::Button(T("Open"),
				ImVec2(buttonWidth, 0.0f)))
		{
			finalizeSelection(fileInputText);
		}
		ImGui::SameLine();
		if (ImGui::Button(T("Back"), ImVec2(-FLT_MIN, 0.0f)))
		{
			subfolders_read = false;
			if (callback)
				callback(true, "");
			ImGui::CloseCurrentPopup();
		}
		error_popup();
		ImGui::PopStyleColor();
		ImGui::EndPopup();
	}
}

StoragePopupResult select_storage_popup(bool isDirectory, bool writeAccess, const std::string& description,
		const StringCallback& callback, const std::string& mimeType)
{
	{
		std::lock_guard<std::mutex> lock(g_storageCallbackMutex);
		if (g_storageCallback)
			return StoragePopupResult::CallbackAlreadySet;
		g_storageCallback = callback;
	}

	const bool supported = hostfs::addStorage(isDirectory, writeAccess, description, &storage_popup_callback, mimeType);
	if (!supported)
	{
		std::lock_guard<std::mutex> lock(g_storageCallbackMutex);
		g_storageCallback = {};
	}
	return supported ? StoragePopupResult::Supported : StoragePopupResult::Unsupported;
}

// See https://github.com/ocornut/imgui/issues/3379
void scrollWhenDraggingOnVoid(ImGuiMouseButton mouse_button)
{
	ImGuiContext& g = *ImGui::GetCurrentContext();
	if (gui_state == GuiState::Settings && g.IO.MouseSource == ImGuiMouseSource_TouchScreen)
		return;
	ImGuiWindow* window = g.CurrentWindow;
	while (window != nullptr
			&& (window->Flags & ImGuiWindowFlags_ChildWindow)
			&& !(window->Flags & ImGuiWindowFlags_DragScrolling)
			&& window->ScrollMax.x == 0.0f
			&& window->ScrollMax.y == 0.0f)
		window = window->ParentWindow;
	if (window == nullptr || !(window->Flags & ImGuiWindowFlags_DragScrolling))
		return;
	const ImGuiIO& io = ImGui::GetIO();
	if (io.MouseSource == ImGuiMouseSource_TouchScreen)
	{
		const ImGuiID gestureId = ImHashStr("##touchScrollGesture", 0, window->ID);
		const ImGuiID frameId = ImHashStr("##touchScrollFrame", 0, window->ID);
		if (window->StateStorage.GetInt(frameId) == g.FrameCount) return;
		int gesture = window->StateStorage.GetInt(gestureId);
		if (window->StateStorage.GetInt(frameId) != g.FrameCount - 1)
		{
			gesture = 0;
			window->DragScrolling = false;
			window->ScrollSpeed = ImVec2();
		}
		window->StateStorage.SetInt(frameId, g.FrameCount);
		if (ImGui::IsMouseClicked(mouse_button))
		{
			// Capture the innermost scrollable pane where the finger went down,
			// not whichever pane it crosses later. Popups keep their own input.
			ImGuiWindow* hovered = g.HoveredWindow;
			while (hovered != nullptr && hovered != window
					&& (!(hovered->Flags & ImGuiWindowFlags_DragScrolling) || hovered->ScrollMax.y == 0.f))
			{
				if (hovered->Flags & ImGuiWindowFlags_Popup) break;
				hovered = hovered->ParentWindow;
			}
			gesture = hovered == window && window->ScrollMax.y > 0.f ? 1 : 0;
			window->DragScrolling = false;
			window->ScrollSpeed = ImVec2();
		}
		if (gesture != 0 && ImGui::IsMouseDragging(mouse_button, io.MouseDragThreshold))
		{
			// Keep scrollbar dragging intact. Content drags instead take ownership
			// before widgets run, so releasing a swipe cannot activate a game/button.
			if (g.ActiveId == ImGui::GetWindowScrollbarID(window, ImGuiAxis_Y)
					|| g.ActiveId == ImGui::GetWindowScrollbarID(window, ImGuiAxis_X))
				gesture = 0;
			else
			{
				gesture = 2;
				window->DragScrolling = true;
				ImGui::SetActiveID(gestureId, window);
				g.ActiveIdMouseButton = mouse_button;
			}
		}
		if (gesture == 2)
			ImGui::KeepAliveID(gestureId);
		if (!io.MouseDown[mouse_button])
		{
			if (g.ActiveId == gestureId) ImGui::ClearActiveID();
			gesture = 0;
		}
		window->StateStorage.SetInt(gestureId, gesture);
		return;
	}
    bool hovered = false;
    bool held = false;
    ImGuiButtonFlags button_flags = (mouse_button == ImGuiMouseButton_Left) ? ImGuiButtonFlags_MouseButtonLeft
    		: (mouse_button == ImGuiMouseButton_Right) ? ImGuiButtonFlags_MouseButtonRight : ImGuiButtonFlags_MouseButtonMiddle;
    // If nothing hovered so far in the frame (not same as IsAnyItemHovered()!) or item is disabled
	if (g.HoveredId == 0 || g.HoveredIdIsDisabled)
    {
    	bool hoveredAllowOverlap = g.HoveredIdAllowOverlap;
    	g.HoveredIdAllowOverlap = true;
    	ImGuiID overlayId = window->GetID("##scrolldraggingoverlay");
    	ImGui::ButtonBehavior(window->Rect(), overlayId, &hovered, &held, button_flags);
    	ImGui::KeepAliveID(overlayId);
    	g.HoveredIdAllowOverlap = hoveredAllowOverlap;
    }
    const ImVec2& delta = ImGui::GetIO().MouseDelta;
    if (held && delta != ImVec2())
    {
    	window->DragScrolling = true;
    	window->ScrollSpeed = delta;
    }
}

// Helper to display a little (?) mark which shows a tooltip when hovered.
void ShowHelpMarker(const char* desc)
{
    ImGui::TextDisabled("%s", T("(?)"));
    if (ImGui::IsItemHovered())
    {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 25.0f);
        ImGui::TextUnformatted(desc);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

template<bool PerGameOption>
bool OptionCheckbox(const char *name, config::Option<bool, PerGameOption>& option, const char *help)
{
	bool pressed;
	{
		DisabledScope scope(option.isReadOnly());

		bool b = option;
		pressed = ImGui::Checkbox(name, &b);
		if (pressed)
			option.set(b);
	}
	if (help != nullptr)
	{
		ImGui::SameLine();
		ShowHelpMarker(help);
	}
	return pressed;
}
template bool OptionCheckbox(const char *name, config::Option<bool, true>& option, const char *help);
template bool OptionCheckbox(const char *name, config::Option<bool, false>& option, const char *help);

template<bool PerGameOption>
bool OptionSlider(const char *name, config::Option<int, PerGameOption>& option, int min, int max, const char *help, const char *format)
{
	bool valueChanged;
	{
		DisabledScope scope(option.isReadOnly());

		int v = option;
		valueChanged = ImGui::SliderInt(name, &v, min, max, format);
		if (valueChanged)
			option.set(v);
	}
	if (help != nullptr)
	{
		ImGui::SameLine();
		ShowHelpMarker(help);
	}
	return valueChanged;
}
template bool OptionSlider(const char *name, config::Option<int, true>& option, int min, int max, const char *help, const char *format);
template bool OptionSlider(const char *name, config::Option<int, false>& option, int min, int max, const char *help, const char *format);

bool OptionArrowButtons(const char *name, config::Option<int>& option, int min, int max, const char *help, const char *format)
{
	const float innerSpacing = ImGui::GetStyle().ItemInnerSpacing.x;
	const std::string id = "##" + std::string(name);
	{
		ImguiStyleVar _(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.f, 0.5f)); // Left
		ImguiStyleColor _1(ImGuiCol_Button, ImGui::GetStyle().Colors[ImGuiCol_FrameBg]);
		const float width = ImGui::CalcItemWidth() - innerSpacing * 2.0f - ImGui::GetFrameHeight() * 2.0f;
		ImguiStyleVar _2(ImGuiStyleVar_DisabledAlpha, 1.0f);
		ImGui::BeginDisabled();
		std::string value = strprintf(format, (int)option);
		ImGui::ButtonEx((value + id).c_str(), ImVec2(width, 0));
		ImGui::EndDisabled();
	}

	ImGui::SameLine(0.0f, innerSpacing);
	ImGui::PushButtonRepeat(true);
	bool valueChanged = false;
	{
		DisabledScope scope(option.isReadOnly());

		if (ImGui::ArrowButton((id + "left").c_str(), ImGuiDir_Left)) { option.set(std::max(min, option - 1)); valueChanged = true; }
		ImGui::SameLine(0.0f, innerSpacing);
		if (ImGui::ArrowButton((id + "right").c_str(), ImGuiDir_Right)) { option.set(std::min(max, option + 1)); valueChanged = true; }
	}
	ImGui::PopButtonRepeat();
	ImGui::SameLine(0.0f, innerSpacing);
	ImGui::Text("%s", name);
	if (help != nullptr)
	{
		ImGui::SameLine();
		ShowHelpMarker(help);
	}
	return valueChanged;
}

template<typename T>
bool OptionRadioButton(const char *name, config::Option<T>& option, T value, const char *help)
{
	bool pressed;
	{
		DisabledScope scope(option.isReadOnly());

		int v = (int)option;
		pressed = ImGui::RadioButton(name, &v, (int)value);
		if (pressed)
			option.set((T)v);
	}
	if (help != nullptr)
	{
		ImGui::SameLine();
		ShowHelpMarker(help);
	}
	return pressed;
}
template bool OptionRadioButton<bool>(const char *name, config::Option<bool>& option, bool value, const char *help);
template bool OptionRadioButton<int>(const char *name, config::Option<int>& option, int value, const char *help);

template<bool PerGameOption>
void OptionComboBox(const char *name, config::Option<int, PerGameOption>& option, const char *values[], int count,
			const char *help)
{
	{
		DisabledScope scope(option.isReadOnly());

		const char *value = option >= 0 && option < count ? values[option] : "?";
		if (ImGui::BeginCombo(name, value, ImGuiComboFlags_None))
		{
			for (int i = 0; i < count; i++)
			{
				bool is_selected = option == i;
				if (ImGui::Selectable(values[i], &is_selected))
					option = i;
				if (is_selected)
					ImGui::SetItemDefaultFocus();
			}
			ImGui::EndCombo();
		}
	}
	if (help != nullptr)
	{
		ImGui::SameLine();
		ShowHelpMarker(help);
	}
}

// Explicit template instantiations
template void OptionComboBox<true>(const char *name, config::Option<int, true>& option, const char *values[], int count, const char *help);
template void OptionComboBox<false>(const char *name, config::Option<int, false>& option, const char *values[], int count, const char *help);

bool SettingsRow(const char* label, const char* currentValue, const char* helpText)
{
	ImGui::TableNextRow();
	ImGui::TableSetColumnIndex(0);

	// Create selectable that spans both columns (full row is clickable)
	std::string selectableId = std::string("##row_") + label;
	bool clicked = ImGui::Selectable(selectableId.c_str(), false,
	                                 ImGuiSelectableFlags_SpanAllColumns |
	                                 ImGuiSelectableFlags_AllowOverlap);

	// Calculate position for label (left column)
	ImVec2 cursorPos = ImGui::GetCursorScreenPos();
	float labelX = cursorPos.x + ImGui::GetStyle().CellPadding.x;
	float labelY = cursorPos.y + ImGui::GetStyle().FramePadding.y;

	// Draw label
	ImGui::SetCursorScreenPos(ImVec2(labelX, labelY));
	ImGui::TextUnformatted(label);

	// Calculate position for value (right column)
	float valueX = cursorPos.x + ImGui::GetColumnWidth(0) + ImGui::GetStyle().CellPadding.x * 2.0f;
	float valueY = cursorPos.y + ImGui::GetStyle().FramePadding.y;

	// Draw current value
	ImGui::SetCursorScreenPos(ImVec2(valueX, valueY));
	ImGui::TextUnformatted(currentValue);

	// Help marker
	if (helpText != nullptr)
	{
		float valueWidth = ImGui::CalcTextSize(currentValue).x;
		ImGui::SetCursorScreenPos(ImVec2(valueX + valueWidth + ImGui::GetStyle().ItemSpacing.x, valueY));
		ShowHelpMarker(helpText);
	}

	return clicked;
}

int SelectionPopup(const char* popupId, const char* title, const char* options[], int optionCount, int currentSelection)
{
	int selectedIndex = -1;

	if (!ImGui::IsPopupOpen(popupId))
		return -1;

	// Center the popup
	centerNextWindow();

	// Set popup size (auto width, constrained height)
	float maxWidth = ImGui::GetIO().DisplaySize.x * 0.8f;
	float maxHeight = ImGui::GetIO().DisplaySize.y * 0.6f;
	ImGui::SetNextWindowSize(ImVec2(maxWidth, 0), ImGuiCond_FirstUseEver);
	ImGui::SetNextWindowSizeConstraints(ImVec2(200, 0), ImVec2(maxWidth, maxHeight));

	ImGuiWindowFlags windowFlags = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
								   ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;

	if (ImGui::BeginPopupModal(popupId, nullptr, windowFlags))
	{
		// Title
		if (title != nullptr)
		{
			ImGui::TextUnformatted(title);
			ImGui::Separator();
			ImGui::Spacing();
		}

		// Options list
		for (int i = 0; i < optionCount; i++)
		{
			bool isSelected = (i == currentSelection);
			if (ImGui::Selectable(options[i], isSelected, ImGuiSelectableFlags_DontClosePopups))
			{
				selectedIndex = i;
				ImGui::CloseCurrentPopup();
			}
			if (isSelected)
				ImGui::SetItemDefaultFocus();
		}

		// Close on Escape or click outside
		if (ImGui::IsKeyPressed(ImGuiKey_Escape)
			|| (ImGui::IsMouseClicked(ImGuiMouseButton_Left)
				&& !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow)))
		{
			ImGui::CloseCurrentPopup();
		}

		ImGui::EndPopup();
	}

	return selectedIndex;
}

void fullScreenWindow(bool modal)
{
	if (!modal)
	{
		ImguiStyleVar _(ImGuiStyleVar_WindowRounding, 0);
		ImguiStyleVar _1(ImGuiStyleVar_WindowBorderSize, 0);

		if (insetLeft > 0)
		{
			ImGui::SetNextWindowPos(ImVec2(0, 0));
			ImGui::SetNextWindowSize(ImVec2(insetLeft, ImGui::GetIO().DisplaySize.y));
			ImGui::Begin("##insetLeft", nullptr, ImGuiWindowFlags_NoDecoration);
			ImGui::End();
		}
		if (insetRight > 0)
		{
			ImGui::SetNextWindowPos(ImVec2(ImGui::GetIO().DisplaySize.x - insetRight, 0));
			ImGui::SetNextWindowSize(ImVec2(insetRight, ImGui::GetIO().DisplaySize.y));
			ImGui::Begin("##insetRight", nullptr, ImGuiWindowFlags_NoDecoration);
			ImGui::End();
		}
		if (insetTop > 0)
		{
			ImGui::SetNextWindowPos(ImVec2(0, 0));
			ImGui::SetNextWindowSize(ImVec2(ImGui::GetIO().DisplaySize.x, insetTop));
			ImGui::Begin("##insetTop", nullptr, ImGuiWindowFlags_NoDecoration);
			ImGui::End();
		}
		if (insetBottom > 0)
		{
			ImGui::SetNextWindowPos(ImVec2(0, ImGui::GetIO().DisplaySize.y - insetBottom));
			ImGui::SetNextWindowSize(ImVec2(ImGui::GetIO().DisplaySize.x, insetBottom));
			ImGui::Begin("##insetBottom", nullptr, ImGuiWindowFlags_NoDecoration);
			ImGui::End();
		}
	}
	// Position the main window below the menu bar only when it is actually visible.
	float menuBarHeight = GuiMenu::mainMenuBarHeight();
	ImGui::SetNextWindowPos(ImVec2(insetLeft, insetTop + menuBarHeight));
	ImGui::SetNextWindowSize(ImVec2(ImGui::GetIO().DisplaySize.x - insetLeft - insetRight, ImGui::GetIO().DisplaySize.y - insetTop - insetBottom - menuBarHeight));
}

static void computeScrollSpeed(float &v)
{
	constexpr float friction = 3.f;
	if (std::abs(v) > friction)
	{
		float sign = (v > 0.f) - (v < 0.f);
		v -= friction * sign;
	}
	else
	{
		v = 0.f;
	}
}

namespace {

struct SettingsTouchSample
{
	ImVec2 position;
	bool pressed;
};

struct SettingsTouchDragItem
{
	ImGuiID window;
	ImRect bounds;
};

std::mutex settingsTouchMutex;
std::vector<SettingsTouchSample> settingsTouchQueue;
std::vector<SettingsTouchDragItem> settingsTouchDragItems;
int settingsTouchDragFrame = -1;

} // namespace

void queueSettingsTouchSample(const ImVec2& position, bool pressed)
{
	std::lock_guard lock(settingsTouchMutex);
	settingsTouchQueue.push_back({position, pressed});
}

bool allowSettingsTouchDrag(bool changed, const ImRect* touchBounds)
{
	if (gui_state == GuiState::Settings && ImGui::IsItemVisible())
	{
		const ImGuiContext& context = *GImGui;
		if (settingsTouchDragFrame != context.FrameCount)
		{
			settingsTouchDragItems.clear();
			settingsTouchDragFrame = context.FrameCount;
		}
		ImRect bounds = touchBounds != nullptr ? *touchBounds : context.LastItemData.NavRect;
		bounds.ClipWith(context.CurrentWindow->ClipRect);
		settingsTouchDragItems.push_back({context.CurrentWindow->ID, bounds});
	}
	return changed;
}

bool handleSettingsTouchInput(const ImVec2& position, bool touchscreen)
{
	enum class Gesture { None, Pending, Scroll, Widget, Consumed };
	static Gesture gesture = Gesture::None;
	static ImGuiID scrollWindows[2] {};
	static ImGuiAxis axis = ImGuiAxis_Y;
	static bool draggable = false;
	static ImVec2 origin, previous;
	static float speed = 0.f;
	static ImU32 pendingRelease = 0;
	static std::vector<SettingsTouchSample> samples;
	{
		std::lock_guard lock(settingsTouchMutex);
		if (samples.empty())
			settingsTouchQueue.swap(samples);
		else
		{
			samples.insert(samples.end(), settingsTouchQueue.begin(), settingsTouchQueue.end());
			settingsTouchQueue.clear();
		}
	}
	if (gui_state != GuiState::Settings || !touchscreen)
	{
		samples.clear();
		gesture = Gesture::None;
		speed = 0.f;
		pendingRelease = 0;
		return false;
	}

	ImGuiContext& context = *GImGui;
	if (pendingRelease != 0)
	{
		// ImGui can spread a touch click across frames. Let its widget see
		// the release before another gesture moves that widget's window.
		if (std::any_of(context.InputEventsQueue.begin(), context.InputEventsQueue.end(),
				[](const ImGuiInputEvent& event) { return event.EventId == pendingRelease; }))
			return true;
		pendingRelease = 0;
	}
	ImGuiIO& io = context.IO;
	ImGuiID movedWindow = 0;
	ImGuiAxis movedAxis = ImGuiAxis_None;
	const auto scrollBy = [&](float delta) {
		ImGuiWindow* window = ImGui::FindWindowByID(scrollWindows[axis]);
		if (window == nullptr || !window->Active || !ImGui::IsWindowContentHoverable(window))
		{
			speed = 0.f;
			return;
		}
		const bool moved = movedWindow == window->ID && movedAxis == axis;
		const float offset = (moved ? window->ScrollTarget[axis] : window->Scroll[axis]) - delta;
		if (axis == ImGuiAxis_X)
			ImGui::SetScrollX(window, offset);
		else
			ImGui::SetScrollY(window, offset);
		movedWindow = window->ID;
		movedAxis = axis;
	};

	// Keep down, move and up in order even when they arrive within one render
	// frame. ImGui will deliver any resulting clicks across its own frames.
	const bool hadSamples = !samples.empty();
	size_t consumed = 0;
	while (consumed < samples.size())
	{
		const SettingsTouchSample& sample = samples[consumed++];
		const ImVec2 point = imguiDriver ? imguiDriver->mapPointerPosition(sample.position) : sample.position;
		const bool valid = point.x >= 0.f && point.y >= 0.f && point.x < io.DisplaySize.x && point.y < io.DisplaySize.y;
		if (sample.pressed && gesture == Gesture::None)
		{
			scrollWindows[ImGuiAxis_X] = scrollWindows[ImGuiAxis_Y] = 0;
			speed = 0.f;
			ImGuiWindow* hovered = nullptr;
			if (valid)
				ImGui::FindHoveredWindowEx(point, false, &hovered, nullptr);
			draggable = hovered != nullptr && settingsTouchDragFrame == context.FrameCount
					&& std::any_of(settingsTouchDragItems.begin(), settingsTouchDragItems.end(), [&](const SettingsTouchDragItem& item) {
						return item.window == hovered->ID && item.bounds.Contains(point);
					});
			for (ImGuiWindow* window = hovered; window != nullptr && window->Active
					&& ImGui::IsWindowContentHoverable(window); window = window->ParentWindow)
			{
				if (window->Flags & ImGuiWindowFlags_NoScrollWithMouse)
					break;
				// Direct scrollbar drags keep their usual widget behavior.
				if ((window->ScrollbarX && ImGui::GetWindowScrollbarRect(window, ImGuiAxis_X).Contains(point))
						|| (window->ScrollbarY && ImGui::GetWindowScrollbarRect(window, ImGuiAxis_Y).Contains(point)))
				{
					scrollWindows[ImGuiAxis_X] = scrollWindows[ImGuiAxis_Y] = 0;
					break;
				}
				if (scrollWindows[ImGuiAxis_X] == 0 && window->ScrollbarX && window->ScrollMax.x > 0.f)
					scrollWindows[ImGuiAxis_X] = window->ID;
				if (scrollWindows[ImGuiAxis_Y] == 0 && window->ScrollMax.y > 0.f)
					scrollWindows[ImGuiAxis_Y] = window->ID;
				if (window->Flags & ImGuiWindowFlags_Popup)
					break;
			}
			gesture = scrollWindows[ImGuiAxis_X] != 0 || scrollWindows[ImGuiAxis_Y] != 0 ? Gesture::Pending : Gesture::Widget;
			origin = previous = point;
		}

		if (gesture == Gesture::Pending && valid)
		{
			const ImVec2 distance = point - origin;
			if (distance != ImVec2() && ImLengthSqr(distance) >= io.MouseDragThreshold * io.MouseDragThreshold)
			{
				axis = std::abs(distance.x) > std::abs(distance.y) ? ImGuiAxis_X : ImGuiAxis_Y;
				if (axis == ImGuiAxis_X && draggable)
				{
					// Only a horizontal value control may replay the press as a drag.
					gesture = Gesture::Widget;
					io.AddMousePosEvent(origin.x, origin.y);
					io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
				}
				else
					gesture = scrollWindows[axis] != 0 ? Gesture::Scroll : Gesture::Consumed;
			}
		}

		if (gesture == Gesture::Scroll && valid)
		{
			const float delta = point[axis] - previous[axis];
			if (delta != 0.f)
			{
				speed = movedWindow == scrollWindows[axis] && movedAxis == axis ? speed + delta : delta;
				scrollBy(delta);
			}
			previous = point;
		}
		io.AddMousePosEvent(valid ? point.x : -FLT_MAX, valid ? point.y : -FLT_MAX);
		if (!sample.pressed && gesture == Gesture::Pending && valid)
			io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
		const ImU32 nextEvent = context.InputEventsNextEventId;
		io.AddMouseButtonEvent(ImGuiMouseButton_Left, sample.pressed && gesture == Gesture::Widget);
		if (!sample.pressed)
		{
			gesture = Gesture::None;
			if (context.InputEventsNextEventId != nextEvent)
			{
				pendingRelease = context.InputEventsNextEventId - 1;
				break;
			}
		}
	}
	samples.erase(samples.begin(), samples.begin() + consumed);
	if (!hadSamples)
	{
		io.AddMousePosEvent(position.x, position.y);
		if (gesture == Gesture::None)
		{
			if (context.NavMoveSubmitted || context.NavActivateId != 0)
				speed = 0.f;
			computeScrollSpeed(speed);
			if (speed != 0.f)
				scrollBy(speed);
		}
		else if (gesture == Gesture::Scroll)
			speed = 0.f;
	}
	return true;
}

void windowDragScroll(bool allowHorizontal)
{
	ImGuiWindow *window = ImGui::GetCurrentWindow();
	if (gui_state == GuiState::Settings && ImGui::GetIO().MouseSource == ImGuiMouseSource_TouchScreen)
	{
		window->DragScrolling = false;
		window->ScrollSpeed = ImVec2();
		return;
	}
	if (GImGui->NavMoveSubmitted || GImGui->NavActivateId != 0)
	{
		window->DragScrolling = false;
		window->ScrollSpeed = ImVec2();
	}
	if (!allowHorizontal)
	{
		// Settings rows are vertically paged. Keep a tiny layout overflow from
		// turning an Android swipe into an unintended horizontal pan.
		window->ScrollSpeed.x = 0.0f;
		if (window->Scroll.x != 0.0f)
			ImGui::SetScrollX(window, 0.0f);
	}
	if (window->DragScrolling)
	{
		if (!ImGui::GetIO().MouseDown[ImGuiMouseButton_Left])
		{
			if (allowHorizontal)
				computeScrollSpeed(window->ScrollSpeed.x);
			computeScrollSpeed(window->ScrollSpeed.y);
			if (window->ScrollSpeed == ImVec2())
			{
				window->DragScrolling = false;
				// FIXME we should really move the mouse off-screen after a touch up and this wouldn't be necessary
				// the only problem is tool tips
				gui_set_mouse_position(-1, -1, true);
			}
		}
		else
		{
			const bool touch = ImGui::GetIO().MouseSource == ImGuiMouseSource_TouchScreen;
			ImVec2 delta = touch ? ImGui::GetIO().MouseDelta : ImGui::GetMouseDragDelta(ImGuiMouseButton_Left);
			if (!touch && delta != ImVec2())
				ImGui::ResetMouseDragDelta();
			if (!allowHorizontal)
				delta.x = 0.0f;
			window->ScrollSpeed = delta;
		}
		if (window->DragScrolling)
		{
			if (allowHorizontal)
				ImGui::SetScrollX(window, window->Scroll.x - window->ScrollSpeed.x);
			ImGui::SetScrollY(window, window->Scroll.y - window->ScrollSpeed.y);
		}
	}
}

void scrollWindowFromTouch()
{
	if (ImGui::GetIO().MouseSource == ImGuiMouseSource_TouchScreen)
	{
		scrollWhenDraggingOnVoid();
		windowDragScroll(false);
	}
}

bool drawEmptyLibraryPrompt(bool hasContentPath, bool scanning)
{
	const char* label = !hasContentPath ? i18n::T("Your game list is empty")
			: scanning ? i18n::T("Scanning for games...") : i18n::T("No games found");
	const bool showAddFolder = !hasContentPath || !scanning;
	const char* button = i18n::T("Add Game Folder");
	const ImVec2 available = ImGui::GetContentRegionAvail(), origin = ImGui::GetCursorPos();
	const float preferredSize = uiLargeFontSize();
	const ImVec2 padding = ScaledVec2(20, 8);
	const ImVec2 labelSize = ImGui::GetFont()->CalcTextSizeA(preferredSize, FLT_MAX, 0, label);
	const ImVec2 buttonSize = showAddFolder
			? ImGui::GetFont()->CalcTextSizeA(preferredSize, FLT_MAX, 0, button) + padding * 2 : ImVec2();
	const float gap = std::max(ImGui::GetStyle().ItemSpacing.y, uiScaled(8));
	const float height = labelSize.y + (showAddFolder ? gap + buttonSize.y : 0.f);
	// Small game browsers (such as Pocket's VMU screen) use the same prompt,
	// scaled to their own viewport. No child panel obscures the theme artwork.
	const float scale = std::clamp(std::min(available.x / std::max(labelSize.x, buttonSize.x), available.y / height), 0.01f, 1.f);
	ImGui::PushFont(nullptr, preferredSize * scale);
	ImguiStyleVar framePadding(ImGuiStyleVar_FramePadding, padding * scale);
	ImguiID id("empty");
	const float top = origin.y + std::max(0.f, (available.y - height * scale) * 0.5f);
	ImGui::SetCursorPos(ImVec2(origin.x + std::max(0.f, (available.x - std::max(labelSize.x, buttonSize.x) * scale) * 0.5f), top));
	ImGui::BeginGroup();
	ImGui::SetCursorPos(ImVec2(origin.x + std::max(0.f, (available.x - labelSize.x * scale) * 0.5f), top));
	ImGui::TextUnformatted(label);
	bool addFolder = false;
	if (showAddFolder)
	{
		ImGui::SetCursorPos(ImVec2(origin.x + std::max(0.f, (available.x - buttonSize.x * scale) * 0.5f), top + (labelSize.y + gap) * scale));
		addFolder = ImGui::Button(button);
	}
	ImGui::EndGroup();
	ImGui::PopFont();
	return addFolder;
}

bool drawSetupThemePicker()
{
	const auto& catalog = themes::catalog();
	const char* original[] = {i18n::T("Original icon view"), i18n::T("Original list view")};
	const bool list = config::LibraryDisplayStyle.get() == static_cast<int>(config::LibraryDisplayStyleMode::List);
	const char* preview = original[list ? 1 : 0];
	for (const auto& entry : catalog)
		if (entry.id == config::CustomTheme.get() && entry.error.empty()) preview = entry.name.c_str();
	bool changed = false;
	ImGui::SetNextItemWidth(-FLT_MIN);
	if (ImGui::BeginCombo("##setup-library-theme", preview))
	{
		ImGui::GetCurrentWindow()->Flags |= ImGuiWindowFlags_DragScrolling;
		scrollWindowFromTouch();
		for (int i = 0; i < 2; ++i)
		{
			const bool selected = config::CustomTheme.get().empty() && list == (i == 1);
			if (ImGui::Selectable(original[i], selected) && !selected)
			{
				config::CustomTheme.get().clear();
				config::ThemeLayout.get().clear();
				config::LibraryDisplayStyle = i;
				changed = true;
			}
			if (selected) ImGui::SetItemDefaultFocus();
		}
		for (const auto& entry : catalog)
		{
			if (!entry.error.empty()) continue;
			const bool selected = config::CustomTheme.get() == entry.id;
			ImguiID id(entry.id);
			if (ImGui::Selectable(entry.name.c_str(), selected) && !selected)
			{
				config::CustomTheme = entry.id;
				config::ThemeLayout.get().clear();
				changed = true;
			}
			if (selected) ImGui::SetItemDefaultFocus();
		}
		ImGui::EndCombo();
	}
	return changed;
}

static void setUV(float ar, ImVec2& uv0, ImVec2& uv1)
{
	uv0 = { 0.f, 0.f };
	uv1 = { 1.f, 1.f };
	if (ar > 1)
	{
		uv0.y = -(ar - 1) / 2;
		uv1.y = 1 + (ar - 1) / 2;
	}
	else if (ar != 0)
	{
		ar = 1 / ar;
		uv0.x = -(ar - 1) / 2;
		uv1.x = 1 + (ar - 1) / 2;
	}
}

void ImguiTexture::draw(const ImVec2& size, const ImVec4& tint_col, const ImVec4& border_col)
{
	ImTextureID id = getId();
	if (id == ImTextureID{})
		ImGui::Dummy(size);
	else
	{
		const float ar = imguiDriver->getAspectRatio(id);
		ImVec2 drawSize(size);
		if (size.x == 0.f)
			drawSize.x = size.y * ar;
		else if (size.y == 0.f)
			drawSize.y = size.x / ar;
		ImVec2 uv0, uv1;
		setUV(ar / drawSize.x * drawSize.y, uv0, uv1);
		ImGui::Image(id, drawSize, uv0, uv1, tint_col, border_col);
	}
}

void ImguiTexture::draw(ImDrawList *drawList, const ImVec2& pos, const ImVec2& size, float alpha)
{
	ImTextureID id = getId();
	if (id == ImTextureID{})
		return;
	const float ar = imguiDriver->getAspectRatio(id);
	ImVec2 uv0, uv1;
	setUV(ar / size.x * size.y, uv0, uv1);
	u32 col = alphaOverride(0xffffff, alpha);
	drawList->AddImage(id, pos, pos + size, uv0, uv1, col);
}

void ImguiTexture::draw(ImDrawList *drawList, const ImVec2& pos, const ImVec2& size,
		const ImVec2& uv0, const ImVec2& uv1, const ImVec4& color)
{
	ImTextureID id = getId();
	if (id == ImTextureID{})
		return;
	u32 col = ImGui::ColorConvertFloat4ToU32(color);
	drawList->AddImage(id, pos, pos + size, uv0, uv1, col);
}

bool ImguiTexture::button(const char* str_id, const ImVec2& image_size, const std::string& title,
		const ImVec4& bg_col, const ImVec4& tint_col, float fallbackTitleSize, float rounding)
{
	ImTextureID id = getId();
	if (id == ImTextureID{})
	{
		if (fallbackTitleSize <= 0.0f || title.empty())
			return ImGui::Button(title.c_str(), image_size);

		ImGui::PushFont(nullptr, fallbackTitleSize);
		const bool pressed = ImGui::Button(str_id, image_size);
		const ImVec2 min = ImGui::GetItemRectMin() + ImGui::GetStyle().FramePadding;
		const ImVec2 max = ImGui::GetItemRectMax() - ImGui::GetStyle().FramePadding;
		const float wrapWidth = std::max(1.0f, max.x - min.x);
		const ImVec4 clipRect(min.x, min.y, max.x, max.y);
		ImFont *font = ImGui::GetFont();
		const float fontSize = ImGui::GetFontSize();
		const char *text = title.c_str();
		const char *textEnd = text + title.size();
		std::vector<std::pair<const char *, const char *>> lines;
		for (const char *line = text; line < textEnd; )
		{
			const char *lineEnd = font->CalcWordWrapPosition(fontSize, line, textEnd, wrapWidth);
			if (lineEnd == line)
				lineEnd = textEnd;
			lines.emplace_back(line, lineEnd);
			line = ImTextCalcWordWrapNextLineStart(lineEnd, textEnd);
		}

		const float lineHeight = ImGui::GetTextLineHeight();
		float y = min.y + std::max(0.0f, (max.y - min.y - lineHeight * lines.size()) * 0.5f);
		for (const auto& line : lines)
		{
			const float lineWidth = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, line.first, line.second).x;
			const ImVec2 textPos(min.x + std::max(0.0f, (max.x - min.x - lineWidth) * 0.5f), y);
			ImGui::GetWindowDrawList()->AddText(font, fontSize, textPos, ImGui::GetColorU32(ImGuiCol_Text),
					line.first, line.second, 0.0f, &clipRect);
			y += lineHeight;
			if (y > max.y)
				break;
		}
		ImGui::PopFont();
		return pressed;
	}
	else
	{
		const float ar = imguiDriver->getAspectRatio(id);
		const ImVec2 size = image_size - ImGui::GetStyle().FramePadding * 2;
		ImVec2 uv0, uv1;
		setUV(ar / size.x * size.y, uv0, uv1);
		if (rounding > 0.0f) {
			const bool pressed = ImGui::Button(str_id, image_size);
			const ImVec2 min = ImGui::GetItemRectMin() + ImGui::GetStyle().FramePadding;
			const ImVec2 max = ImGui::GetItemRectMax() - ImGui::GetStyle().FramePadding;
			const ImU32 tint = ImGui::ColorConvertFloat4ToU32(tint_col);
			ImGui::GetWindowDrawList()->AddImageRounded(id, min, max, uv0, uv1, tint, std::min(rounding, std::min(size.x, size.y) * 0.5f));
			return pressed;
		}
		return ImGui::ImageButton(str_id, id, size, uv0, uv1, bg_col, tint_col);
	}
}

static u8 *loadImage(const std::string& path, int& width, int& height, bool boundedImage = false)
{
	std::unique_ptr<hostfs::File> file(hostfs::storage().openFile(path, "rb"));
	if (file == nullptr)
		return nullptr;

	int channels;
	stbi_set_flip_vertically_on_load_thread(0);
	const s64 fileSize = file->size();
	if (fileSize <= 0 || fileSize > std::numeric_limits<int>::max()
			|| (boundedImage && fileSize > 16 * 1024 * 1024))
		return nullptr;
	std::vector<u8> data(fileSize);
	if (file->read(data.data(), 1, data.size()) != data.size())
		return nullptr;
	if (boundedImage) {
		int sourceWidth = 0, sourceHeight = 0, sourceChannels = 0;
		if (!stbi_info_from_memory(data.data(), (int)data.size(), &sourceWidth, &sourceHeight, &sourceChannels)
				|| sourceWidth <= 0 || sourceHeight <= 0 || sourceWidth > 4096 || sourceHeight > 4096
				|| (u64)sourceWidth * (u64)sourceHeight > 16 * 1024 * 1024)
			return nullptr;
	}
	return stbi_load_from_memory(data.data(), data.size(), &width, &height, &channels, STBI_rgb_alpha);
}

int ImguiFileTexture::textureLoadCount;

namespace {
struct ThemeImageFileStamp
{
	bool exists = false;
	size_t size = 0;
	u64 updateTime = 0;

	bool operator==(const ThemeImageFileStamp& other) const {
		return exists == other.exists && size == other.size && updateTime == other.updateTime;
	}
};

static std::map<std::string, ThemeImageFileStamp> failedThemeImages;
static std::map<std::string, float> fileImageAspects;
static constexpr size_t MaxFailedThemeImages = 64;

// Only one file read/decode can be outstanding. Fast scrolling therefore cannot
// queue the whole library or accumulate decoded images behind the render thread.
struct DecodedFileImage
{
	std::unique_ptr<u8, decltype(&free)> pixels{nullptr, free};
	std::string key;
	int width = 0, height = 0;
	u64 generation = 0;
	bool nearest = false;
	themes::PixelArt pixelArt;
};
static WorkerThread fileImageWorker{"LibraryImages"};
static std::future<DecodedFileImage> pendingFileImage;
static u64 fileImageGeneration = 0;
static bool invalidateFileTextures = false;
struct FileTextureUse
{
	size_t bytes;
	int frame;
};
static std::map<std::string, FileTextureUse> fileTextureUses;
static size_t fileTextureBytes = 0;
static constexpr size_t FileTextureBudget = 256 * 1024 * 1024;
static std::map<std::string, std::chrono::steady_clock::time_point> failedFileImages;

static void finishFileImage(int& loads)
{
	if (loads >= 5 || !pendingFileImage.valid()
			|| pendingFileImage.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
		return;
	++loads;
	DecodedFileImage image = pendingFileImage.get();
	if (image.generation != fileImageGeneration || !imguiDriver)
		return;
	if (!image.pixels)
	{
		// Retry transient/missing files, including artwork published by a scraper
		// after the first lookup. A failed cover must not starve the next request.
		if (failedFileImages.size() >= 128)
			failedFileImages.erase(failedFileImages.begin());
		failedFileImages[image.key] = std::chrono::steady_clock::now() + std::chrono::seconds(2);
		return;
	}
	ImTextureID id{};
	try {
		if (image.pixelArt.resolution > 0)
		{
			const auto pixels = themes::makePixelArtwork(image.pixels.get(), image.width, image.height, image.pixelArt);
			if (!pixels.pixels.empty())
			{
				image.width = pixels.width;
				image.height = pixels.height;
				id = imguiDriver->updateTextureAndAspectRatio(image.key, pixels.pixels.data(),
						image.width, image.height, image.pixelArt.levels <= 4);
			}
		}
		else
			id = imguiDriver->updateTextureAndAspectRatio(image.key, image.pixels.get(),
					image.width, image.height, image.nearest);
	} catch (...) {
		// A renderer resize can reject the upload; a subsequent lookup retries it.
	}
	if (id != ImTextureID{})
	{
		auto& use = fileTextureUses[image.key];
		fileTextureBytes -= use.bytes;
		use = {static_cast<size_t>(image.width) * image.height * 4, ImGui::GetFrameCount()};
		fileTextureBytes += use.bytes;
	}
}

struct DecodedThemeImage
{
	ThemeImageFileStamp stamp;
	int width = 0;
	int height = 0;
	std::vector<u8> pixels;
};
static std::map<std::string, DecodedThemeImage> decodedThemeImages;
static constexpr size_t MaxDecodedThemeImageBytes = 32 * 1024 * 1024;
static size_t decodedThemeImageBytes;

static void eraseDecodedThemeImage(std::map<std::string, DecodedThemeImage>::iterator image)
{
	decodedThemeImageBytes -= image->second.pixels.size();
	decodedThemeImages.erase(image);
}

static void cacheThemeImageFailure(const std::string& path, const ThemeImageFileStamp& stamp)
{
	if (failedThemeImages.size() >= MaxFailedThemeImages)
		failedThemeImages.erase(failedThemeImages.begin());
	failedThemeImages[path] = stamp;
}

static ThemeImageFileStamp themeImageFileStamp(const std::string& path)
{
	ThemeImageFileStamp stamp;
	stamp.exists = hostfs::storage().exists(path);
	if (stamp.exists) {
		try {
			const hostfs::FileInfo info = hostfs::storage().getFileInfo(path);
			stamp.size = info.size;
			stamp.updateTime = info.updateTime;
		} catch (...) {
			// A stat failure is still cached as an existing but unknown file.
		}
	}
	return stamp;
}
}

void ImguiFileTexture::invalidateFileImages()
{
	++fileImageGeneration;
	invalidateFileTextures = true;
	failedFileImages.clear();
	fileImageAspects.clear();
}

void ImguiFileTexture::stopImageLoader()
{
	fileImageWorker.stop();
	pendingFileImage = {};
	invalidateFileImages();
}

void ImguiFileTexture::resetLoadCount()
{
	textureLoadCount = 0;
	// Called after draw submission. Keep recent/visible textures even when their
	// working set exceeds the budget; evicting them would cause flicker and churn.
	const int frame = ImGui::GetFrameCount();
	if (invalidateFileTextures)
	{
		if (imguiDriver)
			for (const auto& image : fileTextureUses)
				imguiDriver->deleteTextureAndAspectRatio(image.first);
		fileTextureUses.clear();
		fileTextureBytes = 0;
		invalidateFileTextures = false;
	}
	while (!fileTextureUses.empty() && fileTextureBytes > FileTextureBudget)
	{
		auto oldest = std::min_element(fileTextureUses.begin(), fileTextureUses.end(),
				[](const auto& a, const auto& b) { return a.second.frame < b.second.frame; });
		if (oldest->second.frame >= frame - 2)
			break;
		if (imguiDriver)
			imguiDriver->deleteTextureAndAspectRatio(oldest->first);
		fileTextureBytes -= oldest->second.bytes;
		fileTextureUses.erase(oldest);
	}
}

void ImguiFileTexture::clearThemeImageFailures()
{
	failedThemeImages.clear();
	decodedThemeImages.clear();
	decodedThemeImageBytes = 0;
	fileImageAspects.clear();
}

float ImguiFileTexture::getAspectRatio() const
{
	if (path.empty())
		return 0.f;
	if (imguiDriver)
	{
		const ImTextureID id = imguiDriver->getTexture(path);
		if (id != ImTextureID{})
			return imguiDriver->getAspectRatio(id);
	}
	const auto cached = fileImageAspects.find(path);
	if (cached != fileImageAspects.end())
		return cached->second;
	std::unique_ptr<hostfs::File> file(hostfs::storage().openFile(path, "rb"));
	int width = 0, height = 0, channels;
	if (!file || !stbi_info_from_callbacks(&STBI::callbacks, file.get(), &width, &height, &channels)
			|| width <= 0 || height <= 0)
		return 0.f;
	// Successful headers share the texture cache's lifetime. Do not cache missing files:
	// a queued scrape may publish that path while the library is still open.
	const float aspect = static_cast<float>(width) / height;
	fileImageAspects.emplace(path, aspect);
	return aspect;
}

ImTextureID ImguiFileTexture::getId()
{
	if (path.empty() || !imguiDriver)
		return {};
	if (!themeAsset)
		finishFileImage(textureLoadCount);
	const std::string textureKey = pixelArt.resolution == 0 ? path : path + "#pixel-art/"
			+ std::to_string(pixelArt.resolution) + "/" + std::to_string(pixelArt.dark) + "/" + std::to_string(pixelArt.light)
			+ "/" + std::to_string(pixelArt.levels);
	ImTextureID id = imguiDriver->getTexture(textureKey);
	if (!themeAsset)
	{
		if (id != ImTextureID{})
		{
			const auto use = fileTextureUses.find(textureKey);
			if (use != fileTextureUses.end())
				use->second.frame = ImGui::GetFrameCount();
			return id;
		}
		const auto failed = failedFileImages.find(textureKey);
		if (failed != failedFileImages.end())
		{
			if (std::chrono::steady_clock::now() < failed->second)
				return {};
			failedFileImages.erase(failed);
		}
		if (!pendingFileImage.valid() && !invalidateFileTextures)
		{
			// Copy all inputs: the temporary ImguiFileTexture and renderer can be
			// destroyed while storage is busy. The worker never touches the GPU.
			pendingFileImage = fileImageWorker.runFuture([path = path, key = textureKey,
					bounded = boundedImage, nearest = nearestSampling, style = pixelArt,
					generation = fileImageGeneration] {
				DecodedFileImage image;
				image.key = key;
				image.generation = generation;
				image.nearest = nearest;
				image.pixelArt = style;
				try {
					image.pixels.reset(loadImage(path, image.width, image.height, bounded));
				} catch (const std::exception& e) {
					WARN_LOG(COMMON, "Cannot load library image %s: %s", path.c_str(), e.what());
				}
				return image;
			});
		}
		return {};
	}
	if (id == ImTextureID())
	{
		ThemeImageFileStamp fileStamp;
		if (themeAsset) {
			fileStamp = themeImageFileStamp(path);
			auto failure = failedThemeImages.find(path);
			if (failure != failedThemeImages.end()) {
				if (failure->second == fileStamp)
					return {};
				failedThemeImages.erase(failure);
			}
			auto decoded = decodedThemeImages.find(path);
			if (decoded != decodedThemeImages.end() && !(decoded->second.stamp == fileStamp)) {
				eraseDecodedThemeImage(decoded);
			}
		}
		constexpr int MaxTextureLoadsPerFrame = 5;
		if (textureLoadCount < MaxTextureLoadsPerFrame)
		{
			textureLoadCount++;
			int width = 0, height = 0;
			u8 *imgData = nullptr;
			std::map<std::string, DecodedThemeImage>::iterator decoded;
			if (themeAsset && (decoded = decodedThemeImages.find(path)) != decodedThemeImages.end()) {
				width = decoded->second.width;
				height = decoded->second.height;
				imgData = decoded->second.pixels.data();
			} else {
				imgData = loadImage(path, width, height, boundedImage);
			}
			if (imgData == nullptr)
			{
				// Only read/decode failures are stable enough to negative-cache.
				if (themeAsset)
					cacheThemeImageFailure(path, fileStamp);
			}
			else
			{
				const bool hasDecodedCache = themeAsset && decodedThemeImages.find(path) != decodedThemeImages.end();
				bool cachedNewDecode = false;
				if (themeAsset && !hasDecodedCache) {
					const size_t pixelBytes = (size_t)width * height * 4;
					if (pixelBytes <= MaxDecodedThemeImageBytes) {
						while (!decodedThemeImages.empty() && decodedThemeImageBytes + pixelBytes > MaxDecodedThemeImageBytes)
							eraseDecodedThemeImage(decodedThemeImages.begin());
						DecodedThemeImage image;
						image.stamp = fileStamp;
						image.width = width;
						image.height = height;
						image.pixels.assign(imgData, imgData + pixelBytes);
						free(imgData);
						// Keep decoded pixels across upload failures so a transient GPU error
						// does not force the theme file to be read and decoded every frame.
						auto inserted = decodedThemeImages.emplace(path, std::move(image));
						decodedThemeImageBytes += pixelBytes;
						decoded = inserted.first;
						imgData = decoded->second.pixels.data();
						cachedNewDecode = true;
					}
				}
				try {
					if (pixelArt.resolution > 0)
					{
						const auto pixels = themes::makePixelArtwork(imgData, width, height, pixelArt);
						if (!pixels.pixels.empty())
							id = imguiDriver->updateTextureAndAspectRatio(textureKey, pixels.pixels.data(), pixels.width, pixels.height, pixelArt.levels <= 4);
					}
					else
						id = imguiDriver->updateTextureAndAspectRatio(textureKey, imgData, width, height, nearestSampling);
				} catch (...) {
					// vulkan can throw during resizing
				}
				if (cachedNewDecode || hasDecodedCache) {
					if (id != ImTextureID())
						eraseDecodedThemeImage(decodedThemeImages.find(path));
				} else {
					free(imgData);
				}
			}
		}
	}
	return id;
}

StateScreenshot::StateScreenshot(const std::string& path)
	: pixels(nullptr, stbi_image_free)
{
	std::vector<u8> png;
	dc_getStateScreenshotForPath(path, png);
	int channels;
	// Validate the decoded size as well as the compressed size in the state header.
	if (png.empty() || !stbi_info_from_memory(png.data(), static_cast<int>(png.size()), &width, &height, &channels)
			|| width <= 0 || height <= 0 || width > 2048 || height > 2048 || width * height > 4'000'000)
		return;
	stbi_set_flip_vertically_on_load_thread(0);
	pixels.reset(stbi_load_from_memory(png.data(), static_cast<int>(png.size()), &width, &height, &channels, STBI_rgb_alpha));
}

void StateScreenshot::downsample(int maxWidth, int maxHeight)
{
	if (!pixels || maxWidth <= 0 || maxHeight <= 0 || (width <= maxWidth && height <= maxHeight))
		return;
	// Average each source rectangle. In row order the output always trails
	// the unread pixels, so no second image allocation is necessary.
	const double scale = std::min(double(maxWidth) / width, double(maxHeight) / height);
	const int w = std::max(1, static_cast<int>(width * scale + 0.5));
	const int h = std::max(1, static_cast<int>(height * scale + 0.5));
	u8 *out = pixels.get();
	for (int y = 0; y < h; ++y)
	{
		const int top = y * height / h;
		const int bottom = (y + 1) * height / h;
		for (int x = 0; x < w; ++x)
		{
			const int left = x * width / w;
			const int right = (x + 1) * width / w;
			unsigned sum[4] {};
			for (int row = top; row < bottom; ++row)
			{
				const u8 *src = pixels.get() + (row * width + left) * 4;
				for (int col = left; col < right; ++col)
					for (unsigned& value : sum)
						value += *src++;
			}
			const unsigned count = (bottom - top) * (right - left);
			for (unsigned value : sum)
				*out++ = (value + count / 2) / count;
		}
	}
	width = w;
	height = h;
}

static struct
{
	std::future<StateScreenshot> load;
	std::string path;
	u64 revision = 0;
	int lastMiss = -1;
} statePreview;

bool ImguiStateTexture::exists()
{
	std::string path = hostfs::getSavestatePath(slot, false);
	return hostfs::storage().exists(path);
}

ImTextureID ImguiStateTexture::getId()
{
	if (resolvedPath.empty())
		resolvedPath = hostfs::getSavestatePath(slot, false);
	const std::string& path = resolvedPath;
	if (const auto id = imguiDriver->getTexture(path))
		return id;
	const u64 revision = dc_getSavestateGeneration();
	const int frame = ImGui::GetFrameCount();
	if (statePreview.load.valid())
	{
		if (statePreview.load.wait_for(std::chrono::seconds::zero()) != std::future_status::ready)
			return {};
		auto image = statePreview.load.get();
		// The selected slot or the file itself may have changed during decoding.
		if (statePreview.path == path && statePreview.revision == revision)
		{
			if (!image.pixels)
				statePreview.lastMiss = frame;
			else
			{
				try {
					return imguiDriver->updateTextureAndAspectRatio(path, image.pixels.get(), image.width, image.height, nearestSampling);
				} catch (...) {
					// A transient renderer failure can be retried next frame.
				}
			}
			return {};
		}
	}
	if (statePreview.path == path && statePreview.revision == revision
			&& statePreview.lastMiss >= 0 && frame - statePreview.lastMiss <= 1 && frame >= statePreview.lastMiss)
	{
		statePreview.lastMiss = frame;
		return {};
	}
	statePreview.lastMiss = -1;
	statePreview.path = path;
	statePreview.revision = revision;
	statePreview.load = std::async(std::launch::async, [path] { return StateScreenshot(path); });
	return {};
}

void ImguiStateTexture::invalidate()
{
	const std::string path = hostfs::getSavestatePath(slot, false);
	if (statePreview.path == path)
		statePreview.path.clear();
	if (imguiDriver)
		imguiDriver->deleteTextureAndAspectRatio(path);
}

std::array<ImguiVmuTexture, 8> ImguiVmuTexture::Vmus { 0, 1, 2, 3, 4, 5, 6, 7 };
constexpr float VMU_WIDTH = 96.f;
constexpr float VMU_HEIGHT = 64.f;
constexpr float VMU_PADDING = 8.f;

ImTextureID ImguiVmuTexture::getId()
{
	if (!vmu_lcd_status[index])
		return {};
	if (idPath.empty())
		idPath = ":vmu:" + std::to_string(index);
	ImTextureID texid = imguiDriver->getTexture(idPath);
	if (texid == ImTextureID() || vmuLastChanged != ::vmuLastChanged[index])
	{
		try {
			texid = imguiDriver->updateTexture(idPath, (const u8 *)vmu_lcd_data[index], 48, 32, true);
			vmuLastChanged = ::vmuLastChanged[index];
		} catch (...) {
		}
	}
	return texid;
}

void ImguiVmuTexture::displayVmus(const ImVec2& pos)
{
	const ScaledVec2 size(VMU_WIDTH, VMU_HEIGHT);
	const float padding = uiScaled(VMU_PADDING);
	assert((ImGui::GetCurrentWindow()->Flags & ImGuiWindowFlags_ChildWindow) == 0);
	ImDrawList *dl = ImGui::GetWindowDrawList();
	ImVec2 cpos(pos + ScaledVec2(2.f, 0));	// 96 pixels wide + 2 * 2 -> 100
	for (int i = 0; i < 8; i++)
	{
		if (!vmu_lcd_status[i] || vmu_window::ownsScreen(i))
			continue;

		ImTextureID texid = Vmus[i].getId();
		if (texid == ImTextureID())
			continue;
		ImVec2 pos_b = cpos + size;
		dl->AddImage(texid, cpos, pos_b, ImVec2(0, 1), ImVec2(1, 0), 0x80ffffff);
		cpos.y += size.y + padding;
	}
}

void Toast::show(const std::string& title, const std::string& message, u32 durationMs)
{
	const u64 now = getTimeMs();
	std::lock_guard<std::mutex> _{mutex};
	// no start anim if still visible
	if (now > endTime + END_ANIM_TIME)
		startTime = getTimeMs();
	endTime = now + durationMs;
	this->title = title;
	this->message = message;
}

bool Toast::draw()
{
	const u64 now = getTimeMs();
	std::lock_guard<std::mutex> _{mutex};
	if (now > endTime + END_ANIM_TIME) {
		title.clear();
		message.clear();
	}
	if (title.empty() && message.empty())
		return false;
	float alpha = 1.f;
	if (now > endTime)
		// Fade out
		alpha = (std::cos((now - endTime) / (float)END_ANIM_TIME * (float)M_PI) + 1.f) / 2.f;

	const ImVec2 displaySize(ImGui::GetIO().DisplaySize);
	const float maxW = std::min(uiScaled(640.f), displaySize.x);
	ImFont *regularFont = ImGui::GetFont();
	const ImVec2 titleSize = title.empty() ? ImVec2()
			: ImGui::GetFont()->CalcTextSizeA(uiLargeFontSize(), FLT_MAX, maxW, &title.front(), &title.back() + 1);
	const float regularFontSize = ImGui::GetStyle().FontSizeBase;
	const ImVec2 msgSize = message.empty() ? ImVec2()
			: regularFont->CalcTextSizeA(regularFontSize, FLT_MAX, maxW, &message.front(), &message.back() + 1);
	const ScaledVec2 padding(5.f, 4.f);
	const ScaledVec2 spacing(0.f, 2.f);
	ImVec2 totalSize(std::max(titleSize.x, msgSize.x), titleSize.y + msgSize.y);
	totalSize += padding * 2.f + spacing * (float)(!title.empty() && !message.empty());

	ImVec2 pos(insetLeft, displaySize.y - totalSize.y);
	if (now - startTime < START_ANIM_TIME)
		// Slide up
		pos.y += totalSize.y * (std::cos((now - startTime) / (float)START_ANIM_TIME * (float)M_PI) + 1.f) / 2.f;
	ImDrawList *dl = ImGui::GetForegroundDrawList();
	const ImU32 bg_col = alphaOverride(ImGui::GetColorU32(ImGuiCol_WindowBg), alpha / 2.f);
	dl->AddRectFilled(pos, pos + totalSize, bg_col, 0.f);
	const ImU32 col = alphaOverride(ImGui::GetColorU32(ImGuiCol_Border), alpha);
	dl->AddRect(pos, pos + totalSize, col, 0.f);

	pos += padding;
	if (!title.empty())
	{
		const ImU32 col = alphaOverride(ImGui::GetColorU32(ImGuiCol_Text), alpha);
		dl->AddText(nullptr, uiLargeFontSize(), pos, col, &title.front(), &title.back() + 1, maxW);
		pos.y += spacing.y + titleSize.y;
	}
	if (!message.empty())
	{
		const ImU32 col = alphaOverride(0xFF00FFFF, alpha);	// yellow
		dl->AddText(regularFont, regularFontSize, pos, col, &message.front(), &message.back() + 1, maxW);
	}

	return true;
}

std::string middleEllipsis(const std::string& s, float width)
{
	if (width <= 0.0f)
		return {};
	if (ImGui::CalcTextSize(s.c_str()).x <= width)
		return s;

	char buf[5];
	ImTextCharToUtf8(buf, ImGui::GetFont()->EllipsisChar);
	const std::string ellipsis = buf;
	if (ImGui::CalcTextSize(ellipsis.c_str()).x > width)
		return {};

	std::string best = ellipsis;
	size_t low = 0;
	size_t high = s.size();
	while (low < high)
	{
		const size_t keptBytes = low + (high - low) / 2;
		size_t prefixEnd = (keptBytes + 1) / 2;
		size_t suffixBegin = s.size() - keptBytes / 2;
		// Truncation points must stay on UTF-8 boundaries for translated labels and paths.
		while (prefixEnd > 0 && (static_cast<unsigned char>(s[prefixEnd]) & 0xc0) == 0x80)
			--prefixEnd;
		while (suffixBegin < s.size() && (static_cast<unsigned char>(s[suffixBegin]) & 0xc0) == 0x80)
			++suffixBegin;
#ifdef IMGUI_ENABLE_HARFBUZZ
		// A valid UTF-8 boundary can still split a Devanagari vowel or conjunct.
		if (ImGuiTextShaper::NeedsShaping(s.data(), s.data() + s.size()))
		{
			prefixEnd = ImGuiTextShaper::ClusterBoundary(ImGui::GetFont(), ImGui::GetFontSize(), s.data(), s.data() + s.size(), s.data() + prefixEnd, false) - s.data();
			suffixBegin = ImGuiTextShaper::ClusterBoundary(ImGui::GetFont(), ImGui::GetFontSize(), s.data(), s.data() + s.size(), s.data() + suffixBegin, true) - s.data();
		}
#endif
		std::string candidate = s.substr(0, prefixEnd) + ellipsis + s.substr(suffixBegin);
		if (ImGui::CalcTextSize(candidate.c_str()).x <= width)
		{
			best.swap(candidate);
			low = keptBytes + 1;
		}
		else
			high = keptBytes;
	}
	return best;
}

bool beginFrame(const char *label, const ImVec2& size_arg, ImVec2 *out_size)
{
	using namespace ImGui;
    ImGuiContext& g = *GImGui;
    ImGuiWindow* window = GetCurrentWindow();
    if (window->SkipItems)
        return false;
    const ImGuiStyle& style = g.Style;
	const ImVec2 label_size = CalcTextSize(label, nullptr, true);
    ImVec2 size = ImTrunc(CalcItemSize(size_arg, CalcItemWidth(), GetTextLineHeightWithSpacing() * 7.25f + style.FramePadding.y * 2.0f));
    ImVec2 frame_size = ImVec2(size.x, ImMax(size.y, label_size.y));
    ImRect frame_bb(window->DC.CursorPos, window->DC.CursorPos + frame_size);
    ImRect bb(frame_bb.Min, frame_bb.Max + ImVec2(label_size.x > 0.0f ? style.ItemInnerSpacing.x + label_size.x : 0.0f, 0.0f));
    window->DC.CursorMaxPos = ImMax(window->DC.CursorMaxPos, bb.Max);

    BeginGroup();
    if (label_size.x > 0.0f)
    {
        ImVec2 label_pos = ImVec2(frame_bb.Max.x + style.ItemInnerSpacing.x, frame_bb.Min.y + style.FramePadding.y);
        RenderText(label_pos, label);
        window->DC.CursorMaxPos = ImMax(window->DC.CursorMaxPos, label_pos + label_size);
    }

    const ImU32 bg_col = GetColorU32(ImGuiCol_FrameBg);
    window->DrawList->AddRectFilled(frame_bb.Min, frame_bb.Max, bg_col, g.Style.FrameRounding, 0);
    window->DC.CursorPos += style.FramePadding;
    PushClipRect(frame_bb.Min + style.FramePadding, frame_bb.Max - style.FramePadding, false);
    if (out_size != nullptr)
    	*out_size = frame_size - style.FramePadding * 2.f;
    BeginGroup();

    return true;
}

void endFrame()
{
	using namespace ImGui;
	EndGroup();
	PopClipRect();
	EndGroup();
}

#ifdef __SWITCH__

static constexpr unsigned Flags_Multiline = 1 << 31;

bool switchEditText(char *value, size_t capacity, ImGuiInputTextFlags flags, bool multiline);

static int switchInputTextCallback(ImGuiInputTextCallbackData *data)
{
	if (data->EventFlag == ImGuiInputTextFlags_CallbackAlways && (data->Flags & ImGuiInputTextFlags_ReadOnly) == 0)
	{
		data->Buf[data->BufTextLen] = '\0';
		if (switchEditText(data->Buf, data->BufSize, data->Flags, (data->Flags & Flags_Multiline) != 0))
		{
			data->BufDirty = true;
			data->BufTextLen = strlen(data->Buf);
			ImGui::ClearActiveID();
			return 1;
		}
		ImGui::ClearActiveID();
	}
	return 0;
}
#endif

#ifdef HOLLYCAST_TEST_HARNESS
static void annotateHarnessTextInput(const char* label, const char* value, ImGuiInputTextFlags flags)
{
	if (!test_harness::ui::collectingInspection())
		return;
	const std::string rawLabel = label ? label : "";
	const std::size_t hiddenLabel = rawLabel.find("##");
	const std::string visibleLabel = rawLabel.substr(0, hiddenLabel);
	const bool password = (flags & ImGuiInputTextFlags_Password) != 0;
	test_harness::Json metadata = {{"semantic_id", "input." + rawLabel},
		{"semantic_label", visibleLabel}, {"kind", "text"}, {"password", password},
		{"read_only", (flags & ImGuiInputTextFlags_ReadOnly) != 0}};
	if (!password && value != nullptr)
	{
		const std::size_t valueLength = std::strlen(value);
		if (valueLength <= 1024)
			metadata["value"] = std::string(value, valueLength);
		else
			test_harness::ui::markTruncated();
	}
	test_harness::ui::annotateItem(test_harness::ui::lastItemId(), metadata);
}
#endif

bool InputText(const char *label, std::string *str, ImGuiInputTextFlags flags, ImGuiInputTextCallback callback, void* user_data)
{
#ifdef __SWITCH__
	if ((flags & ImGuiInputTextFlags_ReadOnly) == 0)
	{
		// TODO This doesn't handle growing the string capacity dynamically
		str->reserve(512);
		const bool changed = ImGui::InputText(label, str, flags | ImGuiInputTextFlags_CallbackAlways, switchInputTextCallback);
#ifdef HOLLYCAST_TEST_HARNESS
		annotateHarnessTextInput(label, str->c_str(), flags);
#endif
		return changed;
	}
#endif
	const bool changed = ImGui::InputText(label, str, flags, callback, user_data);
#ifdef HOLLYCAST_TEST_HARNESS
	annotateHarnessTextInput(label, str->c_str(), flags);
#endif
	return changed;
}

bool InputText(const char *label, char *str, size_t size, ImGuiInputTextFlags flags, ImGuiInputTextCallback callback, void* user_data)
{
#ifdef __SWITCH__
	if ((flags & ImGuiInputTextFlags_ReadOnly) == 0)
	{
		const bool changed = ImGui::InputText(label, str, size, flags | ImGuiInputTextFlags_CallbackAlways, switchInputTextCallback);
#ifdef HOLLYCAST_TEST_HARNESS
		annotateHarnessTextInput(label, str, flags);
#endif
		return changed;
	}
#endif
	const bool changed = ImGui::InputText(label, str, size, flags, callback, user_data);
#ifdef HOLLYCAST_TEST_HARNESS
	annotateHarnessTextInput(label, str, flags);
#endif
	return changed;
}

bool InputTextMultiline(const char* label, char* buf, size_t buf_size, const ImVec2& size, ImGuiInputTextFlags flags, ImGuiInputTextCallback callback, void* user_data)
{
#ifdef __SWITCH__
	if ((flags & ImGuiInputTextFlags_ReadOnly) == 0)
	{
		const bool changed = ImGui::InputTextMultiline(label, buf, buf_size, size, flags | ImGuiInputTextFlags_CallbackAlways | Flags_Multiline, switchInputTextCallback);
#ifdef HOLLYCAST_TEST_HARNESS
		annotateHarnessTextInput(label, buf, flags);
#endif
		return changed;
	}
#endif
	const bool changed = ImGui::InputTextMultiline(label, buf, buf_size, size, flags, callback, user_data);
#ifdef HOLLYCAST_TEST_HARNESS
	annotateHarnessTextInput(label, buf, flags);
#endif
	return changed;
}

// ============================================================================
// Phase 0 Widget Infrastructure Components
// ============================================================================

void SectionDivider(const char* text)
{
	ImGuiStyle& style = ImGui::GetStyle();

	ImGui::Spacing();
	ImGui::PushStyleColor(ImGuiCol_Separator, style.Colors[ImGuiCol_Border]);
	ImGui::Separator();
	ImGui::PopStyleColor();

	if (text != nullptr && text[0] != '\0')
	{
		ImGui::Spacing();
		ImGui::PushStyleColor(ImGuiCol_Text, style.Colors[ImGuiCol_Text]);
		ImGui::TextUnformatted(text);
		ImGui::PopStyleColor();
	}

	ImGui::Spacing();
}

void SectionHeaderWithIcon(const char* icon, const char* text)
{
	ImGui::Spacing();

	// Icon + text with highlighted color
	ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_ButtonHovered]);
	ImGui::PushFont(settingsIconFont);
	ImGui::Text("%s", icon);
	ImGui::PopFont();
	ImGui::SameLine();
	ImGui::Text("%s", text);
	ImGui::PopStyleColor();

	// Separator line
	ImGui::Separator();

	ImGui::Spacing();
}

void SettingIcon(const char* icon, const ImVec2& size)
{
	ImGuiStyle& style = ImGui::GetStyle();

	ImVec2 iconSize = size;
	if (iconSize.x <= 0 || iconSize.y <= 0)
		iconSize = ImVec2(settings.display.uiScale * 16, settings.display.uiScale * 16);

	const ImVec2 iconPos = ImGui::GetCursorScreenPos();
	ImFont* font = settingsIconFont != nullptr ? settingsIconFont : ImGui::GetFont();

	// FontAwesome glyphs do not always fit their box at every UI scale, so measure
	// and shrink only when needed before drawing the icon centered in the row slot.
	float fontSize = std::min(iconSize.x, iconSize.y);
	ImVec2 textSize = font->CalcTextSizeA(fontSize, FLT_MAX, -1.0f, icon);
	if (textSize.x > iconSize.x && textSize.x > 0.0f)
	{
		fontSize *= iconSize.x / textSize.x;
		textSize = font->CalcTextSizeA(fontSize, FLT_MAX, -1.0f, icon);
	}

	const ImVec2 textPos(
		iconPos.x + (iconSize.x - textSize.x) * 0.5f,
		iconPos.y + (iconSize.y - textSize.y) * 0.5f
	);
	ImGui::GetWindowDrawList()->AddText(
		font,
		fontSize,
		textPos,
		ImGui::ColorConvertFloat4ToU32(style.Colors[ImGuiCol_Text]),
		icon
	);
	ImGui::Dummy(iconSize);
}

void BeginSettingsRow(const SettingsRowParams& params)
{
	ImGui::BeginChild(params.label, ImVec2(0, params.minHeight > 0 ? params.minHeight : settings.display.uiScale * 48),
		ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoScrollbar);

	// Draw icon if provided
	if (params.icon != nullptr)
	{
		ImGui::PushFont(settingsIconFont);
		ImGui::Text("%s", params.icon);
		ImGui::PopFont();
		ImGui::SameLine(0, settings.display.uiScale * 12);
	}

	// Draw label (bold)
	ImGui::TextUnformatted(params.label);

	// Reserve space for control on right
	ImGui::SameLine(ImGui::GetContentRegionAvail().x - settings.display.uiScale * 100);
}

void EndSettingsRow()
{
	ImGui::EndChild();
	ImGui::Spacing();
}

bool ToggleSwitch(const char* label, bool* value, const char* helpText)
{
	ImGuiWindow* window = ImGui::GetCurrentWindow();
	if (window->SkipItems)
		return false;

	ImGuiContext& g = *GImGui;
	const ImGuiID id = window->GetID(label);

	const float height = settings.display.uiScale * 24;
	const float width = settings.display.uiScale * 48;
	const float radius = height * 0.5f;
	const ImVec2 pos = window->DC.CursorPos;
	const ImVec2 size(width, height);

	const ImRect bb(pos, ImVec2(pos.x + size.x, pos.y + size.y));
	ImGui::ItemSize(size, ImGui::GetStyle().FramePadding.y);
	if (!ImGui::ItemAdd(bb, id))
		return false;

	bool hovered, held;
	bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);

	if (pressed)
	{
		*value = !*value;
		return true;
	}

	// Animation
	float anim = 0;
	if (g.LastActiveId == id)
	{
		float t = ImMin((float)(g.Time - g.LastActiveIdTimer) / 0.15f, 1.0f);
		anim = *value ? t : (1.0f - t);
	}
	else
	{
		anim = *value ? 1.0f : 0.0f;
	}

	// Render
	ImU32 col_bg;
	if (*value)
		col_bg = ImGui::GetColorU32(ImGuiCol_ButtonActive);
	else
		col_bg = ImGui::GetColorU32(ImGuiCol_FrameBg);

	ImDrawList* draw_list = ImGui::GetWindowDrawList();
	draw_list->AddRectFilled(bb.Min, bb.Max, col_bg, radius);

	// Knob - use theme-aware color
	ImVec2 knob_pos;
	knob_pos.x = ImLerp(bb.Min.x + radius, bb.Max.x - radius, anim);
	knob_pos.y = bb.Min.y + radius;

	const ImU32 knobColor = ImGui::GetColorU32(ImGuiCol_Text);
	draw_list->AddCircleFilled(knob_pos, radius - 1.0f, knobColor);

	return pressed;
}

template<bool PerGameOption>
bool SettingsOption(const char* label, config::Option<bool, PerGameOption>& option,
                   const char* description, const char* icon, const char* helpText)
{
	BeginSettingsRow({label, description, icon, nullptr, settings.display.uiScale * 48});

	bool value = option;
	bool changed = ToggleSwitch(("##" + std::string(label)).c_str(), &value);
#ifdef HOLLYCAST_TEST_HARNESS
	if (test_harness::ui::collectingInspection())
		test_harness::ui::annotateItem(test_harness::ui::lastItemId(), {{"semantic_id", std::string("settings.option.") + label},
			{"semantic_label", label ? label : ""}, {"kind", "toggle"}, {"value", value}});
#endif
	if (changed)
		option = value;

	EndSettingsRow();

	if (helpText != nullptr)
	{
		ImGui::SameLine();
		ShowHelpMarker(helpText);
	}

	return changed;
}

// Explicit template instantiations for SettingsOption
template bool SettingsOption<true>(const char* label, config::Option<bool, true>& option,
                                   const char* description, const char* icon, const char* helpText);
template bool SettingsOption<false>(const char* label, config::Option<bool, false>& option,
                                    const char* description, const char* icon, const char* helpText);

namespace SettingsUI {

namespace Detail {

// Layout constants
namespace Layout {
    constexpr float SMALL_POPUP_PADDING = 20.0f;
    constexpr float MENU_BUTTON_PADDING = 8.0f;
    constexpr float MENU_BUTTON_HEIGHT = 28.0f;
    constexpr float MENU_BUTTON_SPACING = 8.0f;
    constexpr float WIDGET_FRAME_ROUNDING = 4.0f;
    constexpr float POPUP_WIDTH = 600.0f;
    constexpr float POPUP_MIN_WIDTH = 300.0f;
    constexpr float POPUP_ROUNDING = 18.0f;
    constexpr float POPUP_VALUE_RIGHT_PADDING = 28.0f;
}

static ImVec4 ReadablePopupTextColor(const ImVec4& bg)
{
    // Keep the authored foreground colors, but preserve their intended alpha
    // relationship to translucent theme popup surfaces.
    const ImVec4 text = ImGui::GetStyle().Colors[ImGuiCol_Text];
    return ImVec4(text.x, text.y, text.z, std::max(text.w, bg.w));
}

static ImVec4 ReadablePopupDisabledTextColor(const ImVec4& bg)
{
    const ImVec4 text = ImGui::GetStyle().Colors[ImGuiCol_TextDisabled];
    return ImVec4(text.x, text.y, text.z, std::max(text.w, bg.w));
}

// Helper: Apply popup styling
struct PopupStyleScope {
    PopupStyleScope(float padding = Layout::SMALL_POPUP_PADDING, float rounding = Layout::POPUP_ROUNDING) {
        // Popup colors are derived from the current surface so theme switches
        // cannot leave light-theme text on a dark dialog, or the reverse.
        ImGuiStyle& style = ImGui::GetStyle();
        ImVec4 popupBg = style.Colors[ImGuiCol_PopupBg];
        ImVec4 popupText = ReadablePopupTextColor(popupBg);
        ImVec4 popupTextDisabled = ReadablePopupDisabledTextColor(popupBg);

        // Preserve the theme's popup alpha and foreground colors for contrast.
        ImGui::PushStyleColor(ImGuiCol_PopupBg, popupBg);
        ImGui::PushStyleColor(ImGuiCol_Text, popupText);
        ImGui::PushStyleColor(ImGuiCol_TextDisabled, popupTextDisabled);
        ImGui::PushStyleColor(ImGuiCol_Header, style.Colors[ImGuiCol_Header]);
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, style.Colors[ImGuiCol_HeaderHovered]);
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, style.Colors[ImGuiCol_HeaderActive]);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, style.Colors[ImGuiCol_ButtonActive]);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, style.Colors[ImGuiCol_ButtonHovered]);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, style.Colors[ImGuiCol_FrameBg]);

        // Window padding and rounding
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(uiScaled(padding), uiScaled(padding)));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, uiScaled(rounding));
        ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, uiScaled(rounding));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, uiScaled(Layout::WIDGET_FRAME_ROUNDING));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(uiScaled(Layout::MENU_BUTTON_SPACING), uiScaled(Layout::MENU_BUTTON_SPACING)));
    }

    ~PopupStyleScope() {
        ImGui::PopStyleVar(6);
        ImGui::PopStyleColor(9);
    }
};

// Helper: Begin menu button list
struct BeginMenuButtons {
    BeginMenuButtons() {
        // Apply proper spacing for menu buttons
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(uiScaled(Layout::MENU_BUTTON_PADDING), uiScaled(Layout::MENU_BUTTON_PADDING)));
        // Focus reset for keyboard navigation
        ImGui::SetNextItemWidth(-1.0f);
    }
    ~BeginMenuButtons() {
        ImGui::PopStyleVar(2);
    }
};

// Helper: End menu button list
struct EndMenuButtons {
    EndMenuButtons() = default;
};

static float RenderPopupRowLabel(const char* label, const char* icon, float iconSize,
        float iconSpacing, float valueWidth, float valuePadding)
{
    const float rowWidth = ImGui::GetContentRegionAvail().x;
    // Share narrow rows between the label and value so the value cannot
    // overwrite the label when the configured column width no longer fits.
    const float rowRightX = ImGui::GetCursorPosX() + rowWidth;
    const float valueX = rowRightX - std::min(uiScaled(valueWidth + valuePadding), rowWidth * 0.5f);
    SettingIcon(icon, ScaledVec2(iconSize, iconSize));
    ImGui::SameLine(0, uiScaled(iconSpacing));
    ImGui::PushFont(largeFont);
    const float labelWidth = std::max(0.0f, valueX - ImGui::GetCursorPosX() - ImGui::GetStyle().ItemSpacing.x);
    ImGui::TextUnformatted(middleEllipsis(label, labelWidth).c_str());
    ImGui::PopFont();
    return valueX;
}

// Internal helper to render options popup
bool RenderOptionsPopup(const PopupOptionsConfig& cfg)
{
	static ImGuiID editingPopup = 0;
	static int openingValue = 0;
	static int pendingSelection = 0;
	static int openingFrame = -1;
	const ImGuiID ownerPopup = ImGui::GetID(cfg.popupID);
	const bool isOpen = ImGui::IsPopupOpen(cfg.popupID);
	const bool isTopmost = isOpen && !GImGui->OpenPopupStack.empty()
			&& GImGui->OpenPopupStack.back().PopupId == ownerPopup;

	if (isTopmost) {
		const ImGuiPopupData& popup = GImGui->OpenPopupStack.back();
		if (editingPopup != ownerPopup || openingFrame != popup.OpenFrameCount) {
			editingPopup = ownerPopup;
			openingFrame = popup.OpenFrameCount;
			openingValue = *cfg.currentValue;
			pendingSelection = openingValue;
		}
	}

#ifdef HOLLYCAST_TEST_HARNESS
	if (cfg.multiSelect && editingPopup == ownerPopup && isTopmost
			&& test_harness::ui::collectingInspection())
	{
		const ImGuiID rowItemId = ImGui::GetID("##row");
		if (rowItemId != 0)
			test_harness::ui::annotateItem(rowItemId, {{"draft_value", pendingSelection}});
	}
#endif

	if (editingPopup == ownerPopup && isTopmost && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) {
		const bool changed = !cfg.multiSelect && *cfg.currentValue != openingValue;
		*cfg.currentValue = openingValue;
		if (changed && cfg.onChange)
			cfg.onChange(openingValue);
		editingPopup = 0;
		ImGui::ClearActiveID();
		ImGui::ClosePopupToLevel(GImGui->OpenPopupStack.Size - 1, true);
		return changed;
	}

	if (editingPopup == ownerPopup && !isTopmost) {
		// A different (nested) popup is now active or this one closed; stop tracking it here.
		editingPopup = 0;
	}

    const char* rowLabel = cfg.label ? cfg.label : "";
    const float slotStartX = RenderPopupRowLabel(rowLabel, cfg.icon, cfg.iconSize, cfg.iconSpacing,
            cfg.valueWidth, cfg.valueRightPadding);

    // Get current display string
    const char* currentStr = "";
    if (cfg.valueToString) {
        currentStr = cfg.valueToString(*cfg.currentValue);
    } else {
        int idx = (*cfg.currentValue >= 0 && *cfg.currentValue < cfg.optionCount)
                  ? *cfg.currentValue : 0;
        currentStr = cfg.options[idx];
    }
    if (currentStr == nullptr)
        currentStr = "";

    std::string displayValue = currentStr;
    if (cfg.disabled && cfg.disabledPrefix && cfg.disabledPrefix[0] != '\0')
        displayValue.insert(0, cfg.disabledPrefix);

    const float rowRightX = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    const float toggleCenterX = rowRightX - uiScaled(28.0f) - uiScaled(50.0f) * 0.5f;
    const float minRightMargin = uiScaled(16.0f);
    ImGui::SameLine(slotStartX);
    if (cfg.valueVerticalOffset != 0.0f) {
        const ImVec2 pos = ImGui::GetCursorPos();
        ImGui::SetCursorPos(ImVec2(pos.x, pos.y + cfg.valueVerticalOffset));
    }

    auto centeredValueX = [&](float textWidth) {
        const float maxX = rowRightX - minRightMargin - textWidth;
        if (maxX <= slotStartX)
            return slotStartX;
        float x = toggleCenterX - textWidth * 0.5f;
        if (x < slotStartX)
            x = slotStartX;
        if (x > maxX)
            x = maxX;
        return x;
    };

    ImGui::PushFont(SettingsRightValueFont());
    const float valueWidth = std::max(0.0f, rowRightX - slotStartX - minRightMargin);
    const std::string clippedValue = middleEllipsis(displayValue, valueWidth);
    if (!cfg.disabled && cfg.valueClickable) {
        // Keep the selectable's ID stable when resizing changes its visible text.
        const std::string label = clippedValue + "###" + displayValue;
        if (ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_None,
                ImVec2(std::min(uiScaled(cfg.valueWidth), valueWidth), 0.0f)))
            ImGui::OpenPopup(cfg.popupID);
    } else {
        ImGui::SetCursorPosX(centeredValueX(ImGui::CalcTextSize(clippedValue.c_str()).x));
        if (cfg.disabled)
            ImGui::TextDisabled("%s", clippedValue.c_str());
        else
            ImGui::TextUnformatted(clippedValue.c_str());
    }
    ImGui::PopFont();

    // Render popup
    bool valueChanged = false;

    // Configure popup window BEFORE opening
    centerNextWindow();
    float maxWidth = ImGui::GetIO().DisplaySize.x * (cfg.multiSelect ? 0.9f : 0.5f);
    float maxHeight = ImGui::GetIO().DisplaySize.y * (cfg.multiSelect ? 0.85f : 0.7f);

    // Set fixed width for choice dialog
    ImGui::SetNextWindowSizeConstraints(
        ImVec2(cfg.multiSelect ? std::min(uiScaled(Layout::POPUP_MIN_WIDTH), maxWidth) : uiScaled(Layout::POPUP_MIN_WIDTH), 0),
        ImVec2(maxWidth, maxHeight)
    );
    ImGui::SetNextWindowSize(ImVec2(uiScaled(Layout::POPUP_WIDTH), 0), ImGuiCond_Always);

    PopupStyleScope style;
    if (ImGui::BeginPopup(cfg.popupID, cfg.multiSelect ? ImGuiWindowFlags_None : ImGuiWindowFlags_NoScrollbar)) {
        const char* popupTitle = (cfg.title != nullptr && cfg.title[0] != '\0') ? cfg.title : rowLabel;
        const char* popupDescription = (cfg.description != nullptr && cfg.description[0] != '\0') ? cfg.description : cfg.tooltip;
        const bool hasHeader = (popupTitle != nullptr && popupTitle[0] != '\0')
                            || (popupDescription != nullptr && popupDescription[0] != '\0');

        if (popupTitle != nullptr && popupTitle[0] != '\0') {
            ImGui::PushFont(largeFont);
            ImGui::TextUnformatted(popupTitle);
            ImGui::PopFont();
        }
        if (popupDescription != nullptr && popupDescription[0] != '\0') {
            ImGui::PushFont(SettingsDescriptionFont());
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextUnformatted(popupDescription);
            ImGui::PopTextWrapPos();
            ImGui::PopStyleColor();
            ImGui::PopFont();
        }
        if (hasHeader && cfg.showHeaderDivider) {
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
        }

        if (cfg.multiSelect) {
            for (size_t i = 0; i < cfg.selectionPresets.size(); ++i) {
                const auto& preset = cfg.selectionPresets[i];
                const float width = ImGui::CalcTextSize(preset.first).x + ImGui::GetStyle().FramePadding.x * 2;
                const float nextX = ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x;
                const float rightX = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
                if (i != 0 && nextX + width <= rightX)
                    ImGui::SameLine();
                ImGui::PushID(static_cast<int>(i));
                if (ImGui::Button(preset.first))
                    pendingSelection = preset.second;
                ImGui::PopID();
            }
            ImGui::Spacing();
        }

        // Menu button layout
        {
            BeginMenuButtons menuButtons;
            int highlightedStorageIdx = -1;
            const char* highlightedOptionText = nullptr;

            if (cfg.multiSelect) {
                // Bound only the choices so Apply/Cancel stay reachable on small screens.
                const float rowHeight = ImGui::GetFrameHeight();
                const float footerHeight = rowHeight + uiScaled(32.0f);
                const float availableHeight = maxHeight - ImGui::GetCursorPosY()
                    - ImGui::GetStyle().WindowPadding.y - footerHeight;
                const float listHeight = std::min(rowHeight * cfg.optionCount, std::max(rowHeight, availableHeight));
                ImGui::BeginChild("##choices", ImVec2(0, listHeight), ImGuiChildFlags_NavFlattened);
            }

            for (int i = 0; i < cfg.optionCount; i++) {
                int storageIdx = cfg.storageIndexMap ? cfg.storageIndexMap(i) : i;

                if (cfg.multiSelect) {
                    if (storageIdx < 0 || storageIdx >= 31)
                        continue;
                    ImGui::PushID(i);
                    ImGui::CheckboxFlags(cfg.options[i], &pendingSelection, 1 << storageIdx);
                    if (cfg.optionHelp && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                        graphics_help::tooltip(cfg.optionHelp(storageIdx));
                    if (i == 0)
                        ImGui::SetItemDefaultFocus();
                    ImGui::PopID();
                    continue;
                }
                bool isSelected = (*cfg.currentValue == storageIdx);

                // Render selectable with proper sizing
                ImVec2 buttonSize(ImGui::GetContentRegionAvail().x, uiScaled(Layout::MENU_BUTTON_HEIGHT));
                auto onSelected = [&]() {
                    if (ImGui::Selectable(cfg.options[i], isSelected, ImGuiSelectableFlags_DontClosePopups, buttonSize)) {
                        *cfg.currentValue = storageIdx;
                        valueChanged = true;

                        bool shouldClose = true;
                        if (cfg.onChange) {
                            shouldClose = cfg.onChange(storageIdx);
                        }
                        if (shouldClose) {
                            editingPopup = 0;
                            ImGui::CloseCurrentPopup();
                        }
                    }
                };

                // Highlight selected item with the active row style.
                if (isSelected) {
                    ImguiStyleColor selectColor(ImGuiCol_Header, ImGui::GetStyleColorVec4(ImGuiCol_HeaderActive));
                    ImguiStyleColor hoverColor(ImGuiCol_HeaderHovered, ImGui::GetStyleColorVec4(ImGuiCol_HeaderActive));
                    onSelected();
                } else {
                    onSelected();
                }

                // Set default focus on selected item
                if (isSelected) {
                    ImGui::SetItemDefaultFocus();
                }
                if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) {
                    highlightedStorageIdx = storageIdx;
                    highlightedOptionText = cfg.options[i];
                } else if (isSelected && highlightedStorageIdx < 0) {
                    highlightedStorageIdx = storageIdx;
                    highlightedOptionText = cfg.options[i];
                }
                if (cfg.optionHelp && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    graphics_help::tooltip(cfg.optionHelp(storageIdx));
            }
            if (cfg.multiSelect)
                ImGui::EndChild();
            if (cfg.onOptionHighlight && highlightedStorageIdx >= 0)
                cfg.onOptionHighlight(highlightedStorageIdx, highlightedOptionText);
        } // End menu buttons

        if (cfg.multiSelect) {
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
            if (ImGui::Button(T("Apply"))) {
                valueChanged = *cfg.currentValue != pendingSelection;
                *cfg.currentValue = pendingSelection;
                if (!cfg.onChange || cfg.onChange(pendingSelection)) {
                    editingPopup = 0;
                    ImGui::CloseCurrentPopup();
                }
            }
            graphics_help::tooltip(T("Keep the checked options and close this list."));
            ImGui::SameLine();
            if (ImGui::Button(T("Cancel"))) {
                editingPopup = 0;
                ImGui::CloseCurrentPopup();
            }
            graphics_help::tooltip(T("Discard the changes made in this list."));
        }

        ImGui::EndPopup();
    }

    return valueChanged;
}

static ImGuiID liveSliderPopup = 0;
static int liveSliderPopupFrame = -1;

// Internal helper to render slider popup
bool RenderSliderPopup(PopupSliderConfig& cfg)
{
	static ImGuiID editingPopup = 0;
	static int openingValue = 0;
	static int openingFrame = -1;
	const ImGuiID ownerPopup = ImGui::GetID(cfg.popupID);
	const bool isOpen = ImGui::IsPopupOpen(cfg.popupID);
	const bool isTopmost = isOpen && !GImGui->OpenPopupStack.empty()
			&& GImGui->OpenPopupStack.back().PopupId == ownerPopup;

	if (isTopmost)
	{
		const ImGuiPopupData& popup = GImGui->OpenPopupStack.back();
		if (editingPopup != ownerPopup || openingFrame != popup.OpenFrameCount)
		{
			editingPopup = ownerPopup;
			openingFrame = popup.OpenFrameCount;
			if (cfg.onOpen)
				cfg.onOpen();
			openingValue = *cfg.currentValue;
		}
	}

	const auto cancel = [&]()
	{
		const bool changed = *cfg.currentValue != openingValue;
		*cfg.currentValue = openingValue;
		if (changed && cfg.onValueChange)
			cfg.onValueChange();
		if (cfg.onCancel)
			cfg.onCancel();
		cfg.hasPendingChanges = false;
		if (cfg.showApplyFlag)
			*cfg.showApplyFlag = false;
		editingPopup = 0;
		ImGui::ClearActiveID();
		ImGui::ClosePopupToLevel(GImGui->OpenPopupStack.Size - 1, true);
		return changed;
	};

	const bool liveRollback = !cfg.onApply && cfg.onCancel;
	const ImGuiID cancelOwner = liveRollback ? ownerPopup : ImGuiKeyOwner_NoOwner;
	const auto cancelPressed = [&](ImGuiKey key) {
		return (!liveRollback || ImGui::GetKeyOwner(key) == cancelOwner)
				&& ImGui::IsKeyPressed(key, ImGuiInputFlags_None, cancelOwner);
	};
	// Let an active numeric editor handle its own cancel before closing the popup.
	if (editingPopup == ownerPopup && isTopmost && ImGui::GetInputTextState(GImGui->ActiveId) == nullptr
			&& (cancelPressed(ImGuiKey_GamepadFaceRight) || ((cfg.onApply || liveRollback) && cancelPressed(ImGuiKey_Escape))))
		return cancel();

	if (editingPopup == ownerPopup && !isTopmost) {
		editingPopup = 0; // Nested popup took over, or this one closed; release tracking.
	}

    const auto formatValueText = [&](int value, char* out, size_t outSize) {
        if (cfg.valueFormatter) {
            const std::string text = cfg.valueFormatter(value);
            snprintf(out, outSize, "%s", text.c_str());
        } else {
            snprintf(out, outSize, cfg.format, value);
        }
    };

    const char* rowLabel = cfg.label ? cfg.label : "";
    const float slotStartX = RenderPopupRowLabel(rowLabel, cfg.icon, cfg.iconSize, cfg.iconSpacing,
            cfg.valueWidth, Layout::POPUP_VALUE_RIGHT_PADDING);
    const float rowRightX = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    const float toggleCenterX = rowRightX - uiScaled(28.0f) - uiScaled(50.0f) * 0.5f;
    const float minRightMargin = uiScaled(16.0f);
    ImGui::SameLine(slotStartX);
    if (cfg.valueVerticalOffset != 0.0f) {
        const ImVec2 pos = ImGui::GetCursorPos();
        ImGui::SetCursorPos(ImVec2(pos.x, pos.y + cfg.valueVerticalOffset));
    }

    char currentValue[32];
    formatValueText(*cfg.currentValue, currentValue, sizeof(currentValue));

    // Display current value as centered text (full row handles popup opening)
    ImGui::PushFont(SettingsRightValueFont());
    const std::string clippedValue = middleEllipsis(currentValue, rowRightX - slotStartX - minRightMargin);
    const float currentValueWidth = ImGui::CalcTextSize(clippedValue.c_str()).x;
    const float maxX = rowRightX - minRightMargin - currentValueWidth;
    float centeredX = toggleCenterX - currentValueWidth * 0.5f;
    if (maxX <= slotStartX)
        centeredX = slotStartX;
    else
    {
        if (centeredX < slotStartX)
            centeredX = slotStartX;
        if (centeredX > maxX)
            centeredX = maxX;
    }
    ImGui::SetCursorPosX(centeredX);
    ImGui::TextUnformatted(clippedValue.c_str());
    ImGui::PopFont();

    // Render popup
    bool valueChanged = false;

    // Configure popup window BEFORE opening
    centerNextWindow();
    float maxWidth = ImGui::GetIO().DisplaySize.x * 0.85f;
    float maxHeight = ImGui::GetIO().DisplaySize.y * 0.7f;
    // Keep the popup wide enough for the centered slider and range labels
    // without forcing every slider dialog to open at an oversized fixed width.
    const float popupWidth = std::min(std::max(uiScaled(320.0f), uiScaled(cfg.sliderWidth + 48.0f)), maxWidth);
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::min(popupWidth, maxWidth), 0), ImVec2(maxWidth, maxHeight));
    ImGui::SetNextWindowSize(ImVec2(popupWidth, 0), ImGuiCond_Always);

    PopupStyleScope style;

    // A pending preview may require explicit confirmation. Making only that
    // state modal prevents outside input from discarding the popup before its
    // Apply callback rebuilds the UI using the selected value.
    // Keep the same popup identity while becoming modal; switching to
    // BeginPopupModal creates a different window and loses the editing state.
    const bool popupVisible = (
		cfg.onApply
		? ImGui::BeginPopupModal(cfg.popupID, nullptr, ImGuiWindowFlags_NoScrollbar)
		: ImGui::BeginPopup(cfg.popupID, ImGuiWindowFlags_NoScrollbar)
	);

    if (popupVisible) {
        if (liveRollback && isTopmost) {
            liveSliderPopup = ownerPopup;
            liveSliderPopupFrame = ImGui::GetFrameCount();
        }
        if (rowLabel[0] != '\0') {
            ImGui::PushFont(largeFont);
            ImGui::TextUnformatted(rowLabel);
            ImGui::PopFont();
        }

        if (cfg.description) {
            ImGui::PushFont(SettingsDescriptionFont());
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextUnformatted(cfg.description);
            ImGui::PopTextWrapPos();
            ImGui::PopStyleColor();
            ImGui::PopFont();
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        // Display value range and default value
        char rangeText[128];
        snprintf(rangeText, sizeof(rangeText), "Value Range: %d - %d", cfg.minValue, cfg.maxValue);
        ImGui::PushFont(PopupEmphasisFont());
        const float contentWidth = ImGui::GetContentRegionAvail().x;
        ImGui::TextDisabled("%s", rangeText);

        if (cfg.defaultValue >= cfg.minValue && cfg.defaultValue <= cfg.maxValue) {
            char defaultText[128];
            snprintf(defaultText, sizeof(defaultText), "Default Value: %d", cfg.defaultValue);
            const float rangeWidth = ImGui::CalcTextSize(rangeText).x;
            const float defaultWidth = ImGui::CalcTextSize(defaultText).x;
            const float sameLineSpacing = uiScaled(20);
            if (rangeWidth + sameLineSpacing + defaultWidth <= contentWidth)
                ImGui::SameLine(0, sameLineSpacing);
            ImGui::TextDisabled("%s", defaultText);
        }
        ImGui::PopFont();

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        // Rounded slider with no border
        const float frameRounding = 20.0f;
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, uiScaled(frameRounding));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_GrabRounding, uiScaled(frameRounding));

        float sliderWidth = uiScaled(cfg.sliderWidth);
        ImVec2 sliderPos = ImGui::GetCursorScreenPos();
        const ImGuiID popupId = ImGui::GetID(cfg.popupID);
        static ImGuiID modePopupId = 0;
        static bool modeTextEntry = false;
        static bool modeControllerSlider = false;
        static bool modeFocusTextEntry = false;
        static bool modePendingChanges = false;
        static int modeTypedValue = 0;

        const bool popupAppearing = ImGui::IsWindowAppearing();
        if (popupAppearing)
        {
            ImGuiContext& g = *GImGui;
            const bool controllerOpen = (g.NavInputSource == ImGuiInputSource_Gamepad);
            modePopupId = popupId;
            // Mouse opens use the draggable slider. Controller opens use slider-only
            // interaction and accepts with A. Typing switches mouse/keyboard to text entry.
            modeTextEntry = cfg.preferTextEntry;
            modeControllerSlider = controllerOpen && !modeTextEntry;
            modeFocusTextEntry = modeTextEntry;
            modePendingChanges = cfg.hasPendingChanges || (cfg.showApplyFlag && *cfg.showApplyFlag);
            modeTypedValue = *cfg.currentValue;
        }

        const auto hasTextInput = [] {
            ImGuiIO& io = ImGui::GetIO();
            for (int i = 0; i < io.InputQueueCharacters.Size; i++)
            {
                const ImWchar c = io.InputQueueCharacters[i];
                if ((c >= '0' && c <= '9') || c == '-' || c == '+')
                    return true;
            }
            return false;
        };

        if (modePopupId == popupId && !modeControllerSlider && !modeTextEntry && hasTextInput())
        {
            modeTextEntry = true;
            modeFocusTextEntry = true;
            modeTypedValue = *cfg.currentValue;
        }

        const bool textEntryMode = (modePopupId == popupId) && modeTextEntry;
        bool requestFocusApply = false;
        bool controllerAcceptValue = false;
        bool keyboardAcceptValue = false;

        if (textEntryMode)
        {
            char sliderValueText[32];
            formatValueText(modeTypedValue, sliderValueText, sizeof(sliderValueText));
            const ImVec2 valueTextSize = ImGui::CalcTextSize(sliderValueText);
            const float inputWidth = std::max(uiScaled(84.0f), valueTextSize.x + uiScaled(18.0f));
            ImGui::SetCursorScreenPos(ImVec2(
                sliderPos.x + (sliderWidth - inputWidth) * 0.5f,
                sliderPos.y
            ));
            ImGui::SetNextItemWidth(inputWidth);
            ImGui::PushID("SliderTypedValue");
            if (modeFocusTextEntry)
            {
                ImGui::SetKeyboardFocusHere();
                modeFocusTextEntry = false;
            }
            const bool accept = ImGui::InputInt("##TypedValue", &modeTypedValue, 0, 0, ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::PopID();

            if (accept)
            {
                modeTypedValue = std::clamp(modeTypedValue, cfg.minValue, cfg.maxValue);
                if (modeTypedValue != *cfg.currentValue)
                {
                    *cfg.currentValue = modeTypedValue;
                    valueChanged = true;
                    if (cfg.onValueChange)
                        cfg.onValueChange();
                }
                if (cfg.onApply)
                {
                    cfg.hasPendingChanges = modePendingChanges = true;
                    requestFocusApply = true;
                }
                else
                {
                    cfg.hasPendingChanges = modePendingChanges = false;
                    editingPopup = 0;
                    ImGui::CloseCurrentPopup();
                }
            }
        }
        else
        {
            ImGui::SetNextItemWidth(sliderWidth);
            if (popupAppearing)
                ImGui::SetKeyboardFocusHere();

            int tempValue = *cfg.currentValue;
            const bool sliderChanged = allowSettingsTouchDrag(ImGui::SliderInt(
                "##SliderPopup",
                &tempValue,
                cfg.minValue,
                cfg.maxValue,
                "",
                ImGuiSliderFlags_NoInput
            ));
            const bool sliderFocused = ImGui::IsItemFocused();
            const bool sliderActive = ImGui::IsItemActive();
            if (modeControllerSlider && (ImGui::IsItemHovered() || sliderActive) && ImGui::IsMouseDown(ImGuiMouseButton_Left))
                modeControllerSlider = false;

            if (sliderFocused)
            {
                controllerAcceptValue = modePopupId == popupId
                    && modeControllerSlider
                    && !popupAppearing
                    && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown, false);
                if (controllerAcceptValue && cfg.onApply)
                {
                    controllerAcceptValue = false;
                    requestFocusApply = true;
                    ImGui::ClearActiveID();
                }

                int navDelta = 0;
                if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, true)
                    || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft, true)
                    || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickLeft, true))
                    navDelta = -1;
                else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, true)
                         || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight, true)
                         || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickRight, true))
                    navDelta = 1;

                if (navDelta != 0)
                {
                    tempValue = std::clamp(tempValue + navDelta, cfg.minValue, cfg.maxValue);
                    if (tempValue != *cfg.currentValue)
                    {
                        *cfg.currentValue = tempValue;
                        valueChanged = true;
                        if (!modeControllerSlider && cfg.showApplyFlag)
                            *cfg.showApplyFlag = true;
                        cfg.hasPendingChanges = true;
                        modePendingChanges = true;
                        if (cfg.onValueChange)
                            cfg.onValueChange();
                    }
                }

                const bool navDown = ImGui::IsKeyPressed(ImGuiKey_DownArrow, false)
                                  || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadDown, false)
                                  || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickDown, false);
                const bool navUp = ImGui::IsKeyPressed(ImGuiKey_UpArrow, false)
                                || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadUp, false)
                                || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickUp, false);
                if (sliderActive && (navDown || navUp))
                {
                    ImGui::ClearActiveID();
                    requestFocusApply = navDown;
                }
            }

            if (sliderChanged) {
                *cfg.currentValue = tempValue;
                valueChanged = true;

                // Update state tracking
                if (!modeControllerSlider && cfg.showApplyFlag) {
                    *cfg.showApplyFlag = true;
                }
                cfg.hasPendingChanges = true;
                modePendingChanges = true;

                if (cfg.onValueChange) {
                    cfg.onValueChange();
                }
            }
            keyboardAcceptValue = !cfg.onApply && !modeControllerSlider
                && (cfg.hasPendingChanges || modePendingChanges || (cfg.showApplyFlag && *cfg.showApplyFlag))
                && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));

            char sliderValueText[32];
            formatValueText(*cfg.currentValue, sliderValueText, sizeof(sliderValueText));
            const ImVec2 valueTextSize = ImGui::CalcTextSize(sliderValueText);
            const ImVec2 sliderMin = ImGui::GetItemRectMin();
            const ImVec2 sliderMax = ImGui::GetItemRectMax();
            const ImVec2 valueTextPos(
                sliderMin.x + (sliderMax.x - sliderMin.x - valueTextSize.x) * 0.5f,
                sliderMin.y + (sliderMax.y - sliderMin.y - valueTextSize.y) * 0.5f
            );
            ImGui::GetWindowDrawList()->AddText(valueTextPos, ImGui::GetColorU32(ImGuiCol_Text), sliderValueText);
        }

        ImGui::PopStyleVar(3); // Pop FrameRounding, FrameBorderSize, GrabRounding
        graphics_help::tooltip(cfg.tooltip ? cfg.tooltip : cfg.description);

        ImGui::Spacing();

        if (controllerAcceptValue || keyboardAcceptValue) {
            if (cfg.onApply)
                cfg.onApply();
            // Live sliders have already applied through onValueChange, but accepting
            // should still clear pending state and close the popup.
            cfg.hasPendingChanges = false;
            modePendingChanges = false;
            if (cfg.showApplyFlag)
                *cfg.showApplyFlag = false;
            ImGui::CloseCurrentPopup();
            editingPopup = 0;
        } else if (cfg.onApply) {
            ImGui::Separator();
            ImGui::Spacing();

            if (requestFocusApply)
                ImGui::SetKeyboardFocusHere();

            const bool applyPressed = ImGui::Button(cfg.applyButtonText);
            graphics_help::tooltip(T("Use this value and close the adjustment."));
            ImGui::SameLine();
            if (ImGui::Button(T("Cancel"))) {
                valueChanged = cancel() || valueChanged;
            } else if (applyPressed) {
                cfg.onApply();
                cfg.hasPendingChanges = false; // Reset state
                modePendingChanges = false;
                if (cfg.showApplyFlag) {
                    *cfg.showApplyFlag = false; // Reset external flag
                }
                ImGui::CloseCurrentPopup();
                editingPopup = 0;
            }
            graphics_help::tooltip(T("Restore the value from before you opened this adjustment."));
        }

        ImGui::EndPopup();
    }

    return valueChanged;
}

} // namespace Detail

void PrepareSliderPopupNavigation()
{
	ImGuiContext& g = *GImGui;
	if (Detail::liveSliderPopupFrame != g.FrameCount || g.ActiveId != 0 || g.OpenPopupStack.empty())
		return;
	const ImGuiID popup = g.OpenPopupStack.back().PopupId;
	if (popup != Detail::liveSliderPopup)
		return;

	// ImGui closes non-modal popups in NewFrame. Keep cancel available to the
	// live slider so it can roll back, while leaving outside-click handling alone.
	ImGui::SetKeyOwner(ImGuiKey_GamepadFaceRight, popup, ImGuiInputFlags_LockUntilRelease);
	ImGui::SetKeyOwner(ImGuiKey_Escape, popup, ImGuiInputFlags_LockUntilRelease);
}

// Main entry point
bool SettingPopup(PopupConfig& config)
{
    switch (config.type) {
        case PopupType::Options:
            return Detail::RenderOptionsPopup(config.options);
        case PopupType::Slider:
            return Detail::RenderSliderPopup(config.slider);
        default:
            return false;
    }
}

// Convenience overload for options
bool SettingPopup(
    const char* label,
    const char* icon,
    const char* popupID,
    const char* const* options,
    int optionCount,
    int* currentValue,
    bool disabled,
    const char* disabledPrefix)
{
    PopupConfig cfg;
    cfg.type = PopupType::Options;
    cfg.options.label = label;
    cfg.options.icon = icon;
    cfg.options.popupID = popupID;
    cfg.options.options = options;
    cfg.options.optionCount = optionCount;
    cfg.options.currentValue = currentValue;
    cfg.options.disabled = disabled;
    cfg.options.disabledPrefix = disabledPrefix;
    return SettingPopup(cfg);
}

// Convenience overload for slider
bool SettingPopup(
    const char* label,
    const char* icon,
    const char* popupID,
    const char* description,
    int* currentValue,
    int minValue,
    int maxValue,
    const char* format,
    std::function<void()> onApply)
{
    PopupConfig cfg;
    cfg.type = PopupType::Slider;
    cfg.slider.label = label;
    cfg.slider.icon = icon;
    cfg.slider.popupID = popupID;
    cfg.slider.description = description;
    cfg.slider.currentValue = currentValue;
    cfg.slider.minValue = minValue;
    cfg.slider.maxValue = maxValue;
    cfg.slider.format = format;
    cfg.slider.onApply = std::move(onApply);
    return SettingPopup(cfg);
}

bool TextFilter::Draw(const char* label, float width)
{
    if (width != 0.0f)
        ImGui::SetNextItemWidth(width);
    bool value_changed = InputText(label, InputBuf, IM_COUNTOF(InputBuf));
    if (value_changed)
        Build();
    return value_changed;
}

} // namespace SettingsUI
