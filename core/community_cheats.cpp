// Portions Copyright 2026 The Hollycast Authors
#include "community_cheats.h"
#include "json.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace
{
using nlohmann::json;

constexpr const char* SchemaVersion = "hollycast-cheat-v1";
constexpr size_t MaxCatalogSize = 2 * 1024 * 1024;
constexpr size_t MaxEntries = 1024;
constexpr size_t MaxOperations = 256;
constexpr size_t MaxTestedReleases = 32;

const json* field(const json& object, const char* name, const char* legacyName = nullptr)
{
	auto it = object.find(name);
	if (it == object.end() && legacyName != nullptr)
		it = object.find(legacyName);
	return it == object.end() ? nullptr : &*it;
}

bool readString(const json& object, const char* name, std::string& out, size_t maxLength,
		std::string& error, const char* legacyName = nullptr)
{
	const json* value = field(object, name, legacyName);
	if (value == nullptr)
		return true;
	if (value->is_string())
	{
		const auto& str = value->get_ref<const std::string&>();
		const bool valid = std::none_of(str.begin(), str.end(), [](unsigned char c) {
			return c < 32 || c == 127;
		});
		if (str.size() <= maxLength && valid)
		{
			out = str;
			return true;
		}
	}
	error = std::string("Invalid string field '") + name + "'";
	return false;
}

bool readU32(const json& object, const char* name, u32& out, std::string& error,
		const char* legacyName = nullptr, bool optional = false)
{
	const json* value = field(object, name, legacyName);
	if (value == nullptr && optional)
		return true;
	if (value != nullptr && value->is_number_unsigned() && value->get<u64>() <= std::numeric_limits<u32>::max())
	{
		out = value->get<u32>();
		return true;
	}
	error = std::string("Expected an unsigned integer in field '") + name + "'";
	return false;
}

std::string normalized(const std::string& value)
{
	const size_t start = value.find_first_not_of(" \t\r\n");
	if (start == std::string::npos)
		return {};
	std::string result = value.substr(start, value.find_last_not_of(" \t\r\n") - start + 1);
	for (char& c : result)
		if (c >= 'A' && c <= 'Z')
			c += 'a' - 'A';
	return result;
}

u32 operationRamSize(const GameIdentity& identity)
{
	const std::string system = normalized(identity.system);
	if (system == "atomiswave")
		return identity.ramSize == 0 ? 16_MB : std::min<u32>(identity.ramSize, 16_MB);
	if (identity.ramSize != 0)
		return std::min(identity.ramSize, RAM_SIZE_MAX);
	return system == "naomi" || system == "naomi2" || system == "systemsp" ? 32_MB : 16_MB;
}

bool validWrite(u32 width, u32 offset, u32 value, u32 ramSize)
{
	return (width == 8 || width == 16 || width == 32)
		&& static_cast<u64>(offset) + width / 8 <= ramSize
		&& (width == 32 || value < (1u << width));
}

bool parseOperation(const json& node, u32 ramSize, std::vector<Cheat>& out, std::string& error)
{
	if (!node.is_object())
	{
		error = "Operation must be an object";
		return false;
	}
	for (auto it = node.begin(); it != node.end(); ++it)
	{
		const auto& key = it.key();
		if (key != "type" && key != "width" && key != "size" && key != "offset"
				&& key != "address" && key != "value" && key != "description")
		{
			error = "Unsupported operation field";
			return false;
		}
	}
	const json* type = field(node, "type");
	if (type == nullptr || (*type != "set" && *type != "freeze" && *type != "set_value" && *type != "setValue"))
	{
		error = "Only set and freeze operations are supported";
		return false;
	}
	if ((node.contains("width") && node.contains("size")) || (node.contains("offset") && node.contains("address")))
	{
		error = "Operation contains conflicting field names";
		return false;
	}
	u32 width, offset, value;
	std::string description;
	if (!readU32(node, "width", width, error, "size") || !readU32(node, "offset", offset, error, "address")
			|| !readU32(node, "value", value, error) || !readString(node, "description", description, 256, error))
		return false;
	if (!validWrite(width, offset, value, ramSize))
	{
		error = "Operation width, offset or value exceeds the main RAM write limits";
		return false;
	}
	// The cheat engine reapplies setValue on every frame while enabled.
	out.emplace_back(Cheat::Type::setValue, description, false, width, offset, value);
	return true;
}

bool parseIdentity(const json& identity, GameIdentity& game, std::string& error)
{
	if (!identity.is_object())
	{
		error = "Expected an identity object";
		return false;
	}
	if (!readString(identity, "rom_name", game.romName, 260, error, "romName")
			|| !readString(identity, "title", game.title, 256, error)
			|| !readString(identity, "game_id", game.gameId, 64, error, "gameId")
			|| !readString(identity, "region", game.region, 32, error)
			|| !readString(identity, "version", game.version, 32, error)
			|| !readString(identity, "system", game.system, 32, error)
			|| !readU32(identity, "ram_size", game.ramSize, error, "ramSize", true)
			|| !readString(identity, "fingerprint", game.fingerprint, 512, error)
			|| !readString(identity, "fingerprint_algo", game.fingerprintAlgo, 64, error, "fingerprintAlgo")
			|| !readString(identity, "disc_number", game.discNumber, 32, error, "discNumber")
			|| !readString(identity, "release_date", game.releaseDate, 32, error, "releaseDate"))
		return false;
	if (game.ramSize > RAM_SIZE_MAX)
	{
		error = "Identity RAM size exceeds the supported maximum";
		return false;
	}
	return true;
}

json serializeIdentity(const GameIdentity& game)
{
	json identity = {
		{"rom_name", game.romName}, {"title", game.title}, {"game_id", game.gameId}, {"region", game.region},
		{"version", game.version}, {"system", game.system}, {"ram_size", game.ramSize},
		{"fingerprint", game.fingerprint}, {"fingerprint_algo", game.fingerprintAlgo},
	};
	if (!game.discNumber.empty())
		identity["disc_number"] = game.discNumber;
	if (!game.releaseDate.empty())
		identity["release_date"] = game.releaseDate;
	return identity;
}

bool parseEntry(const json& node, CommunityCheatEntry& entry, std::string& error)
{
	const json* schema = field(node, "schema_version", "schemaVersion");
	if (schema == nullptr || *schema != SchemaVersion)
	{
		error = "Expected schema_version hollycast-cheat-v1";
		return false;
	}
	if (node.contains("payload"))
	{
		error = "Catalog entries must provide inline operations";
		return false;
	}
	if (!readString(node, "id", entry.id, 128, error) || !readString(node, "title", entry.title, 256, error))
		return false;
	if (normalized(entry.id).empty() || normalized(entry.title).empty())
	{
		error = "Cheat ID and title are required";
		return false;
	}

	const json* status = field(node, "verification_status", "verificationStatus");
	if (status != nullptr && *status != "working" && *status != "untested")
	{
		error = "Expected verification_status working or untested";
		return false;
	}
	entry.testedWorking = status != nullptr && *status == "working";

	const json* identity = field(node, "identity");
	if (identity == nullptr)
	{
		error = "Expected an identity object";
		return false;
	}
	if (!parseIdentity(*identity, entry.identity, error))
		return false;
	u32 ramSize = operationRamSize(entry.identity);
	const json* testedReleases = field(node, "tested_releases");
	if (testedReleases != nullptr)
	{
		if (!testedReleases->is_array() || testedReleases->size() > MaxTestedReleases)
		{
			error = "Expected an array of up to 32 tested releases";
			return false;
		}
		const std::string system = normalized(entry.identity.system);
		for (const auto& release : *testedReleases)
		{
			GameIdentity tested;
			if (!parseIdentity(release, tested, error))
				return false;
			if (normalized(tested.system) != system || !identityMatchesExact(tested, tested))
			{
				error = "Tested releases must identify a specific release of the same system";
				return false;
			}
			ramSize = std::min(ramSize, operationRamSize(tested));
			entry.testedReleases.push_back(std::move(tested));
		}
	}

	const json* operations = field(node, "operations");
	if (operations == nullptr || !operations->is_array() || operations->empty() || operations->size() > MaxOperations)
	{
		error = "Expected an array of 1 to 256 operations";
		return false;
	}
	entry.operations.reserve(operations->size());
	for (const auto& operation : *operations)
		if (!parseOperation(operation, ramSize, entry.operations, error))
			return false;
	return true;
}
}

std::string serializeReleaseDetails(const GameIdentity& game)
{
	return serializeIdentity(game).dump(2, ' ', false, json::error_handler_t::replace);
}

bool isShareableCheat(const Cheat& operation, u32 ramSize)
{
	return operation.type == Cheat::Type::setValue && operation.valueMask == 0 && operation.repeatCount == 1
		&& operation.repeatValueIncrement == 0 && operation.repeatAddressIncrement == 0
		&& operation.destAddress == 0 && validWrite(operation.size, operation.address, operation.value, ramSize);
}

bool identityMatchesGame(const GameIdentity& a, const GameIdentity& b)
{
	const std::string system = normalized(a.system);
	if (system.empty() || system != normalized(b.system))
		return false;
	const std::string gameId = normalized(a.gameId);
	const std::string title = normalized(a.title);
	return (!gameId.empty() && gameId == normalized(b.gameId))
		|| (!title.empty() && title == normalized(b.title));
}

bool identityMatchesExact(const GameIdentity& a, const GameIdentity& b)
{
	const std::string system = normalized(a.system);
	const std::string gameId = normalized(a.gameId);
	if (system.empty() || system != normalized(b.system) || gameId.empty() || gameId != normalized(b.gameId)
			|| (a.ramSize != 0 && b.ramSize != 0 && a.ramSize != b.ramSize)
			|| (!a.discNumber.empty() && !b.discNumber.empty() && a.discNumber != b.discNumber)
			|| (!a.releaseDate.empty() && !b.releaseDate.empty() && a.releaseDate != b.releaseDate))
		return false;

	const std::string aRegion = normalized(a.region);
	const std::string bRegion = normalized(b.region);
	const std::string aVersion = normalized(a.version);
	const std::string bVersion = normalized(b.version);
	const bool hasRegions = !aRegion.empty() && !bRegion.empty();
	const bool hasVersions = !aVersion.empty() && !bVersion.empty();
	if ((hasRegions && aRegion != bRegion) || (hasVersions && aVersion != bVersion))
		return false;

	const bool hasFingerprints = !a.fingerprint.empty() && !b.fingerprint.empty();
	const std::string algorithm = normalized(a.fingerprintAlgo);
	const bool matchingFingerprint = hasFingerprints && a.fingerprint == b.fingerprint
		&& algorithm == normalized(b.fingerprintAlgo);
	if ((!a.fingerprint.empty() || !b.fingerprint.empty()) && !matchingFingerprint)
		return false;

	if (hasRegions && hasVersions)
		return true;
	return system != "dreamcast" && matchingFingerprint && algorithm == "arcade-set";
}

bool cheatWorksOnRelease(const CommunityCheatEntry& entry, const GameIdentity& game)
{
	return (entry.testedWorking && identityMatchesExact(entry.identity, game))
		|| std::any_of(entry.testedReleases.begin(), entry.testedReleases.end(), [&](const GameIdentity& tested) {
			return identityMatchesExact(tested, game);
		});
}

bool cheatIsForGame(const CommunityCheatEntry& entry, const GameIdentity& game)
{
	return identityMatchesGame(entry.identity, game)
		|| std::any_of(entry.testedReleases.begin(), entry.testedReleases.end(), [&](const GameIdentity& tested) {
			return identityMatchesGame(tested, game);
		});
}

bool parseCommunityCatalog(const std::string& text, std::vector<CommunityCheatEntry>& out, std::string& error)
{
	if (text.size() > MaxCatalogSize)
	{
		error = "Catalog exceeds the 2 MiB size limit";
		return false;
	}

	if (text.find('\0') != std::string::npos)
	{
		error = "Invalid catalog JSON";
		return false;
	}

	try
	{
		const json document = json::parse(text, [](int depth, json::parse_event_t, json&) {
			if (depth > 12)
				throw std::length_error("Catalog is nested too deeply");
			return true;
		});
		const json* version = field(document, "formatVersion");
		const json* entries = field(document, "cheats");
		if (version == nullptr || !version->is_number_unsigned() || *version != 1)
		{
			error = "Expected catalog formatVersion 1";
			return false;
		}
		if (entries == nullptr || !entries->is_array() || entries->size() > MaxEntries)
		{
			error = "Expected a cheats array of up to 1024 entries";
			return false;
		}

		std::vector<CommunityCheatEntry> parsed;
		std::unordered_set<std::string> ids;
		parsed.reserve(entries->size());
		for (const auto& node : *entries)
		{
			CommunityCheatEntry entry;
			if (!parseEntry(node, entry, error))
			{
				error = "Catalog entry " + std::to_string(parsed.size() + 1) + ": " + error;
				return false;
			}
			if (!ids.insert(entry.id).second)
			{
				error = "Duplicate cheat ID in catalog";
				return false;
			}
			parsed.push_back(std::move(entry));
		}
		out = std::move(parsed);
		error.clear();
		return true;
	}
	catch (const json::exception&)
	{
		error = "Invalid catalog JSON";
		return false;
	}
	catch (const std::length_error& e)
	{
		error = e.what();
		return false;
	}
}

namespace
{
std::string serializeEntry(const CommunityCheatEntry& entry, const char* reportedStatus)
{
	const GameIdentity& game = entry.identity;
	const u32 ramSize = operationRamSize(game);
	if (entry.operations.empty() || entry.operations.size() > MaxOperations)
		return {};

	json operations = json::array();
	for (const Cheat& operation : entry.operations)
	{
		if (!isShareableCheat(operation, ramSize))
			return {};
		operations.push_back({
			{"type", "set"}, {"width", operation.size}, {"offset", operation.address},
			{"value", operation.value}, {"description", operation.description},
		});
	}
	json document = {
		{"schema_version", SchemaVersion}, {"id", entry.id}, {"revision", 1},
		{"title", entry.title}, {"verification_status", reportedStatus == nullptr && entry.testedWorking ? "working" : "untested"},
		{"identity", serializeIdentity(game)},
		{"operations", std::move(operations)},
	};
	if (reportedStatus != nullptr)
		document["reported_status"] = reportedStatus;
	else if (!entry.testedReleases.empty())
	{
		auto& releases = document["tested_releases"] = json::array();
		for (const auto& release : entry.testedReleases)
			releases.push_back(serializeIdentity(release));
	}
	CommunityCheatEntry checked;
	std::string error;
	if (!parseEntry(document, checked, error))
		return {};
	try
	{
		return document.dump();
	}
	catch (const json::exception&)
	{
		return {};
	}
}

}

std::string serializeCommunityCheat(const CommunityCheatEntry& entry)
{
	return serializeEntry(entry, nullptr);
}

std::string serializeCheatSubmission(const CommunityCheatEntry& entry, bool userTested)
{
	return serializeEntry(entry, userTested ? "working" : "untested");
}
