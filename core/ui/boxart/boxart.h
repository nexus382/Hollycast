/*
	Copyright 2022 flyinghead
	Portions Copyright 2026 The Hollycast Authors

	This file is part of Flycast.

    Flycast is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    Flycast is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Flycast.  If not, see <https://www.gnu.org/licenses/>.
 */
#pragma once
#include "scraper.h"
#include "artwork_adapter.h"
#include "artwork_media.h"
#include "stdclass.h"
#include "cfg/option.h"

#include <future>
#include <memory>
#include <optional>
#include <mutex>
#include <array>
#include <string>
#include <unordered_map>
#include <map>
#include <vector>
#include <chrono>
#include <atomic>
#include <condition_variable>
#include <deque>

struct GameMedia;
class TheGamesDbAuthorization;
namespace screenscraper { class Session; }

enum class BoxartSourceMode
{
	ScrapedOnly = 0,  // Only use scraped artwork from the box art database / online scraper
	PhysicalMediaOnly = 1, // Shows the Physical media image of the disc on the Rom
	CustomThenScraped = 2, // Use custom boxart, and then when no customs img is available, use scrapped media.
};

//! Singleton class responsible for managing boxart and playtime information.
class Boxart
{
public:
	Boxart();
	GameBoxart getBoxartAndLoad(const GameMedia& media, bool startFetch = true);
	GameBoxart getBoxart(const GameMedia& media);
	// Metadata lookup only: never open a disc or start artwork work.
	GameBoxart getCachedBoxart(const GameMedia& media, BoxartSourceMode mode = BoxartSourceMode::ScrapedOnly);
	std::optional<u64> getLibraryPlaytime(const GameBoxart& game);
	struct MetadataRevision { u64 database, playtime; };
	MetadataRevision metadataRevision();
	std::string getLibraryCoverMediaPath(const GameMedia& media);
	std::string getCustomMediaPath(const GameMedia& media, config::LibraryCoverMediaMode mediaMode, bool verifyLocal = false);
	// Art of the game's disc: its physical media if known, otherwise the label on the disc
	// itself. Empty until that has been read, which happens in the background.
	std::string getDiscArtPath(const GameMedia& media);
	void term();
	void refreshCache();
	void invalidateOfflineArtwork();
	void refreshLibraryPlaytimeDatabase();
	void startPlaytime(const std::string& gameId, const std::string& gamePath);
	void resumePlaytime();
	void checkpointPlaytime(bool isPaused);
	void refreshCustomBoxartIndex(bool force = false);
	// The baseline is covers, hover miximages, title logos and metadata. Theme requirements add image bits.
	void queueBoxart(const GameMedia& media, u32 requestedMedia = artwork::basicMedia);
	void startFetch();
	void cancelArtworkDownloads();
	int activeMediaProvider() const { return activeProvider.load(); }
	bool theGamesDbAuthorizationRejected() const;
	bool customMediaReady();
	bool customMediaFailed();
	// Compare the complete token to invalidate prepared library data, including
	// publication of a local-artwork index by its background worker.
	std::array<u64, 3> libraryRevision();
	struct MediaProgress {
		size_t total = 0, ready = 0, pending = 0, unavailable = 0;
		u32 pendingMedia = 0;
	};
	struct ArtworkChanges {
		u64 revision = 0;
		bool fullRefresh = false;
		std::vector<std::string> gamePaths;
	};
	// Returns distinct source paths changed since revision, or requests a full refresh
	// when changes affect arbitrary rows or the bounded history no longer covers it.
	ArtworkChanges artworkChangesSince(u64 revision);
	bool refreshPending() const { return cacheRefreshPending.load(); }
	// Hold extra-media jobs while the UI incrementally inventories/enqueues a library.
	void setMediaBatchPending(bool pending);
	MediaProgress mediaProgress(const GameMedia& media, u32 requestedMedia);
	void retryArtworkMedia();
	struct DownloadProgress { size_t games = 0, covers = 0; };
	DownloadProgress downloadProgress();

private:
	friend class BoxartWorkTest_AcceptsOnlyCurrentSourceRevision_Test;
	friend class BoxartTest_ExpiredLegacyCooldownCanRetryAfterTgdbMiss_Test;
	friend class BoxartTestAccess;
	friend class ScreenScraperQueueTest;

	enum class CustomIndexState
	{
		NotRequested,
		Building,
		Ready,
		Failed,
	};

	GameBoxart getBiosBoxart(const GameMedia& media,
			config::LibraryCoverMediaMode mediaMode = config::LibraryCoverMediaMode::CurrentArtwork);
	GameBoxart getPhysicalBoxart(const GameMedia& media);
	std::string getCustomBoxartPath(const GameMedia& media);
	std::string getLegacyFlycastCover(const GameMedia& media, bool verifyFile = false);
	std::string getLegacyFlycastCoverLocked(bool arcade, const std::string& fileName, const std::string& root) const;
	std::string getCustomBoxartPathForMediaMode(const GameMedia& media, config::LibraryCoverMediaMode mediaMode,
			bool *indexReady = nullptr, bool verifyFile = false);
	GameBoxart getBoxartAndQueue(const GameMedia& media, bool startFetch, u32 requestedMedia = artwork::basicMedia);
	bool shouldFetchOnline(bool arcade = false) const;
	GameBoxart& gameForMedia(const GameMedia& media);
	bool isCurrentWork(const GameBoxart& item) const;
	//! @pre mutex must be locked. Merge requests added while a worker was running.
	void completeArtworkWork(GameBoxart& item, bool queueOnline, int provider);
	bool takeScreenScraperWork(GameBoxart& item, u64 generation, int provider = 1);
	void runScreenScraperQueue(std::shared_ptr<screenscraper::Session> session, u64 generation,
			const std::string& directory, std::unique_ptr<Scraper> launchbox = {}, std::unique_ptr<Scraper> tgdb = {});
	void loadDatabase();
	void pollCacheRefresh(bool explicitRequest = false);
	bool runCacheRefresh();
	void markArtworkChanged(const std::string& gamePath);
	void markAllArtworkChanged();
	void loadLibraryPlaytimeDatabase();
	void recoverDatabases(const std::string& databaseDir, const std::string& artworkDir);
	void reviewDatabaseArtwork();
	void saveDatabase(bool checkpoint = false);
	void markDatabaseDirty();
	void buildCustomBoxartIndex();
	std::string getDatabaseDirectory() const;
	std::string getSaveDirectory() const {
		return get_writable_data_path("/boxart/");
	}
	std::string getCustomBoxartDirectory() const {
		std::string path = config::BoxartPath.get();
		// File-system paths must end with a separator; Android SAF URIs must stay unchanged.
		if (!path.empty() && path.find("content://") != 0 && path.back() != '/' && path.back() != '\\')
			path += '/';
		return path;
	}
	void fetchBoxart();

	using CustomBoxartIndex = std::array<std::unordered_map<std::string, std::string>,
			static_cast<size_t>(config::LibraryCoverMediaMode::Count)>;
	std::unordered_map<std::string, GameBoxart> games;
	std::unordered_map<std::string, GameBoxart> physicalCache;

	// Independent of artwork refreshes; serialize access to all playtime data.
	std::mutex playtimeMutex;
	std::unordered_map<std::string, u64> libraryPlaytimeByGameId;
	bool playtimeLoaded = false;
	bool playtimeRunning = false;
	bool playtimeDirty = false;
	bool playtimeWritable = true;
	std::string playtimeGameId;
	std::string playtimeDatabasePath;
	std::chrono::steady_clock::time_point playtimeStart;
	std::chrono::steady_clock::time_point playtimeCheckpoint;
	std::chrono::steady_clock::duration playtimeRemainder{};
	std::future<bool> playtimeWrite;

	CustomBoxartIndex customBoxartByName;
	std::unordered_map<std::string, std::string> legacyFlycastCovers;
	std::string customBoxartRoot;
	std::string requestedCustomBoxartRoot;
	std::mutex mutex;
	std::unique_ptr<ArtworkAdapter> scraper;
	int scraperProvider = -1;
	std::unique_ptr<Scraper> arcadeScraper;
	u64 nextWorkRevision = 0;
	bool databaseLoaded = false;
	bool databaseDirty = false;
	// Narrow recovery observations used by BoxartTest's offline scan workloads.
	size_t recoveryDirectoryScans = 0;
	size_t recoveryImageIndexBuilds = 0;
	std::chrono::steady_clock::duration recoveryElapsed{};
	std::mutex databaseWriteMutex;
	std::chrono::steady_clock::time_point lastDatabaseSave; // Protected by databaseWriteMutex.
	// Incremented while mutex is held so a completed save never clears a newer update.
	u64 databaseGeneration = 0;
	u64 playtimeGeneration = 0; // Protected by mutex along with changes to libraryPlaytimeByGameId.
	struct ArtworkChangeEntry { u64 revision; std::string gamePath; };
	static constexpr size_t kArtworkChangeHistoryLimit = 4096;
	std::deque<ArtworkChangeEntry> artworkChangeHistory;
	u64 artworkRevision = 0;
	u64 fullArtworkRefreshRevision = 0;
	bool customIndexLoaded = false;
	CustomIndexState customIndexState = CustomIndexState::NotRequested;
	u64 customIndexGeneration = 0;
	bool customIndexShuttingDown = false;

	std::vector<GameBoxart> toFetch;
	std::condition_variable artworkWake;
	std::atomic<u64> screenGeneration{0};
	u64 cacheRefreshRequestGeneration = 0; // Protected by mutex.
	u64 cacheRefreshCompletedGeneration = 0; // Protected by mutex; UI reaps the worker before clearing pending.
	std::chrono::steady_clock::time_point cacheRefreshRetryAfter{}; // Protected by mutex; prevents per-frame restart attempts.
	std::atomic<bool> cacheRefreshPending{false};
	std::atomic<int> activeProvider{-1};
	std::shared_ptr<TheGamesDbAuthorization> tgdbAuthorization;
	std::shared_ptr<screenscraper::Session> screenSessionSnapshot; // UI-thread owned.
	std::weak_ptr<screenscraper::Session> lastScreenSession; // UI-thread owned, including while downloads are disabled.
	bool mediaBatchPending = false; // Protected by mutex; preserves cover priority during queue refill.
	bool physicalWorking = false; // Protected by mutex; producer can overlap network workers.
	size_t activeScreenJobs = 0; // Protected by mutex; keep idle workers alive until the queue drains.
	// Futures are destroyed first, while the queue's synchronization state still exists.
	std::future<void> physicalFetching;
	std::future<void> onlineFetching;
	std::future<void> screenFetching;
	std::future<void> customIndexFetching;
	std::future<bool> cacheRefreshFetching;

	std::map<std::string, std::string> discLabels; // By game path. Empty until read, or when there is none.
	std::vector<std::string> discLabelQueue;
	std::future<void> discLabelFetching;
	bool discLabelsShuttingDown = false;

	static constexpr char const *DB_NAME = "flycast-gamedb.json";
};

// Where a game's on-disc label is kept. A ".none" file beside it records a disc without one.
std::string discLabelCachePath(const std::string& saveDirectory, const std::string& gamePath);
