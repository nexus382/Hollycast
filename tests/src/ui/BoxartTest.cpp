// Portions Copyright 2026 The Hollycast Authors
#include "gtest/gtest.h"
#include "ui/boxart/boxart.h"
#include "ui/boxart/artwork_adapter.h"
#include "ui/boxart/launchbox.h"
#include "ui/boxart/vmu_icon.h"
#include "ui/game_scanner.h"
#include "ui/library_media.h"
#include "ui/library.h"
#include "reios/reios.h"
#include "imgread/isofs.h"
#include <stb_image.h>

#include <chrono>
#include <cerrno>
#include <ctime>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <thread>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

TEST(DiscLabelTest, EachGameKeepsItsLabelUnderANameThatSurvivesRestarts)
{
	const std::string path = discLabelCachePath("/art/", "/games/Crazy Taxi.cue");
	EXPECT_EQ(path, "/art/disc-labels/" + path.substr(17, 16) + ".png");
	EXPECT_EQ(path.size(), std::string("/art/disc-labels/").size() + 16 + 4);
	EXPECT_EQ(discLabelCachePath("/art/", "/games/Crazy Taxi.cue"), path);
	EXPECT_NE(discLabelCachePath("/art/", "/games/Crazy Taxi 2.cue"), path);
	// Pinned: a change here would orphan every label already saved.
	EXPECT_EQ(discLabelCachePath("/art/", ""), "/art/disc-labels/cbf29ce484222325.png");
	EXPECT_EQ(discLabelCachePath("/art/", "a"), "/art/disc-labels/af63dc4c8601ec8c.png");
}

TEST(BoxartWorkTest, AcceptsOnlyCurrentSourceRevision)
{
	Boxart boxart;
	GameBoxart request;
	request.fileName = "game.cue";
	request.gamePath = "/games/first/game.cue";
	request.workRevision = 7;

	EXPECT_FALSE(boxart.isCurrentWork(request)) << "An absent source must reject work";
	boxart.games.emplace(request.sourceKey(), request);
	EXPECT_TRUE(boxart.isCurrentWork(request)) << "The current source revision must accept work";

	boxart.games.at(request.sourceKey()).workRevision = 8;
	EXPECT_FALSE(boxart.isCurrentWork(request)) << "Replacing a revision must reject the older request";
	request.workRevision = 8;
	EXPECT_TRUE(boxart.isCurrentWork(request)) << "The replacement revision must accept its matching request";

	GameBoxart futureRequest = request;
	futureRequest.workRevision = 9;
	EXPECT_FALSE(boxart.isCurrentWork(futureRequest)) << "A future revision must also reject work";

	GameBoxart otherPathRequest = request;
	otherPathRequest.gamePath = "/games/second/game.cue";
	EXPECT_FALSE(boxart.isCurrentWork(otherPathRequest)) << "Matching basenames must not alias different paths";
	EXPECT_TRUE(boxart.isCurrentWork(request)) << "The original path must remain current";

	GameBoxart arcadeRequest = request;
	arcadeRequest.arcade = true;
	EXPECT_FALSE(boxart.isCurrentWork(arcadeRequest)) << "Arcade work must not match a disc source at the same path";
	boxart.games.emplace(arcadeRequest.sourceKey(), arcadeRequest);
	EXPECT_TRUE(boxart.isCurrentWork(arcadeRequest)) << "A matching arcade source must accept work";

	GameBoxart completedRequest = request;
	completedRequest.uniqueId = "SCRAPED-0001";
	completedRequest.boxartPath = "/artwork/completed.png";
	EXPECT_TRUE(boxart.isCurrentWork(completedRequest)) << "Worker output metadata must not change request eligibility";

	boxart.games.erase(request.sourceKey());
	EXPECT_FALSE(boxart.isCurrentWork(request)) << "Removing a source must reject its previously matching request";
	EXPECT_TRUE(boxart.isCurrentWork(arcadeRequest)) << "Removing one source must leave another source current";

	// Cancelling a batch must release the item for a new request and reject
	// results from the old worker even if its HTTP call finishes later.
	auto& queued = boxart.games.at(arcadeRequest.sourceKey());
	queued.busy = true;
	queued.requestedMedia = artwork::coverMedia;
	boxart.nextWorkRevision = queued.workRevision;
	boxart.toFetch.push_back(queued);
	boxart.setMediaBatchPending(true);
	boxart.cancelArtworkDownloads();
	EXPECT_TRUE(boxart.toFetch.empty());
	EXPECT_FALSE(boxart.mediaBatchPending);
	EXPECT_FALSE(queued.busy);
	EXPECT_EQ(queued.requestedMedia, 0u);
	EXPECT_FALSE(boxart.isCurrentWork(arcadeRequest));
}

class BoxartTestAccess
{
public:
	static size_t recoveryDirectoryScans(const Boxart& boxart) { return boxart.recoveryDirectoryScans; }
	static size_t recoveryImageIndexBuilds(const Boxart& boxart) { return boxart.recoveryImageIndexBuilds; }
	static std::chrono::steady_clock::duration recoveryElapsed(const Boxart& boxart) { return boxart.recoveryElapsed; }
};

namespace {

#ifndef _WIN32
class PausedArcadeScan
{
public:
	PausedArcadeScan(Boxart& boxart, const std::filesystem::path& path)
		: boxart(boxart), path(path), fifoCreated(::mkfifo(path.c_str(), 0600) == 0)
	{}

	~PausedArcadeScan()
	{
		unblockReader();
		if (refresh.valid())
			refresh.wait();
		boxart.term();
		if (writer >= 0)
			::close(writer);
	}

	bool created() const { return fifoCreated; }

	bool waitForReader()
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		do {
			writer = ::open(path.c_str(), O_WRONLY | O_NONBLOCK);
			if (writer >= 0)
				return true;
			if (errno != ENXIO && errno != EINTR)
				return false;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		} while (std::chrono::steady_clock::now() < deadline);
		return false;
	}

	void startRefresh()
	{
		refresh = std::async(std::launch::async, [this]() { boxart.refreshCache(); });
	}

	bool refreshReturnsWithoutUnblocking()
	{
		return refresh.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
	}

	void finishRefresh()
	{
		unblockReader();
		if (refresh.valid())
			refresh.get();
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (boxart.refreshPending() && std::chrono::steady_clock::now() < deadline)
		{
			boxart.startFetch();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
	}

private:
	void unblockReader()
	{
		if (!fifoCreated || released)
			return;
		if (writer < 0)
			writer = ::open(path.c_str(), O_RDWR | O_NONBLOCK);
		if (writer < 0)
			return;
		std::string payload(0x20, ' ');
		payload.replace(0, sizeof("STALE-SCAN") - 1, "STALE-SCAN");
		size_t written = 0;
		while (written < payload.size())
		{
			const ssize_t count = ::write(writer, payload.data() + written, payload.size() - written);
			if (count < 0 && errno == EINTR)
				continue;
			if (count <= 0)
				break;
			written += count;
		}
		released = true;
	}

	Boxart& boxart;
	std::filesystem::path path;
	bool fifoCreated;
	int writer = -1;
	bool released = false;
	std::future<void> refresh;
};
#endif

class BoxartTest : public ::testing::Test
{
protected:
	void SetUp() override
	{
		oldDataPath = get_writable_data_path("");
		oldFetchBoxart = config::FetchBoxart;
		oldSourceMode = config::BoxartSourceMode;
		oldProvider = config::ArtworkProvider;
		oldBoxartPath = config::BoxartPath;
		oldCoverMedia = config::LibraryCoverMedia;
		directory = std::filesystem::temp_directory_path()
				/ ("hollycast-boxart-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		std::filesystem::create_directories(directory);
		set_user_data_dir(directory.string());
		config::FetchBoxart = false;
		config::BoxartSourceMode = static_cast<int>(BoxartSourceMode::ScrapedOnly);
		config::BoxartPath = "";
		boxart = std::make_unique<Boxart>();
		media.name = "No artwork";
		media.fileName = "game.cue";
		media.path = (directory / media.fileName).string();
		writeDisc(directory, "TEST-0001", "Metadata survives");
	}

	void TearDown() override
	{
		boxart->term();
		boxart.reset();
		config::FetchBoxart = oldFetchBoxart;
		config::BoxartSourceMode = oldSourceMode;
		config::ArtworkProvider = oldProvider;
		config::BoxartPath = oldBoxartPath;
		config::LibraryCoverMedia = oldCoverMedia;
		set_user_data_dir(oldDataPath);
		std::filesystem::remove_all(directory);
	}

	void writeDisc(const std::filesystem::path& location, const std::string& product, const std::string& title, bool withArtwork = false)
	{
		std::filesystem::create_directories(location);
		std::vector<u8> sectors(24 * 2048);
		ip_meta_t metadata{};
		std::memset(&metadata, ' ', sizeof(metadata));
		std::memcpy(metadata.hardware_id, "SEGA SEGAKATANA ", sizeof(metadata.hardware_id));
		std::memcpy(metadata.maker_id, "SEGA ENTERPRISES", sizeof(metadata.maker_id));
		std::memcpy(metadata.product_number, product.data(), std::min(product.size(), sizeof(metadata.product_number)));
		std::memcpy(metadata.software_name, title.data(), std::min(title.size(), sizeof(metadata.software_name)));
		std::memcpy(metadata.area_symbols, "JUE     ", sizeof(metadata.area_symbols));
		std::memcpy(sectors.data(), &metadata, sizeof(metadata));
		u8 *pvd = sectors.data() + 16 * 2048;
		pvd[0] = 1;
		std::memcpy(pvd + 1, "CD001", 5);
		pvd[6] = 1;
		pvd[156] = 34;
		pvd[158] = 20;
		pvd[165] = 20;
		pvd[167] = 8;
		pvd[172] = 8;
		pvd[181] = 2;
		if (withArtwork)
		{
			const std::string name = "0GDTEX.PVR;1";
			u8 *entry = sectors.data() + 20 * 2048;
			entry[0] = 33 + name.size();
			entry[2] = entry[9] = 21;
			entry[10] = entry[17] = 16 + 8 * 8 * 2;
			entry[32] = name.size();
			std::memcpy(entry + 33, name.data(), name.size());
			u8 *pvr = sectors.data() + 21 * 2048;
			std::memcpy(pvr, "PVRT", 4);
			pvr[4] = 8 + 8 * 8 * 2;
			pvr[8] = 1;
			pvr[9] = 9;
			pvr[12] = pvr[14] = 8;
			for (int pixel = 0; pixel < 8 * 8; ++pixel)
			{
				pvr[16 + pixel * 2] = 0xe0;
				pvr[17 + pixel * 2] = 0x07;
			}
		}
		std::ofstream track(location / "track.bin", std::ios::binary);
		track.write(reinterpret_cast<const char *>(sectors.data()), sectors.size());
		std::ofstream cue(location / "game.cue");
		cue << "FILE \"track.bin\" BINARY\nTRACK 01 MODE1/2048\nINDEX 01 00:00:00\n";
	}

	GameBoxart finishOfflineFetch()
	{
		return finishOfflineFetch(media);
	}

	GameBoxart finishOfflineFetch(const GameMedia& game, u32 requestedMedia = artwork::basicMedia)
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		GameBoxart art;
		do {
			boxart->queueBoxart(game, requestedMedia);
			boxart->startFetch();
			art = boxart->getBoxart(game);
			if (!art.busy)
				return art;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		} while (std::chrono::steady_clock::now() < deadline);
		ADD_FAILURE() << "Offline artwork fetch did not finish";
		return art;
	}

	void finishCacheRefresh()
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (boxart->refreshPending() && std::chrono::steady_clock::now() < deadline)
		{
			boxart->startFetch();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		ASSERT_FALSE(boxart->refreshPending()) << "Artwork cache refresh did not finish";
	}

	void restart()
	{
		boxart->term();
		boxart = std::make_unique<Boxart>();
	}

	json readDatabase()
	{
		std::ifstream file(directory / "boxart" / "flycast-gamedb.json");
		json database;
		file >> database;
		return database;
	}

	void writeDatabase(const json& database)
	{
		std::filesystem::create_directories(directory / "boxart");
		std::ofstream file(directory / "boxart" / "flycast-gamedb.json");
		file << database.dump();
	}

	void replaceTrackByte(size_t offset, char value)
	{
		std::fstream track(directory / "track.bin", std::ios::binary | std::ios::in | std::ios::out);
		track.seekp(offset);
		track.put(value);
	}

	std::filesystem::path directory;
	GameMedia media;
	std::unique_ptr<Boxart> boxart;
	std::string oldDataPath;
	bool oldFetchBoxart;
	int oldSourceMode;
	int oldProvider;
	std::string oldBoxartPath;
	int oldCoverMedia;
};

TEST_F(BoxartTest, BiosCoverIsAvailableOfflineForEveryProviderAndSourceMode)
{
	GameMedia bios;
	bios.name = "Dreamcast BIOS";
	std::string cover;
	for (int provider : {0, 1, 2})
		for (const auto source : {BoxartSourceMode::ScrapedOnly, BoxartSourceMode::PhysicalMediaOnly,
				BoxartSourceMode::CustomThenScraped})
		{
			SCOPED_TRACE(::testing::Message() << "provider=" << provider << " source=" << static_cast<int>(source));
			config::ArtworkProvider = provider;
			config::BoxartSourceMode = static_cast<int>(source);
			const GameBoxart art = boxart->getBoxartAndLoad(bios);
			ASSERT_FALSE(art.boxartPath.empty());
			EXPECT_EQ(bios.name, art.name);
			EXPECT_FALSE(art.busy);
			if (cover.empty())
				cover = art.boxartPath;
			EXPECT_EQ(cover, art.boxartPath);
			EXPECT_EQ(cover, boxart->getBoxart(bios).boxartPath);
		}
	int width = 0, height = 0, channels = 0;
	const auto image = stbi_load(cover.c_str(), &width, &height, &channels, STBI_rgb_alpha);
	ASSERT_NE(nullptr, image);
	stbi_image_free(image);
	EXPECT_GT(width, 0);
	EXPECT_GT(height, 0);
}

TEST_F(BoxartTest, BiosCoverRecoversLegacyFailureAndDeletedCache)
{
	GameMedia bios;
	bios.name = "Dreamcast BIOS";
	GameBoxart legacy;
	legacy.name = bios.name;
	legacy.offlineArtState = OfflineArtState::Failed;
	legacy.scraped = true;
	writeDatabase(json::array({legacy.to_json((directory / "boxart").string() + "/")}));
	restart();
	config::FetchBoxart = true;
	config::ArtworkProvider = 1;
	const GameBoxart art = boxart->getBoxartAndLoad(bios);
	ASSERT_FALSE(art.boxartPath.empty());
	EXPECT_FALSE(art.busy);
	ASSERT_TRUE(std::filesystem::remove(art.boxartPath));
	const GameBoxart restored = boxart->getBoxart(bios);
	EXPECT_EQ(art.boxartPath, restored.boxartPath);
	EXPECT_TRUE(file_exists(restored.boxartPath));
	EXPECT_FALSE(file_exists(restored.boxartPath + ".tmp"));
	restart();
	EXPECT_EQ(restored.boxartPath, boxart->getBoxartAndLoad(bios).boxartPath);
}

TEST_F(BoxartTest, BiosArtworkKeepsCoverSpineAndPhysicalMediaInTheirOwnSlots)
{
	GameMedia bios;
	bios.name = "Dreamcast BIOS";
	const std::string cover = boxart->getBoxart(bios).boxartPath;
	const std::string disc = boxart->getCustomMediaPath(bios, config::LibraryCoverMediaMode::Physical);
	const std::string spine = boxart->getCustomMediaPath(bios, config::LibraryCoverMediaMode::Spine);
	ASSERT_FALSE(cover.empty());
	ASSERT_FALSE(disc.empty());
	ASSERT_FALSE(spine.empty());
	EXPECT_NE(cover, disc);
	EXPECT_NE(cover, spine);
	EXPECT_NE(disc, spine);
	for (int provider : {0, 1, 2})
		for (const auto source : {BoxartSourceMode::ScrapedOnly, BoxartSourceMode::PhysicalMediaOnly,
				BoxartSourceMode::CustomThenScraped})
		{
			config::ArtworkProvider = provider;
			config::BoxartSourceMode = static_cast<int>(source);
			for (const auto mode : {config::LibraryCoverMediaMode::Cover, config::LibraryCoverMediaMode::Physical,
					config::LibraryCoverMediaMode::Spine})
			{
				config::LibraryCoverMedia = static_cast<int>(mode);
				const std::string expected = mode == config::LibraryCoverMediaMode::Cover ? cover
						: mode == config::LibraryCoverMediaMode::Physical ? disc : spine;
				EXPECT_EQ(expected, boxart->getCustomMediaPath(bios, mode));
				EXPECT_EQ(expected, boxart->getLibraryCoverMediaPath(bios));
			}
		}
	EXPECT_EQ(disc, boxart->getDiscArtPath(bios));
	EXPECT_EQ(cover, boxart->getBoxart(bios).boxartPath);
	EXPECT_TRUE(boxart->getCustomMediaPath(bios, config::LibraryCoverMediaMode::Screenshot).empty());
	EXPECT_TRUE(boxart->getCustomMediaPath(bios, config::LibraryCoverMediaMode::BoxTexture).empty());

	int width = 0, height = 0, channels = 0;
	ASSERT_TRUE(stbi_info(spine.c_str(), &width, &height, &channels));
	EXPECT_GT(width, height * 8) << "The shelf needs a real spine, not a square cover";
	const auto image = stbi_load(disc.c_str(), &width, &height, &channels, STBI_rgb_alpha);
	ASSERT_NE(nullptr, image);
	EXPECT_EQ(width, height);
	EXPECT_EQ(0, image[3]) << "The disc exterior must be transparent";
	EXPECT_EQ(0, image[((height / 2) * width + width / 2) * 4 + 3]) << "The spindle hole must be transparent";
	EXPECT_EQ(255, image[((height / 4) * width + width / 2) * 4 + 3]) << "The printed disc must be opaque";
	stbi_image_free(image);
}

TEST_F(BoxartTest, BiosSpineAndDiscRecoverDeletedCacheWithoutScraping)
{
	GameMedia bios;
	bios.name = "Dreamcast BIOS";
	for (const auto mode : {config::LibraryCoverMediaMode::Physical, config::LibraryCoverMediaMode::Spine})
	{
		const std::string path = boxart->getCustomMediaPath(bios, mode);
		ASSERT_FALSE(path.empty());
		ASSERT_TRUE(std::filesystem::remove(path));
		EXPECT_EQ(path, boxart->getCustomMediaPath(bios, mode, true));
		EXPECT_TRUE(file_exists(path));
		EXPECT_FALSE(file_exists(path + ".tmp"));
		restart();
		EXPECT_EQ(path, boxart->getCustomMediaPath(bios, mode));
	}
}

TEST_F(BoxartTest, BiosNamedCustomMediaOverridesOnlyItsMatchingBundledSlot)
{
	GameMedia bios;
	bios.name = "Dreamcast BIOS";
	const auto root = directory / "custom";
	const std::pair<const char*, config::LibraryCoverMediaMode> slots[] = {
		{"covers", config::LibraryCoverMediaMode::Cover},
		{"spines", config::LibraryCoverMediaMode::Spine},
		{"physicalmedia", config::LibraryCoverMediaMode::Physical},
		{"screenshots", config::LibraryCoverMediaMode::Screenshot},
		{"boxtexture", config::LibraryCoverMediaMode::BoxTexture},
	};
	for (const auto& slot : slots)
	{
		std::filesystem::create_directories(root / slot.first);
		std::ofstream(root / slot.first / "Dreamcast BIOS.png") << "custom artwork";
	}
	config::BoxartPath = root.string();
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (!boxart->customMediaReady() && std::chrono::steady_clock::now() < deadline)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	ASSERT_TRUE(boxart->customMediaReady());
	for (int provider : {0, 1, 2})
		for (const auto source : {BoxartSourceMode::ScrapedOnly, BoxartSourceMode::PhysicalMediaOnly,
				BoxartSourceMode::CustomThenScraped})
		{
			config::ArtworkProvider = provider;
			config::BoxartSourceMode = static_cast<int>(source);
			for (const auto& slot : slots)
			{
				const auto expected = root / slot.first / "Dreamcast BIOS.png";
				EXPECT_EQ(expected.lexically_normal(),
					std::filesystem::path(boxart->getCustomMediaPath(bios, slot.second)).lexically_normal());
			}
			EXPECT_EQ((root / "physicalmedia" / "Dreamcast BIOS.png").lexically_normal(),
				std::filesystem::path(boxart->getDiscArtPath(bios)).lexically_normal());
		}
	for (const auto& slot : slots)
	{
		const auto custom = root / slot.first / "Dreamcast BIOS.png";
		ASSERT_TRUE(std::filesystem::remove(custom));
		const auto fallback = boxart->getCustomMediaPath(bios, slot.second, true);
		if (slot.second == config::LibraryCoverMediaMode::Screenshot
			|| slot.second == config::LibraryCoverMediaMode::BoxTexture)
			EXPECT_TRUE(fallback.empty());
		else
		{
			EXPECT_FALSE(fallback.empty());
			EXPECT_NE(custom.lexically_normal(), std::filesystem::path(fallback).lexically_normal());
			EXPECT_TRUE(file_exists(fallback));
		}
		if (slot.second == config::LibraryCoverMediaMode::Physical)
			EXPECT_EQ(fallback, boxart->getDiscArtPath(bios));
	}
}

TEST_F(BoxartTest, BiosCurrentArtworkPreservesTheCustomSourceSelection)
{
	GameMedia bios;
	bios.name = "Dreamcast BIOS";
	const auto root = directory / "custom";
	std::filesystem::create_directories(root);
	const auto custom = root / "Dreamcast BIOS.png";
	std::ofstream(custom) << "custom artwork";
	config::BoxartPath = root.string();
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (!boxart->customMediaReady() && std::chrono::steady_clock::now() < deadline)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	ASSERT_TRUE(boxart->customMediaReady());
	for (int provider : {0, 1, 2})
		for (const auto source : {BoxartSourceMode::ScrapedOnly, BoxartSourceMode::PhysicalMediaOnly,
				BoxartSourceMode::CustomThenScraped})
		{
			config::ArtworkProvider = provider;
			config::BoxartSourceMode = static_cast<int>(source);
			const auto path = boxart->getBoxart(bios).boxartPath;
			EXPECT_EQ(path, boxart->getBoxartAndLoad(bios).boxartPath);
			EXPECT_TRUE(file_exists(path));
			EXPECT_EQ(source == BoxartSourceMode::CustomThenScraped,
				std::filesystem::path(path).lexically_normal() == custom.lexically_normal());
		}
}

TEST_F(BoxartTest, LibraryInventoryQueuesDiscParsingWithCompleteOnlineMetadata)
{
	config::ArtworkProvider = 1;
	GameBoxart cached;
	cached.fileName = media.fileName;
	cached.gamePath = media.path;
	cached.screenScraperId = 123;
	cached.screenScraperSearched = true;
	writeDatabase(json::array({cached.to_json(directory.string())}));

	library::MediaBatch batch;
	batch.rebuild({media}, artwork::metadataMedia, "Boot inventory");
	EXPECT_TRUE(batch.advance(*boxart).completedPass);
	EXPECT_EQ(batch.progress.pending, 0u);
	EXPECT_TRUE(boxart->getCachedBoxart(media).busy);

	// Physical metadata must be extracted even though the online inventory is done.
	boxart->startFetch();
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (boxart->getCachedBoxart(media).offlineArtState == OfflineArtState::Pending
			&& std::chrono::steady_clock::now() < deadline)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	EXPECT_EQ(boxart->getCachedBoxart(media).uniqueId, "TEST-0001");
}

TEST_F(BoxartTest, LibraryInventoryRequeuesCanceledRequestsWithoutDuplicatingActiveWork)
{
	config::ArtworkProvider = 1;
	library::MediaBatch batch;
	batch.rebuild({media}, artwork::basicMedia, "Added media");
	batch.advance(*boxart);
	ASSERT_TRUE(batch.checked);
	ASSERT_GT(batch.progress.pending, 0u);
	ASSERT_TRUE(boxart->getCachedBoxart(media).busy);
	boxart->invalidateOfflineArtwork();
	ASSERT_FALSE(boxart->getCachedBoxart(media).busy);

	batch.advance(*boxart);
	ASSERT_TRUE(boxart->getCachedBoxart(media).busy);
	const auto revision = boxart->getCachedBoxart(media).workRevision;
	batch.advance(*boxart);
	EXPECT_EQ(boxart->getCachedBoxart(media).workRevision, revision);
}

TEST_F(BoxartTest, NewLibraryInventoryFindsDeletedCachedImages)
{
	config::ArtworkProvider = 2;
	config::FetchBoxart = true; // Queue online work without starting a network worker.
	const auto artworkDirectory = directory / "boxart";
	std::filesystem::create_directories(artworkDirectory);
	const auto image = artworkDirectory / "cached.png";
	std::ofstream(image) << "cached";
	GameBoxart cached;
	cached.fileName = media.fileName;
	cached.gamePath = media.path;
	cached.launchboxId = 123;
	cached.launchboxSearched = true;
	cached.launchboxCheckedMedia = artwork::coverMedia;
	cached.launchboxMedia["cover"] = image.string();
	cached.offlineArtState = OfflineArtState::NoArtwork;
	writeDatabase(json::array({cached.to_json(artworkDirectory.string() + '/')}));
	library::MediaBatch batch;
	batch.rebuild({media}, artwork::coverMedia, "Boot inventory");
	batch.advance(*boxart);
	EXPECT_EQ(batch.progress.pending, 0u);
	EXPECT_TRUE(std::filesystem::exists(image));

	std::filesystem::remove(image);
	batch.rebuild({media}, artwork::coverMedia, "Manual rescan");
	batch.advance(*boxart);
	EXPECT_GT(batch.progress.pending, 0u);
	EXPECT_TRUE(boxart->getCachedBoxart(media).busy);
}

TEST_F(BoxartTest, LibraryInventoryBoundsWorkAndPreservesProgressTotals)
{
	std::vector<GameMedia> games;
	for (size_t i = 0; i < 1000; ++i)
	{
		GameMedia game = media;
		game.path += std::to_string(i);
		game.fileName += std::to_string(i);
		games.push_back(std::move(game));
	}
	library::MediaBatch batch;
	batch.rebuild(std::move(games), artwork::basicMedia, "Large inventory");
	const auto first = batch.advance(*boxart, 16, std::chrono::milliseconds(0));
	EXPECT_EQ(first.processed, 1u);
	EXPECT_FALSE(batch.checked);
	while (!batch.checked)
	{
		const auto advanced = batch.advance(*boxart);
		ASSERT_GT(advanced.processed, 0u);
		ASSERT_LE(advanced.processed, 16u);
	}
	EXPECT_EQ(batch.progress.ready + batch.progress.pending + batch.progress.unavailable, batch.progress.total);
}

TEST_F(BoxartTest, LibraryRebuildKeepsManualMediaScopedToOriginalDiscSources)
{
	config::ArtworkProvider = 2;
	config::FetchBoxart = true;
	const u32 banner = artwork::mediaBit("banner");
	const u32 boxTexture = artwork::mediaBit("boxtexture");
	const u32 title = artwork::mediaBit("title");
	GameMedia added = media;
	added.path = (directory / "added" / media.fileName).string();
	GameMedia later = media;
	later.path = (directory / "later" / media.fileName).string();

	library::MediaBatch batch;
	batch.rebuild({media}, banner, "Manual download", boxTexture);
	// Rebuild before the manual request has been inventoried.
	batch.rebuild({added, media}, artwork::coverMedia, "Theme", 0, "Queued library media");
	EXPECT_EQ(batch.label, "Queued library media");
	EXPECT_EQ(batch.progress.total, 5u);
	EXPECT_TRUE(batch.advance(*boxart, 1).notifyPending);
	EXPECT_FALSE(batch.checked);

	// Refresh again after only the newly added source has been inventoried.
	batch.rebuild({media, added, later}, title, "Theme");
	ASSERT_EQ(batch.games.size(), 3u);
	EXPECT_EQ(batch.games[0].media, artwork::metadataMedia | title | boxTexture);
	EXPECT_EQ(batch.games[1].media, artwork::metadataMedia | title);
	EXPECT_EQ(batch.games[2].media, artwork::metadataMedia | title);
	EXPECT_EQ(batch.progress.total, 7u);
	while (!batch.checked)
		batch.advance(*boxart);
	EXPECT_NE(boxart->getCachedBoxart(media).requestedMedia & boxTexture, 0u);
	EXPECT_EQ(boxart->getCachedBoxart(added).requestedMedia & boxTexture, 0u);
	EXPECT_EQ(boxart->getCachedBoxart(later).requestedMedia & boxTexture, 0u);
	EXPECT_EQ(batch.progress.ready + batch.progress.pending + batch.progress.unavailable, batch.progress.total);

	// An explicit action now also applies to each of the newly added sources.
	batch.rebuild({media, added, later}, title, "Manual download", boxTexture);
	EXPECT_EQ(batch.progress.total, 9u);
	for (const auto& request : batch.games)
		EXPECT_NE(request.media & boxTexture, 0u);

	// The next automatic rebuild no longer carries the selection once it has
	// resolved, even if automatic work from the provider is still pending.
	config::ArtworkProvider = 0;
	while (!batch.checked)
		batch.advance(*boxart);
	EXPECT_GT(batch.progress.pending, 0u);
	batch.rebuild({media, added, later}, title, "Theme");
	EXPECT_EQ(batch.progress.total, 6u);
	for (const auto& request : batch.games)
		EXPECT_EQ(request.media, artwork::metadataMedia | title);
}

TEST_F(BoxartTest, LibrarySortUsesDisplayedMetadataAndPersistedPlaytime)
{
	using Column = library::SortColumn;
	std::vector<GameMedia> games(4);
	const char* ids[] = {"B", "C", "A", "D"};
	const char* titles[] = {"Zulu", "Alpha", "Alpha", "Bravo"};
	const u32 regions[] = {GameBoxart::USA, GameBoxart::EUROPE, GameBoxart::JAPAN, 0};
	json database = json::array();
	for (size_t i = 0; i < games.size(); ++i)
	{
		GameMedia& game = games[i];
		game.name = game.fileName = std::to_string(i) + ".chd";
		game.path = (directory / game.fileName).string();
		database.push_back({{"file_name", game.fileName}, {"game_path", game.path},
				{"name", titles[i]}, {"unique_id", ids[i]}, {"region", regions[i]}});
	}
	writeDatabase(database);
	std::ofstream(directory / "boxart" / "library-playtime.json")
			<< R"({"version":1,"games":{"B":{"seconds":0},"D":{"seconds":60},"A":{"seconds":18446744073709551615}}})";
	const auto history = directory / "boxart" / "vmu-icons" / "library";
	std::filesystem::create_directories(history);
	std::ofstream(history / "cache.json")
			<< R"({"games":{"A":{"last_booted":20},"B":{"last_booted":30},"C":{"last_booted":10}}})";

	auto sorted = [&](Column column, bool descending) {
		std::vector<size_t> rows = {2, 0, 3, 1};
		library::sortRows(rows, games, column, descending, std::locale::classic(), *boxart, nullptr);
		return rows;
	};
	EXPECT_EQ(sorted(Column::ProductId, false), (std::vector<size_t>{2, 0, 1, 3}));
	EXPECT_EQ(sorted(Column::ProductId, true), (std::vector<size_t>{3, 1, 0, 2}));
	EXPECT_EQ(sorted(Column::Title, false), (std::vector<size_t>{2, 1, 3, 0}));
	EXPECT_EQ(sorted(Column::Title, true), (std::vector<size_t>{0, 3, 2, 1}));
	EXPECT_EQ(sorted(Column::Region, false), (std::vector<size_t>{1, 2, 0, 3}));
	EXPECT_EQ(sorted(Column::Region, true), (std::vector<size_t>{3, 0, 2, 1}));
	EXPECT_EQ(boxart->getBoxart(games[0]).playTimeSeconds, 0u);
	EXPECT_FALSE(boxart->getBoxart(games[1]).playTimeSeconds.has_value());
	EXPECT_EQ(boxart->getBoxart(games[2]).playTimeSeconds, UINT64_MAX);
	EXPECT_EQ(sorted(Column::TimePlayed, false), (std::vector<size_t>{1, 0, 3, 2}));
	EXPECT_EQ(sorted(Column::TimePlayed, true), (std::vector<size_t>{2, 3, 0, 1}));
	EXPECT_EQ(sorted(Column::Date, false), (std::vector<size_t>{3, 1, 2, 0}));
	EXPECT_EQ(sorted(Column::Date, true), (std::vector<size_t>{0, 2, 1, 3}));

	const auto beforeBoot = library::sortRevisions(Column::Date, *boxart, nullptr);
	const auto beforePlaytime = library::sortRevisions(Column::TimePlayed, *boxart, nullptr);
	markLibraryGameBooted("D", games[3].path);
	EXPECT_NE(beforeBoot, library::sortRevisions(Column::Date, *boxart, nullptr));
	EXPECT_EQ(beforePlaytime, library::sortRevisions(Column::TimePlayed, *boxart, nullptr));
	EXPECT_EQ(sorted(Column::Date, true), (std::vector<size_t>{3, 0, 2, 1}));
	boxart->startPlaytime("C", games[1].path);
	boxart->resumePlaytime();
	boxart->checkpointPlaytime(true);
	EXPECT_NE(beforePlaytime, library::sortRevisions(Column::TimePlayed, *boxart, nullptr));
	ASSERT_TRUE(boxart->getBoxart(games[1]).playTimeSeconds.has_value());
	EXPECT_EQ(sorted(Column::TimePlayed, false).front(), 0u);
}

TEST_F(BoxartTest, HistoryReadsDoNotCreateArtworkDirectories)
{
	for (int i = 0; i < 100; ++i)
		EXPECT_EQ(0, getLibraryGameLastBooted(media, "TEST-0001"));
	EXPECT_FALSE(std::filesystem::exists(directory / "boxart"));
	markLibraryGameBooted("TEST-0001", media.path);
	EXPECT_GT(getLibraryGameLastBooted(media, "TEST-0001"), 0);
	EXPECT_TRUE(std::filesystem::exists(directory / "boxart" / "vmu-icons" / "library" / "cache.json"));
}

TEST_F(BoxartTest, HistoryLookupFollowsDataFolderChanges)
{
	markLibraryGameBooted("TEST-0001", media.path);
	const time_t booted = getLibraryGameLastBooted(media, "TEST-0001");
	ASSERT_GT(booted, 0);
	set_user_data_dir((directory / "other").string());
	EXPECT_EQ(0, getLibraryGameLastBooted(media, "TEST-0001"));
	EXPECT_FALSE(std::filesystem::exists(directory / "other"));
	set_user_data_dir(directory.string());
	EXPECT_EQ(booted, getLibraryGameLastBooted(media, "TEST-0001"));
}

TEST_F(BoxartTest, LibraryRevisionTracksCompletedArtworkAndStaysStableForReads)
{
	const auto before = boxart->libraryRevision();
	finishOfflineFetch();
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (!boxart->customMediaReady() && std::chrono::steady_clock::now() < deadline)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	ASSERT_TRUE(boxart->customMediaReady());
	const auto completed = boxart->libraryRevision();
	EXPECT_NE(before, completed);
	for (int i = 0; i < 10; ++i)
	{
		boxart->getBoxart(media);
		EXPECT_EQ(completed, boxart->libraryRevision());
	}
}

TEST_F(BoxartTest, LibraryRevisionTracksLocalArtworkIndexReplacement)
{
	const auto before = boxart->libraryRevision();
	const auto covers = directory / "custom" / "covers";
	std::filesystem::create_directories(covers);
	const auto cover = covers / "game.png";
	std::ofstream(cover) << "indexed image";
	config::BoxartPath = (directory / "custom").string();
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (!boxart->customMediaReady() && std::chrono::steady_clock::now() < deadline)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	ASSERT_TRUE(boxart->customMediaReady());
	const auto completed = boxart->libraryRevision();
	EXPECT_NE(before, completed);
	EXPECT_TRUE(std::filesystem::equivalent(cover,
			boxart->getCustomMediaPath(media, config::LibraryCoverMediaMode::Cover)));
	EXPECT_EQ(completed, boxart->libraryRevision());
}

TEST_F(BoxartTest, ArtworkChangesReportOnlyThePublishedSourcePath)
{
	// A configured folder makes readiness wait for the initial index publication.
	const auto customMedia = directory / "custom-media";
	std::filesystem::create_directory(customMedia);
	config::BoxartPath = customMedia.string();
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (!boxart->customMediaReady() && std::chrono::steady_clock::now() < deadline)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	ASSERT_TRUE(boxart->customMediaReady());
	const u64 before = boxart->artworkChangesSince(0).revision;

	ASSERT_EQ("TEST-0001", finishOfflineFetch().uniqueId);
	const auto changes = boxart->artworkChangesSince(before);
	EXPECT_GT(changes.revision, before);
	EXPECT_FALSE(changes.fullRefresh);
	ASSERT_EQ(changes.gamePaths.size(), 1u);
	EXPECT_EQ(changes.gamePaths.front(), media.path);
}

TEST_F(BoxartTest, RenamedDiscRestoresLaunchBoxCoverAcrossRestart)
{
	const GameBoxart offline = finishOfflineFetch(media, artwork::coverMedia);
	const std::string image = (directory / "boxart" / "launchbox.png").string();
	std::ofstream(image) << "cached cover";
	const json matches = {{LaunchBoxCatalog::identity(offline), {
		{"id", 2416}, {"name", "Matched game"}, {"url", "https://images.launchbox-app.com/cover.png"}, {"path", image}}}};
	std::ofstream(directory / "boxart" / "launchbox-matches.json")
		<< json({{"version", 1}, {"matches", matches}}).dump();
	config::ArtworkProvider = 2;
	config::FetchBoxart = true;
	boxart->invalidateOfflineArtwork();
	const GameBoxart original = finishOfflineFetch(media, artwork::coverMedia);
	ASSERT_EQ(2416, original.launchboxId);
	ASSERT_EQ(image, original.boxartPath);
	restart();
	std::filesystem::rename(media.path, directory / "A renamed game.cue");
	media.fileName = "A renamed game.cue";
	media.name = "An arbitrary display name";
	media.path = (directory / media.fileName).string();
	const GameBoxart renamed = finishOfflineFetch(media, artwork::coverMedia);
	EXPECT_EQ("TEST-0001", renamed.uniqueId);
	EXPECT_EQ("Metadata survives", renamed.searchName);
	EXPECT_EQ(2416, renamed.launchboxId);
	EXPECT_EQ(image, renamed.boxartPath);
	EXPECT_EQ(2, renamed.scrapedProvider);
	restart();
	EXPECT_EQ(2416, boxart->getBoxart(media).launchboxId);
}

TEST_F(BoxartTest, SwitchingProviderRearmsExistingOnlineResult)
{
	finishOfflineFetch();
	// Busy clears before the background database write; join before reading/editing it.
	boxart->term();
	json database = readDatabase();
	database[0]["scraped"] = true;
	database[0]["scraped_provider"] = 0;
	const std::string image = (directory / "old.png").string();
	std::ofstream(image) << "previous artwork";
	database[0]["boxart_path"] = image;
	database[0]["boxart_url"] = "https://example.test/old.png";
	writeDatabase(database);
	restart();
	config::ArtworkProvider = 2;
	boxart->queueBoxart(media);
	const GameBoxart pending = boxart->getBoxart(media);
	EXPECT_EQ(0u, pending.launchboxCheckedMedia);
	EXPECT_EQ(image, pending.boxartPath);
	EXPECT_EQ(OfflineArtState::NoArtwork, pending.offlineArtState);
}

TEST_F(BoxartTest, NoArtworkDoesNotRepeatOfflineFetchAndPreservesMetadata)
{
	const GameBoxart art = finishOfflineFetch();
	ASSERT_EQ(OfflineArtState::NoArtwork, art.offlineArtState);
	ASSERT_FALSE(art.busy);
	EXPECT_EQ("TEST-0001", art.uniqueId);
	EXPECT_EQ("Metadata survives", art.searchName);
	EXPECT_EQ(GameBoxart::JAPAN | GameBoxart::USA | GameBoxart::EUROPE, art.region);
	EXPECT_TRUE(art.boxartPath.empty());

	for (int request = 0; request < 10; ++request)
	{
		const GameBoxart cached = boxart->getBoxartAndLoad(media);
		ASSERT_FALSE(cached.busy) << "Completed no-art result queued another offline fetch";
		EXPECT_EQ("TEST-0001", cached.uniqueId);
		EXPECT_EQ("Metadata survives", cached.searchName);
	}
}

TEST_F(BoxartTest, DatabaseReviewRetriesOfflineArtwork)
{
	ASSERT_EQ("TEST-0001", finishOfflineFetch().uniqueId);
	writeDisc(directory, "TEST-0002", "Replacement metadata");
	boxart->refreshCache();
	finishCacheRefresh();
	const GameBoxart refreshed = finishOfflineFetch();
	EXPECT_EQ("TEST-0002", refreshed.uniqueId);
	EXPECT_EQ("Replacement metadata", refreshed.searchName);
}

TEST_F(BoxartTest, RefreshDiscardsInFlightNoArtworkResult)
{
#ifdef _WIN32
	GTEST_SKIP() << "Requires a POSIX FIFO to pause the physical artwork scan";
#else
	media.fileName = "paused.bin";
	media.path = (directory / media.fileName).string();
	media.arcade = true;
	PausedArcadeScan scan(*boxart, media.path);
	ASSERT_TRUE(scan.created());
	ASSERT_TRUE(boxart->getBoxartAndLoad(media).busy);
	ASSERT_TRUE(scan.waitForReader()) << "Physical artwork worker did not open the FIFO";

	scan.startRefresh();
	ASSERT_TRUE(scan.refreshReturnsWithoutUnblocking()) << "Refresh waited for the physical artwork worker";
	boxart->refreshCache(); // A second request must coalesce without touching worker futures.
	EXPECT_TRUE(boxart->refreshPending());
	bool cancelled = false;
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	do {
		if (!boxart->getBoxart(media).busy)
		{
			cancelled = true;
			break;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	} while (std::chrono::steady_clock::now() < deadline);
	scan.finishRefresh();

	const GameBoxart refreshed = boxart->getBoxart(media);
	EXPECT_TRUE(refreshed.uniqueId.empty()) << "Refresh published stale metadata " << refreshed.uniqueId;
	EXPECT_FALSE(refreshed.busy);
	EXPECT_TRUE(cancelled) << "Refresh did not cancel the in-flight artwork request";

	ASSERT_TRUE(std::filesystem::remove(media.path));
	std::ofstream replacement(media.path, std::ios::binary);
	const std::string prefix(0x30, '\0');
	std::string payload(0x20, ' ');
	payload.replace(0, sizeof("FRESH-SCAN") - 1, "FRESH-SCAN");
	replacement.write(prefix.data(), prefix.size());
	replacement.write(payload.data(), payload.size());
	replacement.close();
	ASSERT_TRUE(replacement);
	const GameBoxart fresh = finishOfflineFetch();
	EXPECT_EQ("FRESH-SCAN", fresh.uniqueId);
	EXPECT_FALSE(fresh.busy);
#endif
}

TEST_F(BoxartTest, NoArtworkSurvivesRestartUntilRefresh)
{
	ASSERT_EQ(OfflineArtState::NoArtwork, finishOfflineFetch().offlineArtState);
	restart();
	const json database = readDatabase();
	ASSERT_EQ(1u, database.size());
	EXPECT_EQ("no_artwork", database[0]["offline_art_state"]);
	EXPECT_EQ(true, database[0]["parsed"]);
	EXPECT_EQ(media.path, database[0]["game_path"]);
	writeDisc(directory, "TEST-0002", "Changed disc");
	const GameBoxart cached = boxart->getBoxartAndLoad(media);
	EXPECT_FALSE(cached.busy);
	EXPECT_EQ(OfflineArtState::NoArtwork, cached.offlineArtState);
	EXPECT_EQ("TEST-0001", cached.uniqueId);
}

TEST_F(BoxartTest, ExplicitLibraryInvalidationRearmsNoArtwork)
{
	ASSERT_EQ("TEST-0001", finishOfflineFetch().uniqueId);
	writeDisc(directory, "TEST-0002", "Changed disc");
	boxart->invalidateOfflineArtwork();
	const GameBoxart refreshed = finishOfflineFetch();
	EXPECT_EQ(OfflineArtState::NoArtwork, refreshed.offlineArtState);
	EXPECT_EQ("TEST-0002", refreshed.uniqueId);
	EXPECT_EQ("Changed disc", refreshed.searchName);
	for (int frame = 0; frame < 10; ++frame)
		EXPECT_FALSE(boxart->getBoxartAndLoad(media).busy);
}

TEST_F(BoxartTest, InvalidationSurvivesImmediateRestart)
{
	ASSERT_EQ(OfflineArtState::NoArtwork, finishOfflineFetch().offlineArtState);
	restart();
	ASSERT_EQ(OfflineArtState::NoArtwork, boxart->getBoxart(media).offlineArtState);
	writeDisc(directory, "TEST-0002", "Changed disc");
	boxart->invalidateOfflineArtwork();
	restart();
	const GameBoxart refreshed = finishOfflineFetch();
	EXPECT_EQ(OfflineArtState::NoArtwork, refreshed.offlineArtState);
	EXPECT_EQ("TEST-0002", refreshed.uniqueId);
	EXPECT_EQ("Changed disc", refreshed.searchName);
}

TEST_F(BoxartTest, DuplicateBasenamesKeepIndependentSourceResultsAcrossRestart)
{
	ASSERT_EQ("TEST-0001", finishOfflineFetch().uniqueId);
	const auto otherDirectory = directory / "other";
	writeDisc(otherDirectory, "TEST-0002", "Other disc");
	GameMedia other = media;
	other.path = (otherDirectory / "game.cue").string();
	ASSERT_EQ("TEST-0002", finishOfflineFetch(other).uniqueId);
	restart();
	for (int frame = 0; frame < 10; ++frame)
	{
		const GameBoxart first = boxart->getBoxartAndLoad(media);
		const GameBoxart second = boxart->getBoxartAndLoad(other);
		EXPECT_FALSE(first.busy);
		EXPECT_FALSE(second.busy);
		EXPECT_EQ("TEST-0001", first.uniqueId);
		EXPECT_EQ("TEST-0002", second.uniqueId);
	}
	EXPECT_EQ(2u, readDatabase().size());
}

TEST_F(BoxartTest, LegacyNegativeRetriesOnceAndMigratesToSourceRecord)
{
	writeDatabase(json::array({{
		{"file_name", media.fileName}, {"name", media.name},
		{"unique_id", "OLD-ID"}, {"parsed", true}, {"scraped", false}
	}}));
	const GameBoxart retried = finishOfflineFetch();
	ASSERT_EQ(OfflineArtState::NoArtwork, retried.offlineArtState);
	EXPECT_EQ("TEST-0001", retried.uniqueId);
	restart();
	const json database = readDatabase();
	ASSERT_EQ(1u, database.size());
	EXPECT_EQ(media.path, database[0]["game_path"]);
	EXPECT_EQ("no_artwork", database[0]["offline_art_state"]);
	writeDisc(directory, "TEST-0002", "Changed disc");
	const GameBoxart cached = boxart->getBoxartAndLoad(media);
	EXPECT_FALSE(cached.busy);
	EXPECT_EQ("TEST-0001", cached.uniqueId);
}

TEST_F(BoxartTest, InvalidHeaderStopsPollingButRetriesAfterRestart)
{
	replaceTrackByte(0, 0);
	const GameBoxart failed = finishOfflineFetch();
	ASSERT_EQ(OfflineArtState::Failed, failed.offlineArtState);
	EXPECT_TRUE(failed.uniqueId.empty());
	writeDisc(directory, "TEST-0002", "Recovered disc");
	for (int frame = 0; frame < 10; ++frame)
	{
		const GameBoxart cached = boxart->getBoxartAndLoad(media);
		EXPECT_FALSE(cached.busy);
		EXPECT_EQ(OfflineArtState::Failed, cached.offlineArtState);
	}
	restart();
	const json database = readDatabase();
	ASSERT_EQ(1u, database.size());
	EXPECT_EQ("pending", database[0]["offline_art_state"]);
	EXPECT_EQ(false, database[0]["parsed"]);
	EXPECT_EQ("TEST-0002", finishOfflineFetch().uniqueId);
}

TEST_F(BoxartTest, InvalidIsoPreservesMetadataAndRefreshRetries)
{
	replaceTrackByte(16 * 2048, 0);
	const GameBoxart failed = finishOfflineFetch();
	ASSERT_EQ(OfflineArtState::Failed, failed.offlineArtState);
	EXPECT_EQ("TEST-0001", failed.uniqueId);
	EXPECT_EQ("Metadata survives", failed.searchName);
	EXPECT_EQ(GameBoxart::JAPAN | GameBoxart::USA | GameBoxart::EUROPE, failed.region);
	writeDisc(directory, "TEST-0002", "Recovered ISO");
	EXPECT_FALSE(boxart->getBoxartAndLoad(media).busy);
	boxart->invalidateOfflineArtwork();
	const GameBoxart recovered = finishOfflineFetch();
	EXPECT_EQ(OfflineArtState::NoArtwork, recovered.offlineArtState);
	EXPECT_EQ("TEST-0002", recovered.uniqueId);
}

TEST_F(BoxartTest, PhysicalOnlyNoArtworkPersistsAndRefreshRearms)
{
	config::BoxartSourceMode = static_cast<int>(BoxartSourceMode::PhysicalMediaOnly);
	const GameBoxart first = boxart->getBoxartAndLoad(media);
	ASSERT_EQ(OfflineArtState::NoArtwork, first.offlineArtState);
	EXPECT_EQ("TEST-0001", first.uniqueId);
	restart();
	writeDisc(directory, "TEST-0002", "Changed physical disc");
	EXPECT_EQ("TEST-0001", boxart->getBoxartAndLoad(media).uniqueId);
	boxart->invalidateOfflineArtwork();
	const GameBoxart refreshed = boxart->getBoxartAndLoad(media);
	EXPECT_EQ(OfflineArtState::NoArtwork, refreshed.offlineArtState);
	EXPECT_EQ("TEST-0002", refreshed.uniqueId);
}

TEST_F(BoxartTest, EmptyIsoRootIsNotPersistedAsNoArtwork)
{
	replaceTrackByte(16 * 2048 + 167, 0);
	replaceTrackByte(16 * 2048 + 172, 0);
	const GameBoxart failed = finishOfflineFetch();
	EXPECT_EQ(OfflineArtState::Failed, failed.offlineArtState);
	EXPECT_EQ("TEST-0001", failed.uniqueId);
	restart();
	EXPECT_EQ("pending", readDatabase()[0]["offline_art_state"]);
}

TEST_F(BoxartTest, IsoRootOutsideDiscIsNotPersistedAsNoArtwork)
{
	replaceTrackByte(16 * 2048 + 158, static_cast<char>(200));
	replaceTrackByte(16 * 2048 + 165, static_cast<char>(200));
	const GameBoxart failed = finishOfflineFetch();
	EXPECT_EQ(OfflineArtState::Failed, failed.offlineArtState);
	EXPECT_EQ("Metadata survives", failed.searchName);
	restart();
	EXPECT_EQ("pending", readDatabase()[0]["offline_art_state"]);
}

TEST_F(BoxartTest, UnreadableIsoRootDoesNotReportValid)
{
	std::unique_ptr<Disc> disc(OpenDisc(media.path));
	ASSERT_NE(nullptr, disc);
	std::filesystem::resize_file(directory / "track.bin", 19 * 2048);
	IsoFs filesystem(disc.get());
	bool valid = true;
	std::unique_ptr<IsoFs::Directory> root(filesystem.getRoot(&valid));
	EXPECT_FALSE(valid);
}

TEST_F(BoxartTest, RefreshFindsNewEmbeddedArtworkAndPreservesMetadata)
{
	ASSERT_EQ(OfflineArtState::NoArtwork, finishOfflineFetch().offlineArtState);
	writeDisc(directory, "TEST-0002", "Artwork added", true);
	boxart->invalidateOfflineArtwork();
	const GameBoxart recovered = finishOfflineFetch();
	ASSERT_EQ(OfflineArtState::Complete, recovered.offlineArtState);
	EXPECT_EQ("TEST-0002", recovered.uniqueId);
	EXPECT_EQ("Artwork added", recovered.searchName);
	int width = 0, height = 0, channels = 0;
	std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels(
			stbi_load(recovered.boxartPath.c_str(), &width, &height, &channels, 4), stbi_image_free);
	ASSERT_NE(nullptr, pixels);
	EXPECT_EQ(8, width);
	EXPECT_EQ(8, height);
	EXPECT_EQ(0, pixels.get()[0]);
	EXPECT_EQ(255, pixels.get()[1]);
	EXPECT_EQ(0, pixels.get()[2]);
	EXPECT_EQ(255, pixels.get()[3]);
	for (int frame = 0; frame < 10; ++frame)
		EXPECT_EQ(recovered.boxartPath, boxart->getBoxartAndLoad(media).boxartPath);
}

TEST_F(BoxartTest, FailedImageWriteRetainsMetadataAndCanRetry)
{
	writeDisc(directory, "TEST-0001", "Metadata survives", true);
	{
		std::ofstream blocked(directory / "blocked");
		blocked << "This file prevents creation of an artwork directory";
	}
	set_user_data_dir((directory / "blocked").string());
	const GameBoxart failed = finishOfflineFetch();
	EXPECT_EQ(OfflineArtState::Failed, failed.offlineArtState);
	EXPECT_EQ("TEST-0001", failed.uniqueId);
	EXPECT_EQ("Metadata survives", failed.searchName);
	EXPECT_TRUE(failed.boxartPath.empty());
	EXPECT_FALSE(boxart->getBoxartAndLoad(media).busy);
	set_user_data_dir(directory.string());
	std::filesystem::create_directories(directory / "boxart");
	boxart->invalidateOfflineArtwork();
	const GameBoxart recovered = finishOfflineFetch();
	EXPECT_EQ(OfflineArtState::Complete, recovered.offlineArtState);
	EXPECT_EQ("TEST-0001", recovered.uniqueId);
	EXPECT_TRUE(std::filesystem::exists(recovered.boxartPath));
}

TEST_F(BoxartTest, NoArtworkStillQueuesIndependentOnlineFallback)
{
	ASSERT_EQ(OfflineArtState::NoArtwork, finishOfflineFetch().offlineArtState);
	config::FetchBoxart = true;
	boxart->queueBoxart(media);
	const GameBoxart queued = boxart->getBoxart(media);
	EXPECT_TRUE(queued.busy);
	EXPECT_EQ(OfflineArtState::NoArtwork, queued.offlineArtState);
	EXPECT_EQ("TEST-0001", queued.uniqueId);
	EXPECT_EQ("Metadata survives", queued.searchName);
	EXPECT_FALSE(queued.scraped);
	config::FetchBoxart = false;
}

TEST_F(BoxartTest, DownloadedScreenScraperCategoriesRemainDistinctWithoutALocalMediaFolder)
{
	const auto artRoot = directory / "boxart";
	std::filesystem::create_directories(artRoot);
	GameBoxart cached;
	cached.fileName = media.fileName;
	cached.gamePath = media.path;
	cached.name = "ScreenScraper title";
	cached.offlineArtState = OfflineArtState::NoArtwork;
	cached.screenScraperId = 123;
	cached.developer = "Cached developer";
	const std::pair<const char*, config::LibraryCoverMediaMode> categories[] = {
		{"cover", config::LibraryCoverMediaMode::Cover},
		{"screenshot", config::LibraryCoverMediaMode::Screenshot},
		{"miximage", config::LibraryCoverMediaMode::MixImage},
		{"physical", config::LibraryCoverMediaMode::Physical}
	};
	for (const auto& category : categories)
	{
		const auto path = artRoot / (std::string(category.first) + ".png");
		std::ofstream(path, std::ios::binary) << category.first;
		cached.screenScraperMedia[category.first] = path.string();
	}
	cached.boxartPath = cached.screenScraperMedia.at("cover");
	writeDatabase(json::array({cached.to_json(artRoot.string() + '/')}));
	for (const auto& category : categories)
		EXPECT_EQ(std::filesystem::path(boxart->getCustomMediaPath(media, category.second)),
				std::filesystem::path(cached.screenScraperMedia.at(category.first)));
	EXPECT_TRUE(boxart->getCustomMediaPath(media, config::LibraryCoverMediaMode::FanArt).empty());
	GameMedia details = media;
	boxart->getBoxart(media).applyMetadata(details);
	EXPECT_EQ(details.developer, cached.developer);
}

TEST_F(BoxartTest, DefaultLibraryMediaPrefersFrontCoversAndRespectsExplicitSelections)
{
	config::LibraryCoverMedia.reset();
	EXPECT_EQ(config::LibraryCoverMedia.get(), static_cast<int>(config::LibraryCoverMediaMode::Cover));
	const auto root = directory / "custom";
	const auto cover = root / "covers" / "game.png";
	const auto caseArt = root / "3dboxes" / "game.png";
	for (const auto& path : {cover, caseArt})
	{
		std::filesystem::create_directories(path.parent_path());
		std::ofstream(path) << "artwork";
	}
	config::BoxartPath = root.string();
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (!boxart->customMediaReady() && std::chrono::steady_clock::now() < deadline)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	ASSERT_TRUE(boxart->customMediaReady());
	EXPECT_EQ(std::filesystem::path(boxart->getLibraryCoverMediaPath(media)).lexically_normal(), cover.lexically_normal());
	config::LibraryCoverMedia = static_cast<int>(config::LibraryCoverMediaMode::Case);
	EXPECT_EQ(std::filesystem::path(boxart->getLibraryCoverMediaPath(media)).lexically_normal(), caseArt.lexically_normal());
	config::LibraryCoverMedia = static_cast<int>(config::LibraryCoverMediaMode::CurrentArtwork);
	EXPECT_TRUE(boxart->getLibraryCoverMediaPath(media).empty());
}

TEST_F(BoxartTest, DefaultLibraryMediaUsesCachedCoverBeforeFallingBackToGenericArtwork)
{
	config::LibraryCoverMedia.reset();
	config::ArtworkProvider = 1;
	config::BoxartSourceMode = static_cast<int>(BoxartSourceMode::CustomThenScraped);
	const auto root = directory / "custom";
	const auto caseArt = root / "3dboxes" / "game.png";
	std::filesystem::create_directories(caseArt.parent_path());
	std::ofstream(caseArt) << "case";
	config::BoxartPath = root.string();
	const auto artRoot = directory / "boxart";
	std::filesystem::create_directories(artRoot);
	const auto cover = artRoot / "downloaded-cover.png";
	std::ofstream(cover) << "cover";
	GameBoxart cached;
	cached.fileName = media.fileName;
	cached.gamePath = media.path;
	cached.offlineArtState = OfflineArtState::NoArtwork;
	cached.screenScraperMedia["cover"] = cover.string();
	writeDatabase(json::array({cached.to_json(artRoot.string() + '/')}));
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (!boxart->customMediaReady() && std::chrono::steady_clock::now() < deadline)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	ASSERT_TRUE(boxart->customMediaReady());
	EXPECT_EQ(std::filesystem::path(boxart->getLibraryCoverMediaPath(media)).lexically_normal(), cover.lexically_normal());
	std::filesystem::remove(cover);
	EXPECT_TRUE(boxart->getLibraryCoverMediaPath(media).empty());
	EXPECT_EQ(std::filesystem::path(boxart->getBoxart(media).boxartPath).lexically_normal(), caseArt.lexically_normal());
}

TEST_F(BoxartTest, ProviderSwitchingSelectsItsCachedMediaAndRetryKeepsOtherProviderState)
{
	const auto artRoot = directory / "boxart";
	std::filesystem::create_directories(artRoot);
	GameBoxart cached;
	cached.fileName = media.fileName; cached.gamePath = media.path;
	cached.offlineArtState = OfflineArtState::NoArtwork;
	cached.screenScraperCheckedMedia = 2047;
	cached.tgdbCheckedMedia = 749;
	for (const char* source : {"ss", "tgdb"})
		for (const char* kind : {"cover", "screenshot"})
		{
			const auto path = artRoot / (std::string(source) + "-" + kind + ".png");
			std::ofstream(path) << kind;
			(std::string(source) == "ss" ? cached.screenScraperMedia : cached.tgdbMedia)[kind] = path.string();
		}
	cached.boxartPath = cached.screenScraperMedia.at("cover");
	writeDatabase(json::array({cached.to_json(artRoot.string() + '/')}));
	for (int provider : {0, 1})
	{
		config::ArtworkProvider = provider;
		const auto& expected = provider == 1 ? cached.screenScraperMedia : cached.tgdbMedia;
		EXPECT_EQ(std::filesystem::path(boxart->getCustomMediaPath(media, config::LibraryCoverMediaMode::Screenshot)).lexically_normal(),
				std::filesystem::path(expected.at("screenshot")).lexically_normal());
		EXPECT_EQ(std::filesystem::path(boxart->getBoxart(media).boxartPath).lexically_normal(),
				std::filesystem::path(expected.at("cover")).lexically_normal());
	}
	config::ArtworkProvider = 0;
	boxart->retryArtworkMedia();
	const auto retried = boxart->getBoxart(media);
	EXPECT_EQ(retried.screenScraperCheckedMedia, cached.screenScraperCheckedMedia);
	EXPECT_EQ(retried.tgdbCheckedMedia, 1u | (1u << 6));
	for (const auto& entry : cached.tgdbMedia)
		EXPECT_EQ(std::filesystem::path(retried.tgdbMedia.at(entry.first)).lexically_normal(), std::filesystem::path(entry.second).lexically_normal());
}

TEST_F(BoxartTest, LaunchBoxDiscAndBoxSlotsRemainDistinctAndTgdbIsTheFirstFallback)
{
 const auto artRoot = directory / "boxart"; std::filesystem::create_directories(artRoot);
 GameBoxart cached; cached.fileName = media.fileName; cached.gamePath = media.path;
 cached.offlineArtState = OfflineArtState::NoArtwork;
 const std::pair<const char*, config::LibraryCoverMediaMode> categories[] = {
  {"physical", config::LibraryCoverMediaMode::Physical}, {"case", config::LibraryCoverMediaMode::Case},
  {"backcover", config::LibraryCoverMediaMode::BackCover}, {"spine", config::LibraryCoverMediaMode::Spine}
 };
 for (const auto& category : categories) {
  const auto path = artRoot / (std::string(category.first) + ".png"); std::ofstream(path) << category.first;
  cached.launchboxMedia[category.first] = path.string();
 }
 for (int provider : {0, 1, 2}) {
  const auto path = artRoot / (std::to_string(provider) + "-screenshot.png"); std::ofstream(path) << provider;
  cached.mediaForProvider(provider)["screenshot"] = path.string();
 }
 writeDatabase(json::array({cached.to_json(artRoot.string() + '/')}));
 config::ArtworkProvider = 2;
 for (const auto& category : categories)
  EXPECT_EQ(std::filesystem::path(cached.launchboxMedia.at(category.first)).lexically_normal(),
   std::filesystem::path(boxart->getCustomMediaPath(media, category.second)).lexically_normal());
 EXPECT_EQ(std::filesystem::path(cached.launchboxMedia.at("screenshot")).lexically_normal(),
  std::filesystem::path(boxart->getCustomMediaPath(media, config::LibraryCoverMediaMode::Screenshot)).lexically_normal());
 std::filesystem::remove(cached.launchboxMedia.at("screenshot"));
 EXPECT_EQ(std::filesystem::path(cached.tgdbMedia.at("screenshot")).lexically_normal(),
  std::filesystem::path(boxart->getCustomMediaPath(media, config::LibraryCoverMediaMode::Screenshot)).lexically_normal());
}

TEST_F(BoxartTest, LaunchBoxAdapterKeepsOneBulkIntervalAcrossQueueRefills)
{
	const auto cacheRoot = directory / "adapter-cache";
	std::filesystem::create_directories(cacheRoot);
	const json catalog = {
		{"version", 2}, {"downloaded_at", std::time(nullptr)},
		{"games", json::array({{{"id", 9001}, {"name", "Bulk Adapter Game"},
			{"platform", "Sega Dreamcast"}, {"aliases", json::array()},
			{"images", json::array({{{"file", "adapter.png"}, {"region", "World"}, {"type", "Box - Front"}}})},
			{"metadata", json::object()}}})}
	};
	std::ofstream(cacheRoot / "launchbox-catalog.json") << catalog.dump();
	class NoopScraper final : public Scraper
	{
	public:
		void scrape(GameBoxart&) override {}
	};
	ArtworkAdapter adapter(2,
		std::make_unique<LaunchBox>([](const std::string&, std::vector<u8>&, std::string&) { return 404; }),
		std::make_unique<NoopScraper>());
	ASSERT_TRUE(adapter.initialize(cacheRoot.string()));
	auto makeItem = [](const std::string& id) {
		GameBoxart item;
		item.searchName = "Bulk Adapter Game";
		item.uniqueId = id;
		item.region = GameBoxart::USA;
		return item;
	};
	std::vector<GameBoxart> firstRefill{makeItem("ADAPTER-0001"), makeItem("ADAPTER-0002")};
	adapter.beginBulk();
	adapter.scrape(firstRefill);
	EXPECT_FALSE(std::filesystem::exists(cacheRoot / "launchbox-matches.json"));
	std::vector<GameBoxart> secondRefill{makeItem("ADAPTER-0003")};
	adapter.beginBulk();
	adapter.scrape(secondRefill);
	EXPECT_FALSE(std::filesystem::exists(cacheRoot / "launchbox-matches.json"));
	adapter.endBulk();
	std::ifstream snapshot(cacheRoot / "launchbox-matches.json");
	ASSERT_TRUE(snapshot);
	const json saved = json::parse(snapshot);
	EXPECT_EQ(3u, saved.at("matches").size());
	EXPECT_EQ(3, saved.value("sequence", 0));
}

TEST_F(BoxartTest, InventoryReusesFlatCoversAndDetectsDeletedLocalImages)
{
	const auto local = directory / "custom";
	std::filesystem::create_directories(local);
	const auto cover = local / "game.png";
	std::ofstream(cover) << "cover";
	config::BoxartPath = local.string();
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
	while (!boxart->customMediaReady() && std::chrono::steady_clock::now() < deadline)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	ASSERT_TRUE(boxart->customMediaReady());
	EXPECT_EQ(boxart->mediaProgress(media, artwork::coverMedia).ready, 1u);
	std::filesystem::remove(cover);
	const auto missing = boxart->mediaProgress(media, artwork::coverMedia);
	EXPECT_EQ(missing.ready, 0u);
	EXPECT_EQ(missing.pendingMedia, artwork::coverMedia);
}

TEST_F(BoxartTest, InventoryReusesLegacyDownloadedCoverWithoutConfusingDiscLabel)
{
	const auto artRoot = directory / "boxart";
	std::filesystem::create_directories(artRoot);
	const auto cover = artRoot / "legacy.png";
	std::ofstream(cover) << "legacy cover";
	GameBoxart cached;
	cached.fileName = media.fileName; cached.gamePath = media.path;
	cached.offlineArtState = OfflineArtState::Complete;
	cached.scraped = true; cached.boxartPath = cover.string();
	cached.boxartUrl = "https://example.com/cover.png";
	writeDatabase(json::array({cached.to_json(artRoot.string() + '/')}));
	EXPECT_EQ(boxart->mediaProgress(media, artwork::coverMedia).ready, 1u);
	boxart->term();
	boxart = std::make_unique<Boxart>();
	cached.boxartUrl.clear();
	writeDatabase(json::array({cached.to_json(artRoot.string() + '/')}));
	EXPECT_EQ(boxart->mediaProgress(media, artwork::coverMedia).ready, 0u);
}

TEST_F(BoxartTest, MovedFlycastDatabaseRecoversOnlyItsAdjacentDownloadedCover)
{
	const auto root = directory / "boxart";
	std::filesystem::create_directories(root);
	const std::string base = root.u8string() + "/";
	const std::string cover = base + "783415.png";
	std::ofstream(cover) << "original cover";
	json legacy = {
		{"file_name", media.fileName}, {"name", "Flycast title"}, {"parsed", true}, {"scraped", true},
		{"boxart_url", "https://example.invalid/front.png"}, {"boxart_path", R"(X:\old-cache\783415.png)"}
	};
	writeDatabase(json::array({legacy}));
	const auto resolved = boxart->getCustomMediaPath(media, config::LibraryCoverMediaMode::Cover, true);
	EXPECT_EQ(std::filesystem::u8path(resolved).lexically_normal(), std::filesystem::u8path(cover).lexically_normal());
	EXPECT_EQ(boxart->mediaProgress(media, artwork::coverMedia).ready, 1u);

	const auto original = directory / "old" / "783415.png";
	std::filesystem::create_directories(original.parent_path());
	std::ofstream(original) << "still in original location";
	legacy["boxart_path"] = original.u8string();
	EXPECT_EQ(GameBoxart(legacy, base).boxartPath, original.u8string());
	legacy["boxart_path"] = "/missing/783415.png";
	legacy["boxart_url"] = "";
	EXPECT_EQ(GameBoxart(legacy, base).boxartPath, "/missing/783415.png");
}

TEST_F(BoxartTest, PopulatedRecoveryWorkload)
{
	constexpr size_t groupCount = 12;
	constexpr size_t imagesPerGroup = 20;
	const auto root = directory / "boxart";
	writeDatabase(json::array());
	for (size_t group = 0; group < groupCount; ++group)
	{
		const auto nested = root / ("collection-" + std::to_string(group)) / "art" / "covers";
		std::filesystem::create_directories(nested);
		for (size_t image = 0; image < imagesPerGroup; ++image)
			std::ofstream(nested / ("cover-" + std::to_string(image) + ".png"));
	}

	const auto started = std::chrono::steady_clock::now();
	boxart->getCachedBoxart(media);
	const auto lookupElapsed = std::chrono::steady_clock::now() - started;
	const auto imageCount = groupCount * imagesPerGroup;
	const auto directoryCount = groupCount * 3;
	std::cout << "[recovery-workload] images=" << imageCount
			<< " nested_directories=" << directoryCount
			<< " total_fixture_entries=" << (imageCount + directoryCount + 1)
			<< " recovery_directory_scans=" << BoxartTestAccess::recoveryDirectoryScans(*boxart)
			<< " image_index_builds=" << BoxartTestAccess::recoveryImageIndexBuilds(*boxart)
			<< " recovery_elapsed_us="
			<< std::chrono::duration_cast<std::chrono::microseconds>(BoxartTestAccess::recoveryElapsed(*boxart)).count()
			<< " first_cached_lookup_us="
			<< std::chrono::duration_cast<std::chrono::microseconds>(lookupElapsed).count() << std::endl;
}

TEST_F(BoxartTest, RecoverySkipsImageIndexForSingleDatabase)
{
	const auto root = directory / "boxart";
	std::filesystem::create_directories(root / "many" / "nested" / "images");
	for (size_t image = 0; image < 64; ++image)
		std::ofstream(root / "many" / "nested" / "images" / ("cover-" + std::to_string(image) + ".png"));
	writeDatabase(json::array());

	boxart->getCachedBoxart(media);
	EXPECT_EQ(BoxartTestAccess::recoveryDirectoryScans(*boxart), 1u);
	EXPECT_EQ(BoxartTestAccess::recoveryImageIndexBuilds(*boxart), 0u);

	boxart->term();
	boxart = std::make_unique<Boxart>();
	std::filesystem::remove(root / "flycast-gamedb.json");
	boxart->getCachedBoxart(media);
	EXPECT_EQ(BoxartTestAccess::recoveryDirectoryScans(*boxart), 1u);
	EXPECT_EQ(BoxartTestAccess::recoveryImageIndexBuilds(*boxart), 0u);
}

TEST_F(BoxartTest, RecoveryMergesDuplicateDatabasesAndRepairsMissingCover)
{
	const auto root = directory / "boxart";
	const auto secondary = root / "legacy" / "flycast-gamedb.json";
	const auto corrupt = root / "corrupt" / "flycast-gamedb.json";
	const auto recoveredCover = root / "nested" / "cover (1).png";
	std::filesystem::create_directories(recoveredCover.parent_path());
	std::filesystem::create_directories(secondary.parent_path());
	std::filesystem::create_directories(corrupt.parent_path());
	std::ofstream(recoveredCover) << "recovered image";
	const json weakRecord = {
		{"file_name", media.fileName}, {"name", "Weak title"}, {"overview", "Weak overview"}
	};
	const json preferredRecord = {
		{"file_name", media.fileName}, {"name", "Recovered title"}, {"overview", "Recovered overview"},
		{"scraped", true}, {"boxart_url", "https://example.invalid/cover.png"},
		{"boxart_path", "/old/art/cover.png"}
	};
	writeDatabase(json::array({weakRecord}));
	std::ofstream(secondary) << json::array({preferredRecord}).dump();
	std::ofstream(corrupt) << "{";

	const std::string secondaryContents = [&]() {
		std::ifstream file(secondary);
		return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
	}();
	const std::string corruptContents = [&]() {
		std::ifstream file(corrupt);
		return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
	}();
	boxart->getCachedBoxart(media);

	const json recovered = readDatabase();
	ASSERT_EQ(recovered.size(), 1u);
	EXPECT_EQ(recovered[0]["name"], "Recovered title");
	EXPECT_EQ(recovered[0]["overview"], "Recovered overview");
	auto recoveredPath = std::filesystem::u8path(recovered[0]["boxart_path"].get<std::string>());
	if (recoveredPath.is_relative())
		recoveredPath = root / recoveredPath;
	EXPECT_EQ(recoveredPath.lexically_normal(), recoveredCover.lexically_normal());
	EXPECT_EQ(BoxartTestAccess::recoveryDirectoryScans(*boxart), 2u);
	EXPECT_EQ(BoxartTestAccess::recoveryImageIndexBuilds(*boxart), 1u);
	EXPECT_TRUE(std::filesystem::exists(root / "flycast-gamedb.json"));
	EXPECT_TRUE(std::filesystem::exists(secondary));
	EXPECT_TRUE(std::filesystem::exists(corrupt));
	std::ifstream secondaryFile(secondary);
	EXPECT_EQ(std::string(std::istreambuf_iterator<char>(secondaryFile), std::istreambuf_iterator<char>()), secondaryContents);
	std::ifstream corruptFile(corrupt);
	EXPECT_EQ(std::string(std::istreambuf_iterator<char>(corruptFile), std::istreambuf_iterator<char>()), corruptContents);
}

TEST_F(BoxartTest, UnreadableLocalDirectoryDoesNotAuthorizeDownloads)
{
	config::BoxartPath = (directory / "missing-media-folder").string();
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
	while (!boxart->customMediaFailed() && std::chrono::steady_clock::now() < deadline)
	{
		EXPECT_FALSE(boxart->customMediaReady());
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	ASSERT_TRUE(boxart->customMediaFailed());
	EXPECT_FALSE(boxart->customMediaReady());
	config::FetchBoxart = true;
	EXPECT_FALSE(boxart->getBoxartAndLoad(media, false).busy);
}

TEST_F(BoxartTest, EsdeMediaPrefersCanonicalFoldersOverLegacyAliases)
{
	namespace fs = std::filesystem;
	const fs::path root = directory / "downloaded_media";
	// Windows produces backslash paths here, matching a folder chosen by the user.
	config::BoxartPath = root.string();
	media.fileName = "A Game (USA).chd";
	media.name = "A different display title";
	media.gameName.clear();
	for (const char* folder : {"images", "miximg", "miximages", "cover", "covers", "screenshotS",
			"wheel", "marquees", "3dboxes", "physicalmedia", "titlescreens", "box-2d-side", "spines", "boxtexture", "boxtextures",
			"screenmarquee", "banners", "backcovers", "box-2d-back"})
	{
		fs::create_directories(root / folder);
		std::ofstream(root / folder / "A Game (USA).png", std::ios::binary) << folder;
	}
	std::ofstream(root / "boxtexture" / "Texture only.png", std::ios::binary) << "texture";
	std::ofstream(root / "boxtextures" / "Texture only.png", std::ios::binary) << "other texture";
	boxart->refreshCustomBoxartIndex(true);
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	std::string cover;
	do {
		cover = boxart->getCustomMediaPath(media, config::LibraryCoverMediaMode::Cover);
		if (!cover.empty()) break;
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	} while (std::chrono::steady_clock::now() < deadline);
	ASSERT_FALSE(cover.empty()) << "The configured media directory was not indexed";
	EXPECT_EQ(fs::path(cover).lexically_normal(), (root / "covers" / "A Game (USA).png").lexically_normal());
	const std::pair<config::LibraryCoverMediaMode, const char*> expected[] = {
		{config::LibraryCoverMediaMode::MixImage, "miximages"},
		{config::LibraryCoverMediaMode::Screenshot, "screenshotS"},
		{config::LibraryCoverMediaMode::Title, "marquees"},
		{config::LibraryCoverMediaMode::Case, "3dboxes"},
		{config::LibraryCoverMediaMode::Physical, "physicalmedia"},
		{config::LibraryCoverMediaMode::TitleScreen, "titlescreens"},
		{config::LibraryCoverMediaMode::Spine, "spines"},
		{config::LibraryCoverMediaMode::BoxTexture, "boxtexture"},
		{config::LibraryCoverMediaMode::Banner, "banners"},
		{config::LibraryCoverMediaMode::BackCover, "backcovers"}
	};
	for (const auto& source : expected)
		EXPECT_EQ(fs::path(boxart->getCustomMediaPath(media, source.first)).lexically_normal(),
				(root / source.second / "A Game (USA).png").lexically_normal());
	media.fileName = "Texture only.chd";
	const fs::path textureOnly = (root / "boxtexture" / "Texture only.png").lexically_normal();
	EXPECT_EQ(fs::path(boxart->getCustomMediaPath(media, config::LibraryCoverMediaMode::BoxTexture)).lexically_normal(), textureOnly);
	EXPECT_EQ(fs::path(boxart->getCustomMediaPath(media, config::LibraryCoverMediaMode::Case)).lexically_normal(), textureOnly);
	// A missing category must stay empty, rather than borrowing an old default image.
	EXPECT_TRUE(boxart->getCustomMediaPath(media, config::LibraryCoverMediaMode::FanArt).empty());
	media.fileName = "Not scraped.chd";
	EXPECT_TRUE(boxart->getCustomMediaPath(media, config::LibraryCoverMediaMode::Cover).empty());
}

}

TEST_F(BoxartTest, ScreenScraperCacheOrderPrefersLaunchBoxBeforeTgdb)
{
	config::ArtworkProvider = 1;
	const auto artRoot = directory / "boxart";
	std::filesystem::create_directories(artRoot);
	GameBoxart cached; cached.fileName = media.fileName; cached.gamePath = media.path;
	cached.offlineArtState = OfflineArtState::NoArtwork;
	for (int provider : {0, 2})
	{
		const auto image = artRoot / (std::to_string(provider) + "-cover.png");
		std::ofstream(image) << "cached";
		cached.mediaForProvider(provider)["cover"] = image.string();
	}
	writeDatabase(json::array({cached.to_json(artRoot.string() + '/')}));
	const auto expected = std::filesystem::path(cached.launchboxMedia.at("cover")).lexically_normal();
	EXPECT_EQ(std::filesystem::path(boxart->getBoxart(media).boxartPath).lexically_normal(), expected);
	EXPECT_EQ(std::filesystem::path(boxart->getCustomMediaPath(media, config::LibraryCoverMediaMode::Cover)).lexically_normal(), expected);
}

TEST_F(BoxartTest, ImportsFlycastCoversWithoutChangingHollycastMetadataOrTheExternalCache)
{
	namespace fs = std::filesystem;
	using Mode = config::LibraryCoverMediaMode;
	const auto external = directory / "flycast-cache";
	const auto own = directory / "boxart";
	fs::create_directories(external);
	fs::create_directories(own);
	const auto legacyCover = external / "12345678.png";
	const auto ownCover = own / "cover.png";
	const auto discLabel = own / "disc-label.png";
	std::ofstream(legacyCover) << "legacy";
	std::ofstream(ownCover) << "current";
	std::ofstream(discLabel) << "disc label";
	GameMedia retained = media;
	retained.fileName = "retained.gdi";
	retained.path = (directory / retained.fileName).string();
	GameBoxart current;
	current.gamePath = retained.path;
	current.fileName = retained.fileName;
	current.name = "Current title";
	current.screenScraperMedia["cover"] = ownCover.string();
	GameBoxart disc;
	disc.gamePath = media.path;
	disc.fileName = media.fileName;
	disc.name = media.name;
	disc.boxartPath = discLabel.string();
	disc.offlineArtState = OfflineArtState::Complete;
	writeDatabase(json::array({current.to_json(own.string() + '/'), disc.to_json(own.string() + '/')}));

	const json row = {{"file_name", media.fileName}, {"name", "Old title"}, {"arcade", false},
		{"boxart_path", legacyCover.filename().string()}, {"boxart_url", "https://example.invalid/cover.png"},
		{"parsed", true}, {"scraped", true}};
	json retainedRow = row;
	retainedRow["file_name"] = retained.fileName;
	const auto database = external / "flycast-gamedb.json";
	const std::string legacyDatabase = json::array({row, retainedRow}).dump();
	std::ofstream(database) << legacyDatabase;
	config::BoxartPath = external.string();

	boxart->getBoxart(media);
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (!boxart->customMediaReady() && std::chrono::steady_clock::now() < deadline)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	ASSERT_TRUE(boxart->customMediaReady());
	EXPECT_EQ(fs::path(boxart->getBoxart(media).boxartPath).lexically_normal(), legacyCover);
	EXPECT_EQ(fs::path(boxart->getCustomMediaPath(media, Mode::Cover)).lexically_normal(), legacyCover);
	const auto queued = boxart->getBoxartAndLoad(media, false);
	EXPECT_EQ(queued.name, media.name);
	EXPECT_EQ(fs::path(queued.boxartPath).lexically_normal(), legacyCover);
	EXPECT_EQ(fs::path(boxart->getCachedBoxart(media).boxartPath).lexically_normal(), discLabel);
	EXPECT_EQ(boxart->mediaProgress(media, artwork::coverMedia).ready, 1u);
	EXPECT_EQ(fs::path(boxart->getBoxart(retained).boxartPath).lexically_normal(), ownCover);
	EXPECT_EQ(fs::path(boxart->getBoxartAndLoad(retained, false).boxartPath).lexically_normal(), ownCover);
	EXPECT_EQ(fs::path(boxart->getCustomMediaPath(retained, Mode::Cover)).lexically_normal(), ownCover);
	EXPECT_EQ(boxart->getBoxart(retained).name, "Current title");
	config::FetchBoxart = true;
	boxart->queueBoxart(media, artwork::coverMedia);
	EXPECT_EQ(boxart->getCachedBoxart(media).requestedMedia & artwork::coverMedia, 0u);

	config::BoxartPath = "";
	EXPECT_EQ(fs::path(boxart->getBoxart(media).boxartPath).lexically_normal(), discLabel);
	std::ifstream databaseFile(database);
	std::string actualDatabase;
	std::getline(databaseFile, actualDatabase);
	EXPECT_EQ(actualDatabase, legacyDatabase);
	EXPECT_TRUE(fs::exists(legacyCover));
}

TEST_F(BoxartTest, FlycastCoverLookupKeepsDiscAndArcadeIdentityAndRejectsAmbiguousNames)
{
	namespace fs = std::filesystem;
	using Mode = config::LibraryCoverMediaMode;
	const auto external = directory / "flycast-cache";
	fs::create_directories(external);
	for (const char* name : {"disc.png", "arcade.png", "4321.png", "8765.png", "1234.png", "5678.png"})
		std::ofstream(external / name) << "legacy";
	const auto row = [](const std::string& name, const char* image, bool arcade) {
		return json{{"file_name", name}, {"arcade", arcade}, {"boxart_path", image},
			{"boxart_url", "https://example.invalid/cover.png"}, {"parsed", true}, {"scraped", true}};
	};
	const json disc = row(media.fileName, "disc.png", false);
	json modern = row("modern.gdi", "1234.png", false);
	modern["offline_art_state"] = "complete";
	json pathQualified = row("path-qualified.gdi", "5678.png", false);
	pathQualified["game_path"] = (directory / "path-qualified.gdi").string();
	std::ofstream(external / "flycast-gamedb.json") << json::array({disc, row(media.fileName, "./disc.png", false),
		row(media.fileName, "arcade.png", true), row("conflict.gdi", "4321.png", false),
		row("conflict.gdi", "8765.png", false), modern, pathQualified});
	config::BoxartPath = external.string();
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (!boxart->customMediaReady() && std::chrono::steady_clock::now() < deadline)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	ASSERT_TRUE(boxart->customMediaReady());

	GameMedia other = media;
	other.path = (directory / "relocated" / other.fileName).string();
	EXPECT_EQ(fs::path(boxart->getCustomMediaPath(media, Mode::Cover)).lexically_normal(), external / "disc.png");
	EXPECT_EQ(fs::path(boxart->getCustomMediaPath(other, Mode::Cover)).lexically_normal(), external / "disc.png");
	other.arcade = true;
	EXPECT_EQ(fs::path(boxart->getCustomMediaPath(other, Mode::Cover)).lexically_normal(), external / "arcade.png");
	boxart->queueBoxart(other, artwork::coverMedia);
	EXPECT_TRUE(boxart->getCachedBoxart(other).busy);
	other.arcade = false;
	for (const char* name : {"conflict.gdi", "modern.gdi", "path-qualified.gdi", "game.chd", "4321.chd"})
	{
		other.fileName = name;
		other.path = (directory / other.fileName).string();
		EXPECT_TRUE(boxart->getCustomMediaPath(other, Mode::Cover).empty());
	}

	std::ofstream(external / "replacement.png") << "replacement";
	std::ofstream(external / "flycast-gamedb.json") << json::array({row(media.fileName, "replacement.png", false)});
	boxart->refreshCustomBoxartIndex(true);
	const auto refreshDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (!boxart->customMediaReady() && std::chrono::steady_clock::now() < refreshDeadline)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	ASSERT_TRUE(boxart->customMediaReady());
	other = media;
	other.path = (directory / "relocated" / other.fileName).string();
	EXPECT_EQ(fs::path(boxart->getCustomMediaPath(other, Mode::Cover)).lexically_normal(), external / "replacement.png");
	const auto revision = boxart->artworkChangesSince(0).revision;
	fs::remove(external / "replacement.png");
	EXPECT_TRUE(boxart->getCustomMediaPath(other, Mode::Cover, true).empty());
	EXPECT_TRUE(boxart->getBoxart(other).boxartPath.empty());
	EXPECT_GT(boxart->artworkChangesSince(revision).revision, revision);
}


TEST_F(BoxartTest, ForcedRefreshFindsNewMediaAndRemovesDeletedMediaInTheSameFolder)
{
	const auto custom = directory / "custom";
	std::filesystem::create_directories(custom / "covers");
	std::filesystem::create_directories(custom / "screenshots");
	const auto cover = custom / "covers" / "game.png";
	const auto screenshot = custom / "screenshots" / "game.png";
	std::ofstream(cover) << "cover";
	config::BoxartPath = custom.string();
	auto waitForIndex = [&] {
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (!boxart->customMediaReady() && std::chrono::steady_clock::now() < deadline)
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		return boxart->customMediaReady();
	};
	ASSERT_TRUE(waitForIndex());
	ASSERT_FALSE(boxart->getCustomMediaPath(media, config::LibraryCoverMediaMode::Cover).empty());
	const auto original = boxart->libraryRevision();
	std::filesystem::remove(cover);
	std::ofstream(screenshot) << "new screenshot";
	boxart->refreshCustomBoxartIndex(true);
	ASSERT_TRUE(waitForIndex());
	EXPECT_NE(original, boxart->libraryRevision());
	EXPECT_TRUE(boxart->getCustomMediaPath(media, config::LibraryCoverMediaMode::Cover).empty());
	EXPECT_TRUE(std::filesystem::equivalent(screenshot,
			boxart->getCustomMediaPath(media, config::LibraryCoverMediaMode::Screenshot)));
}


TEST_F(BoxartTest, CheckpointedBatchesPersistEveryCompletedGameOnShutdown)
{
	std::vector<GameMedia> library;
	for (int i = 0; i < 100; ++i)
	{
		GameMedia game = media;
		game.fileName = "game" + std::to_string(i) + ".cue";
		game.path = (directory / game.fileName).string();
		std::filesystem::copy_file(directory / "game.cue", game.path);
		library.push_back(game);
		boxart->queueBoxart(game);
	}
	boxart->startFetch();
	// Shutdown joins the worker and flushes even if its last batch was throttled.
	boxart->term();
	const auto database = readDatabase();
	EXPECT_EQ(library.size(), database.size());
	for (const auto& game : library)
	{
		const auto art = boxart->getCachedBoxart(game);
		EXPECT_EQ("TEST-0001", art.uniqueId);
		EXPECT_EQ(OfflineArtState::NoArtwork, art.offlineArtState);
	}
}

TEST_F(BoxartTest, DeletedLegacyArcadeArtDoesNotDiscardTgdbMiss)
{
	config::ArtworkProvider = 0;
	media.arcade = true;
	media.fileName = "game.zip";
	media.path = (directory / media.fileName).string();
	const auto artRoot = directory / "boxart";
	const auto cover = artRoot / "cover.jpg";
	GameBoxart cached;
	cached.arcade = true;
	cached.fileName = media.fileName;
	cached.gamePath = media.path;
	cached.offlineArtState = OfflineArtState::NoArtwork;
	cached.scraped = true;
	cached.boxartPath = cover.string();
	cached.boxartUrl = "https://example.invalid/game.jpg";
	writeDatabase(json::array({cached.to_json(artRoot.string() + '/')})); // Deleted before startup.
	EXPECT_TRUE(boxart->getCachedBoxart(media).boxartUrl.empty());
	EXPECT_FALSE(boxart->getCachedBoxart(media).scraped);

	// Older caches can have an empty path and stale legacy URL after a TGDB miss.
	boxart->term();
	boxart = std::make_unique<Boxart>();
	cached.boxartPath.clear();
	cached.tgdbSearched = true;
	cached.tgdbCheckedMedia = artwork::coverMedia;
	cached.legacyArcadeMissing[0] = "game";
	writeDatabase(json::array({cached.to_json(artRoot.string() + '/')}));
	config::FetchBoxart = true;
	const auto settled = boxart->getBoxartAndLoad(media, false);
	EXPECT_TRUE(settled.boxartUrl.empty());
	EXPECT_TRUE(settled.scraped);
	EXPECT_FALSE(settled.busy);
}

TEST_F(BoxartTest, DeletedTgdbArcadeCoverRemainsEligible)
{
	config::ArtworkProvider = 0;
	config::FetchBoxart = true;
	media.arcade = true;
	media.fileName = "game.zip";
	media.path = (directory / media.fileName).string();
	const auto artRoot = directory / "boxart";
	GameBoxart cached;
	cached.arcade = true;
	cached.fileName = media.fileName;
	cached.gamePath = media.path;
	cached.offlineArtState = OfflineArtState::NoArtwork;
	cached.scraped = true;
	cached.tgdbSearched = true;
	cached.tgdbCheckedMedia = artwork::coverMedia;
	cached.legacyArcadeMissing[0] = "game";
	cached.boxartPath = (artRoot / "tgdb.jpg").string();
	cached.tgdbMedia["cover"] = cached.boxartPath;
	std::filesystem::create_directories(artRoot);
	std::ofstream(cached.boxartPath) << "cached";
	writeDatabase(json::array({cached.to_json(artRoot.string() + '/')}));
	ASSERT_TRUE(boxart->getCachedBoxart(media).scraped);
	ASSERT_TRUE(std::filesystem::remove(cached.boxartPath));
	const auto queued = boxart->getBoxartAndLoad(media, false);
	EXPECT_TRUE(queued.boxartPath.empty());
	EXPECT_TRUE(queued.busy);
}

TEST_F(BoxartTest, ExpiredLegacyCooldownCanRetryAfterTgdbMiss)
{
	config::ArtworkProvider = 0;
	config::FetchBoxart = true;
	media.arcade = true;
	media.fileName = "game.zip";
	media.path = (directory / media.fileName).string();
	GameBoxart cached;
	cached.arcade = true;
	cached.fileName = media.fileName;
	cached.gamePath = media.path;
	cached.offlineArtState = OfflineArtState::NoArtwork;
	cached.scraped = true;
	cached.tgdbSearched = true;
	cached.tgdbCheckedMedia = artwork::coverMedia;
	cached.legacyArcadeRetryAfter = std::chrono::steady_clock::time_point::max();
	boxart->loadDatabase();
	const auto key = cached.sourceKey();
	boxart->games.emplace(key, cached);
	EXPECT_FALSE(boxart->getBoxartAndLoad(media, false).busy);
	boxart->games.at(key).legacyArcadeRetryAfter = {};
	EXPECT_TRUE(boxart->getBoxartAndLoad(media, false).busy);
	EXPECT_EQ(1u, boxart->toFetch.size());
	EXPECT_TRUE(boxart->getBoxartAndLoad(media, false).busy);
	EXPECT_EQ(1u, boxart->toFetch.size());
}
