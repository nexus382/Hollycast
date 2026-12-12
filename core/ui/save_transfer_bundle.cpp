// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#include "save_transfer_bundle.h"
#include "oslib/storage.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <unordered_set>
#include <utility>
#include <zlib.h>

namespace save_transfer
{
namespace
{
// Version 1 is magic, entry count, then repeated records of name length, data
// length, UTF-8 name, payload and payload CRC-32. Integers are little-endian.
// A trailing checksum allows export to document providers without output seeks.
constexpr std::array<unsigned char, 8> magic = { 'H', 'C', 'S', 'A', 'V', 'E', 0, 1 };
constexpr uint32_t maxEntries = 4096;
constexpr size_t maxNameSize = 255;
constexpr uint64_t vmuSize = 128 * 1024;
constexpr uint64_t maxEntrySize = 512 * 1024 * 1024;
constexpr uint64_t maxBundleSize = 0x7fffffff; // Includes headers on 32-bit hosts.
constexpr uint64_t recordOverhead = 4 + 8 + 4;

void readBytes(hostfs::File& file, void* data, size_t size)
{
	if (file.read(data, 1, size) != size)
		throw std::runtime_error("Could not read the complete save bundle data");
}

void writeBytes(hostfs::File& file, const void* data, size_t size)
{
	if (file.write(data, 1, size) != size)
		throw std::runtime_error("Could not write the save bundle data");
}

template<typename T>
T readInteger(hostfs::File& file)
{
	std::array<unsigned char, sizeof(T)> bytes;
	readBytes(file, bytes.data(), bytes.size());
	T value = 0;
	for (size_t i = 0; i < bytes.size(); ++i)
		value |= static_cast<T>(bytes[i]) << (8 * i);
	return value;
}

template<typename T>
void writeInteger(hostfs::File& file, T value)
{
	std::array<unsigned char, sizeof(T)> bytes;
	for (size_t i = 0; i < bytes.size(); ++i)
		bytes[i] = static_cast<unsigned char>(value >> (8 * i));
	writeBytes(file, bytes.data(), bytes.size());
}

std::string asciiLower(std::string_view name)
{
	std::string lower(name);
	for (char& c : lower)
		if (c >= 'A' && c <= 'Z')
			c += 'a' - 'A';
	return lower;
}

bool readCodePoint(std::string_view& input, uint32_t& codePoint)
{
	const auto lead = static_cast<unsigned char>(input.front());
	input.remove_prefix(1);
	if (lead < 0x80)
	{
		codePoint = lead;
		return true;
	}
	if (lead < 0xc2 || lead > 0xf4)
		return false;
	const unsigned count = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
	if (input.size() < count)
		return false;
	codePoint = lead & (0x7f >> (count + 1));
	for (unsigned i = 0; i < count; ++i)
	{
		const auto next = static_cast<unsigned char>(input[i]);
		if ((next & 0xc0) != 0x80)
			return false;
		codePoint = (codePoint << 6) | (next & 0x3f);
	}
	input.remove_prefix(count);
	return !(count == 2 && codePoint < 0x800)
		&& !(count == 3 && codePoint < 0x10000)
		&& !(codePoint >= 0xd800 && codePoint <= 0xdfff)
		&& codePoint <= 0x10ffff;
}

// Generated from Unicode 15.0 default case folding (Python str.casefold).
// Run length and stride compact consecutive single-code-point mappings.
struct FoldRange
{
	uint32_t first;
	uint32_t last;
	uint32_t stride;
	int32_t delta;
};
constexpr FoldRange foldRanges[] = {
	{ 0x41, 0x5a, 1, 32 }, { 0xb5, 0xb5, 1, 775 }, { 0xc0, 0xd6, 1, 32 },
	{ 0xd8, 0xde, 1, 32 }, { 0x100, 0x12e, 2, 1 }, { 0x132, 0x136, 2, 1 },
	{ 0x139, 0x147, 2, 1 }, { 0x14a, 0x176, 2, 1 }, { 0x178, 0x178, 1, -121 },
	{ 0x179, 0x17d, 2, 1 }, { 0x17f, 0x17f, 1, -268 }, { 0x181, 0x181, 1, 210 },
	{ 0x182, 0x184, 2, 1 }, { 0x186, 0x186, 1, 206 }, { 0x187, 0x187, 1, 1 },
	{ 0x189, 0x18a, 1, 205 }, { 0x18b, 0x18b, 1, 1 }, { 0x18e, 0x18e, 1, 79 },
	{ 0x18f, 0x18f, 1, 202 }, { 0x190, 0x190, 1, 203 }, { 0x191, 0x191, 1, 1 },
	{ 0x193, 0x193, 1, 205 }, { 0x194, 0x194, 1, 207 }, { 0x196, 0x196, 1, 211 },
	{ 0x197, 0x197, 1, 209 }, { 0x198, 0x198, 1, 1 }, { 0x19c, 0x19c, 1, 211 },
	{ 0x19d, 0x19d, 1, 213 }, { 0x19f, 0x19f, 1, 214 }, { 0x1a0, 0x1a4, 2, 1 },
	{ 0x1a6, 0x1a6, 1, 218 }, { 0x1a7, 0x1a7, 1, 1 }, { 0x1a9, 0x1a9, 1, 218 },
	{ 0x1ac, 0x1ac, 1, 1 }, { 0x1ae, 0x1ae, 1, 218 }, { 0x1af, 0x1af, 1, 1 },
	{ 0x1b1, 0x1b2, 1, 217 }, { 0x1b3, 0x1b5, 2, 1 }, { 0x1b7, 0x1b7, 1, 219 },
	{ 0x1b8, 0x1b8, 1, 1 }, { 0x1bc, 0x1bc, 1, 1 }, { 0x1c4, 0x1c4, 1, 2 },
	{ 0x1c5, 0x1c5, 1, 1 }, { 0x1c7, 0x1c7, 1, 2 }, { 0x1c8, 0x1c8, 1, 1 },
	{ 0x1ca, 0x1ca, 1, 2 }, { 0x1cb, 0x1db, 2, 1 }, { 0x1de, 0x1ee, 2, 1 },
	{ 0x1f1, 0x1f1, 1, 2 }, { 0x1f2, 0x1f4, 2, 1 }, { 0x1f6, 0x1f6, 1, -97 },
	{ 0x1f7, 0x1f7, 1, -56 }, { 0x1f8, 0x21e, 2, 1 }, { 0x220, 0x220, 1, -130 },
	{ 0x222, 0x232, 2, 1 }, { 0x23a, 0x23a, 1, 10795 }, { 0x23b, 0x23b, 1, 1 },
	{ 0x23d, 0x23d, 1, -163 }, { 0x23e, 0x23e, 1, 10792 }, { 0x241, 0x241, 1, 1 },
	{ 0x243, 0x243, 1, -195 }, { 0x244, 0x244, 1, 69 }, { 0x245, 0x245, 1, 71 },
	{ 0x246, 0x24e, 2, 1 }, { 0x345, 0x345, 1, 116 }, { 0x370, 0x372, 2, 1 },
	{ 0x376, 0x376, 1, 1 }, { 0x37f, 0x37f, 1, 116 }, { 0x386, 0x386, 1, 38 },
	{ 0x388, 0x38a, 1, 37 }, { 0x38c, 0x38c, 1, 64 }, { 0x38e, 0x38f, 1, 63 },
	{ 0x391, 0x3a1, 1, 32 }, { 0x3a3, 0x3ab, 1, 32 }, { 0x3c2, 0x3c2, 1, 1 },
	{ 0x3cf, 0x3cf, 1, 8 }, { 0x3d0, 0x3d0, 1, -30 }, { 0x3d1, 0x3d1, 1, -25 },
	{ 0x3d5, 0x3d5, 1, -15 }, { 0x3d6, 0x3d6, 1, -22 }, { 0x3d8, 0x3ee, 2, 1 },
	{ 0x3f0, 0x3f0, 1, -54 }, { 0x3f1, 0x3f1, 1, -48 }, { 0x3f4, 0x3f4, 1, -60 },
	{ 0x3f5, 0x3f5, 1, -64 }, { 0x3f7, 0x3f7, 1, 1 }, { 0x3f9, 0x3f9, 1, -7 },
	{ 0x3fa, 0x3fa, 1, 1 }, { 0x3fd, 0x3ff, 1, -130 }, { 0x400, 0x40f, 1, 80 },
	{ 0x410, 0x42f, 1, 32 }, { 0x460, 0x480, 2, 1 }, { 0x48a, 0x4be, 2, 1 },
	{ 0x4c0, 0x4c0, 1, 15 }, { 0x4c1, 0x4cd, 2, 1 }, { 0x4d0, 0x52e, 2, 1 },
	{ 0x531, 0x556, 1, 48 }, { 0x10a0, 0x10c5, 1, 7264 }, { 0x10c7, 0x10c7, 1, 7264 },
	{ 0x10cd, 0x10cd, 1, 7264 }, { 0x13f8, 0x13fd, 1, -8 }, { 0x1c80, 0x1c80, 1, -6222 },
	{ 0x1c81, 0x1c81, 1, -6221 }, { 0x1c82, 0x1c82, 1, -6212 }, { 0x1c83, 0x1c84, 1, -6210 },
	{ 0x1c85, 0x1c85, 1, -6211 }, { 0x1c86, 0x1c86, 1, -6204 }, { 0x1c87, 0x1c87, 1, -6180 },
	{ 0x1c88, 0x1c88, 1, 35267 }, { 0x1c90, 0x1cba, 1, -3008 }, { 0x1cbd, 0x1cbf, 1, -3008 },
	{ 0x1e00, 0x1e94, 2, 1 }, { 0x1e9b, 0x1e9b, 1, -58 }, { 0x1ea0, 0x1efe, 2, 1 },
	{ 0x1f08, 0x1f0f, 1, -8 }, { 0x1f18, 0x1f1d, 1, -8 }, { 0x1f28, 0x1f2f, 1, -8 },
	{ 0x1f38, 0x1f3f, 1, -8 }, { 0x1f48, 0x1f4d, 1, -8 }, { 0x1f59, 0x1f5f, 2, -8 },
	{ 0x1f68, 0x1f6f, 1, -8 }, { 0x1fb8, 0x1fb9, 1, -8 }, { 0x1fba, 0x1fbb, 1, -74 },
	{ 0x1fbe, 0x1fbe, 1, -7173 }, { 0x1fc8, 0x1fcb, 1, -86 }, { 0x1fd8, 0x1fd9, 1, -8 },
	{ 0x1fda, 0x1fdb, 1, -100 }, { 0x1fe8, 0x1fe9, 1, -8 }, { 0x1fea, 0x1feb, 1, -112 },
	{ 0x1fec, 0x1fec, 1, -7 }, { 0x1ff8, 0x1ff9, 1, -128 }, { 0x1ffa, 0x1ffb, 1, -126 },
	{ 0x2126, 0x2126, 1, -7517 }, { 0x212a, 0x212a, 1, -8383 }, { 0x212b, 0x212b, 1, -8262 },
	{ 0x2132, 0x2132, 1, 28 }, { 0x2160, 0x216f, 1, 16 }, { 0x2183, 0x2183, 1, 1 },
	{ 0x24b6, 0x24cf, 1, 26 }, { 0x2c00, 0x2c2f, 1, 48 }, { 0x2c60, 0x2c60, 1, 1 },
	{ 0x2c62, 0x2c62, 1, -10743 }, { 0x2c63, 0x2c63, 1, -3814 }, { 0x2c64, 0x2c64, 1, -10727 },
	{ 0x2c67, 0x2c6b, 2, 1 }, { 0x2c6d, 0x2c6d, 1, -10780 }, { 0x2c6e, 0x2c6e, 1, -10749 },
	{ 0x2c6f, 0x2c6f, 1, -10783 }, { 0x2c70, 0x2c70, 1, -10782 }, { 0x2c72, 0x2c72, 1, 1 },
	{ 0x2c75, 0x2c75, 1, 1 }, { 0x2c7e, 0x2c7f, 1, -10815 }, { 0x2c80, 0x2ce2, 2, 1 },
	{ 0x2ceb, 0x2ced, 2, 1 }, { 0x2cf2, 0x2cf2, 1, 1 }, { 0xa640, 0xa66c, 2, 1 },
	{ 0xa680, 0xa69a, 2, 1 }, { 0xa722, 0xa72e, 2, 1 }, { 0xa732, 0xa76e, 2, 1 },
	{ 0xa779, 0xa77b, 2, 1 }, { 0xa77d, 0xa77d, 1, -35332 }, { 0xa77e, 0xa786, 2, 1 },
	{ 0xa78b, 0xa78b, 1, 1 }, { 0xa78d, 0xa78d, 1, -42280 }, { 0xa790, 0xa792, 2, 1 },
	{ 0xa796, 0xa7a8, 2, 1 }, { 0xa7aa, 0xa7aa, 1, -42308 }, { 0xa7ab, 0xa7ab, 1, -42319 },
	{ 0xa7ac, 0xa7ac, 1, -42315 }, { 0xa7ad, 0xa7ad, 1, -42305 }, { 0xa7ae, 0xa7ae, 1, -42308 },
	{ 0xa7b0, 0xa7b0, 1, -42258 }, { 0xa7b1, 0xa7b1, 1, -42282 }, { 0xa7b2, 0xa7b2, 1, -42261 },
	{ 0xa7b3, 0xa7b3, 1, 928 }, { 0xa7b4, 0xa7c2, 2, 1 }, { 0xa7c4, 0xa7c4, 1, -48 },
	{ 0xa7c5, 0xa7c5, 1, -42307 }, { 0xa7c6, 0xa7c6, 1, -35384 }, { 0xa7c7, 0xa7c9, 2, 1 },
	{ 0xa7d0, 0xa7d0, 1, 1 }, { 0xa7d6, 0xa7d8, 2, 1 }, { 0xa7f5, 0xa7f5, 1, 1 },
	{ 0xab70, 0xabbf, 1, -38864 }, { 0xff21, 0xff3a, 1, 32 }, { 0x10400, 0x10427, 1, 40 },
	{ 0x104b0, 0x104d3, 1, 40 }, { 0x10570, 0x1057a, 1, 39 }, { 0x1057c, 0x1058a, 1, 39 },
	{ 0x1058c, 0x10592, 1, 39 }, { 0x10594, 0x10595, 1, 39 }, { 0x10c80, 0x10cb2, 1, 64 },
	{ 0x118a0, 0x118bf, 1, 32 }, { 0x16e40, 0x16e5f, 1, 32 }, { 0x1e900, 0x1e921, 1, 34 },
};
struct FoldExpansion
{
	uint32_t codePoint;
	std::array<char32_t, 3> replacement;
};
constexpr FoldExpansion foldExpansions[] = {
	{ 0xdf, { 0x73, 0x73, 0x0 } }, { 0x130, { 0x69, 0x307, 0x0 } }, { 0x149, { 0x2bc, 0x6e, 0x0 } },
	{ 0x1f0, { 0x6a, 0x30c, 0x0 } }, { 0x390, { 0x3b9, 0x308, 0x301 } }, { 0x3b0, { 0x3c5, 0x308, 0x301 } },
	{ 0x587, { 0x565, 0x582, 0x0 } }, { 0x1e96, { 0x68, 0x331, 0x0 } }, { 0x1e97, { 0x74, 0x308, 0x0 } },
	{ 0x1e98, { 0x77, 0x30a, 0x0 } }, { 0x1e99, { 0x79, 0x30a, 0x0 } }, { 0x1e9a, { 0x61, 0x2be, 0x0 } },
	{ 0x1e9e, { 0x73, 0x73, 0x0 } }, { 0x1f50, { 0x3c5, 0x313, 0x0 } }, { 0x1f52, { 0x3c5, 0x313, 0x300 } },
	{ 0x1f54, { 0x3c5, 0x313, 0x301 } }, { 0x1f56, { 0x3c5, 0x313, 0x342 } }, { 0x1f80, { 0x1f00, 0x3b9, 0x0 } },
	{ 0x1f81, { 0x1f01, 0x3b9, 0x0 } }, { 0x1f82, { 0x1f02, 0x3b9, 0x0 } }, { 0x1f83, { 0x1f03, 0x3b9, 0x0 } },
	{ 0x1f84, { 0x1f04, 0x3b9, 0x0 } }, { 0x1f85, { 0x1f05, 0x3b9, 0x0 } }, { 0x1f86, { 0x1f06, 0x3b9, 0x0 } },
	{ 0x1f87, { 0x1f07, 0x3b9, 0x0 } }, { 0x1f88, { 0x1f00, 0x3b9, 0x0 } }, { 0x1f89, { 0x1f01, 0x3b9, 0x0 } },
	{ 0x1f8a, { 0x1f02, 0x3b9, 0x0 } }, { 0x1f8b, { 0x1f03, 0x3b9, 0x0 } }, { 0x1f8c, { 0x1f04, 0x3b9, 0x0 } },
	{ 0x1f8d, { 0x1f05, 0x3b9, 0x0 } }, { 0x1f8e, { 0x1f06, 0x3b9, 0x0 } }, { 0x1f8f, { 0x1f07, 0x3b9, 0x0 } },
	{ 0x1f90, { 0x1f20, 0x3b9, 0x0 } }, { 0x1f91, { 0x1f21, 0x3b9, 0x0 } }, { 0x1f92, { 0x1f22, 0x3b9, 0x0 } },
	{ 0x1f93, { 0x1f23, 0x3b9, 0x0 } }, { 0x1f94, { 0x1f24, 0x3b9, 0x0 } }, { 0x1f95, { 0x1f25, 0x3b9, 0x0 } },
	{ 0x1f96, { 0x1f26, 0x3b9, 0x0 } }, { 0x1f97, { 0x1f27, 0x3b9, 0x0 } }, { 0x1f98, { 0x1f20, 0x3b9, 0x0 } },
	{ 0x1f99, { 0x1f21, 0x3b9, 0x0 } }, { 0x1f9a, { 0x1f22, 0x3b9, 0x0 } }, { 0x1f9b, { 0x1f23, 0x3b9, 0x0 } },
	{ 0x1f9c, { 0x1f24, 0x3b9, 0x0 } }, { 0x1f9d, { 0x1f25, 0x3b9, 0x0 } }, { 0x1f9e, { 0x1f26, 0x3b9, 0x0 } },
	{ 0x1f9f, { 0x1f27, 0x3b9, 0x0 } }, { 0x1fa0, { 0x1f60, 0x3b9, 0x0 } }, { 0x1fa1, { 0x1f61, 0x3b9, 0x0 } },
	{ 0x1fa2, { 0x1f62, 0x3b9, 0x0 } }, { 0x1fa3, { 0x1f63, 0x3b9, 0x0 } }, { 0x1fa4, { 0x1f64, 0x3b9, 0x0 } },
	{ 0x1fa5, { 0x1f65, 0x3b9, 0x0 } }, { 0x1fa6, { 0x1f66, 0x3b9, 0x0 } }, { 0x1fa7, { 0x1f67, 0x3b9, 0x0 } },
	{ 0x1fa8, { 0x1f60, 0x3b9, 0x0 } }, { 0x1fa9, { 0x1f61, 0x3b9, 0x0 } }, { 0x1faa, { 0x1f62, 0x3b9, 0x0 } },
	{ 0x1fab, { 0x1f63, 0x3b9, 0x0 } }, { 0x1fac, { 0x1f64, 0x3b9, 0x0 } }, { 0x1fad, { 0x1f65, 0x3b9, 0x0 } },
	{ 0x1fae, { 0x1f66, 0x3b9, 0x0 } }, { 0x1faf, { 0x1f67, 0x3b9, 0x0 } }, { 0x1fb2, { 0x1f70, 0x3b9, 0x0 } },
	{ 0x1fb3, { 0x3b1, 0x3b9, 0x0 } }, { 0x1fb4, { 0x3ac, 0x3b9, 0x0 } }, { 0x1fb6, { 0x3b1, 0x342, 0x0 } },
	{ 0x1fb7, { 0x3b1, 0x342, 0x3b9 } }, { 0x1fbc, { 0x3b1, 0x3b9, 0x0 } }, { 0x1fc2, { 0x1f74, 0x3b9, 0x0 } },
	{ 0x1fc3, { 0x3b7, 0x3b9, 0x0 } }, { 0x1fc4, { 0x3ae, 0x3b9, 0x0 } }, { 0x1fc6, { 0x3b7, 0x342, 0x0 } },
	{ 0x1fc7, { 0x3b7, 0x342, 0x3b9 } }, { 0x1fcc, { 0x3b7, 0x3b9, 0x0 } }, { 0x1fd2, { 0x3b9, 0x308, 0x300 } },
	{ 0x1fd3, { 0x3b9, 0x308, 0x301 } }, { 0x1fd6, { 0x3b9, 0x342, 0x0 } }, { 0x1fd7, { 0x3b9, 0x308, 0x342 } },
	{ 0x1fe2, { 0x3c5, 0x308, 0x300 } }, { 0x1fe3, { 0x3c5, 0x308, 0x301 } }, { 0x1fe4, { 0x3c1, 0x313, 0x0 } },
	{ 0x1fe6, { 0x3c5, 0x342, 0x0 } }, { 0x1fe7, { 0x3c5, 0x308, 0x342 } }, { 0x1ff2, { 0x1f7c, 0x3b9, 0x0 } },
	{ 0x1ff3, { 0x3c9, 0x3b9, 0x0 } }, { 0x1ff4, { 0x3ce, 0x3b9, 0x0 } }, { 0x1ff6, { 0x3c9, 0x342, 0x0 } },
	{ 0x1ff7, { 0x3c9, 0x342, 0x3b9 } }, { 0x1ffc, { 0x3c9, 0x3b9, 0x0 } }, { 0xfb00, { 0x66, 0x66, 0x0 } },
	{ 0xfb01, { 0x66, 0x69, 0x0 } }, { 0xfb02, { 0x66, 0x6c, 0x0 } }, { 0xfb03, { 0x66, 0x66, 0x69 } },
	{ 0xfb04, { 0x66, 0x66, 0x6c } }, { 0xfb05, { 0x73, 0x74, 0x0 } }, { 0xfb06, { 0x73, 0x74, 0x0 } },
	{ 0xfb13, { 0x574, 0x576, 0x0 } }, { 0xfb14, { 0x574, 0x565, 0x0 } }, { 0xfb15, { 0x574, 0x56b, 0x0 } },
	{ 0xfb16, { 0x57e, 0x576, 0x0 } }, { 0xfb17, { 0x574, 0x56d, 0x0 } },
};

std::u32string foldName(std::string_view name)
{
	std::u32string folded;
	folded.reserve(name.size());
	while (!name.empty())
	{
		uint32_t codePoint;
		if (!readCodePoint(name, codePoint))
			throw std::runtime_error("The bundle contains an invalid UTF-8 filename");

		const auto range = std::lower_bound(std::begin(foldRanges), std::end(foldRanges), codePoint,
				[](const FoldRange& candidate, uint32_t value) { return candidate.last < value; });
		if (range != std::end(foldRanges) && codePoint >= range->first
				&& (codePoint - range->first) % range->stride == 0)
		{
			folded.push_back(static_cast<char32_t>(static_cast<int32_t>(codePoint) + range->delta));
			continue;
		}
		const auto expansion = std::lower_bound(std::begin(foldExpansions), std::end(foldExpansions), codePoint,
				[](const FoldExpansion& candidate, uint32_t value) { return candidate.codePoint < value; });
		if (expansion != std::end(foldExpansions) && codePoint == expansion->codePoint)
		{
			for (const char32_t replacement : expansion->replacement)
				if (replacement != 0)
					folded.push_back(replacement);
		}
		else
			folded.push_back(codePoint);
	}
	return folded;
}

bool isPortableName(std::string_view name)
{
	if (name.empty() || name.size() > maxNameSize || name.back() == ' ' || name.back() == '.'
			|| name.find_first_of("/\\:*?|\"<>") != std::string_view::npos)
		return false;

	std::string_view remaining = name;
	while (!remaining.empty())
	{
		uint32_t codePoint;
		if (!readCodePoint(remaining, codePoint) || codePoint < 0x20
				|| (codePoint >= 0x7f && codePoint <= 0x9f)
				|| (codePoint >= 0xfdd0 && codePoint <= 0xfdef)
				|| (codePoint & 0xffff) >= 0xfffe)
			return false;
	}

	std::string_view stem = name.substr(0, name.find('.'));
	while (!stem.empty() && stem.back() == ' ')
		stem.remove_suffix(1);
	const std::string device = asciiLower(stem);
	if (device == "con" || device == "prn" || device == "aux" || device == "nul"
			|| device == "conin$" || device == "conout$")
		return false;
	if (device.compare(0, 3, "com") == 0 || device.compare(0, 3, "lpt") == 0)
	{
		const auto suffix = std::string_view(device).substr(3);
		if ((suffix.size() == 1 && suffix.front() >= '1' && suffix.front() <= '9')
				|| suffix == "\xc2\xb9" || suffix == "\xc2\xb2" || suffix == "\xc2\xb3")
			return false;
	}
	return true;
}

bool hasExtension(std::string_view name, std::string_view extension)
{
	return name.size() > extension.size()
		&& asciiLower(name.substr(name.size() - extension.size())) == extension;
}

void validateEntry(const Entry& entry)
{
	if (isVmuName(entry.name))
	{
		if (entry.size != vmuSize)
			throw std::runtime_error("A VMU image must be exactly 128 KiB");
	}
	else if (!isStateName(entry.name) || entry.size == 0 || entry.size > maxEntrySize)
		throw std::runtime_error("The bundle contains an invalid VMU or save state entry");
}

uint32_t processPayload(hostfs::File& input, uint64_t size, hostfs::File* output)
{
	std::array<unsigned char, 64 * 1024> buffer;
	uint32_t checksum = 0;
	while (size != 0)
	{
		const size_t count = static_cast<size_t>(std::min<uint64_t>(size, buffer.size()));
		readBytes(input, buffer.data(), count);
		checksum = static_cast<uint32_t>(crc32(checksum, buffer.data(), static_cast<uInt>(count)));
		if (output != nullptr)
			writeBytes(*output, buffer.data(), count);
		size -= count;
	}
	return checksum;
}

void checkUnique(std::unordered_set<std::u32string>& names, const std::string& name)
{
	if (!names.insert(foldName(name)).second)
		throw std::runtime_error("Two saves use the same filename. Transfer one copy at a time: " + name);
}
}

bool isVmuName(std::string_view name)
{
	if (!isPortableName(name))
		return false;
	const std::string lower = asciiLower(name);
	return lower != "dc_nvmem.bin" && lower != "dc_flash.bin" && lower != "dc_boot.bin"
		&& lower != "naomi_nvmem.bin" && (hasExtension(lower, ".bin") || hasExtension(lower, ".vmu"));
}

bool isStateName(std::string_view name)
{
	return isPortableName(name) && hasExtension(name, ".state");
}

void writeBundle(hostfs::File& output, const std::vector<Entry>& entries)
{
	if (entries.empty() || entries.size() > maxEntries)
		throw std::runtime_error("Invalid number of saves in the bundle");
	std::unordered_set<std::u32string> names;
	uint64_t totalSize = magic.size() + sizeof(uint32_t);
	for (const Entry& entry : entries)
	{
		validateEntry(entry);
		checkUnique(names, entry.name);
		totalSize += recordOverhead + entry.name.size() + entry.size;
		if (totalSize > maxBundleSize)
			throw std::runtime_error("The save bundle exceeds the size limit");
	}

	writeBytes(output, magic.data(), magic.size());
	writeInteger(output, static_cast<uint32_t>(entries.size()));
	for (const Entry& entry : entries)
	{
		std::unique_ptr<hostfs::File> source(hostfs::storage().openFile(entry.path, "rb"));
		if (!source || source->size() != static_cast<int64_t>(entry.size))
			throw std::runtime_error("A source save is unavailable or changed size");
		writeInteger(output, static_cast<uint32_t>(entry.name.size()));
		writeInteger(output, entry.size);
		writeBytes(output, entry.name.data(), entry.name.size());
		const uint32_t checksum = processPayload(*source, entry.size, &output);
		if (source->size() != static_cast<int64_t>(entry.size))
			throw std::runtime_error("A source save changed size during export");
		writeInteger(output, checksum);
	}
	if (!output.flush())
		throw std::runtime_error("Could not finish writing the save bundle");
}

std::vector<Entry> readBundle(hostfs::File& input)
{
	const int64_t inputSize = input.size();
	if (inputSize < static_cast<int64_t>(magic.size() + sizeof(uint32_t))
			|| static_cast<uint64_t>(inputSize) > maxBundleSize || input.seek(0, SEEK_SET) != 0)
		throw std::runtime_error("Invalid save bundle size");

	std::array<unsigned char, magic.size()> signature;
	readBytes(input, signature.data(), signature.size());
	if (signature != magic)
		throw std::runtime_error("Unsupported save bundle format or version");
	const uint32_t count = readInteger<uint32_t>(input);
	if (count == 0 || count > maxEntries)
		throw std::runtime_error("Invalid number of saves in the bundle");

	std::vector<Entry> entries;
	entries.reserve(count);
	std::unordered_set<std::u32string> names;
	uint64_t remaining = static_cast<uint64_t>(inputSize) - magic.size() - sizeof(count);
	for (uint32_t i = 0; i < count; ++i)
	{
		if (remaining < recordOverhead)
			throw std::runtime_error("The save bundle is truncated");
		const uint32_t nameSize = readInteger<uint32_t>(input);
		Entry entry{};
		entry.size = readInteger<uint64_t>(input);
		remaining -= recordOverhead;
		if (nameSize == 0 || nameSize > maxNameSize || nameSize > remaining || entry.size > remaining - nameSize)
			throw std::runtime_error("Invalid save bundle record length");
		entry.name.resize(nameSize);
		readBytes(input, entry.name.data(), nameSize);
		validateEntry(entry);
		checkUnique(names, entry.name);
		const int64_t position = input.tell();
		if (position < 0)
			throw std::runtime_error("Could not locate a save bundle entry");
		entry.offset = static_cast<uint64_t>(position);
		const uint32_t checksum = processPayload(input, entry.size, nullptr);
		entry.checksum = readInteger<uint32_t>(input);
		if (checksum != entry.checksum)
			throw std::runtime_error("A save bundle entry failed its checksum");
		remaining -= nameSize + entry.size;
		entries.push_back(std::move(entry));
	}
	if (remaining != 0 || input.size() != inputSize)
		throw std::runtime_error("Unexpected data after the save bundle entries");
	return entries;
}

void extractEntry(hostfs::File& input, const Entry& entry, hostfs::File& output)
{
	validateEntry(entry);
	if (entry.offset > maxBundleSize - entry.size || input.seek(static_cast<int64_t>(entry.offset), SEEK_SET) != 0)
		throw std::runtime_error("Could not seek to a save bundle entry");
	if (processPayload(input, entry.size, &output) != entry.checksum)
		throw std::runtime_error("A save bundle entry changed during import");
	if (!output.flush())
		throw std::runtime_error("Could not finish writing the selected save");
}
}
