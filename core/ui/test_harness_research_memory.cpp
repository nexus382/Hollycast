// Portions Copyright 2026 The Hollycast Authors
#include "test_harness_research_memory.h"

#include "emulator.h"
#include "inspector_bookmarks.h"
#include "hw/sh4/dyna/ngen.h"
#include "hw/sh4/sh4_mem.h"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <sstream>
#include <utility>

namespace test_harness::research {
namespace {

constexpr u32 ramBase = 0x8c000000;
constexpr u32 ramSize = 16 * 1024 * 1024;
constexpr u32 maxPatternBytes = 64;
constexpr u32 maxResults = 256;
constexpr u32 maxContextBytes = 32;

struct Range
{
	u32 offset;
	u32 length;
};

u32 unsignedValue(const Json& field, u32 maximum = UINT32_MAX)
{
	if (!field.is_string())
		return static_cast<u32>(integer(field, 0, maximum));

	const auto& text = field.get_ref<const std::string&>();
	require(text.size() >= 3 && text.size() <= 10 && text[0] == '0'
			&& (text[1] == 'x' || text[1] == 'X'), "Expected an unsigned integer or 0x-prefixed hex");
	u32 value = 0;
	const char *end = text.data() + text.size();
	const auto parsed = std::from_chars(text.data() + 2, end, value, 16);
	require(parsed.ec == std::errc{} && parsed.ptr == end && value <= maximum,
			"Invalid or out-of-range hex value");
	return value;
}

Range ramRange(const Json& args, u32 length, u32 alignment)
{
	const u32 address = unsignedValue(args.at("address"));
	require(address >= ramBase && address - ramBase < ramSize, "Address outside Dreamcast RAM");
	const u32 offset = address - ramBase;
	require(length <= ramSize - offset, "Range exceeds Dreamcast RAM");
	require(offset % alignment == 0 && length % alignment == 0, "Range must align to width");
	return {offset, length};
}

u32 valueWidth(const Json& args)
{
	const auto width = static_cast<u32>(integer(args.at("width"), 1, 4));
	require(width == 1 || width == 2 || width == 4, "Width must be 1, 2 or 4");
	return width;
}

u32 maxValue(u32 width)
{
	return UINT32_MAX >> ((4 - width) * 8);
}

u32 readValue(const u8 *bytes, u32 width)
{
	u32 value = 0;
	for (u32 i = 0; i < width; ++i)
		value |= static_cast<u32>(bytes[i]) << (8 * i);
	return value;
}

u32 resultSkip(const Json& args)
{
	return args.contains("skip") ? static_cast<u32>(integer(args.at("skip"), 0, ramSize)) : 0;
}

u32 resultLimit(const Json& args)
{
	return args.contains("limit") ? static_cast<u32>(integer(args.at("limit"), 1, maxResults)) : 64;
}

std::string hexBytes(const u8 *bytes, u32 length)
{
	constexpr char digits[] = "0123456789abcdef";
	std::string result(2 * length, '0');
	for (u32 i = 0; i < length; ++i)
	{
		result[2 * i] = digits[bytes[i] >> 4];
		result[2 * i + 1] = digits[bytes[i] & 15];
	}
	return result;
}

Json results(const char *action, u32 total, u32 skip, Json matches)
{
	const bool truncated = total > skip + matches.size();
	return {{"action", action}, {"total", total}, {"skip", skip}, {"truncated", truncated}, {"matches", std::move(matches)}};
}

Json findPattern(const Json& args, const u8 *ram)
{
	fields(args, {"action", "address", "length", "pattern", "limit", "skip", "context"});
	const auto range = ramRange(args, integer(args.at("length"), 1, ramSize), 1);
	const auto limit = resultLimit(args);
	const auto skip = resultSkip(args);
	const auto context = args.contains("context")
			? static_cast<u32>(integer(args.at("context"), 0, maxContextBytes)) : 8;
	const auto& pattern = args.at("pattern").get_ref<const std::string&>();
	require(pattern.size() <= 4 * maxPatternBytes, "Pattern text is too long");

	// Contiguous literal runs can be compared directly while wildcards are skipped.
	struct Literal
	{
		u32 offset;
		std::vector<u8> bytes;
	};
	std::vector<Literal> literals;
	u32 patternLength = 0;
	std::istringstream tokens(pattern);
	std::string token;
	while (tokens >> token)
	{
		require(patternLength < maxPatternBytes && token.size() == 2, "Expected 1..64 two-character pattern tokens");
		if (token != "??")
		{
			unsigned value = 0;
			const auto parsed = std::from_chars(token.data(), token.data() + token.size(), value, 16);
			require(parsed.ec == std::errc{} && parsed.ptr == token.data() + token.size(),
					"Pattern tokens must be hex bytes or ??");
			if (literals.empty() || literals.back().offset + literals.back().bytes.size() != patternLength)
				literals.push_back({patternLength, {}});
			literals.back().bytes.push_back(static_cast<u8>(value));
		}
		++patternLength;
	}
	require(patternLength != 0 && patternLength <= range.length, "Pattern does not fit in the requested range");
	std::sort(literals.begin(), literals.end(), [](const Literal& a, const Literal& b) {
		return a.bytes.size() > b.bytes.size();
	});

	Json matches = Json::array();
	u32 total = 0;
	const u32 lastOffset = range.offset + range.length - patternLength;
	for (u32 offset = range.offset; offset <= lastOffset; ++offset)
	{
		if (!std::all_of(literals.begin(), literals.end(), [&](const Literal& literal) {
			return std::memcmp(ram + offset + literal.offset, literal.bytes.data(), literal.bytes.size()) == 0;
		}))
			continue;
		++total;
		if (total > skip && matches.size() < limit)
		{
			const u32 contextOffset = offset - std::min(offset - range.offset, context);
			const u32 contextEnd = std::min(offset + patternLength + context, range.offset + range.length);
			matches.push_back({{"address", ramBase + offset}, {"bytes", hexBytes(ram + offset, patternLength)},
					{"context_address", ramBase + contextOffset},
					{"context_bytes", hexBytes(ram + contextOffset, contextEnd - contextOffset)}});
		}
	}
	return results("pattern", total, skip, std::move(matches));
}

ScanComparison refinement(const std::string& mode)
{
	if (mode == "changed")
		return ScanComparison::Changed;
	if (mode == "unchanged")
		return ScanComparison::Unchanged;
	if (mode == "equal")
		return ScanComparison::Equal;
	if (mode == "increased")
		return ScanComparison::Increased;
	if (mode == "decreased")
		return ScanComparison::Decreased;
	if (mode == "increased_by")
		return ScanComparison::IncreasedBy;
	if (mode == "decreased_by")
		return ScanComparison::DecreasedBy;
	throw std::runtime_error("Unknown scan refinement mode");
}

Json scan(const Json& args, const std::string& action)
{
	InspectorScanRequest request{};
	request.limit = resultLimit(args);
	request.skip = resultSkip(args);
	if (action == "scan_results")
	{
		fields(args, {"action", "limit", "skip"});
		request.resultsOnly = true;
		return scanInspectorMemory(request);
	}
	const auto& mode = args.at("mode").get_ref<const std::string&>();
	if (action == "scan_refine")
	{
		fields(args, {"action", "mode", "value", "limit", "skip"});
		request.comparison = refinement(mode);
		const bool requiresValue = request.comparison == ScanComparison::Equal
				|| request.comparison == ScanComparison::IncreasedBy || request.comparison == ScanComparison::DecreasedBy;
		require(args.contains("value") == requiresValue, "Equal and exact-change refinements require a value");
		if (requiresValue)
			request.value = unsignedValue(args.at("value"));
	}
	else
	{
		fields(args, {"action", "address", "length", "width", "mode", "value", "limit", "skip"});
		require(mode == "exact" || mode == "unknown", "Start mode must be exact or unknown");
		request.width = valueWidth(args);
		const auto range = ramRange(args, integer(args.at("length"), 1, ramSize), request.width);
		request.offset = range.offset;
		request.length = range.length;
		require(args.contains("value") == (mode == "exact"), "Only exact start requires a value");
		request.comparison = mode == "exact" ? ScanComparison::Equal : ScanComparison::Unknown;
		if (request.comparison == ScanComparison::Equal)
			request.value = unsignedValue(args.at("value"), maxValue(request.width));
	}
	return scanInspectorMemory(request);
}

Json bookmark(const Json& args)
{
	fields(args, {"action", "address", "width", "name"});
	const auto width = valueWidth(args);
	const auto range = ramRange(args, width, width);
	const std::string name = args.contains("name") ? args.at("name").get<std::string>() : std::string{};
	Json response = {{"action", "bookmark"}, {"address", ramBase + range.offset}, {"width", width}, {"added", false}};
	response["added"] = addInspectorBookmark(range.offset, width, name);
	return response;
}

Json write(const Json& args, const u8 *ram)
{
	fields(args, {"action", "address", "width", "expected", "value"});
	const auto width = valueWidth(args);
	const auto range = ramRange(args, width, width);
	const u32 expected = unsignedValue(args.at("expected"), maxValue(width));
	const u32 value = unsignedValue(args.at("value"), maxValue(width));
	const u32 previous = readValue(ram + range.offset, width);
	const u32 address = ramBase + range.offset;
	const bool matched = previous == expected;
	Json response = {{"action", "write"}, {"address", address}, {"width", width},
			{"written", matched}, {"previous", previous}, {"value", matched ? value : previous}};
	if (matched && previous != value)
	{
		// Flush compiled code even in interpreter mode. Physical writes preserve RAM write barriers.
#if FEAT_SHREC != DYNAREC_NONE
		Sh4Recompiler::Instance->ResetCache();
#endif
		for (u32 i = 0; i < width; ++i)
			WriteMem8_nommu(address + i, static_cast<u8>(value >> (8 * i)));
	}
	return response;
}

} // namespace

Json memoryCommand(const Json& args)
{
	require(emu.paused() && inspectorMemoryAllowed() && mem_b.getSize() == ramSize, "Paused Dreamcast RAM is required");
	const auto& action = args.at("action").get_ref<const std::string&>();
	const u8 *ram = &mem_b[0];
	if (action == "pattern")
		return findPattern(args, ram);
	if (action == "scan_start" || action == "scan_refine" || action == "scan_results")
		return scan(args, action);
	if (action == "bookmark")
		return bookmark(args);
	if (action == "write")
		return write(args, ram);
	throw std::runtime_error("Unknown RAM research action");
}

} // namespace test_harness::research
