// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#include "gtest/gtest.h"
#include "cfg/option.h"
#include "emulator.h"
#include "oslib/oslib.h"
#include "oslib/storage.h"
#include "stdclass.h"
#include "ui/save_transfer_lan.h"
#include "ui/save_transfer_internet.h"
#include "ui/save_transfer_storage.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>

namespace save_transfer
{
namespace
{
class SaveTransferTest : public ::testing::Test
{
protected:
	std::string oldData = get_writable_data_path("");
	std::vector<std::string> oldPaths = config::SavestatePath.get();
	std::filesystem::path folder;

	void SetUp() override
	{
		const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
		auto path = std::filesystem::temp_directory_path() / ("hollycast-transfer-" + std::to_string(nonce));
		ASSERT_TRUE(std::filesystem::create_directory(path));
		folder = path;
		set_user_data_dir(folder.string());
		config::SavestatePath = std::vector<std::string>{folder.string()};
	}

	void TearDown() override
	{
		config::SavestatePath = oldPaths;
		set_user_data_dir(oldData);
		if (!folder.empty())
			std::filesystem::remove_all(folder);
	}
};

TEST_F(SaveTransferTest, UsesLocalGameSpellingOnlyForUnambiguousStates)
{
	const Locations locations({(folder / "Crazy Taxi.chd").string(), (folder / "crazy taxi_2.chd").string(),
			(folder / "Racer.chd").string(), (folder / "racer.gdi").string()});
	EXPECT_EQ("Crazy Taxi.state", locations.localStateName("crazy taxi.STATE"));
	EXPECT_EQ("Crazy Taxi_10.state", locations.localStateName("CRAZY TAXI_10.state"));
	EXPECT_EQ("crazy taxi_2.state", locations.localStateName("Crazy Taxi_2.state"));
	EXPECT_EQ("CRAZY TAXI_99.state", locations.localStateName("CRAZY TAXI_99.state"));
	EXPECT_EQ("RACER.state", locations.localStateName("RACER.state"));
	EXPECT_EQ("Other.state", locations.localStateName("Other.state"));
}

TEST_F(SaveTransferTest, ListsDistinctCopiesAndIgnoresEmptyShadows)
{
	const auto custom = folder / "custom";
	ASSERT_TRUE(std::filesystem::create_directory(custom));
	config::SavestatePath = std::vector<std::string>{custom.string(), folder.string()};
	std::ofstream(folder / "Transfer duplicate.state") << "first";
	std::ofstream(custom / "Transfer duplicate.state") << "second";
	std::ofstream(folder / "Transfer fallback.state") << "valid";
	std::ofstream(custom / "Transfer fallback.state").close();
	bool incomplete;
	const auto entries = Locations({}).listSaves(incomplete);
	EXPECT_EQ(2, std::count_if(entries.begin(), entries.end(), [](const Entry& entry) {
		return entry.name == "Transfer duplicate.state";
	}));
	EXPECT_EQ(1, std::count_if(entries.begin(), entries.end(), [](const Entry& entry) {
		return entry.name == "Transfer fallback.state" && entry.size == 5;
	}));
}

TEST_F(SaveTransferTest, KeepBothReservesIncomingSlotsAndNeverUsesAutosave)
{
	const Locations locations({(folder / "Transfer Game.chd").string()});
	const Entry state{"Transfer Game.state", "", 1};
	std::ofstream(folder / state.name) << "existing";
	std::unordered_set<std::string> reserved{"transfer game_1.state"};
	EXPECT_EQ("Transfer Game_2.state", locations.freeStateSlotName(state, reserved));
	for (int slot = 2; slot < NUM_SAVE_SLOTS; ++slot)
		reserved.insert("transfer game_" + std::to_string(slot) + ".state");
	EXPECT_TRUE(locations.freeStateSlotName(state, reserved).empty());
}

TEST_F(SaveTransferTest, FileCreatedAfterPreviewIsPreserved)
{
	const auto path = folder / "Transfer Game.state";
	hostfs::AtomicFile staged(hostfs::storage(), path.string());
	std::unique_ptr<hostfs::File> file(staged.takeFile());
	ASSERT_NE(nullptr, file);
	ASSERT_EQ(3u, file->write("new", 1, 3));
	ASSERT_TRUE(file->close());
	std::ofstream(path) << "original";
	EXPECT_FALSE(staged.publishNew());
	std::string contents;
	std::ifstream(path) >> contents;
	EXPECT_EQ("original", contents);
}

TEST_F(SaveTransferTest, RejectsDuplicateNamesAndChangedPayloads)
{
	const auto source = folder / "source";
	std::ofstream(source) << "state";
	const Entry state{"Transfer Game.state", source.string(), 5};
	Entry duplicate = state;
	duplicate.name = "transfer game.STATE";
	std::unique_ptr<hostfs::File> file(hostfs::storage().openFile((folder / "bundle").string(), "wb+"));
	ASSERT_NE(nullptr, file);
	auto& bundle = *file;
	EXPECT_THROW(writeBundle(bundle, {state, duplicate}), std::runtime_error);
	writeBundle(bundle, {state});
	const auto entries = readBundle(bundle);
	ASSERT_EQ(1u, entries.size());
	ASSERT_EQ(0, bundle.seek(entries.front().offset, SEEK_SET));
	ASSERT_EQ(1u, bundle.write("x", 1, 1));
	ASSERT_TRUE(bundle.flush());
	std::unique_ptr<hostfs::File> output(hostfs::storage().openFile((folder / "stage").string(), "wb"));
	ASSERT_NE(nullptr, output);
	EXPECT_THROW(extractEntry(bundle, entries.front(), *output), std::runtime_error);
	EXPECT_THROW(readBundle(bundle), std::runtime_error);
}

TEST(SaveTransferNames, RejectsNonSaveTargets)
{
	EXPECT_TRUE(isVmuName("My card.vmu"));
	EXPECT_FALSE(isVmuName("../other.bin"));
	EXPECT_FALSE(isVmuName("DC_FLASH.BIN"));
	EXPECT_FALSE(isVmuName("CON.bin"));
	EXPECT_FALSE(isStateName("folder\\game.state"));
	EXPECT_FALSE(isStateName("game.state:alternate.state"));
}

#ifdef HOLLYCAST_HAVE_SAVE_INTERNET
TEST(SaveTransferCodes, InternetAcceptsOnlyEightDigitsAndSeparators)
{
	EXPECT_EQ("01234567", internet::normalizeCode("01234567"));
	EXPECT_EQ("01234567", internet::normalizeCode(" 0123-4567\r\n"));
	EXPECT_EQ("00000000", internet::normalizeCode("0000 0000"));
	for (const auto *invalid : {"", "1234567", "123456789", "1234.5678", "abcd1234",
			"https://example.trycloudflare.com#12345678", "192.168.0.2:2468"})
		EXPECT_TRUE(internet::normalizeCode(invalid).empty());
}
#endif

#ifdef HAVE_SAVE_TRANSFER_LAN
TEST(SaveTransferCodes, RejectsMissingAndNonLocalCodesBeforeSending)
{
	const std::string token(32, 'a');
	EXPECT_NO_THROW(lan::validateCode("192.168.1.2:12345:" + token));
	EXPECT_THROW(lan::validateCode(""), std::runtime_error);
	EXPECT_THROW(lan::validateCode("https://example.trycloudflare.com#" + token), std::runtime_error);
	EXPECT_THROW(lan::validateCode("203.0.113.1:12345:" + token), std::runtime_error);
	EXPECT_THROW(lan::validateCode("192.168.1.2:65536:" + token), std::runtime_error);
}
#endif
}
}
