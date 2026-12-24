// SPDX-License-Identifier: GPL-2.0-or-later
#include "save_editor_cases.h"
#include <gtest/gtest.h>
#include "ui/vmu_editor/host_store.h"
#include "hw/maple/maple_if.h"
#include <chrono>
#include <filesystem>

TEST(VmuSaveEditor, AllocationAndProtection)
{
	vmu_editor_test::allocation();
}

TEST(VmuSaveEditor, ListsDamagedEntriesWithoutWriting)
{
	vmu_editor_test::damaged();
}

TEST(VmuSaveEditor, PackageFormatsAndArtwork)
{
	vmu_editor_test::packages();
}

TEST(VmuSaveEditor, ManualBackupSafety)
{
	vmu_editor_test::manualBackups();
}

TEST(VmuSaveEditor, RestoreBackupSafety)
{
	vmu_editor_test::restoreBackups();
}

TEST(VmuSaveEditor, AutomaticBackupRetentionAndFailures)
{
	vmu_editor_test::automaticBackups();
}

TEST(VmuSaveEditor, TransactionSafety)
{
	vmu_editor_test::transactions();
}

TEST(VmuSaveEditor, PairPublicationSafety)
{
	vmu_editor_test::pairedPublication();
}

namespace
{
using namespace vmu_editor;
namespace fs = std::filesystem;

// Exercise the production backend with isolated image files and an otherwise
// empty bus. Never run device setup, which would resolve the user's slot paths.
class VmuHostStore : public testing::Test
{
protected:
	Store& store = hostStore();
	decltype(MapleDevices) savedDevices{};
	fs::path folder;
	Bytes blank = Bytes(CardBytes);

	void SetUp() override
	{
		std::swap(savedDevices, MapleDevices);
		if (!WritesSupported)
			GTEST_SKIP() << "This host only supports reading cards";
		ASSERT_FALSE(store.busy());
		ASSERT_TRUE(buildDefaultVmuImage(blank.data(), blank.size()));
		ASSERT_TRUE(inspect(blank).editable());
		const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
		const auto candidate = fs::temp_directory_path() / ("hollycast-vmu-" + std::to_string(nonce));
		ASSERT_TRUE(fs::create_directory(candidate));
		folder = candidate;
	}

	void TearDown() override
	{
		std::swap(savedDevices, MapleDevices);
		if (!folder.empty())
			fs::remove_all(folder);
	}

	std::string path(const std::string& name) const { return (folder / name).u8string(); }
};

TEST_F(VmuHostStore, ManualBackupPreservesDamagedImagesAndPreviousCopies)
{
	const auto card = path("damaged.bin");
	auto damaged = blank;
	damaged[255 * BlockSize] = 0;
	ASSERT_FALSE(inspect(damaged).editable());
	createNew(store, card, damaged);
	EXPECT_THROW(backupCard(store, card, blank), Error);
	EXPECT_FALSE(store.exists(card + ".bak"));
	const auto first = backupCard(store, card, damaged);
	const auto second = backupCard(store, card, damaged);
	EXPECT_EQ(first, card + ".bak");
	EXPECT_EQ(second, card + ".bak.1");
	EXPECT_EQ(store.read(first, CardBytes), damaged);
	EXPECT_EQ(store.read(second, CardBytes), damaged);
	EXPECT_EQ(store.read(card, CardBytes), damaged);
	EXPECT_EQ(std::distance(fs::directory_iterator(folder), fs::directory_iterator()), 3);
}

TEST_F(VmuHostStore, RealImagesBackupsAndMountedGuard)
{
	const auto a = path("vmu_save_A1.bin");
	const auto b = path("GAME_vmu_save_A1.bin");
	auto protectedSave = vmu_editor_test::data("NOICON", 2);
	protectedSave.record[1] = 0xff;
	const auto original = insert(blank, protectedSave);
	createNew(store, a, original);
	createNew(store, b, blank);
	const auto index = inspect(store.read(a, CardBytes));
	ASSERT_EQ(index.entries.size(), 1u);
	const auto offset = index.entries.front().offset;
	const auto save = extract(original, offset);
	EXPECT_TRUE(preview(save).icon.empty());
	const auto dest = insert(blank, vmu_editor_test::data("OTHER"));
	const Change to{b, blank, copyTo(original, offset, blank)};
	const Change from{a, original, erase(original, offset)};
	MapleDevices[3][1] = std::make_shared<maple_sega_vmu>();
	EXPECT_TRUE(store.busy());
	EXPECT_THROW(backupCard(store, a, original), Error);
	EXPECT_THROW(commit(store, to, AutoBackup::On, &from), Error);
	EXPECT_THROW(commit(store, to, AutoBackup::Off, &from), Error);
	EXPECT_THROW(createNew(store, path("blocked.bin"), blank), Error);
	EXPECT_EQ(std::distance(fs::directory_iterator(folder), fs::directory_iterator()), 2);
	MapleDevices[3][1].reset();
	ASSERT_FALSE(store.busy());

	const Snapshot source{a, original};
	const Change copy{b, blank, dest};
	const auto first = commit(store, copy, AutoBackup::On);
	ASSERT_EQ(first.size(), 1u);
	EXPECT_EQ(first[0], b + ".auto.bak");
	EXPECT_FALSE(isCardName(fs::u8path(first[0]).filename().u8string()));
	EXPECT_EQ(store.read(first[0], CardBytes), blank);
	EXPECT_FALSE(store.exists(a + ".auto.bak"));
	EXPECT_THROW(commit(store, to, AutoBackup::On, &from), Error);
	ASSERT_EQ(store.read(a, CardBytes), original);
	const Change move{b, dest, copyTo(original, offset, dest)};
	const auto backups = commit(store, move, AutoBackup::On, &from);
	ASSERT_EQ(backups.size(), 2u);
	EXPECT_EQ(backups[0], first[0]);
	EXPECT_EQ(std::distance(fs::directory_iterator(folder), fs::directory_iterator()), 4);
	EXPECT_EQ(store.read(backups[0], CardBytes), dest);
	EXPECT_EQ(store.read(backups[1], CardBytes), original);
	EXPECT_EQ(store.read(a, CardBytes), from.after);
	const auto moved = store.read(b, CardBytes);
	const auto listed = listCard(moved);
	ASSERT_EQ(listed.entries.size(), 2u);
	EXPECT_TRUE(listed.entries.back().copyProtected());
	EXPECT_TRUE(listed.entries.back().details.icon.empty());
	auto restored = extract(moved, listed.entries.back().offset);
	EXPECT_EQ(restored.bytes, save.bytes);
	EXPECT_NE(restored.record[2], save.record[2]);
	// The start block alone is assigned by the receiving card.
	std::copy_n(save.record.begin() + 2, 2, restored.record.begin() + 2);
	EXPECT_EQ(restored.record, save.record);
	EXPECT_THROW(commit(store, {b, moved, dest}, AutoBackup::On, nullptr, &source), Error);
	EXPECT_EQ(store.read(b, CardBytes), moved);
}

TEST_F(VmuHostStore, BackupsOffLeavesManualAndAutomaticCopiesAlone)
{
	const auto a = path("a.bin"), b = path("b.vmu");
	const auto src = insert(blank, vmu_editor_test::data());
	const auto offset = inspect(src).entries.at(0).offset;
	createNew(store, a, src);
	createNew(store, b, blank);
	const auto manual = backupCard(store, b, blank);
	const auto previous = b + ".auto.bak";
	createNew(store, previous, src);
	const Change dest{b, blank, copyTo(src, offset, blank)};
	const Change source{a, src, erase(src, offset)};
	EXPECT_TRUE(commit(store, dest, AutoBackup::Off, &source).empty());
	EXPECT_EQ(store.read(a, CardBytes), source.after);
	EXPECT_EQ(store.read(b, CardBytes), dest.after);
	EXPECT_FALSE(store.exists(a + ".auto.bak"));
	EXPECT_EQ(store.read(previous, CardBytes), src);
	EXPECT_EQ(store.read(manual, CardBytes), blank);
	EXPECT_EQ(std::distance(fs::directory_iterator(folder), fs::directory_iterator()), 4);
}

TEST_F(VmuHostStore, RestoresBackupAsNewCardWhenOriginalIsMissing)
{
	const auto card = path("game.bin"), restored = path("restored.bin");
	auto damaged = blank;
	damaged[255 * BlockSize] = 0;
	createNew(store, card, damaged);
	const auto backup = backupCard(store, card, damaged);
	ASSERT_TRUE(fs::remove(fs::u8path(card)));
	restoreBackup(store, backup, restored);
	EXPECT_EQ(store.read(restored, CardBytes), damaged);
	EXPECT_EQ(store.read(backup, CardBytes), damaged);
	EXPECT_FALSE(store.exists(card));
	EXPECT_THROW(restoreBackup(store, backup, restored), Error);
	EXPECT_EQ(store.read(restored, CardBytes), damaged);
	MapleDevices[3][1] = std::make_shared<maple_sega_vmu>();
	EXPECT_THROW(restoreBackup(store, backup, path("blocked.bin")), Error);
	EXPECT_FALSE(store.exists(path("blocked.bin")));
	MapleDevices[3][1].reset();
}

TEST_F(VmuHostStore, RefusesLinkedDestinations)
{
	const auto image = path("image.bin"), alias = path("alias.bin");
	createNew(store, image, blank);
	std::error_code error;
	fs::create_hard_link(fs::u8path(image), fs::u8path(alias), error);
	if (error)
		GTEST_SKIP() << "Hard links unavailable: " << error.message();
	const auto after = insert(blank, vmu_editor_test::data());
	EXPECT_TRUE(store.same(image, alias));
	EXPECT_THROW(commit(store, {image, blank, after}, AutoBackup::On), Error);
	EXPECT_FALSE(store.exists(image + ".auto.bak"));
	EXPECT_EQ(store.read(alias, CardBytes), blank);
	fs::remove(fs::u8path(alias));
	fs::create_symlink(fs::u8path(image), fs::u8path(alias), error);
	if (!error) {
		EXPECT_THROW(commit(store, {alias, blank, after}, AutoBackup::On), Error);
		EXPECT_FALSE(store.exists(alias + ".auto.bak"));
		EXPECT_EQ(store.read(image, CardBytes), blank);
	}
}

TEST_F(VmuHostStore, AutomaticBackupCannotReplaceCopySource)
{
	const auto src = path("source.bin"), dst = path("destination.bin");
	const auto backup = dst + ".auto.bak";
	const auto original = insert(blank, vmu_editor_test::data());
	createNew(store, dst, blank);
	createNew(store, backup, original);
	std::error_code error;
	fs::create_symlink(fs::u8path(backup), fs::u8path(src), error);
	if (error)
		GTEST_SKIP() << "Symbolic links unavailable: " << error.message();
	const Snapshot witness{src, original};
	const Change change{dst, blank, original};
	EXPECT_THROW(commit(store, change, AutoBackup::On, nullptr, &witness), Error);
	EXPECT_EQ(store.read(backup, CardBytes), original);
	EXPECT_EQ(store.read(dst, CardBytes), blank);
}

TEST_F(VmuHostStore, ReservedNamesAndPackageCollisions)
{
	for (const auto* name : {"dc_nvmem.bin", "DC_FLASH.BIN", "dc_boot.bin", "Dc_Bios.bin", "naomi_nvmem.bin"}) {
		EXPECT_FALSE(isCardName(name));
		EXPECT_THROW(createNew(store, path(name), blank), Error);
	}
	EXPECT_TRUE(fs::is_empty(folder));
	const auto pair = writePair(vmu_editor_test::data(), "RACER");
	const auto meta = path("RACER.vmi"), payload = path("RACER.vms");
	createNew(store, path("racer.VMS"), pair.vms);
	EXPECT_THROW(createPair(store, meta, pair.vmi, payload, pair.vms), Error);
	EXPECT_FALSE(store.exists(meta));
	EXPECT_EQ(store.read(companionPath(meta, "RACER"), MaxSaveBytes), pair.vms);
	fs::remove(folder / "racer.VMS");
	createNew(store, path("racer.VMI"), pair.vmi);
	EXPECT_THROW(createPair(store, meta, pair.vmi, payload, pair.vms), Error);
	EXPECT_FALSE(store.exists(payload));
	fs::remove(folder / "racer.VMI");
	createPair(store, meta, pair.vmi, payload, pair.vms);
	const auto descriptor = readVmi(store.read(meta, 108));
	const auto file = readPair(descriptor, store.read(companionPath(meta, descriptor.resource), MaxSaveBytes));
	EXPECT_EQ(file.bytes, pair.vms);
}

TEST_F(VmuHostStore, RestoresPublishedDestinationAfterSourceReadFailure)
{
	const auto a = path("a.bin"), b = path("b.bin");
	const auto src = insert(blank, vmu_editor_test::data());
	const auto offset = inspect(src).entries.at(0).offset;
	createNew(store, a, src);
	createNew(store, b, blank);
	const Change dest{b, blank, copyTo(src, offset, blank)};
	const Change source{a, src, erase(src, offset)};

	// Inject one read error after publication. All staging, verification,
	// restoration and cleanup still go through the real host backend.
	class FailRead final : public Store
	{
	public:
		FailRead(Store& backend, const Change& dst, const Change& src) : backend(backend), dst(dst), src(src) {}

		bool busy() override { return backend.busy(); }

		bool same(const std::string& a, const std::string& b) override { return backend.same(a, b); }

		bool exists(const std::string& p) override { return backend.exists(p); }

		bool remove(const std::string& p) override { return backend.remove(p); }

		std::unique_ptr<Stage> stage(const std::string& p, const Bytes& bytes) override
		{
			return backend.stage(p, bytes);
		}

		Bytes read(const std::string& p, std::size_t limit) override
		{
			if (!failed && p == src.path && backend.read(dst.path, CardBytes) == dst.after) {
				failed = true;
				throw Error("Source unavailable");
			}
			return backend.read(p, limit);
		}

		bool failed = false;

	private:
		Store& backend;
		const Change& dst;
		const Change& src;
	} fault(store, dest, source);

	EXPECT_THROW(commit(fault, dest, AutoBackup::On, &source), Error);
	EXPECT_TRUE(fault.failed);
	EXPECT_EQ(store.read(a, CardBytes), src);
	EXPECT_EQ(store.read(b, CardBytes), blank);
	EXPECT_EQ(store.read(a + ".auto.bak", CardBytes), src);
	EXPECT_EQ(store.read(b + ".auto.bak", CardBytes), blank);
	EXPECT_EQ(std::distance(fs::directory_iterator(folder), fs::directory_iterator()), 4);
}
} // namespace
