// Copyright 2026 The Hollycast Authors
// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#include "phone_vmu_backup.h"

#ifdef HAVE_PHONE_VMU
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <fstream>
#include <string_view>
#include <utility>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#endif

namespace phone_vmu
{
namespace fs = std::filesystem;
namespace
{
constexpr std::string_view Marker = ".phone-backup-";

bool digits(std::string_view text)
{
	return text.find_first_not_of("0123456789") == text.npos;
}

std::string cardName(const fs::path& path)
{
	const std::string filename = path.filename().u8string();
	const auto marker = filename.rfind(Marker);
	if (marker == std::string::npos || marker == 0)
		return {};
	const std::string_view stamp = std::string_view(filename).substr(marker + Marker.size());
	if ((stamp.size() != 15 && stamp.size() != 22) || stamp[8] != '-'
			|| !digits(stamp.substr(0, 8)) || !digits(stamp.substr(9, 6)))
		return {};
	if (stamp.size() == 22 && (stamp[15] != '-' || !digits(stamp.substr(16))))
		return {};
	return filename.substr(0, marker);
}

template<typename Visitor>
void visitBackups(const fs::path& directory, Visitor visit, std::error_code& ec)
{
	for (fs::directory_iterator it(directory.empty() ? fs::path(".") : directory, ec), end;
			!ec && it != end; it.increment(ec))
	{
		const std::string name = cardName(it->path());
		std::error_code fileError;
		if (!name.empty() && it->is_regular_file(fileError))
			visit(name, it->path());
	}
}

template<typename Write>
std::error_code writeExclusive(const fs::path& path, Write write)
{
#ifdef _WIN32
	// The MSVCRT used by MinGW rejects fopen's C11 "x" flag. Keep
	// exclusive creation atomic even when two backups share a timestamp.
	const int fd = _wopen(path.c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
	if (fd < 0)
		return { errno, std::generic_category() };
	FILE *file = _fdopen(fd, "wb");
	if (file == nullptr)
	{
		const int error = errno;
		_close(fd);
		std::error_code ignored;
		fs::remove(path, ignored);
		return { error, std::generic_category() };
	}
#else
	FILE *file = std::fopen(path.c_str(), "wbx");
	if (file == nullptr)
		return { errno, std::generic_category() };
#endif
	const bool written = write(file);
	if (std::fclose(file) == 0 && written)
		return {};
	std::error_code ignored;
	fs::remove(path, ignored);
	return std::make_error_code(std::errc::io_error);
}

std::error_code writeImage(const fs::path& path, const std::uint8_t *data, std::size_t size)
{
	return writeExclusive(path, [&](FILE *file) { return std::fwrite(data, 1, size, file) == size; });
}

std::error_code copyCard(const fs::path& source, const fs::path& destination)
{
	std::ifstream input(source, std::ios::binary);
	if (!input)
		return std::make_error_code(std::errc::io_error);
	return writeExclusive(destination, [&](FILE *file) {
		std::array<char, 8192> block;
		while (input)
		{
			input.read(block.data(), block.size());
			const auto count = static_cast<std::size_t>(input.gcount());
			if (std::fwrite(block.data(), 1, count, file) != count)
				return false;
		}
		return input.eof() && !input.bad();
	});
}

template<typename Write>
fs::path createBackup(const fs::path& card, std::time_t now, Write write)
{
	std::tm local {};
#ifdef _WIN32
	if (localtime_s(&local, &now) != 0)
#else
	if (localtime_r(&now, &local) == nullptr)
#endif
		return {};
	char stamp[16];
	if (std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local) == 0)
		return {};

	const std::string filename = card.filename().u8string();
	const std::string base = filename + std::string(Marker) + stamp;
	unsigned suffix = 0;
	std::error_code ec;
	visitBackups(card.parent_path(), [&](const std::string& name, const fs::path& path) {
		if (name != filename)
			return;
		const std::string found = path.filename().u8string();
		if (found.compare(0, base.size(), base) == 0)
		{
			const unsigned sequence = found == base ? 0 : std::stoul(found.substr(base.size() + 1));
			suffix = std::max(suffix, sequence + 1);
		}
	}, ec);
	if (ec)
		return {};
	for (; suffix <= 999999; ++suffix)
	{
		std::string name = base;
		if (suffix != 0)
		{
			const std::string number = std::to_string(suffix);
			name += "-" + std::string(6 - number.size(), '0') + number;
		}
		const fs::path path = card.parent_path() / fs::u8path(name);
		ec = write(path);
		if (ec == std::errc::file_exists)
			continue;
		return ec ? fs::path() : path;
	}
	return {};
}

void pruneBackups(const fs::path& card, const fs::path& keep, const fs::path& selected = {})
{
	const std::string filename = card.filename().u8string();
	const fs::path keptPath = keep.lexically_normal();
	const fs::path selectedPath = selected.lexically_normal();
	std::vector<fs::path> snapshots;
	std::error_code ec;
	visitBackups(card.parent_path(), [&](const std::string& name, const fs::path& path) {
		if (name == filename)
			snapshots.push_back(path);
	}, ec);
	if (ec || snapshots.size() <= 5)
		return;

	std::sort(snapshots.begin(), snapshots.end());
	std::size_t excess = snapshots.size() - 5;
	for (const fs::path& path : snapshots)
	{
		const fs::path normalized = path.lexically_normal();
		if (normalized == keptPath || normalized == selectedPath)
			continue;
		if (!fs::remove(path, ec) && ec)
			break;
		if (--excess == 0)
			break;
	}
}
}

std::vector<CardBackup> listBackups(const std::vector<fs::path>& directories)
{
	std::vector<CardBackup> result;
	for (const fs::path& directory : directories)
	{
		std::error_code ec;
		visitBackups(directory, [&](const std::string& name, const fs::path& path) {
			const std::string stamp = path.filename().u8string().substr(name.size() + Marker.size());
			std::string timestamp = stamp.substr(0, 4) + "-" + stamp.substr(4, 2) + "-" + stamp.substr(6, 2)
					+ " " + stamp.substr(9, 2) + ":" + stamp.substr(11, 2) + ":" + stamp.substr(13, 2);
			if (stamp.size() > 15)
				timestamp += " (#" + std::to_string(std::stoul(stamp.substr(16))) + ")";
			result.push_back({path.parent_path() / fs::u8path(name), path, std::move(timestamp)});
		}, ec);
	}
	std::sort(result.begin(), result.end(), [](const CardBackup& a, const CardBackup& b) {
		return a.card == b.card ? a.snapshot > b.snapshot : a.card < b.card;
	});
	result.erase(std::unique(result.begin(), result.end(), [](const CardBackup& a, const CardBackup& b) {
		return a.snapshot == b.snapshot;
	}), result.end());
	return result;
}

std::vector<CardBackup> newestBackups(const std::vector<fs::path>& directories)
{
	auto result = listBackups(directories);
	result.erase(std::unique(result.begin(), result.end(), [](const CardBackup& a, const CardBackup& b) {
		return a.card == b.card;
	}), result.end());
	return result;
}

bool backupCard(const fs::path& card, const std::uint8_t *data, std::size_t size, std::time_t now)
{
	if (data == nullptr || size != CardSize)
		return false;
	const fs::path snapshot = createBackup(card, now, [&](const fs::path& path) { return writeImage(path, data, size); });
	if (snapshot.empty())
		return false;
	pruneBackups(card, snapshot);
	return true;
}

bool restoreCard(const CardBackup& backup, std::time_t now)
{
	const std::string name = cardName(backup.snapshot);
	if (name.empty() || (backup.snapshot.parent_path() / fs::u8path(name)).lexically_normal() != backup.card.lexically_normal())
		return false;
	std::vector<std::uint8_t> data(CardSize);
	std::ifstream in(backup.snapshot, std::ios::binary);
	if (!in.read(reinterpret_cast<char *>(data.data()), data.size()) || in.peek() != std::ifstream::traits_type::eof() || in.bad())
		return false;
	fs::path temp = backup.card;
	temp += ".phone-restore.tmp";
	std::error_code ec = writeImage(temp, data.data(), data.size());
	for (unsigned suffix = 1; ec == std::errc::file_exists && suffix <= 999999; ++suffix)
	{
		temp = backup.card;
		temp += ".phone-restore.tmp-" + std::to_string(suffix);
		ec = writeImage(temp, data.data(), data.size());
	}
	if (ec)
		return false;
	fs::path previous;
	if (fs::exists(backup.card, ec))
	{
		previous = createBackup(backup.card, now, [&](const fs::path& path) { return copyCard(backup.card, path); });
		if (previous.empty())
			ec = std::make_error_code(std::errc::io_error);
	}
	if (!ec)
		fs::rename(temp, backup.card, ec);
	if (!ec)
	{
		// Keep the undo snapshot even when the local clock predates the retained backups.
		if (!previous.empty())
			pruneBackups(backup.card, previous, backup.snapshot);
		return true;
	}
	fs::remove(temp, ec);
	return false;
}
}
#endif
