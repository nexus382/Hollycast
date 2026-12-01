// Portions Copyright 2026 The Hollycast Authors
#include "gtest/gtest.h"
#include "community_cheats.h"

namespace
{
std::string catalogWith(const std::string& operation, const std::string& status = "")
{
	return R"({"formatVersion":1,"cheats":[{
		"schema_version":"hollycast-cheat-v1","id":"rings","title":"Infinite rings",
		"identity":{"title":"Example Game","game_id":"T-00000","system":"dreamcast","ram_size":4096},)"
		+ status + R"("operations":[)" + operation + "]}]}";
}

std::string catalogWithNotes(const std::string& notes)
{
	return R"({"formatVersion":1,"cheats":[],"notes":[)" + notes + "]}";
}

CommunityCodeNote codeNote()
{
	CommunityCodeNote note;
	note.id = "ring-counter";
	note.identity.system = " Dreamcast ";
	note.identity.gameId = "T-00000";
	note.identity.region = "U";
	note.identity.version = "V1.000";
	note.identity.ramSize = 16_MB;
	note.address = 16_MB - 1;
	note.text = "Player one\nRings = 0; caf\xc3\xa9";
	return note;
}
}

TEST(CommunityCheatTest, CodeNotesRoundTripAndCorrectionsKeepTheirId)
{
	auto note = codeNote();
	std::vector<CommunityCheatEntry> entries;
	std::vector<CommunityCodeNote> notes;
	std::string error;
	const std::string original = serializeCommunityNote(note);
	ASSERT_FALSE(original.empty());
	ASSERT_TRUE(parseCommunityCatalog(catalogWithNotes(original), entries, error, &notes)) << error;
	ASSERT_EQ(notes.size(), 1u);
	EXPECT_EQ(notes[0].id, note.id);
	EXPECT_EQ(notes[0].address, note.address);
	EXPECT_EQ(notes[0].text, note.text);
	auto release = note.identity;
	release.system = "dreamcast";
	EXPECT_TRUE(identityMatchesExact(notes[0].identity, release));
	release.version = "V1.001";
	EXPECT_FALSE(identityMatchesExact(notes[0].identity, release));

	notes[0].text = "Updated description";
	const std::string correction = serializeCommunityNote(notes[0]);
	ASSERT_FALSE(correction.empty());
	ASSERT_TRUE(parseCommunityCatalog(catalogWithNotes(correction), entries, error, &notes)) << error;
	ASSERT_EQ(notes.size(), 1u);
	EXPECT_EQ(notes[0].id, note.id);
	EXPECT_EQ(notes[0].text, "Updated description");
}

TEST(CommunityCheatTest, LegacyCatalogClearsNotes)
{
	std::vector<CommunityCheatEntry> entries;
	std::vector<CommunityCodeNote> notes{codeNote()};
	std::string error = "Previous error";
	ASSERT_TRUE(parseCommunityCatalog(R"({"formatVersion":1,"cheats":[]})", entries, error, &notes)) << error;
	EXPECT_TRUE(notes.empty());
	EXPECT_TRUE(error.empty());
}

TEST(CommunityCheatTest, InvalidNotesDoNotReplaceWorkingCatalog)
{
	std::vector<CommunityCheatEntry> entries;
	std::vector<CommunityCodeNote> notes{codeNote()};
	std::string error;
	ASSERT_TRUE(parseCommunityCatalog(catalogWith(R"({"type":"freeze","width":16,"offset":1,"value":65535})"),
			entries, error)) << error;
	auto note = codeNote();
	note.id = "new-id";
	const std::string valid = serializeCommunityNote(note);
	ASSERT_FALSE(valid.empty());
	EXPECT_FALSE(parseCommunityCatalog(catalogWithNotes(valid + ",{}"), entries, error, &notes));
	EXPECT_FALSE(parseCommunityCatalog(catalogWithNotes(valid + "," + valid), entries, error, &notes));
	EXPECT_FALSE(parseCommunityCatalog(std::string(2 * 1024 * 1024 + 1, ' '), entries, error, &notes));
	ASSERT_EQ(entries.size(), 1u);
	EXPECT_EQ(entries[0].id, "rings");
	ASSERT_EQ(notes.size(), 1u);
	EXPECT_EQ(notes[0].id, "ring-counter");
}

TEST(CommunityCheatTest, CodeNotesRequireBoundedTextAndCompatibleReleaseAddress)
{
	auto note = codeNote();
	note.address = 16_MB;
	EXPECT_TRUE(serializeCommunityNote(note).empty());
	note.address = 0;
	note.identity.version.clear();
	EXPECT_TRUE(serializeCommunityNote(note).empty());
	note.identity.version = "V1.000";
	note.text.assign(1024, 'a');
	EXPECT_FALSE(serializeCommunityNote(note).empty());
	note.text.push_back('a');
	EXPECT_TRUE(serializeCommunityNote(note).empty());
	note.text = "\r\n\t ";
	EXPECT_TRUE(serializeCommunityNote(note).empty());
	note.text = "\xff";
	EXPECT_TRUE(serializeCommunityNote(note).empty());
	std::vector<CommunityCheatEntry> entries;
	std::vector<CommunityCodeNote> notes;
	std::string error;
	EXPECT_FALSE(parseCommunityCatalog(catalogWithNotes(R"({"id":"offset","identity":{
		"system":"dreamcast","game_id":"T-00000","region":"U","version":"V1.000"},
		"address":16777216,"text":"too far"})"), entries, error, &notes));
}

TEST(CommunityCheatTest, LegacyEntryWithoutVerificationOrReleaseMetadata)
{
	std::vector<CommunityCheatEntry> entries;
	std::string error;
	ASSERT_TRUE(parseCommunityCatalog(catalogWith(R"({"type":"freeze","width":16,"offset":1,"value":65535})"), entries, error)) << error;
	ASSERT_EQ(entries.size(), 1u);
	EXPECT_FALSE(entries[0].testedWorking);
	EXPECT_TRUE(entries[0].identity.region.empty());
	EXPECT_TRUE(entries[0].identity.version.empty());
	ASSERT_EQ(entries[0].operations.size(), 1u);
	EXPECT_EQ(entries[0].operations[0].type, Cheat::Type::setValue);
	EXPECT_EQ(entries[0].operations[0].address, 1u);
	EXPECT_FALSE(entries[0].operations[0].enabled);

	entries[0].title = "Rings\ncheats = 0";
	EXPECT_TRUE(serializeCommunityCheat(entries[0]).empty());
}

TEST(CommunityCheatTest, RoundTripsExplicitWorkingEntry)
{
	CommunityCheatEntry entry;
	entry.id = "rings";
	entry.title = "Infinite rings";
	entry.identity.title = "Example Game";
	entry.identity.system = "dreamcast";
	entry.testedWorking = true;
	entry.operations.emplace_back(Cheat::Type::setValue, "Rings", true, 32, 16_MB - 4, 0xffffffff);
	std::vector<CommunityCheatEntry> entries;
	std::string error;
	ASSERT_TRUE(parseCommunityCatalog("{\"formatVersion\":1,\"cheats\":[" + serializeCommunityCheat(entry) + "]}", entries, error)) << error;
	ASSERT_EQ(entries.size(), 1u);
	EXPECT_TRUE(entries[0].testedWorking);
	ASSERT_EQ(entries[0].operations.size(), 1u);
	EXPECT_EQ(entries[0].operations[0].value, 0xffffffffu);
	EXPECT_FALSE(entries[0].operations[0].enabled);

	entry.operations[0].repeatCount = 2;
	EXPECT_TRUE(serializeCommunityCheat(entry).empty());
	entry.operations[0].repeatCount = 1;
	entry.operations[0].type = Cheat::Type::increase;
	EXPECT_TRUE(serializeCommunityCheat(entry).empty());
}

TEST(CommunityCheatTest, RoundTripsOrderedGateDelayAndWriteOnce)
{
	CommunityCheatEntry entry;
	entry.id = "startup";
	entry.title = "Startup changes";
	entry.identity.system = "dreamcast";
	entry.identity.ramSize = 4096;
	entry.operations.emplace_back(Cheat::Type::globalGate, "Wait for ready state", true, 32, 4092, 0x12345678);
	entry.operations.emplace_back(Cheat::Type::delay, "Wait before writing", true, 32, 0, 0xfffff);
	entry.operations.emplace_back(Cheat::Type::writeOnce, "Initial value", true, 16, 4094, 0xffff);
	entry.operations.emplace_back(Cheat::Type::setValue, "Maintain value", true, 8, 16, 0xff);
	entry.operations[1].delayFramesRemaining = 1;
	entry.operations[2].appliedOnce = true;

	const std::string submission = serializeCheatSubmission(entry, true);
	std::vector<CommunityCheatEntry> entries;
	std::string error;
	ASSERT_TRUE(parseCommunityCatalog(R"({"formatVersion":1,"cheats":[)" + submission + "]}", entries, error)) << error;
	ASSERT_EQ(entries.size(), 1u);
	EXPECT_FALSE(entries[0].testedWorking);
	const auto& operations = entries[0].operations;
	ASSERT_EQ(operations.size(), entry.operations.size());
	for (size_t i = 0; i < operations.size(); ++i)
	{
		EXPECT_EQ(operations[i].type, entry.operations[i].type);
		EXPECT_EQ(operations[i].size, entry.operations[i].size);
		EXPECT_EQ(operations[i].address, entry.operations[i].address);
		EXPECT_EQ(operations[i].value, entry.operations[i].value);
		EXPECT_EQ(operations[i].description, entry.operations[i].description);
		EXPECT_FALSE(operations[i].enabled);
	}
	EXPECT_EQ(operations[1].delayFramesRemaining, 0u);
	EXPECT_FALSE(operations[2].appliedOnce);
	EXPECT_TRUE(communityCheatUsesGlobalControls(operations));
	EXPECT_TRUE(communityCheatFits(operations, 4096));
	EXPECT_FALSE(communityCheatFits(operations, 4095));
}

TEST(CommunityCheatTest, RejectsUnsupportedOperationsWithoutReplacingOutput)
{
	const char* invalidOperations[] = {
		R"({"type":"increase","width":8,"offset":0,"value":1})",
		R"({"type":"set","width":8,"offset":0,"value":256})",
		R"({"type":"set","width":16,"offset":4095,"value":1})",
		R"({"type":"set","width":4,"offset":0,"value":1})",
		R"({"type":"set","width":32,"offset":0,"value":4294967296})",
		R"({"type":"set","width":8,"offset":-1,"value":1})",
		R"({"type":"set","width":8,"offset":0.0,"value":1})",
		R"({"type":"set","width":8,"offset":0,"value":1,"repeat_count":2})",
		R"({"type":"write_once","width":8,"offset":0,"value":1})",
		R"({"type":"write_once","width":16,"offset":0,"value":65536})",
		R"({"type":"global_gate","width":16,"offset":0,"value":1},{"type":"set","width":8,"offset":0,"value":1})",
		R"({"type":"global_gate","width":32,"offset":4093,"value":1},{"type":"set","width":8,"offset":0,"value":1})",
		R"({"type":"delay","cycles":1048576},{"type":"set","width":8,"offset":0,"value":1})",
		R"({"type":"delay","cycles":0,"offset":0},{"type":"set","width":8,"offset":0,"value":1})",
		R"({"type":"delay","cycles":0},{"type":"global_gate","width":32,"offset":0,"value":1})",
	};
	std::vector<CommunityCheatEntry> entries(1);
	entries[0].id = "previous";
	std::string error;
	for (const char* operation : invalidOperations)
	{
		EXPECT_FALSE(parseCommunityCatalog(catalogWith(operation), entries, error)) << operation;
		EXPECT_FALSE(error.empty());
		ASSERT_EQ(entries.size(), 1u);
		EXPECT_EQ(entries[0].id, "previous");
	}
	EXPECT_FALSE(parseCommunityCatalog(catalogWith(
		R"({"type":"set","width":8,"offset":0,"value":1})", R"("verification_status":"verified",)"), entries, error));
	EXPECT_FALSE(parseCommunityCatalog(R"({"formatVersion":2,"cheats":[]})", entries, error));
	EXPECT_FALSE(parseCommunityCatalog(R"({"formatVersion":1,"cheats":[{"schema_version":"hollycast-cheat-v1","payload":"other.json"}]})", entries, error));
	EXPECT_TRUE(parseCommunityCatalog(R"({"formatVersion":1,"cheats":[]})", entries, error));
	EXPECT_TRUE(entries.empty());
	EXPECT_TRUE(error.empty());
}

TEST(CommunityCheatTest, CannotShareAWriteSeparatelyFromItsCondition)
{
	std::vector<Cheat> operations = {
		{ Cheat::Type::runNextIfEq, "Check ready", false, 16, 0, 1 },
		{ Cheat::Type::writeOnce, "Controlled write", false, 16, 2, 42 },
		{ Cheat::Type::setValue, "Independent write", false, 16, 4, 43 },
	};
	const auto selections = communityCheatSelections(operations, 4096);
	ASSERT_EQ(selections.size(), 3u);
	EXPECT_TRUE(selections[0].operations.empty());
	EXPECT_TRUE(selections[1].operations.empty());
	ASSERT_EQ(selections[2].operations.size(), 1u);
	EXPECT_EQ(selections[2].operations[0].address, 4u);

	operations[1].groupStart = true;
	operations[1].groupEnd = true;
	const auto separated = communityCheatSelections(operations, 4096);
	ASSERT_EQ(separated.size(), 3u);
	EXPECT_TRUE(separated[0].operations.empty());
	EXPECT_EQ(separated[1].operations.size(), 1u);
}

TEST(CommunityCheatTest, IncludesContiguousContinuationAndBlocksSplitGroups)
{
	std::vector<Cheat> operations = {
		{ Cheat::Type::setValue, "Several writes", false, 32, 0, 11 },
		{ Cheat::Type::setValue, "Several writes (cont'd)", false, 32, 4, 12 },
		{ Cheat::Type::writeOnce, "Several writes", false, 16, 8, 13 },
	};
	const auto complete = communityCheatSelections(operations, 4096);
	ASSERT_EQ(complete.size(), 1u);
	ASSERT_EQ(complete.front().operations.size(), operations.size());
	EXPECT_EQ(complete.front().operations[1].address, 4u);
	EXPECT_EQ(complete.front().operations[2].type, Cheat::Type::writeOnce);

	operations.emplace(operations.begin() + 1, Cheat::Type::setValue, "Other write", false, 32, 12, 14);
	const auto split = communityCheatSelections(operations, 4096);
	ASSERT_EQ(split.size(), 4u);
	EXPECT_TRUE(split[0].operations.empty());
	EXPECT_FALSE(split[1].operations.empty());
	EXPECT_TRUE(split[2].operations.empty());
	EXPECT_TRUE(split[3].operations.empty());
}

TEST(CommunityCheatTest, GlobalControlsRequireTheEntireLocalSequence)
{
	std::vector<Cheat> operations = {
		{ Cheat::Type::setValue, "Built-in", true, 32, 0, 11, true },
		{ Cheat::Type::globalGate, "Startup changes", false, 32, 4, 20 },
		{ Cheat::Type::delay, "Startup changes", false, 32, 0, 0 },
		{ Cheat::Type::writeOnce, "Startup changes", false, 16, 8, 22 },
	};
	const auto complete = communityCheatSelections(operations, 4096);
	ASSERT_EQ(complete.size(), 1u);
	EXPECT_EQ(complete.front().operations.size(), 3u);

	operations.emplace_back(Cheat::Type::setValue, "Another local code", false, 8, 12, 32);
	const auto split = communityCheatSelections(operations, 4096);
	ASSERT_EQ(split.size(), 2u);
	EXPECT_TRUE(split[0].operations.empty());
	EXPECT_TRUE(split[1].operations.empty());
}

TEST(CommunityCheatTest, ExplicitBoundariesSeparateIdenticallyNamedCheats)
{
	std::vector<Cheat> operations = {
		{ Cheat::Type::setValue, "Same name", false, 32, 0, 11 },
		{ Cheat::Type::writeOnce, "Same name", false, 16, 4, 12 },
	};
	operations[0].groupStart = true;
	operations[0].groupEnd = true;
	operations[1].groupStart = true;
	operations[1].groupEnd = true;
	const auto selections = communityCheatSelections(operations, 4096);
	ASSERT_EQ(selections.size(), 2u);
	ASSERT_EQ(selections[0].operations.size(), 1u);
	ASSERT_EQ(selections[1].operations.size(), 1u);
	EXPECT_EQ(selections[0].operations[0].address, 0u);
	EXPECT_EQ(selections[1].operations[0].address, 4u);
}

TEST(CommunityCheatTest, ExplicitGroupUsesItsBoundariesAcrossDifferentDescriptions)
{
	std::vector<Cheat> operations = {
		{ Cheat::Type::setValue, "Several writes", false, 32, 0, 11 },
		{ Cheat::Type::writeOnce, "Second operation", false, 16, 4, 12 },
	};
	operations.front().groupStart = true;
	operations.back().groupEnd = true;
	const auto complete = communityCheatSelections(operations, 4096);
	ASSERT_EQ(complete.size(), 1u);
	EXPECT_EQ(complete.front().operations.size(), 2u);

	operations.back().groupEnd = false;
	const auto incomplete = communityCheatSelections(operations, 4096);
	ASSERT_EQ(incomplete.size(), 1u);
	EXPECT_TRUE(incomplete.front().operations.empty());
}

TEST(CommunityCheatTest, AClosedTailDoesNotResolveASplitLegacyGroup)
{
	std::vector<Cheat> operations = {
		{ Cheat::Type::setValue, "Speed", false, 32, 0, 11 },
		{ Cheat::Type::setValue, "Other", false, 16, 4, 12 },
		{ Cheat::Type::setValue, "Speed", false, 32, 8, 13 },
	};
	operations.back().groupEnd = true;
	const auto selections = communityCheatSelections(operations, 4096);
	ASSERT_EQ(selections.size(), 3u);
	EXPECT_TRUE(selections[0].operations.empty());
	EXPECT_EQ(selections[1].operations.size(), 1u);
	EXPECT_TRUE(selections[2].operations.empty());
}

TEST(CommunityCheatTest, AnIncompleteImportCannotBeSubmittedOrSerialized)
{
	CommunityCheatEntry entry;
	entry.id = "startup";
	entry.title = "Startup changes";
	entry.identity.system = "dreamcast";
	entry.operations = {
		{ Cheat::Type::writeOnce, entry.title, false, 16, 4, 12 },
		{ Cheat::Type::setValue, entry.title, false, 32, 8, 13 },
	};
	entry.operations.front().incompleteImport = true;
	entry.operations.front().groupStart = true;
	entry.operations.back().groupEnd = true;
	ASSERT_FALSE(communityCheatFits(entry.operations, 4096));
	EXPECT_TRUE(serializeCommunityCheat(entry).empty());
	EXPECT_TRUE(serializeCheatSubmission(entry, true).empty());

	const auto selections = communityCheatSelections(entry.operations, 4096);
	ASSERT_EQ(selections.size(), 1u);
	EXPECT_TRUE(selections.front().operations.empty());
}

TEST(CommunityCheatTest, ExactMatchRequiresReleaseEvidence)
{
	GameIdentity active;
	active.system = "dreamcast";
	active.gameId = "T-00000";
	active.region = "USA";
	active.version = "1.00";
	active.ramSize = 16_MB;
	GameIdentity entry = active;
	EXPECT_TRUE(identityMatchesExact(active, entry));
	entry.version.clear();
	EXPECT_FALSE(identityMatchesExact(active, entry));
	entry = active;
	entry.region = "JPN";
	EXPECT_FALSE(identityMatchesExact(active, entry));
	entry = active;
	entry.ramSize = 32_MB;
	EXPECT_FALSE(identityMatchesExact(active, entry));
	entry = active;
	active.fingerprintAlgo = "ip-header-md5";
	active.fingerprint = "first";
	EXPECT_FALSE(identityMatchesExact(active, entry));
	entry = active;
	entry.fingerprint = "second";
	EXPECT_FALSE(identityMatchesExact(active, entry));
	entry = active;
	EXPECT_TRUE(identityMatchesExact(active, entry));
	active.system = entry.system = "naomi";
	active.region.clear();
	active.version.clear();
	entry.region.clear();
	entry.version.clear();
	EXPECT_FALSE(identityMatchesExact(active, entry));
	active.fingerprintAlgo = entry.fingerprintAlgo = "arcade-set";
	EXPECT_TRUE(identityMatchesExact(active, entry));
	entry.fingerprint = "different-set";
	EXPECT_FALSE(identityMatchesExact(active, entry));
}

TEST(CommunityCheatTest, GameMatchUsesSystemAndFullTitleOrGameId)
{
	GameIdentity active;
	active.system = "Dreamcast";
	active.gameId = "T-00000";
	active.title = " Example Game ";
	GameIdentity entry;
	entry.system = "dreamcast";
	entry.title = "example GAME";
	EXPECT_TRUE(identityMatchesGame(active, entry));
	EXPECT_FALSE(identityMatchesExact(active, entry));
	entry.title = "Example Game Special Edition";
	EXPECT_FALSE(identityMatchesGame(active, entry));
	entry.gameId = active.gameId;
	EXPECT_TRUE(identityMatchesGame(active, entry));
	entry.system = "naomi";
	EXPECT_FALSE(identityMatchesGame(active, entry));
	EXPECT_FALSE(identityMatchesGame(GameIdentity{}, GameIdentity{}));
}

TEST(CommunityCheatTest, MaintainerCanVerifyIdenticalOperationsOnMultipleReleases)
{
	CommunityCheatEntry entry;
	entry.id = "rings";
	entry.title = "Infinite rings";
	entry.identity.system = "dreamcast";
	entry.identity.title = "Example Game";
	entry.identity.gameId = "T-100";
	entry.identity.region = "USA";
	entry.identity.version = "1.00";
	entry.identity.discNumber = "1/2";
	entry.identity.releaseDate = "20001201";
	entry.testedWorking = true;
	entry.operations.emplace_back(Cheat::Type::setValue, "", false, 8, 4, 99);
	GameIdentity japanese = entry.identity;
	japanese.gameId = "T-200";
	japanese.title = "Japanese Localized Title";
	japanese.region = "JPN";
	entry.testedReleases.push_back(japanese);

	GameIdentity european = entry.identity;
	european.gameId = "T-300";
	european.region = "EUR";
	std::vector<CommunityCheatEntry> entries;
	std::string error;
	const std::string catalogStart = R"({"formatVersion":1,"cheats":[)";
	ASSERT_TRUE(parseCommunityCatalog(catalogStart + serializeCommunityCheat(entry) + "]}", entries, error)) << error;
	ASSERT_EQ(entries.size(), 1u);
	ASSERT_EQ(entries[0].testedReleases.size(), 1u);
	EXPECT_EQ(entries[0].identity.discNumber, "1/2");
	EXPECT_EQ(entries[0].identity.releaseDate, "20001201");
	EXPECT_TRUE(cheatWorksOnRelease(entries[0], entry.identity));
	EXPECT_TRUE(cheatIsForGame(entries[0], japanese));
	EXPECT_TRUE(cheatWorksOnRelease(entries[0], japanese));
	EXPECT_TRUE(cheatIsForGame(entries[0], european));
	EXPECT_FALSE(cheatWorksOnRelease(entries[0], european));
	japanese.discNumber = "2/2";
	EXPECT_FALSE(cheatWorksOnRelease(entries[0], japanese));
	japanese.discNumber = "1/2";
	japanese.releaseDate = "20001202";
	EXPECT_FALSE(cheatWorksOnRelease(entries[0], japanese));

	const std::string submission = serializeCheatSubmission(entry, true);
	EXPECT_NE(submission.find(R"("reported_status":"working")"), std::string::npos);
	EXPECT_EQ(submission.find("tested_releases"), std::string::npos);
	ASSERT_TRUE(parseCommunityCatalog(catalogStart + submission + "]}", entries, error)) << error;
	ASSERT_EQ(entries.size(), 1u);
	EXPECT_FALSE(entries[0].testedWorking);
	EXPECT_FALSE(cheatWorksOnRelease(entries[0], entry.identity));
	EXPECT_TRUE(entries[0].testedReleases.empty());
	entry.testedReleases[0].gameId.clear();
	EXPECT_TRUE(serializeCommunityCheat(entry).empty());
}

TEST(CommunityCheatTest, ReleaseEligibilityIsIndependentOfGameGroupingAndVerification)
{
	CommunityCheatEntry entry;
	entry.identity.system = "Dreamcast";
	entry.identity.gameId = "MK-100";
	entry.identity.title = "Example Game";
	entry.identity.region = "USA";
	entry.identity.version = "Rev A";
	entry.identity.fingerprint = "original-header";
	entry.identity.fingerprintAlgo = "ip-header-md5";
	EXPECT_TRUE(cheatIsForRelease(entry, entry.identity));
	EXPECT_FALSE(cheatWorksOnRelease(entry, entry.identity));

	auto revision = entry.identity;
	revision.version = "V1.004";
	revision.fingerprint = "v1.004-header";
	EXPECT_FALSE(cheatIsForRelease(entry, revision));
	EXPECT_TRUE(cheatIsForGame(entry, revision));

	auto european = revision;
	european.gameId = "MK-200";
	european.region = "EUR";
	EXPECT_FALSE(cheatIsForRelease(entry, european));
	EXPECT_TRUE(cheatIsForGame(entry, european));

	auto japanese = european;
	japanese.gameId = "T-300";
	japanese.title = "Localized Title";
	japanese.region = "JPN";
	CommunityGameGroups groups;
	std::vector<CommunityCheatEntry> parsed;
	std::string error;
	ASSERT_TRUE(parseCommunityCatalog(R"({"formatVersion":1,"cheats":[],"game_groups":[
		{"system":" dreamcast ","game_ids":[" mk-100 ","t-300"]}]})", parsed, error, nullptr, &groups)) << error;
	EXPECT_FALSE(cheatIsForGame(entry, japanese));
	EXPECT_TRUE(cheatIsForGame(entry, japanese, &groups));
	EXPECT_FALSE(cheatIsForRelease(entry, japanese));
	EXPECT_FALSE(cheatWorksOnRelease(entry, japanese));

	auto unrelated = japanese;
	unrelated.gameId = "T-301";
	EXPECT_FALSE(cheatIsForGame(entry, unrelated, &groups));
	unrelated.gameId = japanese.gameId;
	unrelated.system = "naomi";
	EXPECT_FALSE(cheatIsForGame(entry, unrelated, &groups));

	entry.testedReleases.push_back(japanese);
	EXPECT_TRUE(cheatIsForRelease(entry, japanese));
	EXPECT_TRUE(cheatWorksOnRelease(entry, japanese));
	EXPECT_FALSE(cheatIsForRelease(entry, revision));
}

TEST(CommunityCheatTest, AmbiguousOrInvalidGameGroupsKeepThePreviousCatalog)
{
	std::vector<CommunityCheatEntry> entries;
	std::vector<CommunityCodeNote> notes{codeNote()};
	CommunityGameGroups groups;
	std::string error;
	std::string catalog = catalogWith(R"({"type":"freeze","width":16,"offset":1,"value":65535})");
	catalog.pop_back();
	catalog += R"(,"game_groups":[{"system":"dreamcast","game_ids":["T-100","T-200"]},
		{"system":"naomi","game_ids":["T-100","T-300"]}]})";
	ASSERT_TRUE(parseCommunityCatalog(catalog, entries, error, nullptr, &groups)) << error;
	for (const char* invalid : {
			R"([{"system":"dreamcast","game_ids":["T-100","T-200"]},{"system":"Dreamcast","game_ids":[" t-100 ","T-300"]}])",
			R"([{"system":"dreamcast","game_ids":["T-100","t-100"]}])",
			R"([{"system":"unknown","game_ids":["T-100","T-200"]}])",
			R"([{"system":"dreamcast","game_ids":["T-100"," "]}])",
			R"([{"system":"dreamcast","game_ids":["T-100"]}])"})
	{
		EXPECT_FALSE(parseCommunityCatalog(std::string(R"({"formatVersion":1,"cheats":[],"game_groups":)")
				+ invalid + "}", entries, error, &notes, &groups)) << invalid;
		ASSERT_EQ(entries.size(), 1u);
		EXPECT_EQ(entries[0].id, "rings");
		ASSERT_EQ(notes.size(), 1u);
		EXPECT_EQ(notes[0].id, "ring-counter");
		ASSERT_EQ(groups.size(), 2u);
		EXPECT_EQ(groups.at("dreamcast").count("t-200"), 1u);
		EXPECT_EQ(groups.at("naomi").count("t-300"), 1u);
	}
	ASSERT_TRUE(parseCommunityCatalog(R"({"formatVersion":1,"cheats":[]})", entries, error, &notes, &groups)) << error;
	EXPECT_TRUE(groups.empty());
}
