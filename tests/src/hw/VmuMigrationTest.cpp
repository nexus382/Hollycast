// Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#include "gtest/gtest.h"
#include "cfg/option.h"
#include "emulator.h"
#include "hw/mem/addrspace.h"
#include "hw/maple/maple_devs.h"
#include "hw/maple/maple_if.h"
#include "oslib/vmu_path.h"
#include "stdclass.h"

#include <array>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

namespace {
namespace fs = std::filesystem;

class VmuMigrationTest : public ::testing::Test
{
protected:
	static void SetUpTestSuite()
	{
		// Maple block writes timestamp the card with the emulated SH4 clock.
		ASSERT_TRUE(addrspace::reserve());
		emu.init();
	}

	struct InjectedVmu : maple_sega_vmu
	{
		bool failWrite = false;
		bool failPublish = false;
		bool failReopen = false;
		bool memoryOnlySession = false;
		bool appearCorrectDestination = false;
		std::string appearingDestination;

		bool isMemoryOnlySession() const override { return memoryOnlySession; }

		bool writeMigrationImage(FILE *destination, const u8 *image, size_t size) override
		{
			if (failWrite)
				return false;
			if (!maple_sega_vmu::writeMigrationImage(destination, image, size))
				return false;
			if (!appearingDestination.empty())
			{
				std::ofstream appeared(appearingDestination, std::ios::binary);
				if (appearCorrectDestination)
					appeared.write(reinterpret_cast<const char *>(image), size);
				else
					appeared << "concurrent destination";
			}
			return true;
		}

		FILE *reopenMigrationDestination(const std::string& path) override
		{
			return failReopen ? nullptr : maple_sega_vmu::reopenMigrationDestination(path);
		}

		bool publishMigrationImage(const std::string& temporary, const std::string& destination) override
		{
			return failPublish ? false : maple_sega_vmu::publishMigrationImage(temporary, destination);
		}
	};

	fs::path root = fs::temp_directory_path() / ("hollycast-vmu-migration-"
			+ std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	fs::path data = root / "data";
	fs::path custom = root / "cards";
	std::string oldDataDir = get_writable_data_path("");
	std::string oldVmuDir = config::VMUPath.get();
	std::string oldA1 = config::MapleVmuSlotFileNames[0][0].get();
	bool oldPerGame = config::PerGameVmu;
	int oldSystem = settings.platform.system;
	decltype(settings.content) oldContent = settings.content;

	void SetUp() override
	{
		fs::create_directories(data);
		fs::create_directories(custom);
		set_user_data_dir(data.string());
		config::VMUPath = custom.string();
		config::PerGameVmu = true;
		settings.platform.system = DC_PLATFORM_DREAMCAST;
		settings.content.gameId = "VMU GAME";
		settings.content.fileName = "Disc.cdi";
		settings.content.path = (root / "Disc.cdi").string();
	}

	void TearDown() override
	{
		set_user_data_dir(oldDataDir);
		config::VMUPath = oldVmuDir;
		config::MapleVmuSlotFileNames[0][0] = oldA1;
		config::PerGameVmu = oldPerGame;
		settings.content = oldContent;
		settings.platform.system = oldSystem;
		fs::remove_all(root);
	}

	std::vector<u8> patternedImage() const
	{
		std::vector<u8> image(128_KB);
		for (size_t i = 0; i < image.size(); i++)
			image[i] = static_cast<u8>((i * 31 + i / 512) & 0xff);
		return image;
	}

	void writeImage(const fs::path& path, const std::vector<u8>& image) const
	{
		std::ofstream file(path, std::ios::binary);
		ASSERT_TRUE(file);
		file.write(reinterpret_cast<const char *>(image.data()), image.size());
		ASSERT_TRUE(file);
	}

	std::vector<u8> readImage(const fs::path& path) const
	{
		std::ifstream file(path, std::ios::binary);
		return { std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
	}

	fs::path legacyPerGamePath() const
	{
		return fs::path(get_game_save_prefix() + hostfs::perGameVmuSuffix);
	}

	fs::path preferredPath() const
	{
		return fs::path(hostfs::getVmuPath("A1", true));
	}

	std::shared_ptr<maple_sega_vmu> setupVmu(bool failWrite = false, bool failReopen = false,
			bool memoryOnlySession = false, const std::string& appearingDestination = {}, bool failPublish = false,
			bool appearCorrectDestination = false)
	{
		auto vmu = std::make_shared<InjectedVmu>();
		vmu->failWrite = failWrite;
		vmu->failPublish = failPublish;
		vmu->failReopen = failReopen;
		vmu->memoryOnlySession = memoryOnlySession;
		vmu->appearingDestination = appearingDestination;
		vmu->appearCorrectDestination = appearCorrectDestination;
		vmu->Setup(0, 0, -1, false);
		return vmu;
	}

	u32 writeBlock(maple_sega_vmu& vmu, u32 blockNumber, u8 value)
	{
		std::array<u32, 131> input {};
		std::array<u32, 131> output {};
		input[0] = MDCF_BlockWrite;
		input[1] = MFID_1_Storage;
		input[2] = SWAP32(blockNumber);
		u8 *block = reinterpret_cast<u8 *>(input.data()) + 3 * sizeof(u32);
		std::fill(block, block + 512, value);
		vmu.RawDma(input.data(), sizeof(input), output.data());
		return output[0] & 0xff;
	}

	void unload(std::shared_ptr<maple_sega_vmu> vmu)
	{
		// Exercise normal game shutdown on a private bus without touching other devices.
		decltype(MapleDevices) saved{};
		std::swap(saved, MapleDevices);
		MapleDevices[0][0] = std::move(vmu);
		mcfg_UnloadGame();
		std::swap(saved, MapleDevices);
	}
};

TEST_F(VmuMigrationTest, UnusedPerGameCardExistsDuringPlayAndIsRemovedOnlyOnExit)
{
	const auto path = preferredPath();
	auto vmu = setupVmu();
	ASSERT_NE(nullptr, vmu->file);
	std::vector<u8> blank(128_KB);
	ASSERT_TRUE(buildDefaultVmuImage(blank.data(), blank.size()));
	ASSERT_EQ(blank, readImage(path));
	std::array<u32, 3> request{MDCF_BlockRead, MFID_1_Storage, SWAP32(255u)};
	std::array<u32, 131> reply{};
	vmu->RawDma(request.data(), sizeof(request), reply.data());
	EXPECT_EQ(MDRS_DataTransfer, reply[0] & 0xff);
	EXPECT_EQ(blank, readImage(path));
	unload(std::move(vmu));
	EXPECT_FALSE(fs::exists(path));
}

TEST_F(VmuMigrationTest, RomFilenameFallbackAlsoCleansUpOnlyItsOwnImage)
{
	settings.content.gameId.clear();
	const auto path = legacyPerGamePath();
	auto vmu = setupVmu();
	ASSERT_TRUE(fs::exists(path));
	// A disc swap or settings change must never redirect cleanup.
	settings.content.gameId = "OTHER";
	const auto other = preferredPath();
	const auto blank = readImage(path);
	writeImage(other, blank);
	unload(std::move(vmu));
	EXPECT_FALSE(fs::exists(path));
	EXPECT_EQ(blank, readImage(other));
}

TEST_F(VmuMigrationTest, ExistingBlankAndReconnectedCardsAreKept)
{
	const auto path = preferredPath();
	auto vmu = setupVmu();
	const auto blank = readImage(path);
	ASSERT_EQ(128_KB, blank.size());
	vmu.reset(); // Controller disconnect or device rebuild, not game exit.
	EXPECT_EQ(blank, readImage(path));
	unload(setupVmu());
	EXPECT_EQ(blank, readImage(path));
}

TEST_F(VmuMigrationTest, SharedAndBiosCardsAreKept)
{
	config::PerGameVmu = false;
	config::MapleVmuSlotFileNames[0][0] = "CUSTOM_vmu_save_A1.bin";
	const auto shared = preferredPath();
	unload(setupVmu());
	EXPECT_EQ(128_KB, readImage(shared).size());
	config::PerGameVmu = true;
	settings.content.reset();
	config::MapleVmuSlotFileNames[0][0] = "bios.bin";
	const auto bios = preferredPath();
	unload(setupVmu());
	EXPECT_EQ(128_KB, readImage(bios).size());
}

TEST_F(VmuMigrationTest, FirstWritePersistsEvenWithoutADirectoryEntry)
{
	const auto path = preferredPath();
	auto vmu = setupVmu();
	auto expected = readImage(path);
	ASSERT_EQ(128_KB, expected.size());
	ASSERT_EQ(MDRS_DeviceReply, writeBlock(*vmu, 1, 0x72));
	std::fill_n(expected.begin() + 512, 512, 0x72);
	unload(std::move(vmu));
	EXPECT_EQ(expected, readImage(path));
}

TEST_F(VmuMigrationTest, StorageWriteStillCountsWhenTheBytesMatchTheTemplate)
{
	const auto path = preferredPath();
	auto vmu = setupVmu();
	const auto blank = readImage(path);
	ASSERT_EQ(128_KB, blank.size());
	ASSERT_EQ(MDRS_DeviceReply, writeBlock(*vmu, 1, 0));
	unload(std::move(vmu));
	EXPECT_EQ(blank, readImage(path));
}

TEST_F(VmuMigrationTest, ExternalChangesAndTruncationPreventCleanup)
{
	const auto path = preferredPath();
	auto vmu = setupVmu();
	auto modified = readImage(path);
	ASSERT_EQ(128_KB, modified.size());
	modified.back() ^= 1;
	writeImage(path, modified);
	unload(std::move(vmu));
	EXPECT_EQ(modified, readImage(path));

	settings.content.gameId = "SHORT";
	const auto other = preferredPath();
	vmu = setupVmu();
	modified.resize(12);
	writeImage(other, modified);
	unload(std::move(vmu));
	EXPECT_EQ(modified, readImage(other));
}

TEST_F(VmuMigrationTest, SecondMountedCardPreventsRemoval)
{
	const auto path = preferredPath();
	auto vmu = setupVmu();
	auto second = setupVmu();
	ASSERT_NE(nullptr, second->file);
	unload(std::move(vmu));
	EXPECT_EQ(128_KB, readImage(path).size());
	ASSERT_EQ(MDRS_DeviceReply, writeBlock(*second, 1, 0x34));
	unload(std::move(second));
	const auto saved = readImage(path);
	ASSERT_EQ(128_KB, saved.size());
	EXPECT_EQ(0x34, saved[512]);
}

TEST_F(VmuMigrationTest, HardLinkedImageIsKept)
{
	const auto path = preferredPath();
	auto vmu = setupVmu();
	const auto other = root / "other.bin";
	std::error_code error;
	fs::create_hard_link(path, other, error);
	if (error)
		GTEST_SKIP() << "Hard links unavailable: " << error.message();
	unload(std::move(vmu));
	ASSERT_TRUE(fs::exists(path));
	EXPECT_TRUE(fs::equivalent(path, other));
}

#ifndef _WIN32
TEST_F(VmuMigrationTest, IdenticalReplacementAtTheSamePathIsNeverRemoved)
{
	const auto path = preferredPath();
	auto vmu = setupVmu();
	const auto blank = readImage(path);
	ASSERT_EQ(128_KB, blank.size());
	const auto moved = root / "moved.bin";
	fs::rename(path, moved);
	writeImage(path, blank);
	unload(std::move(vmu));
	EXPECT_EQ(blank, readImage(path));
	EXPECT_EQ(blank, readImage(moved));
}

TEST_F(VmuMigrationTest, SymlinkToTheOriginalIsNotRemoved)
{
	const auto path = preferredPath();
	auto vmu = setupVmu();
	const auto target = root / "target.bin";
	fs::rename(path, target);
	fs::create_symlink(target, path);
	unload(std::move(vmu));
	EXPECT_TRUE(fs::is_symlink(path));
	EXPECT_EQ(128_KB, readImage(target).size());
}
#endif

TEST_F(VmuMigrationTest, ShortSourceSurvivesMigration)
{
	const fs::path source = legacyPerGamePath();
	const fs::path destination = preferredPath();
	const std::vector<u8> shortImage(128_KB - 1, 0x4a);
	writeImage(source, shortImage);

	{
		auto vmu = setupVmu();
		EXPECT_EQ(nullptr, vmu->file);
		EXPECT_TRUE(std::all_of(std::begin(vmu->flash_data), std::end(vmu->flash_data), [](u8 b) { return b == 0; }));
	}

	EXPECT_TRUE(fs::exists(source));
	EXPECT_EQ(shortImage, readImage(source));
	EXPECT_FALSE(fs::exists(destination));
}

TEST_F(VmuMigrationTest, UnreadableSourceIsNotReplacedByABlankCard)
{
	const fs::path source = legacyPerGamePath();
	const fs::path destination = preferredPath();
	fs::create_directory(source);

	{
		auto vmu = setupVmu();
		EXPECT_EQ(nullptr, vmu->file);
		EXPECT_EQ(MDRE_FileError, writeBlock(*vmu, 2, 0x6d));
		EXPECT_TRUE(std::all_of(std::begin(vmu->flash_data), std::end(vmu->flash_data),
				[](u8 value) { return value == 0; }));
	}

	EXPECT_TRUE(fs::is_directory(source));
	EXPECT_FALSE(fs::exists(destination));
}

TEST_F(VmuMigrationTest, FailedDestinationCreationKeepsSourceAndCanRetry)
{
	const fs::path source = legacyPerGamePath();
	const auto image = patternedImage();
	writeImage(source, image);
	fs::remove(custom);
	std::ofstream(custom) << "not a directory";
	config::VMUPath = custom.string();
	const fs::path destination = preferredPath();

	{
		auto vmu = setupVmu();
		ASSERT_NE(nullptr, vmu->file);
	}
	EXPECT_EQ(image, readImage(source));
	EXPECT_TRUE(fs::is_regular_file(custom));

	fs::remove(custom);
	fs::create_directories(custom);
	{
		auto vmu = setupVmu();
		ASSERT_NE(nullptr, vmu->file);
		EXPECT_TRUE(std::equal(image.begin(), image.end(), std::begin(vmu->flash_data)));
	}
	EXPECT_EQ(image, readImage(destination));
	EXPECT_FALSE(fs::exists(source));
}

TEST_F(VmuMigrationTest, FailedMigrationWriteKeepsSourceAndCanRetry)
{
	const fs::path source = legacyPerGamePath();
	const fs::path destination = preferredPath();
	const auto image = patternedImage();
	writeImage(source, image);

	{
		auto vmu = setupVmu(true, false);
		ASSERT_NE(nullptr, vmu->file);
	}
	EXPECT_EQ(image, readImage(source));
	EXPECT_FALSE(fs::exists(destination));

	{
		auto vmu = setupVmu();
		ASSERT_NE(nullptr, vmu->file);
	}
	EXPECT_EQ(image, readImage(destination));
	EXPECT_FALSE(fs::exists(source));
}

TEST_F(VmuMigrationTest, FailedReopenKeepsSourceAndVerifiedDestination)
{
	const fs::path source = legacyPerGamePath();
	const fs::path destination = preferredPath();
	const auto image = patternedImage();
	writeImage(source, image);

	{
		auto vmu = setupVmu(false, true);
		EXPECT_EQ(MDRE_FileError, writeBlock(*vmu, 2, 0x6d));
		EXPECT_TRUE(std::equal(image.begin(), image.end(), std::begin(vmu->flash_data)));
	}
	EXPECT_EQ(image, readImage(source));
	EXPECT_EQ(image, readImage(destination));

	{
		auto vmu = setupVmu();
		ASSERT_NE(nullptr, vmu->file);
		EXPECT_TRUE(std::equal(image.begin(), image.end(), std::begin(vmu->flash_data)));
	}
	EXPECT_EQ(image, readImage(source));
}

TEST_F(VmuMigrationTest, DestinationAppearingDuringMigrationIsNeverReplaced)
{
	const fs::path source = legacyPerGamePath();
	const fs::path destination = preferredPath();
	const auto image = patternedImage();
	const std::string appearedBytes = "concurrent destination";
	writeImage(source, image);

	{
		auto vmu = setupVmu(false, false, false, destination.string());
		EXPECT_EQ(MDRE_FileError, writeBlock(*vmu, 2, 0x6d));
		EXPECT_TRUE(std::equal(image.begin(), image.end(), std::begin(vmu->flash_data)));
	}
	EXPECT_EQ(image, readImage(source));
	EXPECT_EQ(std::vector<u8>(appearedBytes.begin(), appearedBytes.end()), readImage(destination));
}

TEST_F(VmuMigrationTest, MatchingDestinationAppearingDuringMigrationIsUsedSafely)
{
	const fs::path source = legacyPerGamePath();
	const fs::path destination = preferredPath();
	const auto image = patternedImage();
	writeImage(source, image);

	{
		auto vmu = setupVmu(false, false, false, destination.string(), false, true);
		ASSERT_NE(nullptr, vmu->file);
		EXPECT_TRUE(std::equal(image.begin(), image.end(), std::begin(vmu->flash_data)));
	}
	EXPECT_EQ(image, readImage(source));
	EXPECT_EQ(image, readImage(destination));
}

TEST_F(VmuMigrationTest, ExistingDestinationAndSourceAreBothPreserved)
{
	const fs::path source = legacyPerGamePath();
	const fs::path destination = preferredPath();
	const auto sourceImage = patternedImage();
	std::vector<u8> destinationImage(128_KB, 0x93);
	writeImage(source, sourceImage);
	writeImage(destination, destinationImage);

	{
		auto vmu = setupVmu();
		ASSERT_NE(nullptr, vmu->file);
		EXPECT_TRUE(std::equal(destinationImage.begin(), destinationImage.end(), std::begin(vmu->flash_data)));
	}

	EXPECT_EQ(sourceImage, readImage(source));
	EXPECT_EQ(destinationImage, readImage(destination));
}

TEST_F(VmuMigrationTest, GuestReadsCardWithoutMigratingOrPersistingChanges)
{
	const fs::path source = legacyPerGamePath();
	const fs::path destination = preferredPath();
	const auto image = patternedImage();
	writeImage(source, image);

	{
		auto vmu = setupVmu(false, false, true);
		EXPECT_TRUE(vmu->memoryOnly);
		EXPECT_EQ(nullptr, vmu->file);
		EXPECT_TRUE(std::equal(image.begin(), image.end(), std::begin(vmu->flash_data)));
		EXPECT_EQ(MDRS_DeviceReply, writeBlock(*vmu, 2, 0x6d));
		EXPECT_TRUE(vmu->fullSave());
	}

	EXPECT_EQ(image, readImage(source));
	EXPECT_FALSE(fs::exists(destination));
}

TEST_F(VmuMigrationTest, SharedLegacyCardMovesAndBlockWritesReachCommittedFile)
{
	config::PerGameVmu = false;
	const fs::path source = data / "vmu_save_A1.bin";
	config::MapleVmuSlotFileNames[0][0] = "vmu_save_A1.bin";
	const fs::path destination = preferredPath();
	const auto image = patternedImage();
	writeImage(source, image);

	auto vmu = setupVmu();
	ASSERT_NE(nullptr, vmu->file);
	EXPECT_TRUE(std::equal(image.begin(), image.end(), std::begin(vmu->flash_data)));

	std::array<u32, 131> input {};
	std::array<u32, 131> output {};
	input[0] = MDCF_BlockWrite;
	input[1] = MFID_1_Storage;
	input[2] = SWAP32(2); // Block 2, phase 0.
	u8 *block = reinterpret_cast<u8 *>(input.data()) + 3 * sizeof(u32);
	std::fill(block, block + 512, 0x6d);
	const u32 responseSize = vmu->RawDma(input.data(), sizeof(input), output.data());
	EXPECT_EQ(4u, responseSize);
	EXPECT_EQ(MDRS_DeviceReply, output[0] & 0xff);
	vmu.reset();

	auto expected = image;
	std::fill(expected.begin() + 2 * 512, expected.begin() + 3 * 512, 0x6d);
	EXPECT_EQ(expected, readImage(destination));
	EXPECT_FALSE(fs::exists(source));
}

TEST_F(VmuMigrationTest, UnsupportedPublicationKeepsLegacyBackingWritableAndRetriesAfterRestart)
{
	const fs::path source = legacyPerGamePath();
	const fs::path destination = preferredPath();
	const auto image = patternedImage();
	writeImage(source, image);

	{
		auto vmu = setupVmu(false, false, false, {}, true);
		ASSERT_NE(nullptr, vmu->file);
		EXPECT_TRUE(std::equal(image.begin(), image.end(), std::begin(vmu->flash_data)));
		EXPECT_EQ(image, readImage(source));
		EXPECT_EQ(MDRS_DeviceReply, writeBlock(*vmu, 2, 0x6d));
	}

	auto expected = image;
	std::fill(expected.begin() + 2 * 512, expected.begin() + 3 * 512, 0x6d);
	EXPECT_EQ(expected, readImage(source));
	EXPECT_FALSE(fs::exists(destination));

	{
		auto vmu = setupVmu();
		ASSERT_NE(nullptr, vmu->file);
		EXPECT_TRUE(std::equal(expected.begin(), expected.end(), std::begin(vmu->flash_data)));
	}
	EXPECT_EQ(expected, readImage(destination));
	EXPECT_FALSE(fs::exists(source));
}

TEST_F(VmuMigrationTest, CurrentCardAndGenuinelyMissingCardStillOpen)
{
	const fs::path destination = preferredPath();
	const auto image = patternedImage();
	writeImage(destination, image);
	{
		auto vmu = setupVmu();
		ASSERT_NE(nullptr, vmu->file);
		EXPECT_TRUE(std::equal(image.begin(), image.end(), std::begin(vmu->flash_data)));
	}

	fs::remove(destination);
	{
		auto vmu = setupVmu();
		ASSERT_NE(nullptr, vmu->file);
		EXPECT_TRUE(fs::exists(destination));
		EXPECT_NE(0, std::memcmp(vmu->flash_data, image.data(), image.size()));
	}
}

TEST_F(VmuMigrationTest, ValidEmptyCardStillGetsInitialized)
{
	const fs::path destination = preferredPath();
	writeImage(destination, std::vector<u8>(128_KB, 0));
	{
		auto vmu = setupVmu();
		ASSERT_NE(nullptr, vmu->file);
		EXPECT_TRUE(std::any_of(std::begin(vmu->flash_data), std::end(vmu->flash_data), [](u8 b) { return b != 0; }));
	}
	const auto savedImage = readImage(destination);
	EXPECT_TRUE(std::any_of(savedImage.begin(), savedImage.end(), [](u8 b) { return b != 0; }));
}

}
