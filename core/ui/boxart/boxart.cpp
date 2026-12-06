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
#include "boxart.h"
#include "gamesdb.h"
#include "screenscraper.h"
#include "../game_scanner.h"
#include "oslib/oslib.h"
#include "oslib/directory.h"
#include "oslib/resources.h"
#include "oslib/storage.h"
#include "cfg/option.h"
#include "arcade_scraper.h"
#include "launchbox.h"
#include "artwork_adapter.h"
#include "emulator.h"
#include "imgread/common.h"
#include <nowide/convert.hpp>
#include <nowide/stackstring.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstring>
#include <cstdio>
#include <future>
#include <functional>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <string_view>
#include <unordered_set>

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

std::array<int, 3> cachedProviderOrder(int preferred)
{
	if (preferred == 1) return {1, 2, 0};
	if (preferred == 2) return {2, 0, 1};
	return {0, 1, 2};
}

bool selectProviderCover(GameBoxart& item)
{
	for (int provider : cachedProviderOrder(config::ArtworkProvider.get()))
	{
		const auto& media = item.mediaForProvider(provider);
		const auto cover = media.find("cover");
		if (cover != media.end() && file_exists(cover->second))
		{
			item.boxartPath = cover->second;
			return true;
		}
	}
	return false;
}

// Resolve completed/missing categories once when queue state changes. Scheduling
// and cover-priority scans must consult these bits, not stat every completed file.
u32 pendingArtworkMedia(const GameBoxart& item, int provider, u32 selection)
{
	u32 pending = 0;
	for (size_t i = 0; i < artwork::mediaTypes.size(); ++i)
	{
		const u32 bit = 1u << i;
		if ((selection & bit) && ArtworkAdapter::needsMedia(item, provider, bit)) pending |= bit;
	}
	if ((selection & artwork::metadataMedia) && ArtworkAdapter::needsMedia(item, provider, artwork::metadataMedia))
		pending |= artwork::metadataMedia;
	return pending;
}

bool needsArcadeArtwork(const GameBoxart& item, int provider, u32 selection)
{
	// The legacy cover endpoint and the TGDB catalog can fail independently.
	return (provider != 2 && ArcadeScraper::needsCover(item))
		|| (provider != 1 && ArtworkAdapter::needsMedia(item, provider, selection));
}

static constexpr size_t kOnlineBoxartBatchSize = 10;
static constexpr size_t kPhysicalBoxartBatchSize = 40;
static constexpr size_t kPhysicalBoxartWorkerCount = 4;
static constexpr size_t kLibraryPlaytimeDatabaseMaxSize = 4 * 1024 * 1024;
static constexpr size_t kLibraryPlaytimeDatabaseMaxEntries = 100000;
static constexpr const char *LIBRARY_PLAYTIME_DB_NAME = "library-playtime.json";

bool isContentUri(const std::string& path)
{
	return path.rfind("content://", 0) == 0;
}

std::string appendFilesystemPath(const std::string& directory, const std::string& name)
{
	if (directory.empty() || directory.back() == '/' || directory.back() == '\\')
		return directory + name;
#ifdef _WIN32
	return directory + "\\" + name;
#else
	return directory + "/" + name;
#endif
}

bool ensureFilesystemDirectory(const std::string& path)
{
	// Android SAF paths can persist in shared settings. Reject content URIs in
	// every build so native filesystem APIs never treat one as a directory.
	return !path.empty() && !isContentUri(path) && (file_exists(path) || make_directory(path));
}

bool isWritableFilesystemDirectory(const std::string& path)
{
	if (!ensureFilesystemDirectory(path))
		return false;
	try {
		const hostfs::FileInfo info = hostfs::storage().getFileInfo(path);
		return info.isDirectory && info.isWritable;
	} catch (const hostfs::StorageException&) {
		return false;
	}
}

std::string stableDatabaseKey(const std::string& path)
{
	u64 hash = 14695981039346656037ULL;
	for (unsigned char c : path)
	{
		hash ^= c;
		hash *= 1099511628211ULL;
	}
	char key[17];
	std::snprintf(key, sizeof(key), "%016llx", static_cast<unsigned long long>(hash));
	return key;
}

bool readStorageFile(const std::string& path, std::string& output, size_t maximumSize = std::numeric_limits<size_t>::max())
{
	std::unique_ptr<hostfs::File> file(hostfs::storage().openFile(path, "rb"));
	if (file == nullptr)
		return false;
	const s64 size = file->size();
	if (size < 0 || static_cast<u64>(size) > maximumSize)
		return false;
	output.resize(static_cast<size_t>(size));
	return output.empty() || file->read(output.data(), 1, output.size()) == output.size();
}

std::string normalizeLibraryGameId(std::string value)
{
	value = trim_ws(value);
	std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
		return static_cast<char>(std::toupper(c));
	});
	return value;
}

std::string gameIdFromFilename(const std::string& filename)
{
	if (filename.empty())
		return {};

	std::error_code error;
	const std::filesystem::path absolutePath = std::filesystem::absolute(filename, error);
	std::string fullyQualifiedFilename = error ? filename : absolutePath.string();

#ifdef _WIN32
	// Ensure backslashes are used for Windows paths, even when absolute() fails
	std::replace(fullyQualifiedFilename.begin(), fullyQualifiedFilename.end(), '/', '\\');
#endif

	return "FILE:" + fullyQualifiedFilename;
}

std::string getLibraryPlaytimeDatabasePath(const std::string& root)
{
	try {
		return isContentUri(root)
			? hostfs::storage().getSubPath(root, LIBRARY_PLAYTIME_DB_NAME)
			: appendFilesystemPath(root, LIBRARY_PLAYTIME_DB_NAME);
	} catch (const hostfs::StorageException&) {
		return {};
	}
}

bool replaceFileAtomically(const std::string& temporaryPath, const std::string& path)
{
#ifdef _WIN32
	nowide::wstackstring temporary, destination;
	return temporary.convert(temporaryPath.c_str())
		&& destination.convert(path.c_str())
		&& MoveFileExW(temporary.get(), destination.get(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
	return flycast::rename(temporaryPath.c_str(), path.c_str()) == 0;
#endif
}

bool writeFileAtomically(const std::string& path, const std::string& contents)
{
	const std::string temporaryPath = path + ".tmp";
	FILE *file = nowide::fopen(temporaryPath.c_str(), "wb");
	if (file == nullptr)
		return false;
	bool written = std::fwrite(contents.data(), 1, contents.size(), file) == contents.size();
	if (std::fflush(file) != 0)
		written = false;
	if (std::fclose(file) != 0)
		written = false;
	if (!written)
	{
		nowide::remove(temporaryPath.c_str());
		return false;
	}
	if (replaceFileAtomically(temporaryPath, path))
		return true;
	nowide::remove(temporaryPath.c_str());
	return false;
}

bool isSupportedBoxartExtension(const std::string& ext)
{
	std::string lowerExt = ext;
	std::transform(lowerExt.begin(), lowerExt.end(), lowerExt.begin(), [](unsigned char c) {
		return static_cast<char>(std::tolower(c));
	});
	return lowerExt == "png" || lowerExt == "jpg" || lowerExt == "jpeg" || lowerExt == "bmp";
}

bool isSupportedManualExtension(const std::string& ext)
{
	std::string lowerExt = ext;
	std::transform(lowerExt.begin(), lowerExt.end(), lowerExt.begin(), [](unsigned char c) {
		return static_cast<char>(std::tolower(c));
	});
	return isSupportedBoxartExtension(lowerExt) || lowerExt == "pdf" || lowerExt == "cbz" || lowerExt == "cbr";
}

std::string normalizeBoxartKey(const std::string& value)
{
	std::string out;
	out.reserve(value.size());
	bool prevSpace = true;
	for (unsigned char c : value)
	{
		if (c < 0x80 && std::isalnum(c))
		{
			out.push_back(static_cast<char>(std::tolower(c)));
			prevSpace = false;
		}
		else if (c >= 0x80)
		{
			out.push_back(static_cast<char>(c));
			prevSpace = false;
		}
		else if (!prevSpace)
		{
			out.push_back(' ');
			prevSpace = true;
		}
	}
	return trim_ws(out);
}

std::string makeBoxartKey(const std::string& filepath)
{
	return normalizeBoxartKey(get_file_basename(filepath));
}

GameBoxart makeMediaBoxart(const GameMedia& media)
{
	GameBoxart boxart;
	boxart.fileName = media.fileName;
	boxart.gamePath = media.path;
	boxart.name = media.name;
	boxart.searchName = media.gameName;
	boxart.arcade = media.arcade;
	return boxart;
}

bool isMissingBoxartFile(const GameBoxart& boxart)
{
	return !boxart.boxartPath.empty() && !file_exists(boxart.boxartPath);
}

bool isMissingScrapedBoxartFile(const GameBoxart& boxart)
{
	return (boxart.scraped || boxart.arcade) && !boxart.boxartUrl.empty()
		&& (boxart.boxartPath.empty() || isMissingBoxartFile(boxart));
}

bool hasCheckedArcadeTgdbMiss(const GameBoxart& boxart)
{
	return boxart.arcade && boxart.tgdbSearched && (boxart.tgdbCheckedMedia & artwork::coverMedia)
		&& boxart.tgdbMedia.count("cover") == 0;
}

size_t findLastPathSeparator(const std::string& path)
{
#ifdef _WIN32
	// Windows accepts both separators in paths. POSIX treats backslash as a
	// valid filename character, so only split on '/' outside Windows.
	return path.find_last_of("/\\");
#else
	return path.find_last_of('/');
#endif
}

std::string parentPath(const std::string& path)
{
	const size_t pos = findLastPathSeparator(path);
	if (pos == std::string::npos)
		return {};
	return path.substr(0, pos + 1);
}

std::string fileNameFromPath(const std::string& path)
{
	const size_t pos = findLastPathSeparator(path);
	if (pos == std::string::npos)
		return path;
	return path.substr(pos + 1);
}

// Boxart database recovery may need to match copied artwork such as
// "Game (1).png" back to an older database entry that still points at
// "Game.png", or the other way around.
std::string removeCopySuffix(std::string name)
{
	const std::string ext = get_file_extension(name);
	if (ext.empty())
		return name;

	std::string base = get_file_basename(name);
	const size_t closeParen = base.rfind(')');
	const size_t openParen = base.rfind(" (");
	if (closeParen == base.length() - 1 && openParen != std::string::npos && openParen < closeParen)
	{
		bool allDigits = true;
		for (size_t i = openParen + 2; i < closeParen; i++)
			if (!std::isdigit(static_cast<unsigned char>(base[i])))
			{
				allDigits = false;
				break;
			}
		if (allDigits)
			base = base.substr(0, openParen);
	}
	return base + "." + ext;
}

std::string normalizePath(std::string path)
{
#ifdef _WIN32
	// Backslash is only a path separator on Windows. POSIX platforms can use it
	// in filenames, so do not rewrite it there.
	std::replace(path.begin(), path.end(), '\\', '/');
#endif
	std::transform(path.begin(), path.end(), path.begin(), [](unsigned char c) {
		return static_cast<char>(std::tolower(c));
	});
	return path;
}

bool isPathInDirectory(const std::string& path, const std::string& directory)
{
	const std::string normalizedPath = normalizePath(path);
	const std::string normalizedDirectory = normalizePath(directory);
	return normalizedPath.substr(0, normalizedDirectory.length()) == normalizedDirectory;
}

std::string legacyFlycastPathKey(const std::string& path)
{
	if (isContentUri(path))
		return path;
	const auto normalized = std::filesystem::u8path(path).lexically_normal().generic_u8string();
	std::string key(normalized.begin(), normalized.end());
#ifdef _WIN32
	key = normalizePath(std::move(key));
#endif
	return key;
}

std::string legacyFlycastGameKey(bool arcade, const std::string& fileName)
{
	return (arcade ? "arcade:" : "disc:") + fileName;
}

void indexLegacyFlycastCovers(const std::string& root, const std::string& databaseName,
		std::unordered_map<std::string, std::string>& covers, std::unordered_set<std::string>& coverFiles)
{
	const bool scopedStorage = isContentUri(root);
	std::unordered_map<std::string, std::string> documents;
	std::string contents;
	constexpr size_t maxSize = 64 * 1024 * 1024;
	try {
		std::string database;
		if (scopedStorage)
		{
			// Use actual document URIs returned by the provider for the database
			// and its flat cache files. Document IDs need not resemble filenames.
			for (const auto& entry : hostfs::storage().listContent(root))
			{
				if (entry.isDirectory || !isContentUri(entry.path))
					continue;
				const auto [document, inserted] = documents.emplace(entry.name, entry.path);
				if (!inserted && document->second != entry.path)
					document->second.clear();
			}
			const auto document = documents.find(databaseName);
			if (document != documents.end())
				database = document->second;
		}
		else
		{
			database = appendFilesystemPath(root, databaseName);
			if (!file_exists(database))
				return;
		}
		if (database.empty() || !readStorageFile(database, contents, maxSize))
			return;
	} catch (const hostfs::StorageException&) {
		// An unreadable optional Flycast database must not block named custom media.
		return;
	}
	const json rows = json::parse(contents, nullptr, false);
	if (!rows.is_array())
		return;

	const auto addCover = [&](std::string key, const std::string& path) {
		const auto [entry, inserted] = covers.emplace(std::move(key), path);
		if (!inserted && entry->second != path && legacyFlycastPathKey(entry->second) != legacyFlycastPathKey(path))
			entry->second.clear();
	};
	for (const auto& row : rows)
	{
		// HollyCast shares the database filename, but these fields identify its own rows.
		if (!row.is_object() || !row.contains("file_name") || !row.contains("boxart_path")
				|| !row.contains("boxart_url") || !row.contains("scraped") || !row.contains("arcade")
				|| row.contains("game_path") || row.contains("offline_art_state") || row.contains("screenscraper_id")
				|| row.contains("tgdb_id") || row.contains("launchbox_id"))
			continue;
		const GameBoxart legacy(row, scopedStorage ? std::string{} : root);
		if (legacy.fileName.empty() || !legacy.scraped || legacy.boxartUrl.empty())
			continue;

		std::string cover;
		if (scopedStorage)
		{
			std::string_view name = legacy.boxartPath;
			while (name.substr(0, 2) == "./")
				name.remove_prefix(2);
			const bool windowsAbsolute = name.size() >= 3 && std::isalpha(static_cast<unsigned char>(name[0]))
					&& name[1] == ':' && (name[2] == '\\' || name[2] == '/');
			if (windowsAbsolute || (!name.empty() && name.front() == '/') || name.substr(0, 2) == "\\\\")
				name.remove_prefix(name.find_last_of("/\\") + 1);
			if (name.find_first_of("/\\:") == std::string_view::npos)
			{
				const std::string filename(name);
				const auto document = documents.find(filename);
				if (document != documents.end() && isSupportedBoxartExtension(get_file_extension(filename)))
					cover = document->second;
			}
		}
		else
		{
			std::error_code ec;
			if (!isContentUri(legacy.boxartPath) && isSupportedBoxartExtension(get_file_extension(legacy.boxartPath))
					&& file_exists(legacy.boxartPath)
					&& std::filesystem::is_regular_file(std::filesystem::u8path(legacy.boxartPath), ec))
				cover = legacy.boxartPath;
		}
		if (!cover.empty())
			coverFiles.insert(legacyFlycastPathKey(cover));
		addCover(legacyFlycastGameKey(legacy.arcade, legacy.fileName), cover);
	}
}

int boxartMergeScore(const GameBoxart& boxart)
{
	int score = 0;
	const bool hasBoxartFile = !boxart.boxartPath.empty() && file_exists(boxart.boxartPath);
	if (boxart.scraped && !boxart.boxartUrl.empty())
		score += hasBoxartFile ? 100 : 70;
	if (hasBoxartFile)
		score += 20;
	if (boxart.offlineArtState != OfflineArtState::Pending)
		score += 10;
	if (boxart.scraped)
		score += 5;
	if (!boxart.overview.empty())
		score += 2;
	if (!boxart.name.empty())
		score += 1;
	return score;
}

void scrapePhysicalBoxart(std::vector<GameBoxart>& boxart, const std::string& saveDirectory,
		const std::function<void(GameBoxart&)>& completed)
{
	std::atomic<size_t> nextIndex{ 0 };
	const size_t workerCount = std::min(kPhysicalBoxartWorkerCount, boxart.size());
	std::vector<std::future<void>> workers;
	workers.reserve(workerCount);
	for (size_t i = 0; i < workerCount; i++)
	{
		workers.push_back(std::async(std::launch::async, [&boxart, &nextIndex, &completed, saveDirectory]() {
			OfflineScraper scraper;
			scraper.initialize(saveDirectory);
			while (true)
			{
				const size_t index = nextIndex.fetch_add(1);
				if (index >= boxart.size())
					break;
				try { scraper.scrape(boxart[index]); }
				catch (...) {
					WARN_LOG(COMMON, "Disc artwork scan failed; online matching will use the library title");
					boxart[index].offlineArtState = OfflineArtState::Failed;
				}
				completed(boxart[index]);
			}
		}));
	}
	for (std::future<void>& worker : workers)
		worker.get();
}

#ifdef __ANDROID__
int hexValue(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

std::string decodeUriComponent(const std::string& value)
{
	// Android SAF encodes document IDs in URIs: "primary%3ARoms%2Fcovers" becomes "primary:Roms/covers".
	std::string decoded;
	decoded.reserve(value.size());
	for (size_t i = 0; i < value.size(); ++i)
	{
		if (value[i] == '%' && i + 2 < value.size())
		{
			const int hi = hexValue(value[i + 1]);
			const int lo = hexValue(value[i + 2]);
			if (hi >= 0 && lo >= 0)
			{
				decoded.push_back(static_cast<char>((hi << 4) | lo));
				i += 2;
				continue;
			}
		}
		decoded.push_back(value[i]);
	}
	return decoded;
}

std::string getAndroidDocumentId(const std::string& uri, const char* marker)
{
	// The shared media scanner uses this only for Android Storage Access Framework content:// URIs.
	const std::string decoded = decodeUriComponent(uri);
	const size_t markerPos = decoded.find(marker);
	if (markerPos == std::string::npos)
		return {};
	const size_t idStart = markerPos + std::strlen(marker);
	const size_t idEnd = std::strcmp(marker, "/tree/") == 0 ? decoded.find("/document/", idStart) : std::string::npos;
	return decoded.substr(idStart, idEnd == std::string::npos ? std::string::npos : idEnd - idStart);
}
#endif

std::string getParentPath(const std::string& root, const std::string& path)
{
	// SAF content URIs only exist on Android. Other platforms use filesystem paths.
	#ifdef __ANDROID__
	if (root.find("content://") == 0 || path.find("content://") == 0)
	{
		const std::string rootId = getAndroidDocumentId(root, "/tree/");
		const std::string pathId = getAndroidDocumentId(path, "/document/");
		if (rootId.empty() || pathId.size() <= rootId.size() || pathId.compare(0, rootId.size(), rootId) != 0)
			return {};
		std::string relative = pathId.substr(rootId.size());
		while (!relative.empty() && relative.front() == '/')
			relative.erase(relative.begin());
		const size_t slash = relative.find('/');
		return slash == std::string::npos ? std::string{} : relative.substr(0, slash);
	}
	#endif

	if (path.size() <= root.size() || path.compare(0, root.size(), root) != 0)
		return {};

	std::string relative = path.substr(root.size());
	while (!relative.empty() && (relative.front() == '/' || relative.front() == '\\'))
		relative.erase(relative.begin());
	const size_t slash = relative.find_first_of("/\\");
	return slash == std::string::npos ? std::string{} : relative.substr(0, slash);
}

struct MediaFolderAlias
{
	config::LibraryCoverMediaMode mode;
	std::vector<std::string_view> aliases;
};

std::string toLowerString(std::string_view value)
{
	std::string lower(value);
	std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
		return static_cast<char>(std::tolower(c));
	});
	return lower;
}

const MediaFolderAlias* findMediaFolderAlias(const std::string& folder)
{
	static const std::array<MediaFolderAlias, 13> mediaAliases{
		MediaFolderAlias {config::LibraryCoverMediaMode::MixImage,
				{"miximages", "miximage", "miximg", "miximgs", "mix", "mixrbv1", "image", "images"}},
		MediaFolderAlias {config::LibraryCoverMediaMode::Cover,
				{"covers", "cover", "box2dfront", "boxfront", "box-2d", "box2d"}},
		MediaFolderAlias {config::LibraryCoverMediaMode::Case,
				{"3dboxes", "3dbox", "box3d", "box-3d", "case", "cases", "insert", "custom"}},
		MediaFolderAlias {config::LibraryCoverMediaMode::BackCover,
				{"backcovers", "backcover", "box-2d-back", "box2dback"}},
		MediaFolderAlias {config::LibraryCoverMediaMode::Banner,
				{"banners", "banner", "screenmarquee", "screenmarqueesmall"}},
		MediaFolderAlias {config::LibraryCoverMediaMode::FanArt,
				{"fanart", "fanarts", "fan-art", "background", "backgrounds"}},
		MediaFolderAlias {config::LibraryCoverMediaMode::Screenshot,
				{"screenshots", "screenshot", "ss"}},
		MediaFolderAlias {config::LibraryCoverMediaMode::TitleScreen,
				{"titlescreens", "titlescreen", "title-screens", "title-screen", "sstitle"}},
		MediaFolderAlias {config::LibraryCoverMediaMode::Title,
				{"marquees", "marquee", "wheelhd", "wheel-hd", "wheel", "wheels", "title"}},
		MediaFolderAlias {config::LibraryCoverMediaMode::Physical,
				{"physicalmedia", "physical-media", "support2d", "support-2d", "supporttexture", "support-texture", "support", "physical", "disc"}},
		MediaFolderAlias {config::LibraryCoverMediaMode::Manual,
				{"manuals", "manual", "manualss"}},
		MediaFolderAlias {config::LibraryCoverMediaMode::Spine,
				{"spines", "spine", "box-2d-side", "box2dside"}},
		MediaFolderAlias {config::LibraryCoverMediaMode::BoxTexture,
				{"boxtexture", "box-texture", "boxtextures"}},
	};

	const std::string folderLower = toLowerString(folder);
	for (const MediaFolderAlias& aliasGroup : mediaAliases)
		for (const std::string_view alias : aliasGroup.aliases)
			if (folderLower == alias)
				return &aliasGroup;
	return nullptr;
}

bool isSupportedCustomMediaExtension(config::LibraryCoverMediaMode mediaMode, const std::string& ext)
{
	return mediaMode == config::LibraryCoverMediaMode::Manual
			? isSupportedManualExtension(ext)
			: isSupportedBoxartExtension(ext);
}

bool isGeneratedVmuIconPath(const std::string& root, const std::string& path)
{
	if (path.size() <= root.size() || path.compare(0, root.size(), root) != 0)
		return false;

	std::string relative = path.substr(root.size());
	while (!relative.empty() && (relative.front() == '/' || relative.front() == '\\'))
		relative.erase(relative.begin());
	const size_t slash = relative.find_first_of("/\\");
	const std::string firstComponent = slash == std::string::npos ? relative : relative.substr(0, slash);
	return firstComponent == "vmu-icons";
}

} // namespace

Boxart::Boxart() : tgdbAuthorization(std::make_shared<TheGamesDbAuthorization>())
{
}

GameBoxart& Boxart::gameForMedia(const GameMedia& media)
{
	const GameBoxart source = makeMediaBoxart(media);
	const std::string key = source.sourceKey();
	auto current = games.find(key);
	if (current != games.end())
		return current->second;
	GameBoxart record = source;
	auto legacy = games.find("legacy:" + media.fileName);
	if (legacy != games.end() && legacy->second.arcade == media.arcade)
	{
		record = std::move(legacy->second);
		games.erase(legacy);
		record.gamePath = media.path;
	}
	record.workRevision = ++nextWorkRevision;
	markDatabaseDirty();
	return games.emplace(key, std::move(record)).first->second;
}

bool Boxart::isCurrentWork(const GameBoxart& item) const
{
	const auto current = games.find(item.sourceKey());
	return !cacheRefreshPending.load() && current != games.end()
		&& current->second.workRevision == item.workRevision;
}

void Boxart::completeArtworkWork(GameBoxart& item, bool queueOnline, int provider)
{
	if (!isCurrentWork(item))
	{
		artworkWake.notify_all();
		return;
	}
	const auto& current = games.at(item.sourceKey());
	if (!item.arcade) item.requestedMedia |= current.requestedMedia;
	item.requestedProvider = current.requestedProvider < 0 ? provider : current.requestedProvider;
	// A newly selected provider inherits requests made while the old job ran.
	if (item.requestedProvider != provider && current.busy) queueOnline = true;
	// Offline arcade discovery still runs when a Flycast cover is available.
	// Keep that cover outside the writable record and avoid a follow-up download.
	if (queueOnline && item.arcade)
	{
		const std::string legacyCover = getLegacyFlycastCoverLocked(true, item.fileName, customBoxartRoot);
		if (!legacyCover.empty())
			queueOnline = false;
	}
	if (!item.arcade)
		item.requestedMedia = pendingArtworkMedia(item, item.requestedProvider, item.requestedMedia);
	item.busy = queueOnline && (item.arcade
		? needsArcadeArtwork(item, item.requestedProvider, item.requestedMedia)
		: item.requestedMedia != 0);

	if (item.busy)
		toFetch.push_back(item);
	else
	{
		item.requestedMedia = 0;
		item.screenScraperDetails.reset();
	}
	games[item.sourceKey()] = item;
	markDatabaseDirty();
	markArtworkChanged(item.gamePath);
	artworkWake.notify_all();
}

void Boxart::invalidateOfflineArtwork()
{
	if (cacheRefreshPending.load())
		return;
	loadDatabase();
	std::lock_guard<std::mutex> guard(mutex);
	++screenGeneration;
	artworkWake.notify_all();
	for (auto& entry : games)
	{
		GameBoxart& record = entry.second;
		record.workRevision = ++nextWorkRevision;
		record.busy = false;
		record.screenScraperDetails.reset();
		if (record.offlineArtState == OfflineArtState::NoArtwork || record.offlineArtState == OfflineArtState::Failed)
			record.offlineArtState = OfflineArtState::Pending;
	}
	physicalCache.clear();
	++nextWorkRevision;
	toFetch.clear();
	markDatabaseDirty();
}

GameBoxart Boxart::getCachedBoxart(const GameMedia& media, BoxartSourceMode mode)
{
	const bool refreshing = cacheRefreshPending.load();
	if (!refreshing)
		loadDatabase();
	GameBoxart source = makeMediaBoxart(media);
	const std::string key = source.sourceKey();
	std::lock_guard<std::mutex> guard(mutex);
	if (!refreshing && mode == BoxartSourceMode::PhysicalMediaOnly)
	{
		const auto physical = physicalCache.find(key);
		if (physical != physicalCache.end())
			return physical->second;
	}
	auto it = games.find(key);
	if (it == games.end())
	{
		// Older databases used filenames. A read must not migrate or claim the record.
		it = games.find("legacy:" + media.fileName);
		if (it == games.end() || it->second.arcade != media.arcade)
			return source;
	}
	GameBoxart cached = it->second;
	if (refreshing)
		cached.busy = false;
	return cached;
}

Boxart::MetadataRevision Boxart::metadataRevision()
{
	std::lock_guard<std::mutex> guard(mutex);
	return {databaseGeneration, playtimeGeneration};
}

GameBoxart Boxart::getBoxart(const GameMedia& media)
{
	if (media.path.empty() && media.fileName.empty() && !media.arcade && !media.device)
		return getBiosBoxart(media);
	if (cacheRefreshPending.load())
	{
		GameBoxart cached = getCachedBoxart(media);
		cached.playTimeSeconds = getLibraryPlaytime(cached);
		return cached;
	}
	loadDatabase();
	const int sourceMode = config::BoxartSourceMode.get();
	if (sourceMode == static_cast<int>(BoxartSourceMode::PhysicalMediaOnly))
		return getPhysicalBoxart(media);

	GameBoxart boxart;

	{
		std::lock_guard<std::mutex> guard(mutex);
		boxart = gameForMedia(media);
	}

	if (!boxart.isValid()) {
		boxart = makeMediaBoxart(media);
	} else if (isMissingBoxartFile(boxart)) {
		boxart.boxartPath.clear();
	}

	boxart.playTimeSeconds = getLibraryPlaytime(boxart);

	// A legacy front cover outranks a disc label, but an existing downloaded
	// cover remains preferred. The base path was already checked above.
	if (!selectProviderCover(boxart) && (boxart.boxartPath.empty() || boxart.boxartUrl.empty()))
	{
		const std::string legacyCover = getLegacyFlycastCover(media);
		if (!legacyCover.empty())
			boxart.boxartPath = legacyCover;
	}
	if (sourceMode == static_cast<int>(BoxartSourceMode::CustomThenScraped))
	{
		const std::string customPath = getCustomBoxartPath(media);
		if (!customPath.empty())
			boxart.boxartPath = customPath;
	}
	// Original Box Art prefers scraped art, but still falls back to the disc's
	// physical media image when the online database has no artwork for the game.

	return boxart;
}

GameBoxart Boxart::getBoxartAndLoad(const GameMedia& media, bool startFetch)
{
	return getBoxartAndQueue(media, startFetch);
}

void Boxart::queueBoxart(const GameMedia& media, u32 requestedMedia)
{
	getBoxartAndQueue(media, false, requestedMedia);
}


bool Boxart::customMediaReady()
{
	refreshCustomBoxartIndex(false);
	const std::string root = getCustomBoxartDirectory();
	std::lock_guard<std::mutex> guard(mutex);
	return root.empty() || (customIndexState == CustomIndexState::Ready && customIndexLoaded && customBoxartRoot == root);
}

bool Boxart::customMediaFailed()
{
	std::lock_guard<std::mutex> guard(mutex);
	return customIndexState == CustomIndexState::Failed;
}

std::array<u64, 3> Boxart::libraryRevision()
{
	if (cacheRefreshPending.load())
	{
		std::lock_guard<std::mutex> guard(mutex);
		return {databaseGeneration, customIndexGeneration, static_cast<u64>(customIndexState)};
	}
	loadDatabase();
	refreshCustomBoxartIndex(false);
	std::lock_guard<std::mutex> guard(mutex);
	return {databaseGeneration, customIndexGeneration, static_cast<u64>(customIndexState)};
}

void Boxart::markArtworkChanged(const std::string& gamePath)
{
	if (gamePath.empty())
	{
		markAllArtworkChanged();
		return;
	}
	artworkChangeHistory.push_back({++artworkRevision, gamePath});
	if (artworkChangeHistory.size() > kArtworkChangeHistoryLimit)
		artworkChangeHistory.pop_front();
}

void Boxart::markAllArtworkChanged()
{
	fullArtworkRefreshRevision = ++artworkRevision;
	artworkChangeHistory.clear();
}

Boxart::ArtworkChanges Boxart::artworkChangesSince(u64 revision)
{
	std::lock_guard<std::mutex> guard(mutex);
	ArtworkChanges changes;
	changes.revision = artworkRevision;
	if (revision >= artworkRevision)
		return changes;
	if (revision < fullArtworkRefreshRevision
			|| (!artworkChangeHistory.empty() && revision < artworkChangeHistory.front().revision
				&& artworkChangeHistory.front().revision - revision > 1))
	{
		changes.fullRefresh = true;
		return changes;
	}
	std::unordered_set<std::string> seen;
	for (const ArtworkChangeEntry& entry : artworkChangeHistory)
		if (entry.revision > revision && seen.insert(entry.gamePath).second)
			changes.gamePaths.push_back(entry.gamePath);
	return changes;
}

Boxart::MediaProgress Boxart::mediaProgress(const GameMedia& media, u32 requestedMedia)
{
	MediaProgress progress;
	if (cacheRefreshPending.load())
		return progress;
	loadDatabase();
	GameBoxart record;
	{
		std::lock_guard<std::mutex> guard(mutex);
		record = gameForMedia(media);
	}
	const int provider = config::ArtworkProvider.get();
	const u32 supported = ArtworkAdapter::supportedMedia(provider);
	for (size_t i = 0; i < artwork::mediaTypes.size(); ++i)
	{
		const u32 bit = 1u << i;
		if (!(requestedMedia & bit)) continue;
		++progress.total;
		if (!getCustomMediaPath(media, artwork::mediaTypes[i].mode, true).empty()) ++progress.ready;
		else if (!(supported & bit) || !ArtworkAdapter::needsMedia(record, provider, bit)) ++progress.unavailable;
		else { ++progress.pending; progress.pendingMedia |= bit; }
	}
	if (requestedMedia & artwork::metadataMedia)
	{
		++progress.total;
		if (ArtworkAdapter::needsMedia(record, provider, artwork::metadataMedia))
		{
			++progress.pending;
			progress.pendingMedia |= artwork::metadataMedia;
		}
		else if (record.screenScraperId || record.tgdbId || record.launchboxId) ++progress.ready;
		else ++progress.unavailable;
	}
	return progress;
}

void Boxart::setMediaBatchPending(bool pending)
{
	std::lock_guard<std::mutex> guard(mutex);
	if (mediaBatchPending == pending) return;
	mediaBatchPending = pending;
	artworkWake.notify_all();
}

void Boxart::cancelArtworkDownloads()
{
	std::lock_guard<std::mutex> guard(mutex);
	++screenGeneration;
	mediaBatchPending = false;
	toFetch.clear();
	for (auto& [key, record] : games)
	{
		if (!record.busy)
			continue;
		// Workers may still be returning from HTTP. Their results must not
		// repopulate the queue or clear a new request for the same game.
		record.workRevision = ++nextWorkRevision;
		record.busy = false;
		record.requestedMedia = 0;
		record.requestedProvider = -1;
		record.screenScraperDetails.reset();
	}
	artworkWake.notify_all();
}

void Boxart::startFetch()
{
	fetchBoxart();
}

bool Boxart::theGamesDbAuthorizationRejected() const
{
	return !tgdbAuthorization->beginRequest().has_value();
}

void Boxart::retryArtworkMedia()
{
	if (cacheRefreshPending.load())
		return;
	loadDatabase();
	std::lock_guard<std::mutex> guard(mutex);
	tgdbAuthorization->reset();
	++screenGeneration;
	artworkWake.notify_all();
	for (auto& entry : games)
	{
		auto& record = entry.second;
		if (record.arcade)
		{
			// Leave active arcade jobs in place while restarting the disc queue.
			if (record.busy)
				continue;
			record.legacyArcadeMissing = {};
			record.legacyArcadeRetryAfter = {};
			if (record.boxartPath.empty())
			{
				record.tgdbCheckedMedia &= ~artwork::coverMedia;
				record.tgdbSearched = false;
				record.scraped = false;
			}
			record.workRevision = ++nextWorkRevision;
			continue;
		}
  const int primary = config::ArtworkProvider.get();
  for (int provider : (primary == 1 ? std::vector<int>{1, 2, 0} : primary == 2 ? std::vector<int>{2, 0} : std::vector<int>{0}))
  {
   u32& checked = record.checkedMediaForProvider(provider);
   checked = 0;
   record.searchedForProvider(provider) = false;
   const auto& cached = record.mediaForProvider(provider);
   for (size_t i = 0; i < artwork::mediaTypes.size(); ++i)
   {
    const auto media = cached.find(artwork::mediaTypes[i].name);
    if (media != cached.end() && file_exists(media->second)) checked |= 1u << i;
   }
  }
		record.workRevision = ++nextWorkRevision;
		record.busy = false;
		record.requestedMedia = 0;
		record.screenScraperDetails.reset();
	}
	toFetch.erase(std::remove_if(toFetch.begin(), toFetch.end(), [](const GameBoxart& item) { return !item.arcade; }), toFetch.end());
	markDatabaseDirty();
}

GameBoxart Boxart::getBoxartAndQueue(const GameMedia& media, bool startFetch, u32 requestedMedia)
{
	if (media.path.empty() && media.fileName.empty() && !media.arcade && !media.device)
		return getBiosBoxart(media);
	if (cacheRefreshPending.load())
		return getBoxart(media);
	loadDatabase();
	const int sourceMode = config::BoxartSourceMode.get();
	if (sourceMode == static_cast<int>(BoxartSourceMode::PhysicalMediaOnly))
		return getPhysicalBoxart(media);
	const bool useCustomBoxart = sourceMode == static_cast<int>(BoxartSourceMode::CustomThenScraped);
	bool customIndexReady = true;
	std::string customPath;
	if (useCustomBoxart)
		customPath = getCustomBoxartPathForMediaMode(media, config::LibraryCoverMediaMode::CurrentArtwork, &customIndexReady);
	const int provider = config::ArtworkProvider.get();
 const bool useScreenScraper = provider == 1;
 // Wait for the local index before deciding that an image needs downloading.
 if (!customMediaReady()) return getBoxart(media);
	const std::string legacyCover = getLegacyFlycastCover(media, true);
	if (!legacyCover.empty())
		requestedMedia &= ~artwork::coverMedia;
 if (!media.arcade)
 {
  requestedMedia |= artwork::metadataMedia;
  for (size_t i = 0; i < artwork::mediaTypes.size(); ++i)
   if ((requestedMedia & (1u << i)) && !getCustomMediaPath(media, artwork::mediaTypes[i].mode, true).empty())
    requestedMedia &= ~(1u << i);
 }
 requestedMedia &= ArtworkAdapter::supportedMedia(provider) | artwork::metadataMedia;
	const bool wantOnline = shouldFetchOnline(media.arcade);
	// Covers can be prepared while account discovery is still connecting.
	const bool queueOnline = wantOnline || (useScreenScraper && config::FetchBoxart);
	// Preserve basic cover-fetching rules; an explicit bulk request may also need other artwork.
	const bool queueScrape = (queueOnline && requestedMedia)
		|| !useCustomBoxart || (customIndexReady && customPath.empty());

	GameBoxart boxart;
	{
		std::lock_guard<std::mutex> guard(mutex);
		GameBoxart& record = gameForMedia(media);
		boxart = record;

		const bool missingBoxartFile = isMissingBoxartFile(boxart);
		const bool missingScrapedBoxartFile = isMissingScrapedBoxartFile(boxart);
		if (missingBoxartFile || missingScrapedBoxartFile)
		{
			boxart.boxartPath.clear();
			if (missingBoxartFile && boxart.offlineArtState == OfflineArtState::Complete)
				boxart.offlineArtState = OfflineArtState::Pending;
			if (missingScrapedBoxartFile)
			{
				boxart.scraped = hasCheckedArcadeTgdbMiss(boxart);
				if (boxart.arcade)
					boxart.boxartUrl.clear();
			}
			boxart.workRevision = ++nextWorkRevision;
			boxart.busy = false;
			record = boxart;
			markDatabaseDirty();
			markArtworkChanged(boxart.gamePath);
		}
		const bool needsOffline = boxart.offlineArtState == OfflineArtState::Pending;
		if (!media.arcade) requestedMedia = pendingArtworkMedia(boxart, provider, requestedMedia);
		const bool needsOnline = queueOnline && (media.arcade
			? legacyCover.empty() && needsArcadeArtwork(boxart, provider, requestedMedia)
			: requestedMedia != 0);
		if (queueScrape && (needsOffline || needsOnline))
		{
   boxart.requestedProvider = record.requestedProvider = provider;
			if (!media.arcade)
				boxart.requestedMedia = record.requestedMedia |= requestedMedia;
			if (!boxart.busy)
			{
				boxart.busy = record.busy = true;
				boxart.workRevision = record.workRevision = ++nextWorkRevision;
				toFetch.push_back(boxart);
				artworkWake.notify_all();
			}
		}
	}

	boxart.playTimeSeconds = getLibraryPlaytime(boxart);

	if (!selectProviderCover(boxart) && !legacyCover.empty()
			&& (boxart.boxartPath.empty() || boxart.boxartUrl.empty()))
		boxart.boxartPath = legacyCover;
	if (useCustomBoxart)
	{
		if (!customPath.empty())
		{
			boxart.boxartPath = customPath;
			boxart.busy = false;
		}
	}
	// Original Box Art keeps the physical media image visible while, or after,
	// online scraping finds metadata without an original boxart image.
	if (startFetch)
		fetchBoxart();

	return boxart;
}

bool Boxart::shouldFetchOnline(bool arcade) const
{
	if (!config::FetchBoxart || config::BoxartSourceMode.get() == static_cast<int>(BoxartSourceMode::PhysicalMediaOnly))
		return false;
	if (config::ArtworkProvider.get() == 1 && !arcade)
	{
		const auto session = screenscraper::currentSession();
		return session && session->ready();
	}
	return true;
}

GameBoxart Boxart::getBiosBoxart(const GameMedia& media, config::LibraryCoverMediaMode mediaMode)
{
	GameBoxart boxart = makeMediaBoxart(media);
	if (mediaMode == config::LibraryCoverMediaMode::CurrentArtwork
		&& config::BoxartSourceMode.get() == static_cast<int>(BoxartSourceMode::CustomThenScraped))
	{
		const std::string custom = getCustomBoxartPath(media);
		if (!custom.empty())
		{
			boxart.setBoxartPath(custom);
			return boxart;
		}
	}
	const char *filename;
	switch (mediaMode)
	{
	case config::LibraryCoverMediaMode::CurrentArtwork:
	case config::LibraryCoverMediaMode::Cover:
		filename = "dreamcast_logo_grey.jpg";
		break;
	case config::LibraryCoverMediaMode::Physical:
		filename = "dreamcast_bios_disc.png";
		break;
	case config::LibraryCoverMediaMode::Spine:
		filename = "dreamcast_bios_spine.png";
		break;
	default:
		return boxart;
	}
	const std::string directory = getSaveDirectory();
	const std::string path = directory + filename;
	// The virtual BIOS entry has no catalog entry. Keep its artwork independent of online
	// providers and legacy database records that marked it as failed or unavailable.
	if (!file_exists(path))
	{
		if (!ensureFilesystemDirectory(directory))
			return boxart;
		size_t size = 0;
		const auto image = resource::load(std::string("picture/") + filename, size);
		if (!image || size == 0)
			return boxart;
		const std::string partial = path + ".tmp";
		FILE *file = nowide::fopen(partial.c_str(), "wb");
		if (file == nullptr)
			return boxart;
		const bool written = fwrite(image.get(), 1, size, file) == size;
		const bool closed = fclose(file) == 0;
		// Publish only the complete image so an interrupted write is retried.
		if (!written || !closed || nowide::rename(partial.c_str(), path.c_str()) != 0)
		{
			nowide::remove(partial.c_str());
			return boxart;
		}
	}
	boxart.setBoxartPath(path);
	return boxart;
}

GameBoxart Boxart::getPhysicalBoxart(const GameMedia& media)
{
	GameBoxart boxart;
	bool needsWork = false;
	{
		std::lock_guard<std::mutex> guard(mutex);
		const std::string key = makeMediaBoxart(media).sourceKey();
		auto it = physicalCache.find(key);
		if (it != physicalCache.end())
			boxart = it->second;
		else
		{
			GameBoxart& record = gameForMedia(media);
			record.workRevision = ++nextWorkRevision;
			boxart = record;
			boxart.boxartPath.clear();
			boxart.boxartUrl.clear();
			boxart.scraped = false;
			if (boxart.offlineArtState == OfflineArtState::Complete)
				boxart.offlineArtState = OfflineArtState::Pending;
			physicalCache[key] = boxart;
			needsWork = boxart.offlineArtState == OfflineArtState::Pending;
		}
	}
	if (needsWork)
	{
		OfflineScraper physicalScraper;
		physicalScraper.initialize(getSaveDirectory());
		physicalScraper.scrape(boxart);
		{
			std::lock_guard<std::mutex> guard(mutex);
			auto current = physicalCache.find(boxart.sourceKey());
			if (current != physicalCache.end() && current->second.workRevision == boxart.workRevision && isCurrentWork(boxart))
			{
				current->second = boxart;
				GameBoxart& record = games.at(boxart.sourceKey());
				record.offlineArtState = boxart.offlineArtState;
				record.uniqueId = boxart.uniqueId;
				record.searchName = boxart.searchName;
				record.region = boxart.region;
				if (!record.scraped && !boxart.boxartPath.empty())
					record.boxartPath = boxart.boxartPath;
				markDatabaseDirty();
				markArtworkChanged(boxart.gamePath);
			}
			else
				boxart = makeMediaBoxart(media);
		}
		saveDatabase();
	}
	boxart.playTimeSeconds = getLibraryPlaytime(boxart);
	return boxart;
}

std::string Boxart::getCustomBoxartPath(const GameMedia& media)
{
	return getCustomBoxartPathForMediaMode(media, config::LibraryCoverMediaMode::CurrentArtwork);
}

std::string Boxart::getLegacyFlycastCover(const GameMedia& media, bool verifyFile)
{
	if (media.device || media.fileName.empty() || cacheRefreshPending.load()
			|| config::BoxartSourceMode.get() == static_cast<int>(BoxartSourceMode::PhysicalMediaOnly))
		return {};
	const std::string root = getCustomBoxartDirectory();
	if (root.empty())
		return {};
	refreshCustomBoxartIndex(false);
	std::string cover;
	{
		std::lock_guard<std::mutex> guard(mutex);
		cover = getLegacyFlycastCoverLocked(media.arcade, media.fileName, root);
	}
	if (verifyFile && !cover.empty()
			&& !(isContentUri(cover) ? hostfs::storage().exists(cover) : file_exists(cover)))
	{
		std::lock_guard<std::mutex> guard(mutex);
		const auto current = legacyFlycastCovers.find(legacyFlycastGameKey(media.arcade, media.fileName));
		if (customIndexLoaded && customBoxartRoot == root
				&& current != legacyFlycastCovers.end() && current->second == cover)
		{
			legacyFlycastCovers.erase(current);
			markAllArtworkChanged();
		}
		return {};
	}
	return cover;
}

std::string Boxart::getLegacyFlycastCoverLocked(bool arcade, const std::string& fileName, const std::string& root) const
{
	if (!customIndexLoaded || customBoxartRoot != root)
		return {};
	const auto cover = legacyFlycastCovers.find(legacyFlycastGameKey(arcade, fileName));
	return cover == legacyFlycastCovers.end() ? std::string{} : cover->second;
}

std::string Boxart::getLibraryCoverMediaPath(const GameMedia& media)
{
	const auto coverMediaMode = static_cast<config::LibraryCoverMediaMode>(config::LibraryCoverMedia.get());
	if (coverMediaMode == config::LibraryCoverMediaMode::CurrentArtwork)
		return {};
	if (static_cast<size_t>(coverMediaMode) >= customBoxartByName.size())
		return {};
	return getCustomMediaPath(media, coverMediaMode);
}

std::string Boxart::getCustomMediaPath(const GameMedia& media, config::LibraryCoverMediaMode mediaMode, bool verifyLocal)
{
	const std::string custom = getCustomBoxartPathForMediaMode(media, mediaMode, nullptr, verifyLocal);
	if (!custom.empty())
		return custom;
	// Bundled BIOS media fills missing slots without replacing named local artwork.
	if (media.path.empty() && media.fileName.empty() && !media.arcade && !media.device)
		return getBiosBoxart(media, mediaMode).boxartPath;
	if (cacheRefreshPending.load())
		return {};
	loadDatabase();
	std::unique_lock<std::mutex> guard(mutex);
	const auto& record = gameForMedia(media);
	for (const auto& kind : artwork::mediaTypes)
		if (kind.mode == mediaMode)
		{
   for (int provider : cachedProviderOrder(config::ArtworkProvider.get()))
   {
    const auto& cached = record.mediaForProvider(provider);
    const auto it = cached.find(kind.name);
    if (it != cached.end() && file_exists(it->second)) return it->second;
   }
			break;
		}
	// Older databases kept downloaded covers in boxartPath only. An embedded disc
	// label has no remote URL and must never satisfy a request for a front cover.
	if (mediaMode == config::LibraryCoverMediaMode::Cover && record.scraped
		&& !record.boxartUrl.empty() && file_exists(record.boxartPath))
		return record.boxartPath;
	guard.unlock();
	if (mediaMode == config::LibraryCoverMediaMode::Cover)
		return getLegacyFlycastCover(media, verifyLocal);
	return {};
}

std::string Boxart::getCustomBoxartPathForMediaMode(const GameMedia& media, config::LibraryCoverMediaMode mediaMode,
		bool *indexReady, bool verifyFile)
{
	const size_t modeIndex = static_cast<size_t>(mediaMode);
	if (modeIndex >= customBoxartByName.size())
		return {};

	refreshCustomBoxartIndex(false);
	const std::string root = getCustomBoxartDirectory();

	const std::string fileKey = makeBoxartKey(media.fileName);
	const std::string nameKey = makeBoxartKey(media.name);
	const std::string gameNameKey = makeBoxartKey(media.gameName);

	std::unique_lock<std::mutex> guard(mutex);
	if (indexReady != nullptr)
		*indexReady = customIndexLoaded && customBoxartRoot == root;
	auto& mediaIndex = customBoxartByName[modeIndex];
	for (const auto& key : {fileKey, nameKey, gameNameKey})
	{
		if (key.empty()) continue;
		const auto it = mediaIndex.find(key);
		if (it == mediaIndex.end()) continue;
		if (!verifyFile) return it->second;
		const std::string path = it->second;
		// Android document URIs require a storage-provider query, which may block.
		// A concurrent index rebuild may replace this entry during the query.
		guard.unlock();
		const bool exists = isContentUri(path) ? hostfs::storage().exists(path) : file_exists(path);
		guard.lock();
		const auto current = mediaIndex.find(key);
		if (current == mediaIndex.end() || current->second != path) continue;
		if (exists) return path;
		mediaIndex.erase(current);
	}
	return {};
}

Boxart::DownloadProgress Boxart::downloadProgress()
{
	std::lock_guard<std::mutex> guard(mutex);
	DownloadProgress result;
	for (const auto& entry : games)
		if (!entry.second.arcade && entry.second.busy)
		{
			++result.games;
			if (entry.second.requestedMedia & screenscraper::coverMedia)
				++result.covers;
		}
	return result;
}

bool Boxart::takeScreenScraperWork(GameBoxart& item, u64 generation, int provider)
{
	std::unique_lock<std::mutex> lock(mutex);
	while (screenGeneration == generation)
	{
		toFetch.erase(std::remove_if(toFetch.begin(), toFetch.end(), [this](const auto& queued) {
			return !isCurrentWork(queued);
		}), toFetch.end());
		bool primaryPending = mediaBatchPending || physicalWorking;
		bool launchboxPending = false;
		bool coversPending = mediaBatchPending;
		for (const auto& entry : games)
		{
			const auto& game = entry.second;
			if (!game.busy || game.arcade) continue;
			const int next = ArtworkAdapter::nextProvider(game, game.requestedMedia);
			primaryPending |= next == 1;
			launchboxPending |= next == 2;
			if (next == 1 && (ArtworkAdapter::stageMedia(game, 1, game.requestedMedia) & artwork::coverMedia))
				coversPending = true;
		}
		// No fallback starts while an earlier provider, local header scan or UI
		// inventory is outstanding anywhere in the batch. Paused is not complete.
		if (provider != 1 && (primaryPending || (provider == 0 && launchboxPending))) return false;
		const auto next = std::find_if(toFetch.begin(), toFetch.end(), [&](const auto& queued) {
			if (queued.arcade || queued.offlineArtState == OfflineArtState::Pending) return false;
			const auto& current = games.at(queued.sourceKey());
			if (ArtworkAdapter::nextProvider(current, current.requestedMedia) != provider) return false;
			return provider != 1 || !coversPending
				|| (ArtworkAdapter::stageMedia(current, 1, current.requestedMedia) & artwork::coverMedia);
		});
		if (next != toFetch.end())
		{
			item = std::move(*next);
			toFetch.erase(next);
			const auto& current = games.at(item.sourceKey());
			item.requestedMedia = ArtworkAdapter::stageMedia(current, provider, current.requestedMedia);
			if (provider == 1 && coversPending)
				item.requestedMedia &= artwork::coverMedia | artwork::metadataMedia;
			++activeScreenJobs;
			return true;
		}
		if (provider != 1 || (!primaryPending && !activeScreenJobs)) return false;
		artworkWake.wait(lock);
	}
	return false;
}

void Boxart::runScreenScraperQueue(std::shared_ptr<screenscraper::Session> session, u64 generation,
		const std::string& directory, std::unique_ptr<Scraper> launchbox, std::unique_ptr<Scraper> tgdb)
{
	ScreenScraper primary(session);
	if (!primary.initialize(directory))
	{
		session->pause("ScreenScraper cannot open its artwork cache. Retrying after one minute.");
		return;
	}
	bool launchboxInitialized = false, tgdbInitialized = false;
	const auto finish = [&](GameBoxart& item) {
		std::lock_guard<std::mutex> lock(mutex);
		--activeScreenJobs;
		completeArtworkWork(item, true, 1);
	};
	while (screenGeneration == generation)
	{
		activeProvider = 1;
		std::vector<std::future<void>> workers;
		for (int i = 0; i < session->status().maxThreads; ++i)
			workers.push_back(std::async(std::launch::async, [&, this] {
				ThreadName name("BoxArt-ScreenScraper");
				while (screenGeneration == generation)
				{
					GameBoxart item;
					if (!takeScreenScraperWork(item, generation)) return;
					while (!session->ready())
					{
						if (screenGeneration != generation || !session->status().connected) { finish(item); return; }
						std::unique_lock<std::mutex> lock(mutex);
						artworkWake.wait_for(lock, std::chrono::milliseconds(100));
					}
					try { primary.scrape(item); }
					catch (const std::exception& error) { INFO_LOG(COMMON, "Artwork scraper: %s", error.what()); }
					catch (...) { session->pause("ScreenScraper download failed. Retrying after one minute."); }
					finish(item);
				}
			}));
		for (auto& worker : workers)
			while (worker.wait_for(std::chrono::seconds(1)) != std::future_status::ready) saveDatabase(true);
		for (auto& worker : workers) worker.get();
		if (screenGeneration != generation || !session->status().connected) break;
		// Fallback catalogs are lazy: a complete ScreenScraper result never opens
		// LaunchBox's catalog or makes a TGDB request. Each phase drains completely.
		for (int provider : {2, 0})
		{
			GameBoxart item;
			while ((provider != 0 || !theGamesDbAuthorizationRejected()) && takeScreenScraperWork(item, generation, provider))
			{
				activeProvider = provider;
				auto& fallback = provider == 2 ? launchbox : tgdb;
				auto& initialized = provider == 2 ? launchboxInitialized : tgdbInitialized;
				try
				{
					if (!fallback)
					{
						if (provider == 2)
							fallback = std::make_unique<LaunchBox>();
						else
							fallback = std::make_unique<TheGamesDb>(TheGamesDb::Transport{}, tgdbAuthorization);
					}
					if (!initialized)
					{
						if (!fallback->initialize(directory)) throw std::runtime_error("Cannot open fallback artwork cache.");
						initialized = true;
					}
					if (provider == 2) fallback->beginBulk();
					while (!fallback->ready() && screenGeneration == generation
							&& (provider != 0 || !theGamesDbAuthorizationRejected()))
					{
						std::unique_lock<std::mutex> lock(mutex);
						artworkWake.wait_for(lock, std::chrono::milliseconds(100));
					}
					if (screenGeneration == generation && (provider != 0 || !theGamesDbAuthorizationRejected()))
					{
						const GameBoxart before = item;
						// Retain metadata priority even after a partial/failed fallback.
						auto restore = [&] {
							if ((before.screenScraperId || (provider == 0 && before.launchboxId)) && !before.name.empty()) item.name = before.name;
							for (auto field : {&GameBoxart::releaseDate, &GameBoxart::overview, &GameBoxart::developer,
									&GameBoxart::publisher, &GameBoxart::genre, &GameBoxart::players})
								if (!(before.*field).empty()) item.*field = before.*field;
						};
						try { fallback->scrape(item); } catch (...) { restore(); throw; }
						restore();
					}
				}
				catch (const std::exception& error)
				{
					INFO_LOG(COMMON, "Artwork fallback: %s", error.what());
					finish(item);
					saveDatabase();
					if (provider == 0 && theGamesDbAuthorizationRejected())
						break;
					// Retain the provider object and its backoff after transient failures.
					// A failed cache initialization also receives a bounded retry delay.
					std::unique_lock<std::mutex> lock(mutex);
					artworkWake.wait_for(lock, std::chrono::seconds(60), [&] { return screenGeneration != generation; });
					continue;
				}
				finish(item);
			}
			if (provider == 2 && launchbox && launchboxInitialized)
			{
				bool drained = false;
				{
					std::lock_guard<std::mutex> lock(mutex);
					drained = toFetch.empty() && !mediaBatchPending && !physicalWorking && !activeScreenJobs;
					for (const auto& entry : games)
						if (entry.second.busy && !entry.second.arcade
								&& ArtworkAdapter::nextProvider(entry.second, entry.second.requestedMedia) >= 1)
							drained = false;
				}
				if (drained)
				{
					try { launchbox->endBulk(); }
					catch (const std::exception& error) { INFO_LOG(COMMON, "Artwork fallback cache flush: %s", error.what()); }
				}
			}
		}
		saveDatabase();
		std::unique_lock<std::mutex> lock(mutex);
		if (!mediaBatchPending && !physicalWorking && !std::any_of(toFetch.begin(), toFetch.end(),
				[](const auto& item) { return !item.arcade; })) break;
		if (theGamesDbAuthorizationRejected())
		{
			// Leave TGDB-only slots queued while allowing earlier stages to process new work.
			activeProvider = -1;
			artworkWake.wait(lock, [&] {
				return screenGeneration != generation || mediaBatchPending || physicalWorking
					|| std::any_of(toFetch.begin(), toFetch.end(), [&](const GameBoxart& queued) {
						if (queued.arcade || queued.offlineArtState == OfflineArtState::Pending || !isCurrentWork(queued))
							return false;
						const auto& current = games.at(queued.sourceKey());
						return ArtworkAdapter::nextProvider(current, current.requestedMedia) > 0;
					});
			});
		}
	}
	activeProvider = -1;
	saveDatabase();
}

void Boxart::fetchBoxart()
{
	if (cacheRefreshPending.load())
	{
		pollCacheRefresh();
		if (cacheRefreshPending.load())
			return;
	}
	// Snapshot UI-owned configuration before launching either worker.
	const bool wantOnline = shouldFetchOnline();
	const int selectedProvider = config::ArtworkProvider.get();
 const bool useScreenScraper = selectedProvider == 1;
	const bool allowOnline = config::FetchBoxart
		&& config::BoxartSourceMode.get() != static_cast<int>(BoxartSourceMode::PhysicalMediaOnly);
	const auto screenSession = useScreenScraper && allowOnline ? screenscraper::currentSession() : nullptr;
	// Keep Dreamcast requests pending even before application access is provisioned.
	// Otherwise the legacy worker discards them and each inventory poll queues them again.
	const bool retainOnlineWork = useScreenScraper && allowOnline;
	if (screenSessionSnapshot != screenSession)
	{
		screenSessionSnapshot = screenSession;
		std::lock_guard<std::mutex> guard(mutex);
		if (screenSession && screenSession != lastScreenSession.lock())
		{
			lastScreenSession = screenSession;
			tgdbAuthorization->reset();
		}
		++screenGeneration;
		artworkWake.notify_all();
	}
	if (screenFetching.valid() && screenFetching.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
	{
		try { screenFetching.get(); }
		catch (...) { ERROR_LOG(COMMON, "ScreenScraper queue worker failed"); }
	}
	if (physicalFetching.valid() && physicalFetching.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
	{
		try {
			physicalFetching.get();
		} catch (const std::exception& e) {
			ERROR_LOG(COMMON, "Physical boxart scraper thread exception: %s", e.what());
		} catch (...) {
			ERROR_LOG(COMMON, "Physical boxart scraper thread unknown exception");
		}
	}
	if (onlineFetching.valid() && onlineFetching.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
	{
		try {
			onlineFetching.get();
		} catch (const std::exception& e) {
			ERROR_LOG(COMMON, "Online boxart scraper thread exception: %s", e.what());
		} catch (...) {
			ERROR_LOG(COMMON, "Online boxart scraper thread unknown exception");
		}
	}

	if (!physicalFetching.valid())
	{
		bool hasPhysicalBoxart = false;
		{
			std::lock_guard<std::mutex> guard(mutex);
			for (const GameBoxart& item : toFetch)
				if (item.offlineArtState == OfflineArtState::Pending)
				{
					hasPhysicalBoxart = true;
					break;
				}
		}
		if (hasPhysicalBoxart)
		{
			{
				std::lock_guard<std::mutex> guard(mutex);
				physicalWorking = true;
			}
			physicalFetching = std::async(std::launch::async, [this, wantOnline, allowOnline, retainOnlineWork, selectedProvider]() {
				ThreadName _("BoxArt-physical");
				try {
					while (true)
					{
						std::vector<GameBoxart> physicalBoxart;
						{
							std::lock_guard<std::mutex> guard(mutex);
							// Keep toFetch as a vector for online front-batching, but compact it
							// once here instead of erasing physical items one by one.
							std::vector<GameBoxart> remaining;
							remaining.reserve(toFetch.size());
							for (GameBoxart& item : toFetch)
							{
								if (item.offlineArtState == OfflineArtState::Pending && physicalBoxart.size() < kPhysicalBoxartBatchSize)
								{
									physicalBoxart.push_back(std::move(item));
								}
								else
								{
									remaining.push_back(std::move(item));
								}
							}
							toFetch = std::move(remaining);
						}
						if (physicalBoxart.empty())
							break;

						DEBUG_LOG(COMMON, "Scraping physical boxart for %d games", (int)physicalBoxart.size());
						scrapePhysicalBoxart(physicalBoxart, getSaveDirectory(), [&](GameBoxart& item) {
							std::lock_guard<std::mutex> guard(mutex);
							completeArtworkWork(item, wantOnline || retainOnlineWork || (allowOnline && item.arcade), selectedProvider);
						});
						saveDatabase(true);
					}
					saveDatabase();
				} catch (...) {
					std::lock_guard<std::mutex> guard(mutex);
					physicalWorking = false;
					artworkWake.notify_all();
					throw;
				}
				std::lock_guard<std::mutex> guard(mutex);
				physicalWorking = false;
				artworkWake.notify_all();
			});
		}
	}

	if (retainOnlineWork && wantOnline && !screenFetching.valid())
	{
		std::lock_guard<std::mutex> guard(mutex);
		if (physicalWorking || std::any_of(toFetch.begin(), toFetch.end(), [](const GameBoxart& item) { return !item.arcade; }))
			screenFetching = std::async(std::launch::async, &Boxart::runScreenScraperQueue, this,
				screenSession, screenGeneration.load(), getSaveDirectory(), nullptr, nullptr);
	}
	if (onlineFetching.valid())
		return;
	const bool tgdbPaused = allowOnline && selectedProvider == 0 && theGamesDbAuthorizationRejected();
	if (allowOnline && !useScreenScraper && !tgdbPaused && scraper && scraperProvider == selectedProvider && !scraper->ready()) return;
	const bool launchBoxOnly = allowOnline && selectedProvider == 2 && scraperProvider == 2
			&& scraper && !scraper->fallbackReady();
	// Backoff and daily-limit pauses retain the rest of a manually queued library.
	// Disabling downloads or signing out still releases queued work normally.
	std::vector<GameBoxart> boxart;
	{
		std::lock_guard<std::mutex> guard(mutex);
		if (toFetch.empty())
			return;
		// Legacy/arcade work is independent of the streaming Dreamcast queue.
		const auto eligibleItem = [&](const GameBoxart& item) {
			if (item.offlineArtState == OfflineArtState::Pending || (retainOnlineWork && !item.arcade))
				return false;
			if (launchBoxOnly)
			{
				// A manual request can add LaunchBox work to an item parked for TGDB.
				const auto& current = games.at(item.sourceKey());
				return LaunchBox::needsMedia(current, current.requestedMedia ? current.requestedMedia : artwork::coverMedia);
			}
			return !tgdbPaused || ArcadeScraper::needsCover(item);
		};
		if (std::none_of(toFetch.begin(), toFetch.end(), eligibleItem)) return;
		const auto end = std::stable_partition(toFetch.begin(), toFetch.end(), eligibleItem);
		const size_t eligible = static_cast<size_t>(end - toFetch.begin());
		if (!eligible)
			return;
		size_t size = std::min(eligible, kOnlineBoxartBatchSize);
		boxart = std::vector<GameBoxart>(toFetch.begin(), toFetch.begin() + size);
		for (auto& item : boxart)
			item.requestedMedia |= games.at(item.sourceKey()).requestedMedia;
		toFetch.erase(toFetch.begin(), toFetch.begin() + size);
	}
	const int provider = selectedProvider;
	onlineFetching = std::async(std::launch::async, [this, provider, wantOnline, allowOnline, useScreenScraper, tgdbPaused, boxart = std::move(boxart)]() mutable {
		ThreadName _("BoxArt-online");
		DEBUG_LOG(COMMON, "Scraping online boxart for %d games", (int)boxart.size());
		if (allowOnline)
		{
			if (!useScreenScraper && !tgdbPaused && (scraper == nullptr || scraperProvider != provider))
			{
				scraperProvider = provider;
				auto tgdb = std::make_unique<TheGamesDb>(TheGamesDb::Transport{}, tgdbAuthorization);
				if (provider == 2)
					scraper = std::make_unique<ArtworkAdapter>(provider, std::make_unique<LaunchBox>(), std::move(tgdb));
				else
					scraper = std::make_unique<ArtworkAdapter>(provider, std::move(tgdb));
				if (!scraper->initialize(getSaveDirectory()))
				{
					ERROR_LOG(COMMON, "Artwork provider initialization failed");
					scraper.reset();
					std::lock_guard<std::mutex> guard(mutex);
					for (const GameBoxart& b : boxart)
						if (isCurrentWork(b))
							toFetch.push_back(b);
					return;
				}
			}
			if (arcadeScraper == nullptr) {
				arcadeScraper = std::make_unique<ArcadeScraper>();
				arcadeScraper->initialize(getSaveDirectory());
			}
			try {
				if (provider == 0 || useScreenScraper) arcadeScraper->scrape(boxart);
				if (!useScreenScraper && !tgdbPaused)
				{
					scraper->beginBulk();
					scraper->scrape(boxart);
				}
				{
					std::lock_guard<std::mutex> guard(mutex);
					for (GameBoxart& b : boxart)
					{
						b.scrapedProvider = useScreenScraper ? 0 : provider;
						const bool queueOnline = wantOnline || (b.arcade && allowOnline);
						completeArtworkWork(b, queueOnline, provider);
					}
				}
			} catch (const std::exception& e) {
				if (*e.what() != '\0')
					INFO_LOG(COMMON, "Artwork scraper error: %s", e.what());
				{
					// Preserve partial media and requests added while this batch was running.
					std::lock_guard<std::mutex> guard(mutex);
					for (GameBoxart& b : boxart)
						completeArtworkWork(b, true, provider);
				}
			}
		}
		else
		{
			std::lock_guard<std::mutex> guard(mutex);
			for (GameBoxart& b : boxart)
				completeArtworkWork(b, false, provider);
		}
		bool drainScraper = false;
		{
			std::lock_guard<std::mutex> guard(mutex);
			drainScraper = scraper && toFetch.empty() && !mediaBatchPending && !physicalWorking;
		}
		if (drainScraper)
		{
			try { scraper->endBulk(); }
			catch (const std::exception& error) { INFO_LOG(COMMON, "Artwork cache flush: %s", error.what()); }
			catch (...) { INFO_LOG(COMMON, "Artwork cache flush failed"); }
		}
		saveDatabase();
	});
}

std::string Boxart::getDatabaseDirectory() const
{
	const std::string artworkDir = getSaveDirectory();
	if (!isContentUri(artworkDir) && isWritableFilesystemDirectory(artworkDir))
		return artworkDir;

	// SAF and read-only artwork folders cannot provide atomic metadata writes. Keep
	// metadata in Hollycast's writable data area, keyed by the selected media root.
	const std::string boxartDir = get_writable_data_path("boxart/");
	if (!ensureFilesystemDirectory(boxartDir))
		return {};
	const std::string databaseRoot = appendFilesystemPath(boxartDir, "databases");
	if (!ensureFilesystemDirectory(databaseRoot))
		return {};
	const std::string databaseDir = appendFilesystemPath(databaseRoot, stableDatabaseKey(artworkDir));
	return ensureFilesystemDirectory(databaseDir) ? databaseDir : std::string{};
}

void Boxart::markDatabaseDirty()
{
	// All callers hold mutex. The generation protects changes made while a save is writing.
	databaseDirty = true;
	++databaseGeneration;
}

void Boxart::saveDatabase(bool checkpoint)
{
	std::lock_guard<std::mutex> writeGuard(databaseWriteMutex);
	// A large inventory can complete many small batches per second. Checkpoint
	// progress without serializing/fsyncing the whole database for each batch;
	// worker completion, refresh and shutdown always perform an unthrottled save.
	if (checkpoint && std::chrono::steady_clock::now() - lastDatabaseSave < std::chrono::seconds(2))
		return;
	std::vector<GameBoxart> snapshot;
	u64 savedGeneration = 0;
	const std::string artworkDir = getSaveDirectory();
	{
		std::lock_guard<std::mutex> guard(mutex);
		if (!databaseDirty)
			return;
		savedGeneration = databaseGeneration;
		snapshot.reserve(games.size());
		for (const auto& game : games)
			if (game.second.scraped || game.second.offlineArtState != OfflineArtState::Pending || game.second.isValid())
				snapshot.push_back(game.second);
	}

	const std::string databaseDir = getDatabaseDirectory();
	if (databaseDir.empty())
	{
		WARN_LOG(COMMON, "Can't save boxart database: no writable metadata directory for %s", artworkDir.c_str());
		return;
	}
	const std::string databasePath = appendFilesystemPath(databaseDir, DB_NAME);
	json array;
	for (const GameBoxart& game : snapshot)
		array.push_back(game.to_json(artworkDir));
	const std::string serialized = array.dump(4, ' ', false, json::error_handler_t::replace);

	if (!writeFileAtomically(databasePath, serialized))
	{
		WARN_LOG(COMMON, "Can't save boxart database to %s: error %d", databasePath.c_str(), errno);
		return;
	}

	lastDatabaseSave = std::chrono::steady_clock::now();
	std::lock_guard<std::mutex> guard(mutex);
	if (databaseGeneration == savedGeneration)
		databaseDirty = false;
}

void Boxart::recoverDatabases(const std::string& databaseDir, const std::string& artworkDir)
{
	const auto recoveryStarted = std::chrono::steady_clock::now();
	const auto recordRecoveryElapsed = [this, recoveryStarted]() {
		recoveryElapsed = std::chrono::steady_clock::now() - recoveryStarted;
	};
	std::vector<std::string> databasePaths;
	try {
		hostfs::DirectoryTree tree(databaseDir);
		++recoveryDirectoryScans;
		for (auto it = tree.begin(); it != tree.end(); ++it)
		{
			const hostfs::FileInfo& entry = *it;
			if (entry.isDirectory)
				continue;
			if (entry.name == DB_NAME)
			{
				databasePaths.push_back(entry.path);
			}
		}
	} catch (const std::exception& e) {
		WARN_LOG(COMMON, "Boxart database recovery scan failed: %s", e.what());
		recordRecoveryElapsed();
		return;
	}

	if (databasePaths.size() <= 1)
	{
		recordRecoveryElapsed();
		return;
	}

	std::unordered_map<std::string, std::string> imagePathsByName;
	try {
		hostfs::DirectoryTree artworkTree(artworkDir);
		++recoveryDirectoryScans;
		++recoveryImageIndexBuilds;
		for (auto it = artworkTree.begin(); it != artworkTree.end(); ++it)
		{
			const hostfs::FileInfo& entry = *it;
			if (!entry.isDirectory && isSupportedBoxartExtension(get_file_extension(entry.name)))
			{
				imagePathsByName.emplace(normalizePath(entry.name), entry.path);
				imagePathsByName.emplace(normalizePath(removeCopySuffix(entry.name)), entry.path);
			}
		}
	} catch (const std::exception& e) {
		WARN_LOG(COMMON, "Boxart database recovery scan failed: %s", e.what());
		recordRecoveryElapsed();
		return;
	}

	const std::string mainDbPath = appendFilesystemPath(databaseDir, DB_NAME);
	std::unordered_map<std::string, GameBoxart> mergedGames;
	for (const std::string& dbPath : databasePaths)
	{
		std::string contents;
		if (!readStorageFile(dbPath, contents))
			continue;

		try {
			json v = json::parse(contents);
			if (!v.is_array())
				continue;
			const std::string dbDir = parentPath(dbPath);
			for (const auto& o : v)
			{
				GameBoxart candidate(o, dbDir);
				if (candidate.fileName.empty() && candidate.name.empty())
					continue;

				if (!candidate.boxartPath.empty() && !file_exists(candidate.boxartPath))
				{
					const std::string imageName = normalizePath(removeCopySuffix(fileNameFromPath(candidate.boxartPath)));
					auto imageIt = imagePathsByName.find(imageName);
					if (imageIt != imagePathsByName.end())
						candidate.boxartPath = imageIt->second;
				}
				const std::string key = candidate.sourceKey();
				auto existing = mergedGames.find(key);
				if (existing == mergedGames.end() || boxartMergeScore(candidate) > boxartMergeScore(existing->second))
					mergedGames[key] = candidate;
			}
		} catch (const json::exception& e) {
			WARN_LOG(COMMON, "Skipping corrupt boxart database %s: %s", dbPath.c_str(), e.what());
		}
	}

	if (mergedGames.empty())
	{
		recordRecoveryElapsed();
		return;
	}

	json array;
	for (const auto& game : mergedGames)
		array.push_back(game.second.to_json(artworkDir));

	if (!writeFileAtomically(mainDbPath, array.dump(4, ' ', false, json::error_handler_t::replace)))
	{
		WARN_LOG(COMMON, "Can't write recovered boxart database to %s: error %d", mainDbPath.c_str(), errno);
		recordRecoveryElapsed();
		return;
	}

	INFO_LOG(COMMON, "Recovered %d games from %d boxart databases without deleting source files", (int)mergedGames.size(), (int)databasePaths.size());
	recordRecoveryElapsed();
}

void Boxart::loadDatabase()
{
	{
		std::lock_guard<std::mutex> guard(mutex);
		if (databaseLoaded)
			return;
		databaseLoaded = true;
		databaseDirty = false;
		++databaseGeneration;
	}

	const std::string artworkDir = getSaveDirectory();
	loadLibraryPlaytimeDatabase();
	const std::string databaseDir = getDatabaseDirectory();
	if (databaseDir.empty())
	{
		WARN_LOG(COMMON, "Can't load boxart database: no writable metadata directory for %s", artworkDir.c_str());
		refreshCustomBoxartIndex(false);
		return;
	}
	if (databaseDir == artworkDir)
		recoverDatabases(databaseDir, artworkDir);

	std::string contents;
	std::string databasePath = appendFilesystemPath(databaseDir, DB_NAME);
	bool loadedLegacyDatabase = false;
	if (!readStorageFile(databasePath, contents) && databaseDir != artworkDir)
	{
		try {
			const std::string legacyPath = isContentUri(artworkDir)
				? hostfs::storage().getSubPath(artworkDir, DB_NAME)
				: appendFilesystemPath(artworkDir, DB_NAME);
			loadedLegacyDatabase = readStorageFile(legacyPath, contents);
		} catch (const hostfs::StorageException&) {
		}
	}
	if (contents.empty())
	{
		refreshCustomBoxartIndex(false);
		return;
	}

	DEBUG_LOG(COMMON, "Loading boxart database from %s", databasePath.c_str());
	try {
		std::vector<GameBoxart> loadedGames;
		json v = json::parse(contents);
		for (const auto& o : v)
			loadedGames.emplace_back(o, artworkDir);
		std::lock_guard<std::mutex> guard(mutex);
		for (GameBoxart& game : loadedGames)
		{
			game.workRevision = ++nextWorkRevision;
			games[game.sourceKey()] = std::move(game);
		}
		// Another reader may have observed the empty cache while the JSON was loading.
		if (!loadedGames.empty())
			++databaseGeneration;
		if (loadedLegacyDatabase)
			markDatabaseDirty();
	} catch (const json::exception& e) {
		WARN_LOG(COMMON, "Corrupted database file: %s", e.what());
	}
	reviewDatabaseArtwork();
	refreshCustomBoxartIndex(false);
}

std::optional<u64> Boxart::getLibraryPlaytime(const GameBoxart& game)
{
	const std::string gameId = !game.arcade && !game.uniqueId.empty()
			? normalizeLibraryGameId(game.uniqueId) : gameIdFromFilename(game.fileName);
	if (gameId.empty())
		return std::nullopt;
	std::lock_guard<std::mutex> guard(playtimeMutex);
	const auto it = libraryPlaytimeByGameId.find(gameId);
	return it == libraryPlaytimeByGameId.end() ? std::nullopt : std::optional<u64>(it->second);
}

void Boxart::loadLibraryPlaytimeDatabase()
{
	std::lock_guard<std::mutex> sessionGuard(playtimeMutex);
	if (playtimeLoaded)
		return;
	playtimeLoaded = true;
	std::unordered_map<std::string, u64> loadedPlaytimes;
	// Use the same writable metadata fallback as artwork for SAF/read-only roots.
	const std::string directory = getDatabaseDirectory();
	playtimeDatabasePath = directory.empty() ? std::string{} : getLibraryPlaytimeDatabasePath(directory);
	const std::string& databasePath = playtimeDatabasePath;
	if (databasePath.empty())
	{
		playtimeWritable = false;
		std::lock_guard<std::mutex> guard(mutex);
		libraryPlaytimeByGameId.clear();
		return;
	}

	try {
		const hostfs::FileInfo info = hostfs::storage().getFileInfo(databasePath);
		if (info.isDirectory || info.size > kLibraryPlaytimeDatabaseMaxSize)
		{
			playtimeWritable = false;
			WARN_LOG(COMMON, "Ignoring Library play-time database %s: invalid file type or size", databasePath.c_str());
			std::lock_guard<std::mutex> guard(mutex);
			libraryPlaytimeByGameId.clear();
			return;
		}
	} catch (const hostfs::StorageException&) {
		std::lock_guard<std::mutex> guard(mutex);
		libraryPlaytimeByGameId.clear();
		return;
	}

	std::string contents;
	if (!readStorageFile(databasePath, contents, kLibraryPlaytimeDatabaseMaxSize))
	{
		playtimeWritable = false;
		WARN_LOG(COMMON, "Can't read Library play-time database %s", databasePath.c_str());
		std::lock_guard<std::mutex> guard(mutex);
		libraryPlaytimeByGameId.clear();
		return;
	}

	try {
		const json root = json::parse(contents);
		if (!root.is_object() || root.value("version", 0) != 1 || !root.contains("games") || !root["games"].is_object())
			throw json::type_error::create(302, "expected a version 1 Library play-time database", &root);
		const json& games = root["games"];
		if (games.size() > kLibraryPlaytimeDatabaseMaxEntries)
			throw json::out_of_range::create(408, "too many Library play-time entries", &games);

		size_t invalidEntries = 0;
		for (auto it = games.begin(); it != games.end(); ++it)
		{
			const std::string gameId = normalizeLibraryGameId(it.key());
			const json& entry = it.value();
			auto seconds = entry.is_object() ? entry.find("seconds") : entry.end();
			if (gameId.empty() || gameId.size() > 1024 || seconds == entry.end()
					|| (!seconds->is_number_unsigned()
							&& (!seconds->is_number_integer() || seconds->get<s64>() < 0)))
			{
				++invalidEntries;
				continue;
			}
			loadedPlaytimes.emplace(gameId, seconds->get<u64>());
		}
		if (invalidEntries != 0)
			WARN_LOG(COMMON, "Ignored %d invalid Library play-time entries in %s", (int)invalidEntries, databasePath.c_str());
	} catch (const json::exception& e) {
		WARN_LOG(COMMON, "Ignoring invalid Library play-time database %s: %s", databasePath.c_str(), e.what());
		// Preserve the original file for recovery rather than overwriting it.
		playtimeWritable = false;
		loadedPlaytimes.clear();
	}

	std::lock_guard<std::mutex> guard(mutex);
	libraryPlaytimeByGameId = std::move(loadedPlaytimes);
	++playtimeGeneration;
}

void Boxart::refreshLibraryPlaytimeDatabase()
{
	loadLibraryPlaytimeDatabase();
}

void Boxart::startPlaytime(const std::string& gameId, const std::string& gamePath)
{
	checkpointPlaytime(true);
	loadLibraryPlaytimeDatabase();
	std::lock_guard<std::mutex> guard(playtimeMutex);
	// Terminate is broadcast after settings.content is cleared. Retain the ID
	// here so shutdown never attributes the final interval to another title.
	playtimeGameId = normalizeLibraryGameId(gameId);
	// Arcade archives have no product ID in the artwork metadata. Use the
	// storage display name, which also works for Android content URIs.
	if (playtimeGameId.empty() && !gamePath.empty())
	{
		try {
			playtimeGameId = gameIdFromFilename(hostfs::storage().getFileInfo(gamePath).name);
		} catch (const hostfs::StorageException&) {
			WARN_LOG(COMMON, "Cannot identify title for playtime: %s", gamePath.c_str());
		}
	}
	if (gamePath.empty() || playtimeGameId.size() > 1024)
		playtimeGameId.clear();
	playtimeRemainder = {};
}

void Boxart::resumePlaytime()
{
	std::lock_guard<std::mutex> guard(playtimeMutex);
	if (!playtimeRunning && !playtimeGameId.empty())
	{
		playtimeRunning = true;
		playtimeStart = playtimeCheckpoint = std::chrono::steady_clock::now();
	}
}

void Boxart::checkpointPlaytime(bool isPaused)
{
	std::lock_guard<std::mutex> sessionGuard(playtimeMutex);
	const auto now = std::chrono::steady_clock::now();
	if (!isPaused && (!playtimeRunning || now - playtimeCheckpoint < std::chrono::seconds(30)))
		return;
	playtimeCheckpoint = now;
	if (playtimeWrite.valid())
	{
		// Periodic disk I/O never stalls emulation. Pause/shutdown must join it
		// before replacing the same file with the final session total.
		if (!isPaused && playtimeWrite.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
			return;
		if (!playtimeWrite.get())
			playtimeDirty = true;
	}
	if (playtimeRunning)
	{
		const auto elapsed = now - playtimeStart + playtimeRemainder;
		const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(elapsed);
		playtimeRemainder = elapsed - seconds;
		playtimeStart = now;
		std::lock_guard<std::mutex> guard(mutex);
		u64& total = libraryPlaytimeByGameId[playtimeGameId];
		total += std::min<u64>(seconds.count(), std::numeric_limits<u64>::max() - total);
		++playtimeGeneration;
		playtimeDirty = true;
	}
	if (isPaused)
		playtimeRunning = false;
	if (!playtimeDirty || !playtimeWritable)
		return;
	json entries = json::object();
	{
		std::lock_guard<std::mutex> guard(mutex);
		for (const auto& entry : libraryPlaytimeByGameId)
			entries[entry.first] = {{"seconds", entry.second}};
	}
	const std::string contents = json{{"version", 1}, {"games", entries}}.dump();
	const std::string path = playtimeDatabasePath;
	auto write = [path, contents]() {
		try {
			if (writeFileAtomically(path, contents))
				return true;
		} catch (const std::exception& e) {
			WARN_LOG(COMMON, "Playtime save failed: %s", e.what());
		}
		WARN_LOG(COMMON, "Unable to save Library playtime to %s", path.c_str());
		return false;
	};
	if (isPaused)
		playtimeDirty = !write();
	else
	{
		playtimeWrite = std::async(std::launch::async, std::move(write));
		playtimeDirty = false;
	}
}

void Boxart::reviewDatabaseArtwork()
{
	struct ArtworkReview
	{
		std::string key, gamePath, boxartPath;
		u64 workRevision;
		bool scraped, usableImage;
	};
	std::vector<ArtworkReview> review;
	{
		std::lock_guard<std::mutex> guard(mutex);
		review.reserve(games.size());
		for (const auto& game : games)
			if (!game.second.boxartPath.empty() || game.second.scraped
				|| (game.second.arcade && !game.second.boxartUrl.empty()))
				review.push_back({game.first, game.second.gamePath, game.second.boxartPath,
					game.second.workRevision, game.second.scraped, true});
	}

	// File-system metadata checks must never hold the library lookup mutex.
	for (ArtworkReview& entry : review)
		entry.usableImage = !entry.boxartPath.empty()
			&& isSupportedBoxartExtension(get_file_extension(entry.boxartPath)) && file_exists(entry.boxartPath);

	std::lock_guard<std::mutex> guard(mutex);
	for (const ArtworkReview& entry : review)
	{
		auto current = games.find(entry.key);
		if (current == games.end() || current->second.workRevision != entry.workRevision
				|| current->second.boxartPath != entry.boxartPath || current->second.scraped != entry.scraped)
			continue;
		GameBoxart& game = current->second;
		if (entry.usableImage)
			continue;
		bool changed = false;
		if (game.arcade && !game.boxartUrl.empty())
		{
			game.boxartUrl.clear();
			changed = true;
		}
		if (!game.boxartPath.empty())
		{
			game.boxartPath.clear();
			if (game.offlineArtState == OfflineArtState::Complete)
				game.offlineArtState = OfflineArtState::Pending;
			if (!game.boxartUrl.empty())
				game.scraped = false;
			changed = true;
		}
		// Arcade TGDB uses scraped for completed searches, including a cover miss.
		const bool checkedArcadeCover = hasCheckedArcadeTgdbMiss(game);
		if (game.scraped != checkedArcadeCover)
		{
			game.scraped = checkedArcadeCover;
			game.busy = false;
			changed = true;
		}
		if (changed)
		{
			markDatabaseDirty();
			markArtworkChanged(game.gamePath);
		}
	}
}

void Boxart::refreshCache()
{
	{
		std::lock_guard<std::mutex> guard(mutex);
		++cacheRefreshRequestGeneration;
		cacheRefreshRetryAfter = {};
		if (!cacheRefreshPending.load())
		{
			cacheRefreshPending = true;
			++screenGeneration;
			customIndexShuttingDown = true;
			++customIndexGeneration;
			toFetch.clear();
			artworkWake.notify_all();
		}
	}
	pollCacheRefresh(true);
}

// Only the UI thread owns cacheRefreshFetching and the scraper futures. The
// refresh worker drains them off-thread; this method reaps it before releasing
// requests that the library UI deferred while the reset was pending.
void Boxart::pollCacheRefresh(bool explicitRequest)
{
	if (!cacheRefreshPending.load())
		return;
	bool workerFailed = false;
	if (cacheRefreshFetching.valid())
	{
		if (cacheRefreshFetching.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
			return;
		try {
			workerFailed = !cacheRefreshFetching.get();
		} catch (const std::exception& e) {
			ERROR_LOG(COMMON, "Artwork cache refresh failed: %s", e.what());
			workerFailed = true;
		} catch (...) {
			ERROR_LOG(COMMON, "Artwork cache refresh failed");
			workerFailed = true;
		}
	}

	bool complete = false;
	{
		std::lock_guard<std::mutex> guard(mutex);
		if (cacheRefreshCompletedGeneration >= cacheRefreshRequestGeneration)
		{
			cacheRefreshPending = false;
			customIndexShuttingDown = false;
			customIndexState = CustomIndexState::NotRequested;
			cacheRefreshRetryAfter = {};
			complete = true;
		}
		else if (workerFailed && !explicitRequest)
		{
			cacheRefreshRetryAfter = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			return;
		}
		else if (std::chrono::steady_clock::now() < cacheRefreshRetryAfter)
			return;
	}
	if (complete)
	{
		refreshCustomBoxartIndex(true);
		return;
	}
	if (!cacheRefreshFetching.valid())
	{
		try {
			{
				std::lock_guard<std::mutex> guard(mutex);
				cacheRefreshRetryAfter = {};
			}
			cacheRefreshFetching = std::async(std::launch::async, &Boxart::runCacheRefresh, this);
		} catch (const std::exception& e) {
			ERROR_LOG(COMMON, "Cannot start artwork cache refresh: %s", e.what());
			std::lock_guard<std::mutex> guard(mutex);
			cacheRefreshRetryAfter = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		} catch (...) {
			ERROR_LOG(COMMON, "Cannot start artwork cache refresh");
			std::lock_guard<std::mutex> guard(mutex);
			cacheRefreshRetryAfter = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		}
	}
}

bool Boxart::runCacheRefresh()
{
	bool workersDrained = false;
	u64 drainedRequestGeneration = 0;
	const auto drain = [](std::future<void>& worker, const char *name) {
		if (!worker.valid())
			return;
		try {
			worker.get();
		} catch (const std::exception& e) {
			ERROR_LOG(COMMON, "%s worker failed during artwork refresh: %s", name, e.what());
		} catch (...) {
			ERROR_LOG(COMMON, "%s worker failed during artwork refresh", name);
		}
	};
	try {
		while (true)
		{
			u64 requestGeneration;
			{
				std::lock_guard<std::mutex> guard(mutex);
				requestGeneration = cacheRefreshRequestGeneration;
				customIndexShuttingDown = true;
				++customIndexGeneration;
			}

			// A full library refresh can outlast an HTTP request, disc scan or custom
			// artwork walk. Keep all waits and database traversal off the UI thread.
			drain(customIndexFetching, "Custom artwork index");
			drain(physicalFetching, "Physical boxart");
			drain(screenFetching, "ScreenScraper");
			drain(onlineFetching, "Online artwork");
			workersDrained = true;
			drainedRequestGeneration = requestGeneration;
			{
				std::lock_guard<std::mutex> guard(mutex);
				for (auto& entry : games)
				{
					GameBoxart& record = entry.second;
					record.workRevision = ++nextWorkRevision;
					record.busy = false;
					record.screenScraperDetails.reset();
					if (record.offlineArtState == OfflineArtState::NoArtwork || record.offlineArtState == OfflineArtState::Failed)
						record.offlineArtState = OfflineArtState::Pending;
				}
				physicalCache.clear();
				toFetch.clear();
				markDatabaseDirty();
			}
			saveDatabase();
			{
				std::lock_guard<std::mutex> guard(mutex);
				games.clear();
				physicalCache.clear();
				toFetch.clear();
				databaseLoaded = false;
				databaseDirty = false;
				++databaseGeneration;
				customIndexLoaded = false;
				customIndexState = CustomIndexState::NotRequested;
				requestedCustomBoxartRoot.clear();
			}
			loadDatabase(); // Also reviews saved image paths outside the queue lock.
			saveDatabase();

			std::lock_guard<std::mutex> guard(mutex);
			if (cacheRefreshRequestGeneration == requestGeneration)
			{
				cacheRefreshCompletedGeneration = requestGeneration;
				markAllArtworkChanged();
				return true;
			}
			// Coalesce repeated refreshes by repeating the disk review once for the
			// newest request before allowing the UI to queue replacement work.
		}
	} catch (const std::exception& e) {
		ERROR_LOG(COMMON, "Artwork cache refresh failed: %s", e.what());
	} catch (...) {
		ERROR_LOG(COMMON, "Artwork cache refresh failed");
	}
	if (workersDrained)
	{
		std::lock_guard<std::mutex> guard(mutex);
		games.clear();
		physicalCache.clear();
		toFetch.clear();
		databaseLoaded = false;
		databaseDirty = false;
		customIndexLoaded = false;
		customIndexState = CustomIndexState::NotRequested;
		requestedCustomBoxartRoot.clear();
		cacheRefreshCompletedGeneration = std::max(cacheRefreshCompletedGeneration, drainedRequestGeneration);
		markAllArtworkChanged();
	}
	return workersDrained;
}

std::string discLabelCachePath(const std::string& saveDirectory, const std::string& gamePath)
{
	// FNV-1a: std::hash may differ between runs, and these files outlive them.
	u64 hash = 0xcbf29ce484222325ull;
	for (const unsigned char c : gamePath)
		hash = (hash ^ c) * 0x100000001b3ull;
	char name[32];
	snprintf(name, sizeof(name), "%016llx", static_cast<unsigned long long>(hash));
	return saveDirectory + "disc-labels/" + name + ".png";
}

static std::string readDiscLabel(const std::string& saveDirectory, const std::string& gamePath)
{
	const std::string path = discLabelCachePath(saveDirectory, gamePath);
	const std::string none = path + ".none";
	if (file_exists(path))
		return path;
	const std::string folder = saveDirectory + "disc-labels";
	if (file_exists(none) || !(file_exists(folder) || make_directory(folder)))
		return {};
	try {
		std::unique_ptr<Disc> disc(OpenDisc(gamePath));
		if (disc == nullptr)
			return {};
		// Only a finished file may take the final name, as its presence means it is complete.
		const std::string partial = path + ".tmp";
		const DiscLabelResult label = saveDiscLabel(*disc, partial);
		if (label == DiscLabelResult::Missing)
		{
			if (FILE *marker = nowide::fopen(none.c_str(), "wb"))
				fclose(marker);
		}
		if (label == DiscLabelResult::Saved && nowide::rename(partial.c_str(), path.c_str()) == 0)
			return path;
	} catch (const std::exception& e) {
		WARN_LOG(COMMON, "Can't read the disc label of %s: %s", gamePath.c_str(), e.what());
	}
	return {};
}

std::string Boxart::getDiscArtPath(const GameMedia& media)
{
	const std::string physical = getCustomMediaPath(media, config::LibraryCoverMediaMode::Physical);
	if (!physical.empty())
		return physical;
	if (media.path.empty() || getGamePlatform(media.fileName) != DC_PLATFORM_DREAMCAST)
		return {};
	std::lock_guard<std::mutex> guard(mutex);
	std::string label;
	if (const auto known = discLabels.find(media.path); known != discLabels.end())
		label = known->second;
	else
	{
		discLabels[media.path];
		discLabelQueue.push_back(media.path);
	}
	// One reader at a time. It stops when the queue runs dry, and the next call restarts it.
	const bool idle = !discLabelFetching.valid() || discLabelFetching.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
	if (idle && !discLabelQueue.empty() && !discLabelsShuttingDown)
	{
		if (discLabelFetching.valid())
			discLabelFetching.get();
		discLabelFetching = std::async(std::launch::async, [this, saveDirectory = getSaveDirectory()] {
			ThreadName _("BoxArt-disc");
			while (true)
			{
				std::string gamePath;
				{
					std::lock_guard<std::mutex> guard(mutex);
					if (discLabelQueue.empty() || discLabelsShuttingDown)
						return;
					gamePath = std::move(discLabelQueue.back());
					discLabelQueue.pop_back();
				}
				const std::string found = readDiscLabel(saveDirectory, gamePath);
				std::lock_guard<std::mutex> guard(mutex);
				discLabels[gamePath] = found;
			}
		});
	}
	return label;
}

void Boxart::term()
{
	{
		std::lock_guard<std::mutex> guard(mutex);
		++screenGeneration;
		artworkWake.notify_all();
	}
	screenscraper::disconnect(); // Release workers waiting for rate limits before joining them.
	if (cacheRefreshFetching.valid())
	{
		try {
			cacheRefreshFetching.get();
		} catch (const std::exception& e) {
			ERROR_LOG(COMMON, "Artwork cache refresh worker failed during shutdown: %s", e.what());
		} catch (...) {
			ERROR_LOG(COMMON, "Artwork cache refresh worker failed during shutdown");
		}
	}
	cacheRefreshPending = false;
	checkpointPlaytime(true);
	{
		std::lock_guard<std::mutex> guard(mutex);
		customIndexShuttingDown = true;
		++customIndexGeneration;
		discLabelsShuttingDown = true;
	}
	if (discLabelFetching.valid())
		discLabelFetching.get();
	if (customIndexFetching.valid())
		customIndexFetching.get();
	if (physicalFetching.valid())
		physicalFetching.get();
	if (onlineFetching.valid())
		onlineFetching.get();
	if (screenFetching.valid())
		screenFetching.get();
	saveDatabase();
}

void Boxart::refreshCustomBoxartIndex(bool force)
{
	if (cacheRefreshPending.load())
		return;
	const std::string root = getCustomBoxartDirectory();

	if (customIndexFetching.valid() && customIndexFetching.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
		customIndexFetching.get();

	bool startWorker = false;
	{
		std::lock_guard<std::mutex> guard(mutex);
		if (customIndexShuttingDown)
			return;

		const bool rootChanged = root != requestedCustomBoxartRoot;
		const bool needsInitialBuild = customIndexState == CustomIndexState::NotRequested;
		if (!rootChanged && !force && !needsInitialBuild)
			return;

		if (rootChanged)
		{
			requestedCustomBoxartRoot = root;
			if (root != customBoxartRoot)
			{
				for (auto& mediaIndex : customBoxartByName)
					mediaIndex.clear();
				legacyFlycastCovers.clear();
				customBoxartRoot = root;
				customIndexLoaded = false;
				physicalCache.clear();
			}
		}
		++customIndexGeneration;
		customIndexState = CustomIndexState::Building;
		startWorker = !customIndexFetching.valid();
	}

	if (startWorker)
		customIndexFetching = std::async(std::launch::async, [this]() { buildCustomBoxartIndex(); });
}

void Boxart::buildCustomBoxartIndex()
{
	while (true)
	{
		std::string root;
		u64 generation;
		{
			std::lock_guard<std::mutex> guard(mutex);
			if (customIndexShuttingDown)
				return;
			root = requestedCustomBoxartRoot;
			generation = customIndexGeneration;
		}

		std::unordered_map<std::string, std::string> newIndex;
		CustomBoxartIndex mediaModeIndexes;
		std::unordered_map<std::string, std::string> legacyCovers;
		bool succeeded = true;
		try {
			if (!root.empty())
			{
				hostfs::storage().getFileInfo(root);
				std::unordered_set<std::string> legacyCoverFiles;
				indexLegacyFlycastCovers(root, DB_NAME, legacyCovers, legacyCoverFiles);
				hostfs::DirectoryTree tree(root);
				for (auto it = tree.begin(); it != tree.end(); ++it)
				{
					const hostfs::FileInfo& entry = *it;
					// Database-owned files must keep their ROM identity instead of
					// being treated as ordinary custom art with a matching image name.
					if (entry.isDirectory || isGeneratedVmuIconPath(root, entry.path)
							|| (!legacyCoverFiles.empty() && legacyCoverFiles.count(legacyFlycastPathKey(entry.path))))
						continue;
					const std::string ext = get_file_extension(entry.name);
					const std::string key = makeBoxartKey(entry.name);
					if (key.empty())
						continue;

					const std::string firstFolder = toLowerString(getParentPath(root, entry.path));
					const MediaFolderAlias* alias = findMediaFolderAlias(firstFolder);
					if (alias == nullptr)
					{
						if (isSupportedBoxartExtension(ext))
						{
							newIndex[key] = entry.path;
							// Flat custom-boxart folders predate the named ES-DE folders.
							if (firstFolder.empty())
								mediaModeIndexes[static_cast<size_t>(config::LibraryCoverMediaMode::Cover)].emplace(key, entry.path);
						}
						continue;
					}
					if (!isSupportedCustomMediaExtension(alias->mode, ext))
						continue;
					if (isSupportedBoxartExtension(ext))
						newIndex[key] = entry.path;

					const size_t modeIndex = static_cast<size_t>(alias->mode);
					auto& mediaIndex = mediaModeIndexes[modeIndex];
					const auto existing = mediaIndex.find(key);
					if (existing == mediaIndex.end())
						mediaIndex.emplace(key, entry.path);
					else
					{
						// ES-DE's canonical folders precede scraper aliases and the legacy
						// images folder. Filesystem traversal order must not pick the artwork.
						const std::string previousFolder = toLowerString(getParentPath(root, existing->second));
						const auto priority = std::find(alias->aliases.begin(), alias->aliases.end(), firstFolder);
						const auto previousPriority = std::find(alias->aliases.begin(), alias->aliases.end(), previousFolder);
						if (priority < previousPriority || (priority == previousPriority && entry.path < existing->second))
							existing->second = entry.path;
					}
					// Older libraries also used flat box textures as the Case fallback.
					// Keep that fallback while allowing animations to request the texture specifically.
					if (alias->mode == config::LibraryCoverMediaMode::BoxTexture)
					{
						auto& cases = mediaModeIndexes[static_cast<size_t>(config::LibraryCoverMediaMode::Case)];
						const auto result = cases.emplace(key, mediaIndex.at(key));
						if (!result.second)
						{
							const auto* previous = findMediaFolderAlias(toLowerString(getParentPath(root, result.first->second)));
							if (previous && previous->mode == config::LibraryCoverMediaMode::BoxTexture)
								result.first->second = mediaIndex.at(key);
						}
					}
				}
			}
		} catch (const std::exception& e) {
			WARN_LOG(COMMON, "Custom boxart scan failed: %s", e.what());
			succeeded = false;
		}

		std::lock_guard<std::mutex> guard(mutex);
		if (customIndexShuttingDown)
			return;
		if (generation != customIndexGeneration)
			continue;
		if (!succeeded)
		{
			if (!customIndexLoaded || customBoxartRoot != root)
			{
				for (auto& mediaIndex : customBoxartByName)
					mediaIndex.clear();
				legacyFlycastCovers.clear();
				customBoxartRoot = root;
				customIndexLoaded = false;
				markAllArtworkChanged();
			}
			customIndexState = CustomIndexState::Failed;
			return;
		}

		customBoxartRoot = root;
		legacyFlycastCovers.swap(legacyCovers);
		for (size_t i = 0; i < customBoxartByName.size(); ++i)
			customBoxartByName[i].swap(mediaModeIndexes[i]);
		customBoxartByName[static_cast<size_t>(config::LibraryCoverMediaMode::CurrentArtwork)] = std::move(newIndex);
		customIndexLoaded = true;
		customIndexState = CustomIndexState::Ready;
		markAllArtworkChanged();
		return;
	}
}
