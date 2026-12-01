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
