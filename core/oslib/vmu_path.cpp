/*
	Copyright 2021 flyinghead
	Portions Copyright 2026 The Hollycast Authors

	This file is part of Flycast.

    Flycast is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    Flycast is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Flycast.  If not, see <https://www.gnu.org/licenses/>.
 */
#include "vmu_path.h"
#include "cfg/option.h"
#include "stdclass.h"
#include "storage.h"
#include <cstring>
#include <string_view>
#include <vector>
#if defined(_WIN32) && !defined(TARGET_UWP)
#include <windows.h>
#include <io.h>
#include <nowide/stackstring.hpp>
#elif defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__DragonFly__)
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace hostfs {

bool hasVmuExtension(const std::string& name)
{
	const auto extension = get_file_extension(name);
	return extension == "bin" || extension == "vmu";
}

bool isConfiguredVmuFileNameValid(const std::string& name)
{
	if (name.find_first_of("/\\:*?|<>\"") != std::string::npos)
		return false;
	std::string lower = name;
	string_tolower(lower);
	return lower != "dc_nvmem.bin" && lower != "dc_flash.bin" && hasVmuExtension(lower);
}

std::string sharedVmuFileName(const std::string& port)
{
	if (port.size() == 2 && port[0] >= 'A' && port[0] <= 'D' && port[1] >= '1' && port[1] <= '2')
	{
		const auto& selected = config::MapleVmuSlotFileNames[port[0] - 'A'][port[1] - '1'].get();
		if (isConfiguredVmuFileNameValid(selected))
			return selected;
	}
	return defaultVmuFileName(port);
}

static std::string customVmuFilePath(const std::string& name)
{
	if (!config::VMUPath.get().empty())
	{
		try {
			return storage().getSubPath(config::VMUPath, name);
		} catch (const StorageException&) {
		}
	}
	return {};
}

std::string findVmuFile(const std::string& name)
{
	const auto custom = customVmuFilePath(name);
	if (!custom.empty())
	{
		try {
			if (storage().exists(custom))
				return custom;
		} catch (const StorageException&) {
		}
	}
	const auto writable = get_writable_data_path(name);
	if (file_exists(writable))
		return writable;
	const auto readable = get_readonly_data_path(name);
	return storage().exists(readable) ? readable : std::string();
}

bool isPerGameVmu(const std::string& port)
{
	return port == "A1" && config::PerGameVmu
			&& ((settings.platform.isConsole() && !settings.content.gameId.empty()) || !settings.content.path.empty());
}

std::string getVmuPath(const std::string& port, bool save)
{
	std::string vmuName;
	if (isPerGameVmu(port))
	{
		if (settings.platform.isConsole() && !settings.content.gameId.empty())
		{
			constexpr std::string_view INVALID_CHARS { " /\\:*?|<>\"" };
			vmuName = settings.content.gameId;
			for (char &c: vmuName)
				if (INVALID_CHARS.find(c) != INVALID_CHARS.npos)
					c = '_';
			vmuName += perGameVmuSuffix;
		}
		else
			return get_game_save_prefix() + perGameVmuSuffix;
	}

	if (vmuName.empty())
		vmuName = sharedVmuFileName(port);

	if (save)
	{
		const auto custom = customVmuFilePath(vmuName);
		return custom.empty() ? get_writable_data_path(vmuName) : custom;
	}

	const auto found = findVmuFile(vmuName);
	if (!found.empty())
		return found;
	if (isPerGameVmu(port) && !settings.content.path.empty())
	{
		// Older standalone releases named per-game cards after the ROM.
		const auto legacy = get_game_save_prefix() + perGameVmuSuffix;
		try {
			if (storage().exists(legacy))
				return legacy;
		} catch (const StorageException&) {
			// Preserve the candidate path when its existence cannot be checked.
			// Setup can then distinguish an unreadable card from a missing one.
			return legacy;
		}
	}
	// VMU saves used to live in .reicast, outside its data directory.
	const auto legacy = get_readonly_config_path(vmuName);
	return file_exists(legacy) ? legacy : get_writable_data_path(vmuName);
}

bool shareVmuFile(FILE *file)
{
#if defined(LOCK_SH) && defined(LOCK_NB)
	// The lock lives with the open file. Never block emulation for cleanup.
	return flock(fileno(file), LOCK_SH | LOCK_NB) == 0;
#elif defined(_WIN32) && !defined(TARGET_UWP)
	return true; // Windows enforces sharing when we reopen for deletion.
#else
	return false;
#endif
}

bool removeUnusedVmu(FILE *&file, const std::string& path, const void *blank, std::size_t size)
{
	if (file == nullptr || std::ferror(file) || std::fflush(file) != 0
			|| customStorage().isKnownPath(path) || customStorage().isKnownPathForWrite(path))
		return false;
	std::vector<unsigned char> bytes(size);
#if defined(_WIN32) && !defined(TARGET_UWP)
	BY_HANDLE_FILE_INFORMATION original{};
	const HANDLE handle = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(file)));
	if (!GetFileInformationByHandle(handle, &original) || original.nNumberOfLinks != 1
			|| (original.nFileIndexLow == 0 && original.nFileIndexHigh == 0))
		return false;
	// The CRT handle does not share delete access. Reopen exclusively and
	// verify identity again, then delete by handle so a replacement is safe.
	nowide::wstackstring name;
	if (!name.convert(path.c_str()))
		return false;
	const int result = std::fclose(file);
	file = nullptr;
	if (result != 0)
		return false;
	const HANDLE current = CreateFileW(name.get(), GENERIC_READ | DELETE, 0, nullptr, OPEN_EXISTING,
			FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
	if (current == INVALID_HANDLE_VALUE)
		return false;
	BY_HANDLE_FILE_INFORMATION info{};
	DWORD count = 0;
	FILE_DISPOSITION_INFO disposition{ TRUE };
	const bool removed = GetFileInformationByHandle(current, &info)
			&& !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_READONLY))
			&& info.nNumberOfLinks == 1 && info.dwVolumeSerialNumber == original.dwVolumeSerialNumber
			&& info.nFileIndexHigh == original.nFileIndexHigh && info.nFileIndexLow == original.nFileIndexLow
			&& info.nFileSizeHigh == 0 && info.nFileSizeLow == size
			&& ReadFile(current, bytes.data(), static_cast<DWORD>(size), &count, nullptr) && count == size
			&& std::memcmp(blank, bytes.data(), size) == 0
			&& SetFileInformationByHandle(current, FileDispositionInfo, &disposition, sizeof(disposition));
	CloseHandle(current);
	return removed;
#elif defined(LOCK_EX) && defined(LOCK_NB)
	const int fd = fileno(file);
	struct stat opened{}, named{};
	if (flock(fd, LOCK_EX | LOCK_NB) != 0 || fstat(fd, &opened) != 0 || !S_ISREG(opened.st_mode)
			|| opened.st_nlink != 1 || opened.st_ino == 0 || opened.st_size != static_cast<off_t>(size)
			|| std::fseek(file, 0, SEEK_SET) != 0 || std::fread(bytes.data(), 1, size, file) != size
			|| std::ferror(file) || std::memcmp(blank, bytes.data(), size) != 0)
		return false;
	// Keep the descriptor locked through unlink. Don't follow a symlink or
	// remove another file placed at this path while the game was running.
	return lstat(path.c_str(), &named) == 0 && S_ISREG(named.st_mode) && named.st_nlink == 1
			&& (named.st_mode & (S_IWUSR | S_IWGRP | S_IWOTH)) != 0
			&& named.st_dev == opened.st_dev && named.st_ino == opened.st_ino && named.st_size == opened.st_size
			&& unlink(path.c_str()) == 0;
#else
	return false;
#endif
}

}
