// Portions Copyright 2026 The Hollycast Authors
#include "community_cheats.h"
#include "json.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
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
constexpr size_t MaxGameGroupIds = 32;
constexpr size_t MaxNoteTextSize = 1024;
constexpr u32 MaxDelayCycles = 0xfffff;
constexpr std::string_view ContinuationSuffix = " (cont'd)";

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

bool parseGameGroups(const json& groups, CommunityGameGroups& parsed, std::string& error)
{
	if (!groups.is_array() || groups.size() > MaxEntries)
	{
		error = "Expected a game_groups array of up to 1024 entries";
		return false;
	}
	for (size_t groupIndex = 0; groupIndex < groups.size(); ++groupIndex)
	{
		const auto& group = groups[groupIndex];
		std::string system;
		if (!readString(group, "system", system, 32, error))
			return false;
		system = normalized(system);
		if (system != "dreamcast" && system != "naomi" && system != "naomi2"
				&& system != "atomiswave" && system != "systemsp")
		{
			error = "Game group must name a supported system";
			return false;
		}
		const json* ids = field(group, "game_ids");
		if (ids == nullptr || !ids->is_array() || ids->size() < 2 || ids->size() > MaxGameGroupIds)
		{
			error = "Expected 2 to 32 game_ids in each game group";
			return false;
		}
		auto& systemGroups = parsed[system];
		for (const auto& value : *ids)
		{
			if (!value.is_string())
			{
				error = "Expected a product ID string in game group";
				return false;
			}
			const auto& id = value.get_ref<const std::string&>();
			if (id.size() > 64 || std::any_of(id.begin(), id.end(), [](unsigned char c) {
					return c < 32 || c == 127;
				}) || normalized(id).empty())
			{
				error = "Invalid product ID in game group";
				return false;
			}
			if (!systemGroups.emplace(normalized(id), groupIndex).second)
			{
				error = "Duplicate product ID in game groups for the same system";
				return false;
			}
		}
	}
	return true;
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

bool isGlobalControl(const Cheat& operation)
{
	return operation.type == Cheat::Type::globalGate || operation.type == Cheat::Type::delay;
}

bool validOperation(const Cheat& operation, u32 ramSize)
{
	if (operation.builtIn || operation.incompleteImport || operation.valueMask != 0 || operation.repeatCount != 1
			|| operation.repeatValueIncrement != 0 || operation.repeatAddressIncrement != 0
			|| operation.destAddress != 0)
		return false;
	const u32 width = operation.size;
	switch (operation.type)
	{
	case Cheat::Type::setValue:
		if (width != 8 && width != 16 && width != 32)
			return false;
		break;
	case Cheat::Type::writeOnce:
		if (width != 16)
			return false;
		break;
	case Cheat::Type::globalGate:
		if (width != 32)
			return false;
		break;
	case Cheat::Type::delay:
		return width == 32 && operation.address == 0 && operation.value <= MaxDelayCycles;
	default:
		return false;
	}
	return static_cast<u64>(operation.address) + width / 8 <= ramSize
		&& (width == 32 || operation.value < (1u << width));
}

bool parseOperation(const json& node, u32 ramSize, std::vector<Cheat>& out, std::string& error)
{
	if (!node.is_object())
	{
		error = "Operation must be an object";
		return false;
	}
	const json* type = field(node, "type");
	Cheat operation;
	if (type != nullptr && (*type == "set" || *type == "freeze" || *type == "set_value" || *type == "setValue"))
		// Legacy set and freeze both write every frame while enabled.
		operation.type = Cheat::Type::setValue;
	else if (type != nullptr && *type == "write_once")
		operation.type = Cheat::Type::writeOnce;
	else if (type != nullptr && *type == "global_gate")
		operation.type = Cheat::Type::globalGate;
	else if (type != nullptr && *type == "delay")
		operation.type = Cheat::Type::delay;
	else
	{
		error = "Unsupported operation type";
		return false;
	}

	for (auto it = node.begin(); it != node.end(); ++it)
	{
		const auto& key = it.key();
		if (key == "type" || key == "description")
			continue;
		const bool validField = operation.type == Cheat::Type::delay ? key == "cycles"
				: key == "width" || key == "size" || key == "offset" || key == "address" || key == "value";
		if (!validField)
		{
			error = "Unsupported operation field";
			return false;
		}
	}
	if (!readString(node, "description", operation.description, 256, error))
		return false;
	if (operation.type == Cheat::Type::delay)
	{
		operation.size = 32;
		if (!readU32(node, "cycles", operation.value, error))
			return false;
	}
	else
	{
		if ((node.contains("width") && node.contains("size")) || (node.contains("offset") && node.contains("address")))
		{
			error = "Operation contains conflicting field names";
			return false;
		}
		if (!readU32(node, "width", operation.size, error, "size") || !readU32(node, "offset", operation.address, error, "address")
				|| !readU32(node, "value", operation.value, error))
			return false;
	}
	if (!validOperation(operation, ramSize))
	{
		error = operation.type == Cheat::Type::delay ? "Delay requires a 20-bit cycle count"
				: "Operation width, RAM offset or value exceeds the limits for its type";
		return false;
	}
	// Runtime state starts when the local cheat is enabled.
	out.push_back(std::move(operation));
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

bool parseNote(const json& node, CommunityCodeNote& note, std::string& error)
{
	if (!readString(node, "id", note.id, 128, error))
		return false;
	if (normalized(note.id).empty())
	{
		error = "Note ID is required";
		return false;
	}
	const json* identity = field(node, "identity");
	if (identity == nullptr)
	{
		error = "Expected an identity object";
		return false;
	}
	if (!parseIdentity(*identity, note.identity, error))
		return false;
	if (!identityMatchesExact(note.identity, note.identity))
	{
		error = "Note identity must identify a specific release";
		return false;
	}
	if (!readU32(node, "address", note.address, error))
		return false;
	if (note.address >= operationRamSize(note.identity))
	{
		error = "Note address exceeds the RAM range for its release";
		return false;
	}
	const json* value = field(node, "text");
	if (value != nullptr && value->is_string())
	{
		const auto& text = value->get_ref<const std::string&>();
		// Notes are displayed as multiline text, independent of local cheat file formatting.
		if (text.size() <= MaxNoteTextSize && text.find_first_not_of(" \t\r\n") != std::string::npos
				&& std::none_of(text.begin(), text.end(), [](unsigned char c) {
					return (c < 32 && c != '\t' && c != '\r' && c != '\n') || c == 127;
				}))
		{
			note.text = text;
			return true;
		}
	}
	error = "Expected nonempty note text of up to 1024 UTF-8 bytes";
	return false;
}

bool parseNoteList(const json& notes, std::vector<CommunityCodeNote>& parsed, std::string& error)
{
	if (!notes.is_array() || notes.size() > MaxEntries)
	{
		error = "Expected a notes array of up to 1024 entries";
		return false;
	}
	std::unordered_set<std::string> ids;
	parsed.reserve(notes.size());
	for (const auto& node : notes)
	{
		CommunityCodeNote note;
		if (!parseNote(node, note, error))
		{
			error = "Catalog note " + std::to_string(parsed.size() + 1) + ": " + error;
			return false;
		}
		if (!ids.insert(normalized(note.id)).second)
		{
			error = "Duplicate note ID in catalog";
			return false;
		}
		parsed.push_back(std::move(note));
	}
	return true;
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
	if (std::all_of(entry.operations.begin(), entry.operations.end(), isGlobalControl))
	{
		error = "A cheat sequence must contain at least one RAM write";
		return false;
	}
	return true;
}
}

std::string serializeReleaseDetails(const GameIdentity& game)
{
	return serializeIdentity(game).dump(2, ' ', false, json::error_handler_t::replace);
}

bool communityCheatFits(const std::vector<Cheat>& operations, u32 ramSize)
{
	if (operations.empty() || operations.size() > MaxOperations)
		return false;
	bool hasWrite = false;
	for (const Cheat& operation : operations)
	{
		if (!validOperation(operation, ramSize))
			return false;
		hasWrite |= !isGlobalControl(operation);
	}
	return hasWrite;
}

bool communityCheatUsesGlobalControls(const std::vector<Cheat>& operations)
{
	return std::any_of(operations.begin(), operations.end(), isGlobalControl);
}

std::vector<CommunityCheatSelection> communityCheatSelections(const std::vector<Cheat>& cheats, u32 ramSize)
{
	struct NamedGroups
	{
		std::vector<size_t> indices;
		bool inferredBoundary = false;
	};
	std::vector<CommunityCheatSelection> selections;
	std::unordered_map<std::string, NamedGroups> namedGroups;
	const size_t localCount = std::count_if(cheats.begin(), cheats.end(), [](const Cheat& operation) {
		return !operation.builtIn;
	});
	const bool hasGlobalControls = std::any_of(cheats.begin(), cheats.end(), [](const Cheat& operation) {
		return !operation.builtIn && isGlobalControl(operation);
	});
	for (auto first = cheats.begin(); first != cheats.end();)
	{
		const std::string& title = first->description;
		const bool explicitStart = first->groupStart;
		std::string continuation = title;
		continuation += ContinuationSuffix;
		auto end = first + 1;
		while (end != cheats.end() && !end->groupStart && !(end - 1)->groupEnd
				&& (explicitStart || end->description == title || end->description == continuation))
			++end;
		if (std::any_of(first, end, [](const Cheat& operation) { return !operation.builtIn; }))
		{
			auto& selection = selections.emplace_back();
			selection.title = title;
			const auto priorType = first == cheats.begin() || explicitStart || (first - 1)->groupEnd
					? Cheat::Type::disabled : (first - 1)->type;
			const bool followsCondition = priorType >= Cheat::Type::runNextIfEq && priorType <= Cheat::Type::runNextIfLt;
			const bool orphanContinuation = !explicitStart && title.size() >= ContinuationSuffix.size()
					&& title.compare(title.size() - ContinuationSuffix.size(), ContinuationSuffix.size(), ContinuationSuffix) == 0;
			const bool explicitEnd = (end - 1)->groupEnd;
			const auto count = static_cast<size_t>(end - first);
			const std::string groupName = orphanContinuation
					? title.substr(0, title.size() - ContinuationSuffix.size()) : title;
			auto& sameName = namedGroups[groupName];
			sameName.indices.push_back(selections.size() - 1);
			sameName.inferredBoundary |= !explicitStart || !explicitEnd;
			// A gate or delay can control every local operation, even outside its named group.
			// A run-next condition can cross a description boundary.
			if (!title.empty() && !orphanContinuation && !followsCondition && count <= MaxOperations
					&& (!explicitStart || explicitEnd)
					&& (!hasGlobalControls || count == localCount))
			{
				std::vector<Cheat> operations(first, end);
				if (communityCheatFits(operations, ramSize))
					selection.operations = std::move(operations);
			}
		}
		first = end;
	}
	for (const auto& item : namedGroups)
	{
		const auto& group = item.second;
		// A legacy duplicate makes every group under that name ambiguous.
		// An older file can carry an end marker without a matching start.
		if (group.inferredBoundary && group.indices.size() > 1)
			for (size_t index : group.indices)
				selections[index].operations.clear();
	}
	return selections;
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

bool cheatIsForRelease(const CommunityCheatEntry& entry, const GameIdentity& game)
{
	return identityMatchesExact(entry.identity, game)
		|| std::any_of(entry.testedReleases.begin(), entry.testedReleases.end(), [&](const GameIdentity& tested) {
			return identityMatchesExact(tested, game);
		});
}

bool cheatIsForGame(const CommunityCheatEntry& entry, const GameIdentity& game, const CommunityGameGroups* groups)
{
	const std::string system = normalized(game.system);
	const CommunityGameGroups::mapped_type* systemGroups = nullptr;
	if (groups != nullptr)
	{
		const auto it = groups->find(system);
		if (it != groups->end())
			systemGroups = &it->second;
	}
	const auto gameGroup = systemGroups == nullptr ? CommunityGameGroups::mapped_type::const_iterator{}
			: systemGroups->find(normalized(game.gameId));
	const auto matches = [&](const GameIdentity& identity) {
		if (identityMatchesGame(identity, game))
			return true;
		if (systemGroups == nullptr || gameGroup == systemGroups->end() || normalized(identity.system) != system)
			return false;
		const auto identityGroup = systemGroups->find(normalized(identity.gameId));
		return identityGroup != systemGroups->end() && identityGroup->second == gameGroup->second;
	};
	return matches(entry.identity) || std::any_of(entry.testedReleases.begin(), entry.testedReleases.end(), matches);
}

bool parseCommunityCatalog(const std::string& text, std::vector<CommunityCheatEntry>& out, std::string& error,
		std::vector<CommunityCodeNote>* notes, CommunityGameGroups* groups)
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
		std::vector<CommunityCodeNote> parsedNotes;
		if (const json* list = field(document, "notes"); list != nullptr && !parseNoteList(*list, parsedNotes, error))
			return false;
		CommunityGameGroups parsedGroups;
		if (const json* list = field(document, "game_groups"); list != nullptr && !parseGameGroups(*list, parsedGroups, error))
			return false;
		out = std::move(parsed);
		if (notes != nullptr)
			*notes = std::move(parsedNotes);
		if (groups != nullptr)
			*groups = std::move(parsedGroups);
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

std::string serializeCommunityNote(const CommunityCodeNote& note)
{
	const json document = {
		{"id", note.id}, {"identity", serializeIdentity(note.identity)},
		{"address", note.address}, {"text", note.text},
	};
	CommunityCodeNote checked;
	std::string error;
	if (!parseNote(document, checked, error))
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

namespace
{
std::string serializeEntry(const CommunityCheatEntry& entry, const char* reportedStatus)
{
	const GameIdentity& game = entry.identity;
	const u32 ramSize = operationRamSize(game);
	if (!communityCheatFits(entry.operations, ramSize))
		return {};

	json operations = json::array();
	for (const Cheat& operation : entry.operations)
	{
		if (operation.type == Cheat::Type::delay)
		{
			operations.push_back({ {"type", "delay"}, {"cycles", operation.value}, {"description", operation.description} });
			continue;
		}
		const char* type = "set";
		if (operation.type == Cheat::Type::writeOnce)
			type = "write_once";
		else if (operation.type == Cheat::Type::globalGate)
			type = "global_gate";
		operations.push_back({
			{"type", type}, {"width", operation.size}, {"offset", operation.address},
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
