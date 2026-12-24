// Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace vmu_editor
{
using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;
using DirectoryEntry = std::array<Byte, 32>;
constexpr unsigned BlockSize = 512;
constexpr unsigned UserBlocks = 200;
constexpr unsigned CardBytes = 256 * BlockSize;
constexpr unsigned MaxSaveBytes = UserBlocks * BlockSize;
constexpr Byte DataFile = 0x33;
constexpr Byte GameFile = 0xcc;

struct Error : std::runtime_error
{
	using std::runtime_error::runtime_error;
};

// A File keeps the complete 32-byte directory record and all allocated data blocks.
// A standalone VMS can have an unpadded final block; insert pads only that tail.
struct File
{
	DirectoryEntry record{};
	Bytes bytes;
};

struct Preview
{
	std::string title, description, app;
	// One to three consecutive 32x32 frames, low byte red, high byte alpha.
	static constexpr unsigned FramePixels = 32 * 32;
	std::vector<std::uint32_t> icon;
	unsigned animationSpeed = 0;
	const std::uint32_t* frameAt(double seconds) const;
};

struct Entry
{
	unsigned offset = 0;
	DirectoryEntry record{};
	std::vector<unsigned> chain;
	std::string name, timestamp, issue;
	Preview details;
	unsigned blocks() const;

	bool copyProtected() const { return record[1] != 0; }
};

struct Index
{
	unsigned fat = 0, freeBlocks = 0;
	std::vector<unsigned> vacant;
	std::vector<Entry> entries;
	std::string issue;

	bool editable() const { return issue.empty(); }
};

// inspect retains occupied rows even when their metadata, chain or icon is bad.
// If system metadata is damaged, only safely reachable directory blocks are listed.
Index inspect(const Bytes& image);
// Decode each safe entry once for display. Ordinary filesystem checks skip artwork.
Index listCard(const Bytes& image);
File extract(const Bytes& image, unsigned offset);
Preview preview(const File& file);
Bytes insert(const Bytes& image, const File& file);
Bytes erase(const Bytes& image, unsigned offset);
// Offline transfers preserve the copy flag and all directory bytes except the first block address.
Bytes copyTo(const Bytes& src, unsigned offset, const Bytes& dst);

namespace detail
{
unsigned le16(const Byte* p);
std::uint32_t le32(const Byte* p);
void put16(Byte* p, unsigned x);
void put32(Byte* p, std::uint32_t x);
void require(bool condition, const char* message);
std::string rawField(const Byte* p, std::size_t n);
std::string displayField(const Byte* p, std::size_t n);
std::string nameKey(const DirectoryEntry& d);
bool validCardName(const DirectoryEntry& d);
std::string timestamp(const Byte* p);
bool validDate(unsigned year, unsigned month, unsigned day, unsigned hour, unsigned minute, unsigned second);
void checkRecord(const File& f);
} // namespace detail
} // namespace vmu_editor
