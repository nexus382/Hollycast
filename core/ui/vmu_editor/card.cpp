// Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#include "card.h"

#include <algorithm>
#include <cstdio>
#include <set>

namespace vmu_editor
{
namespace detail
{
unsigned le16(const Byte* p)
{
	return p[0] | (unsigned(p[1]) << 8);
}

std::uint32_t le32(const Byte* p)
{
	return le16(p) | (std::uint32_t(le16(p + 2)) << 16);
}

void put16(Byte* p, unsigned x)
{
	p[0] = Byte(x);
	p[1] = Byte(x >> 8);
}

void put32(Byte* p, std::uint32_t x)
{
	put16(p, x);
	put16(p + 2, x >> 16);
}

void require(bool condition, const char* message)
{
	if (!condition)
		throw Error(message);
}

std::string rawField(const Byte* p, std::size_t n)
{
	while (n && (p[n - 1] == 0 || p[n - 1] == ' '))
		--n;
	return {reinterpret_cast<const char*>(p), n};
}

std::string displayField(const Byte* p, std::size_t n)
{
	// Original names may contain legacy-encoded bytes, not UTF-8. Preserve their exact
	// identity and do not pass control bytes, embedded NULs or invalid UTF-8 to ImGui.
	std::string out;
	constexpr char hex[] = "0123456789ABCDEF";
	for (unsigned char c : rawField(p, n)) {
		if (c >= 32 && c <= 126)
			out += static_cast<char>(c);
		else {
			out += "\\x";
			out += hex[c >> 4];
			out += hex[c & 15];
		}
	}
	return out;
}

std::string nameKey(const DirectoryEntry& d)
{
	std::string s = rawField(d.data() + 4, 12);
	for (char& c : s)
		if (c >= 'a' && c <= 'z')
			c = char(c - 'a' + 'A');
	return s;
}

bool validCardName(const DirectoryEntry& d)
{
	const auto s = rawField(d.data() + 4, 12);
	return !s.empty() && s.find('\0') == std::string::npos;
}

bool validDate(unsigned y, unsigned mo, unsigned day, unsigned h, unsigned m, unsigned s)
{
	constexpr unsigned days[] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	if (!y || y > 9999 || mo < 1 || mo > 12 || !day || h > 23 || m > 59 || s > 59)
		return false;
	return day <= days[mo] + (mo == 2 && y % 4 == 0 && (y % 100 != 0 || y % 400 == 0));
}

std::string timestamp(const Byte* p)
{
	unsigned v[7]{};
	for (unsigned i = 0; i < 7; ++i) {
		if ((p[i] & 15) > 9 || (p[i] >> 4) > 9)
			return {};
		v[i] = (p[i] >> 4) * 10 + (p[i] & 15);
	}
	const unsigned y = 100 * v[0] + v[1];
	if (!validDate(y, v[2], v[3], v[4], v[5], v[6]))
		return {};
	char buf[32];
	std::snprintf(buf, sizeof buf, "%04u-%02u-%02u %02u:%02u:%02u", y, v[2], v[3], v[4], v[5], v[6]);
	return buf;
}

void checkRecord(const File& f)
{
	const auto& d = f.record;
	require(d[0] == DataFile || d[0] == GameFile, "Unsupported VMU file type.");
	require(d[1] == 0 || d[1] == 0xff, "Unrecognized copy-protection flag.");
	require(validCardName(d), "Invalid VMU directory name.");
	require(!f.bytes.empty() && f.bytes.size() <= MaxSaveBytes, "Invalid save size.");
	require(le16(d.data() + 24) == (f.bytes.size() + BlockSize - 1) / BlockSize,
	        "Save length and directory size disagree.");
	const bool game = d[0] == GameFile;
	require(le16(d.data() + 26) == unsigned(game) && (!game || f.bytes.size() > BlockSize),
	        "Invalid VMU header location.");
}
} // namespace detail

using namespace detail;

namespace
{
constexpr unsigned End = 0xfffa, Bad = 0xfffb, Free = 0xfffc;

unsigned fatAt(const Bytes& b, unsigned fat, unsigned block)
{
	return le16(&b[fat * BlockSize + block * 2]);
}

void setFat(Bytes& b, unsigned fat, unsigned block, unsigned next)
{
	put16(&b[fat * BlockSize + block * 2], next);
}

void ensureEditable(const Index& i)
{
	if (!i.editable())
		throw Error(i.issue);
}

const Entry& entryAt(const Index& i, unsigned offset)
{
	auto it = std::find_if(i.entries.begin(), i.entries.end(),
	                       [offset](const Entry& e) { return e.offset == offset; });
	require(it != i.entries.end(), "The selected directory entry no longer exists.");
	if (!it->issue.empty())
		throw Error(it->issue);
	return *it;
}
} // namespace

unsigned Entry::blocks() const
{
	return le16(record.data() + 24);
}

Index inspect(const Bytes& b)
{
	Index out;
	auto bad = [&out](const char* msg) {
		if (out.issue.empty())
			out.issue = msg;
	};
	if (b.size() != CardBytes) {
		bad("Only standard 128 KiB cards are supported.");
		return out;
	}
	const Byte* root = &b[255 * BlockSize];
	if (!std::all_of(root, root + 16, [](Byte c) { return c == 0x55; })) {
		bad("Unformatted VMU or invalid root.");
		return out;
	}
	const unsigned fat = le16(root + 0x46), dirCount = le16(root + 0x4c);
	unsigned dir = le16(root + 0x4a);
	if (le16(root + 0x48) != 1 || fat < UserBlocks || fat >= 255 || !dirCount || dirCount > 13 ||
	    le16(root + 0x50) != UserBlocks) {
		bad("Unsupported allocation layout (expected the standard 200 user blocks).");
		return out;
	}
	out.fat = fat;
	if (fatAt(b, fat, fat) != End || fatAt(b, fat, 255) != End)
		bad("Invalid FAT or root allocation.");
	std::array<bool, 256> seenDir{};
	std::array<int, UserBlocks> owner{};
	owner.fill(-1);
	std::set<std::string> names;
	for (unsigned n = 0; n < dirCount; ++n) {
		if (dir < UserBlocks || dir >= 255 || dir == fat || seenDir[dir]) {
			bad("Invalid directory link.");
			break;
		}
		seenDir[dir] = true;
		for (unsigned slot = 0; slot < 16; ++slot) {
			const unsigned off = dir * BlockSize + slot * 32;
			const Byte* d = &b[off];
			if (!d[0]) {
				out.vacant.push_back(off);
				continue;
			}
			auto& e = out.entries.emplace_back();
			std::copy_n(d, 32, e.record.begin());
			e.offset = off;
			e.name = displayField(d + 4, 12);
			e.timestamp = timestamp(d + 16);
			auto malformed = [&](const char* msg) {
				if (e.issue.empty())
					e.issue = msg;
				bad("Card contains damaged or unsupported entries. Editing is disabled.");
			};
			const bool game = d[0] == GameFile;
			if (d[0] != DataFile && !game)
				malformed("Unknown file type");
			if (d[1] != 0 && d[1] != 0xff)
				malformed("Unrecognized protection flag");
			if (!validCardName(e.record) || !names.insert(nameKey(e.record)).second)
				malformed("Empty, ambiguous or duplicate name");
			unsigned block = le16(d + 2);
			const auto count = e.blocks();
			if (!count || count > UserBlocks || le16(d + 26) != unsigned(game))
				malformed("Invalid size or header offset");
			if (game && (block != 0 || count < 2))
				malformed("Invalid mini-game extent");
			for (unsigned j = 0; j < std::min(count, UserBlocks); ++j) {
				if (block >= UserBlocks) {
					malformed("File points outside the user area");
					break;
				}
				if (owner[block] >= 0) {
					out.entries[static_cast<std::size_t>(owner[block])].issue = "Overlapping or cyclic allocation";
					malformed("Overlapping or cyclic allocation");
					break;
				}
				owner[block] = static_cast<int>(out.entries.size() - 1);
				e.chain.push_back(block);
				if (game && block != j)
					malformed("Non-contiguous mini-game");
				block = fatAt(b, fat, block);
			}
			if (block != End || e.chain.size() != count)
				malformed("File length and FAT chain disagree");
		}
		dir = fatAt(b, fat, dir); // Directory blocks are a FAT chain; do not assume descending block numbers.
	}
	if (dir != End)
		bad("Directory length does not match the root.");
	for (unsigned block = 0; block < UserBlocks; ++block) {
		const auto next = fatAt(b, fat, block);
		if (next == Free)
			++out.freeBlocks;
		if (owner[block] < 0 && next != Free && next != Bad)
			bad("Unreferenced user blocks. Editing is disabled.");
	}
	return out;
}

namespace
{
// Only called with a complete, validated chain from the same image.
File readEntry(const Bytes& image, const Entry& entry)
{
	File out{entry.record, {}};
	out.bytes.reserve(entry.chain.size() * BlockSize);
	for (unsigned block : entry.chain) {
		const auto p = image.begin() + block * BlockSize;
		out.bytes.insert(out.bytes.end(), p, p + BlockSize);
	}
	return out;
}
} // namespace

Index listCard(const Bytes& image)
{
	auto index = inspect(image);
	// Inspect the entire directory first. A later entry may share an earlier one's blocks.
	for (auto& e : index.entries)
		if (e.issue.empty())
			e.details = preview(readEntry(image, e));
	return index;
}

File extract(const Bytes& image, unsigned offset)
{
	const auto index = inspect(image);
	return readEntry(image, entryAt(index, offset));
}

Bytes insert(const Bytes& image, const File& file)
{
	const auto i = inspect(image);
	ensureEditable(i);
	checkRecord(file);
	require(!i.vacant.empty(), "The destination directory is full.");
	const auto count = le16(file.record.data() + 24);
	require(count <= i.freeBlocks, "Not enough free blocks on the destination.");
	const auto key = nameKey(file.record);
	for (const auto& e : i.entries)
		require(nameKey(e.record) != key, "A file with that VMU name already exists; nothing was overwritten.");
	const bool game = file.record[0] == GameFile;
	std::vector<unsigned> allocation;
	for (unsigned k = 0; k < UserBlocks && allocation.size() < count; ++k) {
		const auto block = game ? k : UserBlocks - 1 - k;
		if (fatAt(image, i.fat, block) == Free)
			allocation.push_back(block);
		else if (game)
			throw Error("A mini-game needs consecutive free blocks starting at zero.");
	}
	require(allocation.size() == count, "Could not allocate enough file blocks.");
	Bytes out = image;
	const unsigned slot = i.vacant.front();
	std::copy(file.record.begin(), file.record.end(), out.begin() + slot);
	put16(&out[slot + 2], allocation.front());
	for (unsigned k = 0; k < count; ++k) {
		const auto at = allocation[k] * BlockSize;
		const auto len = std::min<std::size_t>(BlockSize, file.bytes.size() - k * BlockSize);
		std::copy_n(file.bytes.begin() + k * BlockSize, len, out.begin() + at);
		std::fill(out.begin() + at + len, out.begin() + at + BlockSize, 0);
		setFat(out, i.fat, allocation[k], k + 1 == count ? End : allocation[k + 1]);
	}
	ensureEditable(inspect(out));
	return out;
}

Bytes erase(const Bytes& image, unsigned offset)
{
	const auto i = inspect(image);
	ensureEditable(i);
	const auto& e = entryAt(i, offset);
	Bytes out = image;
	for (unsigned block : e.chain)
		setFat(out, i.fat, block, Free);
	std::fill_n(out.begin() + e.offset, 32, 0);
	ensureEditable(inspect(out));
	return out;
}

Bytes copyTo(const Bytes& src, unsigned offset, const Bytes& dst)
{
	const auto index = inspect(src);
	ensureEditable(index);
	return insert(dst, readEntry(src, entryAt(index, offset)));
}
} // namespace vmu_editor
