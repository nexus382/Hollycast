// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later

#include "save_transfer_storage.h"
#include "cfg/option.h"
#include "emulator.h"
#include "oslib/oslib.h"
#include "oslib/storage.h"
#include "oslib/vmu_path.h"

#include <algorithm>
#include <array>
#include <ctime>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace save_transfer
{
namespace
{
constexpr uint64_t vmuSize = 128 * 1024;
using Names = std::unordered_set<std::string>;

std::string nameKey(std::string name)
{
	for (char& c : name)
		if (c >= 'A' && c <= 'Z')
			c += 'a' - 'A';
	return name;
}

std::string nativeRoot(const std::string& root)
{
	return root.empty() ? "." : root;
}

std::string pathKey(std::string path)
{
#ifdef _WIN32
	if (path.find("://") == std::string::npos)
	{
		std::replace(path.begin(), path.end(), '\\', '/');
		path = nameKey(std::move(path));
	}
#endif
	while (path.size() > 1 && path.back() == '/')
		path.pop_back();
	return path;
}

std::string gameFileName(const std::string& path)
{
	if (path.find("://") != std::string::npos)
		return hostfs::storage().getFileInfo(path).name;
	const auto slash = get_last_slash_pos(path);
	return slash == std::string::npos ? path : path.substr(slash + 1);
}

bool isSlotSuffix(const std::string& suffix)
{
	for (int slot = 1; slot <= NUM_SAVE_SLOTS; ++slot)
		if (suffix == std::to_string(slot))
			return true;
	return false;
}

bool isGameState(const std::string& name, const Names& stems)
{
	const std::string lower = nameKey(name);
	const auto extension = lower.rfind(".state");
	if (extension == std::string::npos)
		return false;
	const std::string stem = lower.substr(0, extension);
	if (stems.count(stem))
		return true;
	const auto slotMarker = stem.rfind('_');
	if (slotMarker == std::string::npos || !stems.count(stem.substr(0, slotMarker)))
		return false;
	return isSlotSuffix(stem.substr(slotMarker + 1));
}

Names sharedVmuNames()
{
	Names names;
	for (int bus = 0; bus < 4; ++bus)
		for (int slot = 0; slot < 2; ++slot)
		{
			const auto port = hostfs::vmuSlotLabel(bus, slot);
			names.insert(nameKey(hostfs::defaultVmuFileName(port)));
			names.insert(nameKey(hostfs::sharedVmuFileName(port)));
		}
	return names;
}

bool isKnownVmu(const std::string& name, const Names& shared)
{
	const std::string lower = nameKey(name);
	const std::string suffix = nameKey(hostfs::perGameVmuSuffix);
	return shared.count(lower)
		|| (lower.size() > suffix.size() && lower.compare(lower.size() - suffix.size(), suffix.size(), suffix) == 0);
}

bool isLegacyVmu(const std::string& name, const Names& romNames)
{
	const std::string suffix = nameKey(hostfs::perGameVmuSuffix);
	const std::string lower = nameKey(name);
	if (lower.size() <= suffix.size() || lower.compare(lower.size() - suffix.size(), suffix.size(), suffix) != 0)
		return false;
	return romNames.count(lower.substr(0, lower.size() - suffix.size())) != 0;
}

bool hasVmuRoot(const std::string& path)
{
	// Unassigned .bin files can be any binary. A formatted VMU has a 16-byte
	// signature at the start of its final 512-byte block.
	std::unique_ptr<hostfs::File> file(hostfs::storage().openFile(path, "rb"));
	std::array<unsigned char, 16> signature;
	return file && file->seek(vmuSize - 512, SEEK_SET) == 0
		&& file->read(signature.data(), 1, signature.size()) == signature.size()
		&& std::all_of(signature.begin(), signature.end(), [](unsigned char byte) { return byte == 0x55; });
}

std::vector<std::string> configuredRoots(bool vmu)
{
	if (!vmu)
		return config::SavestatePath.get();
	return {config::VMUPath.get()};
}

bool existsIn(const std::string& folder, const std::string& name)
{
	try {
		return !folder.empty() && hostfs::storage().exists(hostfs::storage().getSubPath(folder, name));
	} catch (const hostfs::StorageException&) {
		return false;
	}
}
}

std::string backupVmu(const std::string& source, const Names& reserved)
{
	auto& storage = hostfs::storage();
	const auto original = storage.getFileInfo(source).name;
	const auto dot = original.rfind('.');
	if (dot == std::string::npos || !isVmuName(original))
		return {};

	const auto now = std::time(nullptr);
	std::tm local{};
#ifdef _WIN32
	if (localtime_s(&local, &now) != 0)
#else
	if (!localtime_r(&now, &local))
#endif
		return {};
	char stamp[32];
	if (!std::strftime(stamp, sizeof(stamp), "_%Y-%m-%d_%H-%M-%S", &local))
		return {};

	// Keep the card extension and use the manager's folder even for legacy cards.
	const auto& root = config::VMUPath.get();
	for (int n = 0; n < 1000; ++n)
	{
		const std::string suffix = stamp + (n ? "_" + std::to_string(n) : "") + original.substr(dot);
		size_t length = std::min(dot, 255 - suffix.size());
		while (length && (static_cast<unsigned char>(original[length]) & 0xc0) == 0x80)
			--length;
		const auto name = original.substr(0, length) + suffix;
		if (reserved.count(nameKey(name)))
			continue;
		const auto path = root.empty() ? get_writable_data_path(name) : storage.getSubPath(root, name);
		if (storage.exists(path))
			continue;

		std::unique_ptr<hostfs::File> input(storage.openFile(source, "rb"));
		std::vector<u8> bytes(vmuSize);
		if (!input || input->read(bytes.data(), 1, bytes.size()) != bytes.size() || input->error())
			return {};
		hostfs::AtomicFile staged(storage, path);
		std::unique_ptr<hostfs::File> output(staged.takeFile());
		if (!output || output->write(bytes.data(), 1, bytes.size()) != bytes.size()
				|| !output->flush() || !output->close() || !staged.publishNew())
			return {};
		return name;
	}
	return {};
}

Locations::Locations(const std::vector<std::string>& gamePaths)
{
	for (const auto& path : gamePaths)
	{
		if (path.empty())
			continue;
		try {
			const auto original = gameFileName(path);
			const auto name = nameKey(original);
			romNames.insert(name);
			const auto stem = get_file_basename(original);
			const auto [it, inserted] = gameStems.try_emplace(nameKey(stem), stem);
			if (!inserted && it->second != stem)
				it->second.clear(); // Several spellings exist. Do not guess which game to use.
			const auto folder = hostfs::storage().getParentPath(path);
			if (!folder.empty())
				gameFolders[folder].insert(get_file_basename(name));
		} catch (const hostfs::StorageException&) {
		}
	}
}

std::vector<Entry> Locations::listSaves(bool& incomplete) const
{
	incomplete = false;
	std::vector<Entry> entries;
	Names seenPaths, stateRoots, vmuRoots;
	const Names shared = sharedVmuNames();
	auto scan = [&](const std::string& folder, bool vmu, const Names* stems = nullptr, bool legacy = false) {
		Names& roots = vmu ? vmuRoots : stateRoots;
		if (folder.empty() || !roots.insert(pathKey(folder)).second)
			return;
		std::vector<hostfs::FileInfo> contents;
		try {
			contents = hostfs::storage().listContent(folder);
		} catch (const hostfs::StorageException&) {
			// Optional system search paths may never have been created.
			if (stems || (!legacy && folder == nativeRoot(get_writable_data_path(""))))
				incomplete = true;
			for (const auto& root : configuredRoots(vmu))
				if (folder == root)
					incomplete = true;
			return;
		}
		std::sort(contents.begin(), contents.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
		for (const auto& file : contents)
		{
			if (file.isDirectory)
				continue;
			if (vmu ? !isVmuName(file.name) : !isStateName(file.name))
				continue;
			if (!vmu && stems != nullptr && !isGameState(file.name, *stems))
				continue;
			const bool knownVmu = vmu && isKnownVmu(file.name, shared);
			if (vmu && (stems != nullptr || legacy) && !knownVmu)
				continue;
			size_t size;
			try {
				size = file.size != 0 ? file.size : hostfs::storage().getFileInfo(file.path).size;
				if (vmu && !knownVmu && (size != vmuSize
						|| (get_file_extension(file.name) != "vmu" && !hasVmuRoot(file.path))))
					continue;
			} catch (const hostfs::StorageException&) {
				incomplete = true;
				continue;
			}
			const auto keyPath = pathKey(file.path);
			if ((vmu ? size == vmuSize : size != 0) && seenPaths.insert(keyPath).second)
				entries.push_back({file.name, file.path, size});
		}
	};

	for (const auto& root : configuredRoots(false))
		scan(root, false);
	for (const auto& root : configuredRoots(true))
		scan(root, true);
	for (const auto& root : get_readonly_data_dirs())
	{
		scan(nativeRoot(root), false);
		scan(nativeRoot(root), true);
	}
	std::vector<std::string> orderedFolders;
	for (const auto& folder : gameFolders)
		orderedFolders.push_back(folder.first);
	std::sort(orderedFolders.begin(), orderedFolders.end());
	for (const auto& folder : orderedFolders)
	{
		scan(folder, false, &gameFolders.at(folder));
		scan(folder, true, &gameFolders.at(folder));
	}
	// Older releases kept their active VMU files next to the configuration file.
	scan(nativeRoot(get_writable_config_path("")), true, nullptr, true);

	std::stable_sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.name < b.name; });
	return entries;
}

std::string Locations::localStateName(const std::string& name) const
{
	// The loader derives the filename from the local ROM, including its case.
	// Prefer an exact stem before interpreting a trailing number as a slot.
	const auto stem = get_file_basename(name);
	const auto key = nameKey(stem);
	auto game = gameStems.find(key);
	std::string suffix;
	if (game == gameStems.end())
	{
		const auto marker = key.rfind('_');
		if (marker == std::string::npos || !isSlotSuffix(key.substr(marker + 1)))
			return name;
		game = gameStems.find(key.substr(0, marker));
		if (game == gameStems.end())
			return name;
		suffix = key.substr(marker);
	}
	return game->second.empty() ? name : game->second + suffix + ".state";
}

std::string Locations::destinationFor(const Entry& entry) const
{
	const bool vmu = isVmuName(entry.name);
	const auto writable = get_writable_data_path(entry.name);
	// ROM-named per-game cards are read from the default data directory
	// even when the user configures a separate folder for current cards.
	if (vmu && !config::VMUPath.get().empty() && isLegacyVmu(entry.name, romNames))
		return writable;
	std::string first;
	for (const auto& root : configuredRoots(vmu))
	{
		if (root.empty())
			continue;
		try {
			auto path = hostfs::storage().getSubPath(root, entry.name);
			if (hostfs::storage().exists(path))
				return path;
			if (first.empty())
				first = std::move(path);
		} catch (const hostfs::StorageException&) {
		}
	}
	if (first.empty() || hostfs::storage().exists(writable))
		return writable;
	return first;
}

bool Locations::destinationExists(const Entry& entry) const
{
	if (hostfs::storage().exists(destinationFor(entry)))
		return true;
	const bool vmu = isVmuName(entry.name);
	for (const auto& root : configuredRoots(vmu))
		if (existsIn(root, entry.name))
			return true;
	for (const auto& root : get_readonly_data_dirs())
		if (existsIn(nativeRoot(root), entry.name))
			return true;
	if (vmu && hostfs::storage().exists(get_readonly_config_path(entry.name)))
		return true;
	for (const auto& folder : gameFolders)
		if ((vmu || isGameState(entry.name, folder.second)) && existsIn(folder.first, entry.name))
			return true;
	return false;
}

std::string Locations::freeStateSlotName(const Entry& entry, const Names& reserved) const
{
	const auto extension = entry.name.find_last_of('.');
	auto stem = entry.name.substr(0, extension);
	const auto marker = stem.rfind('_');
	// Prefer an exact game name, including titles whose names end in a slot-like suffix.
	bool exact = false;
	bool numbered = false;
	for (const auto& folder : gameFolders)
	{
		exact |= folder.second.count(nameKey(stem)) != 0;
		numbered |= isGameState(entry.name, folder.second);
	}
	if (!exact)
	{
		if (!numbered || marker == std::string::npos)
			return {};
		stem.resize(marker);
	}
	Entry target = entry;
	// NUM_SAVE_SLOTS itself is the automatic slot, overwritten on game exit.
	for (int slot = 0; slot < NUM_SAVE_SLOTS; ++slot)
	{
		target.name = stem + (slot == 0 ? "" : "_" + std::to_string(slot)) + ".state";
		if (isStateName(target.name) && !reserved.count(nameKey(target.name)) && !destinationExists(target))
			return target.name;
	}
	return {};
}
}
