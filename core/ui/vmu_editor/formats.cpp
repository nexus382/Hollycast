// SPDX-License-Identifier: GPL-2.0-or-later
#include "formats.h"
#include <algorithm>
#include <cmath>
#include <ctime>
#include <utility>

namespace vmu_editor
{
using namespace detail;

namespace
{
bool isSpecial(const File& f)
{
	return f.record[0] == DataFile && nameKey(f.record) == "ICONDATA_VMS";
}

bool room(std::size_t off, std::size_t n, std::size_t len)
{
	return off <= len && n <= len - off;
}

unsigned bcd(unsigned x)
{
	return (x / 10) * 16 + x % 10;
}

unsigned dec(Byte v)
{
	return (v >> 4) * 10 + (v & 15);
}

void setDate(Byte* d, unsigned y, unsigned mo, unsigned day, unsigned h, unsigned m, unsigned s, unsigned dow)
{
	d[0] = Byte(bcd(y / 100));
	d[1] = Byte(bcd(y % 100));
	d[2] = Byte(bcd(mo));
	d[3] = Byte(bcd(day));
	d[4] = Byte(bcd(h));
	d[5] = Byte(bcd(m));
	d[6] = Byte(bcd(s));
	d[7] = Byte(dow);
}

void timestampNow(Byte* d)
{
	const auto t = std::time(nullptr);
	std::tm v{};
#ifdef _WIN32
	if (localtime_s(&v, &t) != 0)
		return;
#else
	if (!localtime_r(&t, &v))
		return;
#endif
	setDate(d, 1900 + v.tm_year, 1 + v.tm_mon, v.tm_mday, v.tm_hour, v.tm_min, v.tm_sec,
	        (v.tm_wday + 6) % 7); // VMU directory weekday 0 = Monday.
}

std::uint32_t rgba(unsigned v)
{
	return ((v >> 8 & 15) * 17u) | ((v >> 4 & 15) * 17u << 8) | ((v & 15) * 17u << 16) |
	       ((v >> 12 & 15) * 17u << 24);
}

std::vector<std::uint32_t> colorIcon(const Byte* palette, const Byte* bitmap, unsigned frames = 1)
{
	std::vector<std::uint32_t> result(Preview::FramePixels * frames);
	for (unsigned i = 0; i < result.size(); ++i) {
		const unsigned index = (i & 1) ? bitmap[i / 2] & 15 : bitmap[i / 2] >> 4;
		result[i] = rgba(le16(palette + 2 * index));
	}
	return result;
}

Preview specialPreview(const Bytes& b)
{
	Preview p;
	if (b.size() < 24)
		return p;
	p.title = displayField(b.data(), 16);
	const auto mono = le32(&b[16]), color = le32(&b[20]);
	if (color >= 24 && room(color, 544, b.size()))
		p.icon = colorIcon(&b[color], &b[color + 32]);
	else if (mono >= 24 && room(mono, 128, b.size())) {
		p.icon.resize(Preview::FramePixels);
		for (unsigned i = 0; i < Preview::FramePixels; ++i)
			p.icon[i] = b[mono + i / 8] & (0x80 >> (i % 8)) ? 0xff000000u : 0xffffffffu;
	}
	return p;
}

constexpr unsigned EyeSizes[] = {0, 8064, 4544, 2048};

// Package offsets are relative to the start of the header. VMU mini-games put
// their header in block 1. Their executable is not bounded by the DATA size field.
std::size_t logicalSize(const File& f)
{
	checkRecord(f);
	const auto& b = f.bytes;
	if (isSpecial(f)) {
		require(!specialPreview(b).icon.empty(), "Invalid ICONDATA_VMS icon offsets.");
		return b.size();
	}
	const bool game = f.record[0] == GameFile;
	const std::size_t off = game ? BlockSize : 0;
	require(room(off, 128, b.size()), "Truncated VMS header.");
	const Byte* h = b.data() + off;
	const unsigned icons = le16(h + 64), eye = le16(h + 68);
	require(icons <= 3 && eye < 4, "Unsupported VMS icon or eyecatch format.");
	const std::size_t prefix = 128 + BlockSize * icons + EyeSizes[eye];
	require(room(off, prefix, b.size()), "Truncated VMS artwork.");
	if (game)
		return b.size();
	const auto len = le32(h + 72);
	require(room(prefix, len, b.size()), "VMS payload length exceeds file size.");
	const std::size_t end = prefix + len;
	// A VMS can be logical length or padded through the final allocated block.
	require(b.size() == end || (b.size() - 1) / BlockSize == (end - 1) / BlockSize,
	        "Unexpected trailing VMS data.");
	if (le16(h + 70) != 0) {
		unsigned value = 0;
		for (std::size_t i = 0; i < end; ++i) {
			value ^= unsigned(i == 70 || i == 71 ? 0 : b[i]) << 8;
			for (unsigned bit = 0; bit < 8; ++bit)
				value = ((value << 1) ^ ((value & 0x8000) ? 0x1021 : 0)) & 0xffff;
		}
		require(value == le16(h + 70), "VMS checksum mismatch.");
	}
	return end;
}

void wordswap(Bytes& bytes)
{
	for (std::size_t i = 0; i < bytes.size(); i += 4) {
		std::swap(bytes[i], bytes[i + 3]);
		std::swap(bytes[i + 1], bytes[i + 2]);
	}
}

void exportable(const File& f)
{
	checkRecord(f);
	require(f.record[1] == 0, "Copy-protected saves cannot be exported.");
}
} // namespace

bool safeLeaf(const std::string& s, std::size_t limit)
{
	if (s.empty() || s.size() > limit)
		return false;
	std::string upper;
	for (char c : s) {
		if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
			return false;
		upper += c >= 'a' && c <= 'z' ? char(c - 'a' + 'A') : c;
	}
	return upper != "CON" && upper != "AUX" && upper != "PRN" && upper != "NUL" &&
	       !(upper.size() == 4 && (upper.substr(0, 3) == "COM" || upper.substr(0, 3) == "LPT") && upper[3] >= '1' &&
	         upper[3] <= '9');
}

const std::uint32_t* Preview::frameAt(double seconds) const
{
	const auto count = icon.size() / FramePixels;
	if (count == 0)
		return nullptr;
	if (count == 1 || !std::isfinite(seconds) || seconds <= 0)
		return icon.data();
	// Use the library preview cadence for saves that specify no speed.
	const double duration = animationSpeed ? animationSpeed / 30.0 : 0.45;
	const auto frame = static_cast<std::size_t>(std::fmod(seconds, duration * count) / duration);
	return icon.data() + (frame % count) * FramePixels;
}

Preview preview(const File& f)
{
	if (isSpecial(f))
		return specialPreview(f.bytes);
	Preview p;
	const std::size_t off = std::size_t(le16(f.record.data() + 26)) * BlockSize;
	if (!room(off, 128, f.bytes.size()))
		return p;
	const Byte* h = f.bytes.data() + off;
	const auto n = le16(h + 64);
	const auto eye = le16(h + 68);
	if (n > 3 || eye >= 4)
		return p;
	const auto prefix = 128 + n * BlockSize + EyeSizes[eye];
	if (!room(off, prefix, f.bytes.size()) ||
	    (f.record[0] == DataFile && !room(off + prefix, le32(h + 72), f.bytes.size())))
		return p;
	p.title = displayField(h, 16);
	p.description = displayField(h + 16, 32);
	p.app = displayField(h + 48, 16);
	if (n) {
		p.icon = colorIcon(h + 96, h + 128, n);
		p.animationSpeed = le16(h + 66);
	}
	return p;
}

File readDci(const Bytes& input)
{
	require(input.size() > 32 && input.size() <= MaxSaveBytes + 32 && (input.size() - 32) % BlockSize == 0,
	        "Invalid DCI length; expected a directory record and complete blocks.");
	File f;
	std::copy_n(input.begin(), 32, f.record.begin());
	f.bytes.assign(input.begin() + 32, input.end());
	checkRecord(f);
	wordswap(f.bytes);
	return f; // DCI is lossless, including unusual saves with no valid graphical header.
}

Bytes writeDci(const File& f)
{
	exportable(f);
	Bytes body = f.bytes;
	body.resize(std::size_t(le16(f.record.data() + 24)) * BlockSize);
	wordswap(body);
	Bytes out(f.record.begin(), f.record.end());
	out.insert(out.end(), body.begin(), body.end());
	return out;
}

File readVms(const Bytes& bytes, const std::string& name, bool game)
{
	require(!name.empty() && name.size() <= 12 && name.front() != ' ' && name.back() != ' ' &&
	                std::all_of(name.begin(), name.end(),
	                            [](unsigned char c) { return c >= 32 && c < 127 && c != '/' && c != '\\'; }),
	        "Enter the exact 1-12 character VMU directory name (not a host path).");
	require(!bytes.empty() && bytes.size() <= MaxSaveBytes, "Invalid VMS size.");
	File f{{}, bytes};
	f.record[0] = game ? GameFile : DataFile;
	std::copy(name.begin(), name.end(), f.record.begin() + 4);
	timestampNow(f.record.data() + 16);
	put16(f.record.data() + 24, unsigned((bytes.size() + 511) / 512));
	put16(f.record.data() + 26, unsigned(game));
	logicalSize(f);
	return f;
}

Descriptor readVmi(const Bytes& v)
{
	require(v.size() == 108, "A VMI descriptor must be exactly 108 bytes.");
	require(le16(&v[76]) == 0, "Unsupported VMI version."); // 0x4e is a sequence number, not a file count.
	Descriptor d;
	d.resource = rawField(&v[80], 8);
	require(safeLeaf(d.resource, 8), "Invalid VMI resource basename.");
	constexpr char mask[] = "SEGA";
	for (unsigned i = 0; i < 4; ++i)
		require(v[i] == (v[80 + i] & mask[i]), "Invalid VMI resource checksum.");
	const auto mode = le16(&v[100]);
	require((mode & ~3u) == 0, "Unsupported VMI file mode.");
	d.entry[0] = (mode & 2) ? GameFile : DataFile;
	d.entry[1] = (mode & 1) ? 0xff : 0;
	std::copy_n(v.begin() + 88, 12, d.entry.begin() + 4);
	require(validCardName(d.entry), "Invalid VMI directory name.");
	d.size = le32(&v[104]);
	require(d.size > 0 && d.size <= MaxSaveBytes, "Invalid VMI data length.");
	put16(d.entry.data() + 24, (d.size + 511) / 512);
	put16(d.entry.data() + 26, (mode & 2) ? 1 : 0);
	if (!std::all_of(v.begin() + 68, v.begin() + 76, [](Byte b) { return b == 0; })) {
		const unsigned y = le16(&v[68]);
		require(validDate(y, v[70], v[71], v[72], v[73], v[74]) && v[75] <= 6, "Invalid VMI timestamp.");
		setDate(d.entry.data() + 16, y, v[70], v[71], v[72], v[73], v[74],
		        (v[75] + 6) % 7); // VMI weekday 0 = Sunday.
	}
	return d;
}

File readPair(const Descriptor& d, const Bytes& data)
{
	require(data.size() == d.size, "VMI and companion VMS have different sizes.");
	File f{d.entry, data};
	logicalSize(f);
	return f;
}

Pair writePair(const File& f, const std::string& resource)
{
	exportable(f);
	require(safeLeaf(resource, 8), "Use a 1-8 character alphanumeric, dash or underscore resource name.");
	const auto n = logicalSize(f);
	// Only discard known zero padding. Opaque saves can contain significant
	// bytes beyond a stale or nonstandard header's declared payload.
	require(std::all_of(f.bytes.begin() + n, f.bytes.end(), [](Byte value) { return value == 0; }),
	        "Nonzero data follows the declared VMS payload. Export DCI to keep every byte.");
	Pair p{Bytes(108), Bytes(f.bytes.begin(), f.bytes.begin() + n)};
	// Keep original fixed-width text bytes; the UI's escaped rendering is not a file encoding.
	const bool special = isSpecial(f);
	const std::size_t header = std::size_t(le16(f.record.data() + 26)) * BlockSize;
	const auto desc = header + (special ? 0 : 16);
	std::copy_n(f.bytes.begin() + desc, special ? 16 : 32, p.vmi.begin() + 4);
	const Byte* t = f.record.data() + 16;
	if (!timestamp(t).empty() && t[7] <= 6) {
		put16(&p.vmi[68], dec(t[0]) * 100 + dec(t[1]));
		for (unsigned k = 0; k < 5; ++k)
			p.vmi[70 + k] = Byte(dec(t[k + 2]));
		p.vmi[75] = Byte((t[7] + 1) % 7);
	}
	put16(&p.vmi[78], 1);
	std::copy(resource.begin(), resource.end(), p.vmi.begin() + 80);
	for (unsigned k = 0; k < 4; ++k)
		p.vmi[k] = p.vmi[80 + k] & "SEGA"[k];
	std::copy_n(f.record.begin() + 4, 12, p.vmi.begin() + 88);
	put16(&p.vmi[100], f.record[0] == GameFile ? 2 : 0);
	put32(&p.vmi[104], static_cast<std::uint32_t>(n));
	return p;
}
} // namespace vmu_editor
