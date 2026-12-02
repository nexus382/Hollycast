// Portions Copyright 2026 The Hollycast Authors
#include "inspector_bookmarks.h"
#include "inspector_notes.h"
#include "gui_util.h"
#include "hw/sh4/sh4_mem.h"
#include "json.hpp"
#include "oslib/storage.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string_view>

namespace {

namespace fs = std::filesystem;
using i18n::T;
using nlohmann::json;

constexpr u32 ramBase = 0x8c000000;
constexpr size_t bookmarkLimit = 64;
constexpr size_t watchLimit = 8;
constexpr size_t bookmarkFileLimit = 32 * 1024;

struct Bookmark
{
	u32 offset;
	u32 width;
	char name[64] {};
	bool watch = false;
	std::optional<u32> value;
	std::optional<u32> previous;
	std::optional<u32> freeze;
};

struct Bookmarks
{
	std::mutex mutex;
	std::atomic<unsigned> revision { 0 };
	std::atomic<bool> active { false };
	std::atomic<bool> watching { false };
	bool loaded = false;
	fs::path file;
	std::vector<Bookmark> entries;
} bookmarks;

constexpr Event events[] = { Event::Start, Event::Terminate, Event::DiskChange, Event::Reset,
		Event::LoadState, Event::Network, Event::Pause, Event::Resume, Event::VBlank };

u32 inspectorRamSize()
{
	const u32 size = RAM_SIZE;
	return (size == 16_MB || size == 32_MB) && mem_b.getSize() == size ? size : 0;
}

bool validRange(u32 offset, u32 width, u32 ramSize)
{
	return (width == 1 || width == 2 || width == 4)
			&& offset % width == 0 && offset < ramSize && width <= ramSize - offset;
}

bool validName(std::string_view name)
{
	return !name.empty() && name.size() < sizeof(Bookmark::name)
			&& name.find_first_not_of(' ') != std::string_view::npos
			&& std::none_of(name.begin(), name.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

u32 readRam(u32 offset, u32 width)
{
	const u32 address = ramBase + offset;
	switch (width)
	{
	case 1: return ReadMem8_nommu(address);
	case 2: return ReadMem16_nommu(address);
	case 4: return ReadMem32_nommu(address);
	default: return 0;
	}
}

void writeRam(u32 offset, u32 width, u32 value)
{
	// The RAM mapping uses the primary alias protected by the SH-4 code cache.
	// Its normal page write barrier invalidates affected blocks on demand.
	const u32 address = ramBase + offset;
	switch (width)
	{
	case 1: WriteMem8_nommu(address, static_cast<u8>(value)); break;
	case 2: WriteMem16_nommu(address, static_cast<u16>(value)); break;
	case 4: WriteMem32_nommu(address, value); break;
	}
}

void setValue(Bookmark& entry, u32 value)
{
	if (entry.value != value)
	{
		entry.previous = entry.value;
		entry.value = value;
	}
}

// Caller holds bookmarks.mutex.
void updateActivity()
{
	bookmarks.watching = std::any_of(bookmarks.entries.begin(), bookmarks.entries.end(),
			[](const Bookmark& entry) { return entry.watch; });
	bookmarks.active = bookmarks.watching.load() || std::any_of(bookmarks.entries.begin(), bookmarks.entries.end(),
			[](const Bookmark& entry) { return entry.freeze.has_value(); });
}

// Serialize only the persistent fields. Freeze targets, last values and HUD selections are session state.
bool saveBookmarks(const fs::path& path, const std::vector<Bookmark>& entries)
{
	if (path.empty())
		return true;
	json data = json::array();
	for (const Bookmark& entry : entries)
		data.push_back({ { "offset", entry.offset }, { "width", entry.width }, { "name", entry.name } });
	const std::string serialized = data.dump(2, ' ', false, json::error_handler_t::replace);
	std::error_code error;
	fs::create_directories(path.parent_path(), error);
	if (error)
		return false;

	auto& storage = hostfs::storage();
	const auto destination = path.u8string();
	hostfs::AtomicFile staged(storage, destination);
	const std::unique_ptr<hostfs::File> output(staged.takeFile());
	if (!output)
		return false;
	const bool written = output->write(serialized.data(), 1, serialized.size()) == serialized.size();
	const bool closed = output->close();
	return written && closed && staged.publish();
}

std::vector<Bookmark> loadBookmarks(const fs::path& path, u32 ramSize)
{
	std::vector<Bookmark> entries;
	if (path.empty())
		return entries;
	const std::unique_ptr<hostfs::File> input(hostfs::storage().openFile(path.u8string(), "rb"));
	if (!input)
		return entries;
	const auto size = input->size();
	if (size <= 0 || size > static_cast<s64>(bookmarkFileLimit))
		return entries;
	std::string serialized(static_cast<size_t>(size), '\0');
	if (input->read(serialized.data(), 1, serialized.size()) != serialized.size())
		return entries;
	const json data = json::parse(serialized, nullptr, false);
	if (!data.is_array() || data.size() > bookmarkLimit)
		return entries;
	for (const json& item : data)
	{
		if (!item.is_object() || !item.contains("offset") || !item["offset"].is_number_unsigned()
				|| !item.contains("width") || !item["width"].is_number_unsigned()
				|| !item.contains("name") || !item["name"].is_string())
			continue;
		const auto offset = item["offset"].get<u64>();
		const auto width = item["width"].get<u64>();
		const auto& name = item["name"].get_ref<const std::string&>();
		if (offset >= ramSize || width > ramSize || !validRange(static_cast<u32>(offset), static_cast<u32>(width), ramSize)
				|| !validName(name) || std::any_of(entries.begin(), entries.end(), [&](const Bookmark& existing) {
					return existing.offset == offset && existing.width == width;
				}))
			continue;
		Bookmark& entry = entries.emplace_back(Bookmark { static_cast<u32>(offset), static_cast<u32>(width) });
		name.copy(entry.name, name.size());
	}
	return entries;
}

fs::path releaseFile()
{
	const GameIdentity identity = currentInspectorRelease();
	if (settings.content.path.empty())
		return {};
	// Unknown releases are keyed by the exact local media path. Known discs
	// and arcade sets retain their bookmarks when the same release is moved.
	const std::string key = identity.system + '\n'
			+ (identity.fingerprint.empty() ? "path\n" + settings.content.path
					: identity.fingerprintAlgo + '\n' + identity.fingerprint);
	MD5Sum hash;
	constexpr char hex[] = "0123456789abcdef";
	std::string filename;
	for (u8 byte : hash.add(key.data(), static_cast<unsigned long>(key.size())).getDigest())
	{
		filename += hex[byte >> 4];
		filename += hex[byte & 15];
	}
	return fs::u8path(get_writable_data_path("inspector-bookmarks")) / (filename + ".json");
}

bool prepareBookmarks()
{
	if (!inspectorMemoryAllowed() || !emu.paused())
		return false;
	const u32 ramSize = inspectorRamSize();
	if (ramSize == 0)
		return false;
	unsigned revision;
	{
		std::lock_guard lock(bookmarks.mutex);
		if (bookmarks.loaded)
			return true;
		revision = bookmarks.revision;
	}
	auto file = releaseFile();
	auto entries = loadBookmarks(file, ramSize);
	if (!inspectorMemoryAllowed() || !emu.paused())
		return false;
	std::lock_guard lock(bookmarks.mutex);
	if (bookmarks.revision != revision)
		return false;
	bookmarks.loaded = true;
	bookmarks.file = std::move(file);
	bookmarks.entries = std::move(entries);
	return true;
}

void clearActivity(bool clearWatches)
{
	std::lock_guard lock(bookmarks.mutex);
	++bookmarks.revision;
	for (Bookmark& entry : bookmarks.entries)
	{
		entry.value.reset();
		entry.previous.reset();
		entry.freeze.reset();
		if (clearWatches)
			entry.watch = false;
	}
	updateActivity();
}

void sampleFrame()
{
	if (!bookmarks.active)
		return;
	if (!inspectorMemoryAllowed())
	{
		clearActivity(true);
		return;
	}
	if (!emu.running())
		return;
	const u32 ramSize = inspectorRamSize();
	if (ramSize == 0)
	{
		clearActivity(true);
		return;
	}
	struct Sample
	{
		size_t index;
		u32 offset;
		u32 width;
		std::optional<u32> freeze;
		u32 value;
	};
	std::array<Sample, bookmarkLimit> samples;
	size_t count = 0;
	unsigned revision;
	{
		std::lock_guard lock(bookmarks.mutex);
		revision = bookmarks.revision;
		for (size_t index = 0; index < bookmarks.entries.size(); ++index)
		{
			const Bookmark& entry = bookmarks.entries[index];
			if ((entry.watch || entry.freeze) && validRange(entry.offset, entry.width, ramSize))
				samples[count++] = { index, entry.offset, entry.width, entry.freeze, 0 };
		}
	}
	// Do not hold the bookmark lock while accessing SH-4 memory. Network
	// transitions and release changes can invalidate the sample asynchronously.
	const auto canSample = [revision] {
		if (bookmarks.revision != revision)
			return false;
		if (inspectorMemoryAllowed())
			return true;
		clearActivity(true);
		return false;
	};
	for (size_t i = 0; i < count; ++i)
	{
		Sample& sample = samples[i];
		if (!canSample())
			return;
		if (sample.freeze && readRam(sample.offset, sample.width) != *sample.freeze)
		{
			if (!canSample())
				return;
			writeRam(sample.offset, sample.width, *sample.freeze);
		}
	}
	// Overlapping watches must all observe the same, final contents of this frame.
	for (size_t i = 0; i < count; ++i)
	{
		if (!canSample())
			return;
		samples[i].value = readRam(samples[i].offset, samples[i].width);
	}
	std::lock_guard lock(bookmarks.mutex);
	if (bookmarks.revision == revision)
		for (size_t i = 0; i < count; ++i)
			setValue(bookmarks.entries[samples[i].index], samples[i].value);
}

void emuEvent(Event event, void*)
{
	switch (event)
	{
	case Event::Start:
	case Event::Terminate:
	case Event::DiskChange:
		{
			std::lock_guard lock(bookmarks.mutex);
			++bookmarks.revision;
			bookmarks.loaded = false;
			bookmarks.entries.clear();
			bookmarks.file.clear();
			updateActivity();
		}
		break;
	case Event::Reset:
	case Event::LoadState:
		clearActivity(!inspectorMemoryAllowed());
		break;
	case Event::Network:
		clearActivity(true);
		break;
	case Event::Pause:
	case Event::Resume:
		if (bookmarks.active && !inspectorMemoryAllowed())
			clearActivity(true);
		break;
	case Event::VBlank:
		sampleFrame();
		break;
	default:
		break;
	}
}

void showValue(const char* label, std::optional<u32> value, u32 width)
{
	if (value)
		ImGui::Text("%s: 0x%0*X (%u)", label, static_cast<int>(width * 2), *value, *value);
	else
		ImGui::TextDisabled("%s: %s", label, T("Unavailable"));
}

bool drawRenameBookmark(Bookmark& entry)
{
	static char draft[sizeof(Bookmark::name)];
	if (ImGui::SmallButton(T("Rename")))
	{
		std::strcpy(draft, entry.name);
		ImGui::OpenPopup("rename-bookmark");
	}
	if (!ImGui::BeginPopup("rename-bookmark"))
		return false;
	const bool entered = InputText(T("Bookmark name"), draft, sizeof(draft), ImGuiInputTextFlags_EnterReturnsTrue);
	const bool valid = validName(draft);
	ImGui::BeginDisabled(!valid);
	const bool save = (ImGui::Button(T("Save")) || entered) && valid;
	ImGui::EndDisabled();
	ImGui::SameLine();
	const bool cancel = ImGui::Button(T("Cancel"));
	if (save || cancel)
		ImGui::CloseCurrentPopup();
	ImGui::EndPopup();
	if (!save || std::strcmp(entry.name, draft) == 0)
		return false;
	std::strcpy(entry.name, draft);
	return true;
}

bool commitBookmarks(std::vector<Bookmark> entries, unsigned revision, bool persist, bool changed)
{
	std::unique_lock lock(bookmarks.mutex);
	if (bookmarks.revision != revision)
		return false;
	// Publish the small release file while paused, so a lifecycle callback cannot
	// invalidate the edit between replacing the file and committing its definitions.
	if (persist && !saveBookmarks(bookmarks.file, entries))
	{
		lock.unlock();
		gui_error(T("Could not save memory bookmarks"));
		return false;
	}
	bookmarks.entries = std::move(entries);
	if (changed)
	{
		++bookmarks.revision;
		updateActivity();
	}
	return true;
}

} // namespace

bool inspectorMemoryAllowed()
{
	return EventManager::isGameRunning() && !settings.network.online && !settings.raHardcoreMode
			&& !settings.platform.isHikaru() && !config::GGPOEnable && !config::BattleCableEnable
			&& !settings.naomi.multiboard;
}

void initInspectorBookmarks()
{
	for (Event event : events)
		EventManager::listen(event, emuEvent);
}

void termInspectorBookmarks()
{
	for (Event event : events)
		EventManager::unlisten(event, emuEvent);
	emuEvent(Event::Terminate, nullptr);
}

bool addInspectorBookmark(u32 offset, u32 width, const std::string& name)
{
	if ((!name.empty() && !validName(name)) || !prepareBookmarks() || !validRange(offset, width, inspectorRamSize()))
		return false;
	unsigned revision;
	std::vector<Bookmark> entries;
	{
		std::lock_guard lock(bookmarks.mutex);
		if (!bookmarks.loaded || bookmarks.entries.size() == bookmarkLimit
				|| std::any_of(bookmarks.entries.begin(), bookmarks.entries.end(), [&](const Bookmark& entry) {
					return entry.offset == offset && entry.width == width;
				}))
			return false;
		revision = bookmarks.revision;
		entries = bookmarks.entries;
	}
	Bookmark& entry = entries.emplace_back(Bookmark { offset, width });
	if (name.empty())
		std::snprintf(entry.name, sizeof(entry.name), "0x%08X", ramBase + offset);
	else
		name.copy(entry.name, name.size());
	return commitBookmarks(std::move(entries), revision, true, true);
}

std::optional<u32> drawInspectorBookmarks()
{
	if (!prepareBookmarks())
		return std::nullopt;
	unsigned revision;
	std::vector<Bookmark> entries;
	{
		std::lock_guard lock(bookmarks.mutex);
		revision = bookmarks.revision;
		entries = bookmarks.entries;
	}
	if (entries.empty())
	{
		ImGui::TextWrapped("%s", T("Add a bookmark from a search result or from Browse RAM."));
		return std::nullopt;
	}
	std::optional<u32> selected;
	bool durableEdit = false;
	bool runtimeEdit = false;
	const u32 ramSize = inspectorRamSize();
	size_t watchCount = std::count_if(entries.begin(), entries.end(), [](const Bookmark& entry) { return entry.watch; });
	if (!ImGui::BeginChild("##memory-bookmarks"))
	{
		ImGui::EndChild();
		return std::nullopt;
	}
	for (auto it = entries.begin(); it != entries.end(); )
	{
		Bookmark& entry = *it;
		if (bookmarks.revision != revision || !inspectorMemoryAllowed() || !emu.paused())
			break;
		if (!validRange(entry.offset, entry.width, ramSize))
		{
			++it;
			continue;
		}
		setValue(entry, readRam(entry.offset, entry.width));
		ImGui::PushID(static_cast<int>(entry.offset));
		ImGui::PushID(static_cast<int>(entry.width));
		ImGui::Text("0x%08X  (%u-bit)", ramBase + entry.offset, entry.width * 8);
		ImGui::TextWrapped("%s", entry.name);
		showValue(T("Current"), entry.value, entry.width);
		showValue(T("Previous"), entry.previous, entry.width);
		ImGui::BeginDisabled(!entry.watch && watchCount >= watchLimit);
		if (ImGui::Checkbox(T("Watch"), &entry.watch))
		{
			watchCount = entry.watch ? watchCount + 1 : watchCount - 1;
			runtimeEdit = true;
		}
		ImGui::EndDisabled();
		ImGui::SameLine();
		bool freeze = entry.freeze.has_value();
		const bool overlapsFreeze = std::any_of(entries.begin(), entries.end(), [&](const Bookmark& other) {
			return &other != &entry && other.freeze && entry.offset < other.offset + other.width
					&& other.offset < entry.offset + entry.width;
		});
		ImGui::BeginDisabled(!freeze && overlapsFreeze);
		if (ImGui::Checkbox(T("Freeze"), &freeze))
		{
			entry.freeze = freeze ? entry.value : std::nullopt;
			runtimeEdit = true;
		}
		ImGui::EndDisabled();
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
			ImGui::SetTooltip("%s", overlapsFreeze ? T("Another freeze overlaps this address.")
					: T("Keep this value while the game runs. Resetting or loading a state cancels the freeze."));
		if (ImGui::SmallButton(T("Go to RAM")))
			selected = entry.offset;
		ImGui::SameLine();
		durableEdit |= drawRenameBookmark(entry);
		ImGui::SameLine();
		const bool remove = ImGui::SmallButton(T("Remove"));
		ImGui::PopID();
		ImGui::PopID();
		ImGui::Separator();
		if (remove)
		{
			if (entry.watch)
				--watchCount;
			it = entries.erase(it);
			durableEdit = true;
		}
		else
			++it;
	}
	windowDragScroll(false);
	ImGui::EndChild();
	if (!inspectorMemoryAllowed() || !emu.paused())
		return std::nullopt;
	if (!commitBookmarks(std::move(entries), revision, durableEdit, durableEdit || runtimeEdit))
		return std::nullopt;
	return selected;
}

void drawInspectorWatchOverlay(float right, float top)
{
	if (!bookmarks.watching || !emu.running() || !inspectorMemoryAllowed())
		return;
	std::array<Bookmark, watchLimit> watches;
	size_t count = 0;
	unsigned revision;
	{
		std::lock_guard lock(bookmarks.mutex);
		revision = bookmarks.revision;
		for (const Bookmark& entry : bookmarks.entries)
			if (entry.watch && count < watches.size())
				watches[count++] = entry;
	}
	if (count == 0 || bookmarks.revision != revision || !emu.running() || !inspectorMemoryAllowed())
		return;
	ImGui::SetNextWindowPos(ImVec2(right - uiScaled(8.f), top + uiScaled(8.f)),
			ImGuiCond_Always, ImVec2(1.f, 0.f));
	ImGui::SetNextWindowSizeConstraints(ImVec2(0.f, 0.f),
			ImVec2(std::min(uiScaled(340.f), ImGui::GetIO().DisplaySize.x / 2.f),
					std::max(0.f, ImGui::GetIO().DisplaySize.y - top - uiScaled(16.f))));
	ImGui::SetNextWindowBgAlpha(0.72f);
	if (ImGui::Begin("##memory-watch-overlay", nullptr, ImGuiWindowFlags_NoDecoration
			| ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings
			| ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_AlwaysAutoResize))
	{
		for (size_t i = 0; i < count; ++i)
		{
			const Bookmark& watch = watches[i];
			ImGui::PushTextWrapPos(0.f);
			ImGui::TextUnformatted(watch.name);
			ImGui::PopTextWrapPos();
			if (watch.freeze)
				ImGui::TextDisabled("%s", T("Frozen"));
			showValue(T("Current"), watch.value, watch.width);
		}
	}
	ImGui::End();
}
