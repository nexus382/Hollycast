// Portions Copyright 2026 The Hollycast Authors
#include "gtest/gtest.h"
#include "ui/boxart/artwork_adapter.h"
#include "ui/boxart/screenscraper.h"
#include "ui/boxart/boxart.h"
#include "ui/boxart/gamesdb.h"
#include "ui/boxart/launchbox.h"
#include "ui/game_scanner.h"
#include <stb_image_write.h>
#include <atomic>
#include <algorithm>
#include <condition_variable>
#include <ctime>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <future>
#include <mutex>
#include <sstream>
#include <thread>

namespace {
using namespace screenscraper;

json user(int threads = 10)
{
	return {{"id", "tester"}, {"maxthreads", std::to_string(threads)},
		{"requeststoday", "20"}, {"maxrequestsperday", "1000"},
		{"requestskotoday", "2"}, {"maxrequestskoperday", "100"},
		{"maxrequestspermin", "0"}, {"maxdownloadspeed", "0"}};
}

int reply(std::vector<u8>& bytes, const json& response)
{
	const std::string body = json{{"response", response}}.dump();
	bytes.assign(body.begin(), body.end());
	return 200;
}

std::string encodedSearchTerm(const std::string& url)
{
	const auto query = url.find('?');
	if (query == std::string::npos) return {};
	std::istringstream fields(url.substr(query + 1));
	std::string field;
	const std::string prefix = "recherche=";
	while (std::getline(fields, field, '&'))
		if (field.compare(0, prefix.size(), prefix) == 0)
			return field.substr(prefix.size());
	return {};
}

Credentials credentials()
{
	return {"test-app", "app-secret", "tester", "user-secret &"};
}

std::vector<u8> png()
{
	std::vector<u8> bytes;
	const u8 pixel[] = {100, 120, 140, 255};
	stbi_write_png_to_func([](void *context, void *data, int size) {
		auto& output = *static_cast<std::vector<u8>*>(context);
		const auto *first = static_cast<u8*>(data);
		output.insert(output.end(), first, first + size);
	}, &bytes, 1, 1, 4, pixel, 4);
	return bytes;
}

class BlockedRequest
{
public:
	~BlockedRequest() { release(); }

	void wait()
	{
		std::unique_lock<std::mutex> lock(mutex);
		entered = true;
		changed.notify_all();
		changed.wait(lock, [this] { return released; });
	}

	bool waitForEntry(std::chrono::milliseconds timeout)
	{
		std::unique_lock<std::mutex> lock(mutex);
		return changed.wait_for(lock, timeout, [this] { return entered; });
	}

	void release()
	{
		std::lock_guard<std::mutex> lock(mutex);
		released = true;
		changed.notify_all();
	}

private:
	std::mutex mutex;
	std::condition_variable changed;
	bool entered = false;
	bool released = false;
};

json game()
{
	return {{"id", "1234"}, {"systeme", {{"id", "23"}}},
		{"noms", json::array({{{"region", "us"}, {"text", "Sonic Adventure"}}})},
		{"dates", json::array({{{"region", "us"}, {"text", "1999-09-09"}}})},
		{"joueurs", {{"text", "1"}}}, {"developpeur", {{"text", "Sonic Team"}}},
		{"medias", json::array({
			{{"type", "box-2D"}, {"region", "us"}},
			{{"type", "mixrbv1"}, {"region", "us"}},
			{{"type", "mixrbv2"}, {"region", "us"}},
			{{"type", "wheel-hd"}, {"region", "wor"}},
			{{"type", "screenmarquee"}, {"region", "wor"}}})}};
}

class ScreenScraperTest : public ::testing::Test
{
protected:
	void SetUp() override
	{
		previousSelection = config::ScreenScraperMedia;
		static std::atomic<unsigned> next{0};
		root = std::filesystem::temp_directory_path()
			/ ("hollycast-screenscraper-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())
				+ "-" + std::to_string(next++));
		std::filesystem::create_directories(root);
	}
	void TearDown() override
	{
		config::ScreenScraperMedia = previousSelection;
		std::filesystem::remove_all(root);
	}
	GameBoxart item() const
	{
		GameBoxart result;
		result.fileName = "Sonic Adventure (USA).chd";
		result.gamePath = "/games/" + result.fileName;
		result.name = "Sonic Adventure";
		result.searchName = "SONIC ADVENTURE";
		result.region = GameBoxart::USA;
		result.requestedMedia = coverMedia;
		return result;
	}
	std::filesystem::path root;
	int previousSelection = 0;
};

TEST_F(ScreenScraperTest, DownloadsOnlySelectedMediaAndPersistsCredentialFreePaths)
{
	std::vector<std::string> downloads;
	int searches = 0;
	auto session = std::make_shared<Session>(credentials(), [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
		EXPECT_NE(url.find("sspassword=user-secret%20%26"), std::string::npos);
		if (url.find("ssuserInfos.php") != std::string::npos) return reply(bytes, {{"ssuser", user()}});
		if (url.find("jeuRecherche.php") != std::string::npos)
		{
			++searches;
			return reply(bytes, {{"jeux", json::array({game()})}});
		}
		downloads.push_back(url);
		bytes = png();
		return 200;
	});
	session->login();
	ASSERT_EQ(session->status().maxThreads, 10);
	ScreenScraper scraper(session);
	const std::string base = root.u8string() + '/';
	ASSERT_TRUE(scraper.initialize(base));
	auto art = item();
	art.requestedMedia = 3; // cover + mix
	scraper.scrape(art);
	ASSERT_EQ(downloads.size(), 2u);
	EXPECT_NE(downloads[0].find("box-2D%28us%29"), std::string::npos);
	EXPECT_NE(downloads[1].find("mixrbv2%28us%29"), std::string::npos);
	EXPECT_EQ(art.screenScraperMedia.size(), 2u);
	EXPECT_TRUE(std::filesystem::exists(std::filesystem::u8path(art.screenScraperMedia.at("miximage"))));
	EXPECT_EQ(art.developer, "Sonic Team");
	EXPECT_EQ(art.releaseDate, "1999-09-09");
	EXPECT_FALSE(needsMedia(art, 3));
	EXPECT_TRUE(needsMedia(art, 7));
	scraper.scrape(art);
	EXPECT_EQ(searches, 1);
	EXPECT_EQ(downloads.size(), 2u);
	const json saved = art.to_json(base);
	EXPECT_EQ(saved.dump().find("secret"), std::string::npos);
	EXPECT_FALSE(saved["screenscraper_media"]["miximage"].get<std::string>().empty());
	EXPECT_EQ(saved["screenscraper_media"]["miximage"].get<std::string>().find(base), std::string::npos);
	const GameBoxart restored(saved, base);
	EXPECT_EQ(restored.screenScraperMedia, art.screenScraperMedia);
	EXPECT_EQ(restored.requestedMedia, 0u) << "Manual bulk requests must not restart after loading the database";
	std::filesystem::remove(std::filesystem::u8path(art.screenScraperMedia.at("miximage")));
	EXPECT_TRUE(needsMedia(art, 3));
}

TEST_F(ScreenScraperTest, PassesJsonAndImageBudgetsToLimitAwareTransport)
{
	std::vector<size_t> limits;
	Session session(credentials(), [&](const std::string& url, std::vector<u8>& bytes, std::string&, size_t limit) {
		limits.push_back(limit);
		if (url.find("ssuserInfos.php") != std::string::npos)
			return reply(bytes, {{"ssuser", user()}});
		bytes = png();
		return 200;
	});
	session.login();
	ASSERT_EQ(limits.size(), 1u);
	EXPECT_EQ(limits.back(), 4u * 1024 * 1024);
	EXPECT_EQ(session.requestImage(1234, "box-2D", "us").size(), png().size());
	ASSERT_EQ(limits.size(), 2u);
	EXPECT_EQ(limits.back(), 32u * 1024 * 1024);
}

TEST_F(ScreenScraperTest, AmbiguousMatchesPreserveExistingArtworkAndDoNotRepeat)
{
	int searches = 0;
	auto session = std::make_shared<Session>(credentials(), [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
		if (url.find("ssuserInfos.php") != std::string::npos) return reply(bytes, {{"ssuser", user()}});
		++searches;
		auto other = game();
		other["id"] = "5678";
		return reply(bytes, {{"jeux", json::array({game(), other})}});
	});
	session->login();
	ScreenScraper scraper(session);
	ASSERT_TRUE(scraper.initialize(root.u8string() + '/'));
	auto art = item();
	art.requestedMedia = allMedia;
	art.boxartPath = "existing-cover.png";
	scraper.scrape(art);
	EXPECT_EQ(art.boxartPath, "existing-cover.png");
	EXPECT_EQ(art.screenScraperId, 0u);
	EXPECT_TRUE(art.screenScraperMedia.empty());
	EXPECT_FALSE(needsMedia(art, allMedia));
	scraper.scrape(art);
	EXPECT_EQ(searches, 1);
}

TEST_F(ScreenScraperTest, FilenamePunctuationAndWholeWordSearchRecoverPreviouslyMissedTitles)
{
	struct Title { const char *file; const char *header; const char *encodedQuery; const char *matched; u32 id; };
	const Title titles[] = {
		{"90 Minutes - Sega Championship Football (Europe).chd", "90MINUTES -SEGA CHAMPIONSHIP FOOTBALL-", "90%20Minutes%20-%20Sega%20Championship%20Football", "90 Minutes : Sega Championship Football", 13696},
		{"AeroWings 2 - Airstrike (USA).chd", "AEROWINGS 2 AIR STRIKE", "AeroWings%202%20-%20Airstrike", "AeroWings 2 : Airstrike", 13738},
		{"Capcom vs. SNK (USA).chd", "CAPCOM VS SNK", "Capcom%20vs.%20SNK", "Capcom vs. SNK", 13565},
		{"Dragons Blood (Europe).chd", "DRAGONS_BLOOD", "blood", "Dragon's Blood", 13573},
	};
	for (const auto& title : titles)
	{
		SCOPED_TRACE(title.file);
		int images = 0;
		auto session = std::make_shared<Session>(credentials(), [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
			if (url.find("ssuserInfos.php") != std::string::npos) return reply(bytes, {{"ssuser", user()}});
			if (url.find("jeuRecherche.php") != std::string::npos)
			{
				if (encodedSearchTerm(url) != title.encodedQuery)
					return reply(bytes, {{"jeux", json::array()}});
				auto found = game();
				found["id"] = std::to_string(title.id);
				found["noms"] = json::array({{{"region", "us"}, {"text", title.matched}}});
				auto unrelated = found;
				unrelated["id"] = "999999";
				unrelated["noms"] = json::array({{{"region", "us"}, {"text", std::string(title.matched) + " Pro"}}});
				return reply(bytes, {{"jeux", json::array({unrelated, found})}});
			}
			++images;
			bytes = png();
			return 200;
		});
		session->login();
		ScreenScraper scraper(session);
		ASSERT_TRUE(scraper.initialize(root.u8string() + '/'));
		auto art = item();
		art.fileName = title.file;
		art.name = title.file;
		art.searchName = title.header;
		scraper.scrape(art);
		EXPECT_EQ(art.screenScraperId, title.id);
		EXPECT_EQ(images, 1);
	}
}

TEST_F(ScreenScraperTest, ShortSearchFallsBackToFullFilenameAndKeepsSessionHealthy)
{
	bool searchedShortTitle = false;
	auto session = std::make_shared<Session>(credentials(), [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
		if (url.find("ssuserInfos.php") != std::string::npos)
			return reply(bytes, {{"ssuser", user()}});
		const auto query = encodedSearchTerm(url);
		EXPECT_FALSE(query.empty());
		if (query == "F1")
		{
			searchedShortTitle = true;
			const std::string body = "Erreur : informations obligatoires manquantes !  \r\n";
			bytes.assign(body.begin(), body.end());
			return 200;
		}
		if (query == "F1%20World%20Grand%20Prix")
		{
			auto found = game();
			found["id"] = "1234";
			found["noms"] = json::array({{{"region", "us"}, {"text", "F1 World Grand Prix"}}});
			return reply(bytes, {{"jeux", json::array({found})}});
		}
		return reply(bytes, {{"jeux", json::array()}});
	});
	session->login();
	ScreenScraper scraper(session);
	ASSERT_TRUE(scraper.initialize(root.u8string() + '/'));
	auto art = item();
	art.fileName = "F1 World Grand Prix (USA).chd";
	art.name = "F1";
	art.searchName = "F1";
	art.requestedMedia = artwork::metadataMedia;
	scraper.scrape(art);

	EXPECT_FALSE(searchedShortTitle);
	EXPECT_EQ(art.screenScraperId, 1234u);
	EXPECT_TRUE(session->ready());
	EXPECT_EQ(session->status().message, "Signed in to ScreenScraper.");
}

TEST_F(ScreenScraperTest, SkipsAllShortSearchesAndStillSearchesThreeCharacterNames)
{
	int shortSearches = 0;
	auto shortSession = std::make_shared<Session>(credentials(), [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
		if (url.find("ssuserInfos.php") != std::string::npos)
			return reply(bytes, {{"ssuser", user()}});
		if (url.find("jeuRecherche.php") != std::string::npos)
			++shortSearches;
		return reply(bytes, {{"jeux", json::array()}});
	});
	shortSession->login();
	ScreenScraper shortScraper(shortSession);
	ASSERT_TRUE(shortScraper.initialize(root.u8string() + '/'));
	auto shortTitle = item();
	shortTitle.fileName = "F1.chd";
	shortTitle.name = "F1";
	shortTitle.searchName = "F1";
	shortTitle.requestedMedia = artwork::metadataMedia;
	shortScraper.scrape(shortTitle);
	EXPECT_EQ(shortSearches, 0);
	EXPECT_TRUE(shortTitle.screenScraperSearched);
	EXPECT_TRUE(shortSession->ready());
	EXPECT_EQ(shortSession->status().message, "Signed in to ScreenScraper.");

	std::vector<std::string> queries;
	auto fullSession = std::make_shared<Session>(credentials(), [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
		if (url.find("ssuserInfos.php") != std::string::npos)
			return reply(bytes, {{"ssuser", user()}});
		const auto query = encodedSearchTerm(url);
		EXPECT_FALSE(query.empty());
		queries.push_back(query);
		auto found = game();
		found["id"] = "1234";
		found["noms"] = json::array({{{"region", "us"}, {"text", "F16 Fighter Pilot"}}});
		return reply(bytes, {{"jeux", json::array({found})}});
	});
	fullSession->login();
	ScreenScraper fullScraper(fullSession);
	ASSERT_TRUE(fullScraper.initialize(root.u8string() + '/'));
	auto fullTitle = item();
	fullTitle.fileName = "F16 Fighter Pilot (USA).chd";
	fullTitle.name = "F16";
	fullTitle.searchName = "F16";
	fullTitle.requestedMedia = artwork::metadataMedia;
	fullScraper.scrape(fullTitle);
	ASSERT_FALSE(queries.empty());
	EXPECT_EQ(queries.front(), "F16");
	EXPECT_EQ(fullTitle.screenScraperId, 1234u);
	EXPECT_TRUE(fullSession->ready());
}

TEST_F(ScreenScraperTest, WordSearchNeverAcceptsAnUnrelatedTopResult)
{
	auto session = std::make_shared<Session>(credentials(), [](const std::string& url, std::vector<u8>& bytes, std::string&) {
		if (url.find("ssuserInfos.php") != std::string::npos) return reply(bytes, {{"ssuser", user()}});
		EXPECT_NE(url.find("jeuRecherche.php"), std::string::npos);
		return reply(bytes, {{"jeux", json::array({game()})}});
	});
	session->login();
	ScreenScraper scraper(session);
	ASSERT_TRUE(scraper.initialize(root.u8string() + '/'));
	auto art = item();
	art.fileName = "Dragons Blood.chd";
	art.name = "Dragons Blood";
	art.searchName = "DRAGONS_BLOOD";
	scraper.scrape(art);
	EXPECT_EQ(art.screenScraperId, 0u);
	EXPECT_TRUE(art.screenScraperMedia.empty());
}

TEST_F(ScreenScraperTest, ImprovedMatchingRetriesOldFailuresWithoutInvalidatingSuccessfulDownloads)
{
	auto art = item();
	art.screenScraperSearched = true;
	art.screenScraperCheckedMedia = allMedia;
	const std::string base = root.u8string() + '/';
	auto oldFailure = art.to_json(base);
	oldFailure.erase("screenscraper_match_version");
	GameBoxart retry(oldFailure, base);
	EXPECT_FALSE(retry.screenScraperSearched);
	EXPECT_EQ(retry.screenScraperCheckedMedia, 0u);
	EXPECT_TRUE(needsMedia(retry, coverMedia));
	GameBoxart currentFailure(art.to_json(base), base);
	EXPECT_FALSE(needsMedia(currentFailure, coverMedia));
	oldFailure["screenscraper_id"] = 1234;
	GameBoxart matched(oldFailure, base);
	EXPECT_TRUE(matched.screenScraperSearched);
	EXPECT_EQ(matched.screenScraperCheckedMedia, allMedia);
}

TEST_F(ScreenScraperTest, MissingMediaAndAlternateMixAreHandledWithoutDownloadingOtherTypes)
{
	int images = 0;
	auto session = std::make_shared<Session>(credentials(), [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
		if (url.find("ssuserInfos.php") != std::string::npos) return reply(bytes, {{"ssuser", user()}});
		if (url.find("jeuRecherche.php") != std::string::npos)
		{
			auto result = game();
			result["medias"].erase(2); // V2 absent; V1 still usable.
			return reply(bytes, {{"jeux", json::array({result})}});
		}
		++images;
		EXPECT_NE(url.find("mixrbv1"), std::string::npos);
		bytes = png();
		return 200;
	});
	session->login();
	ScreenScraper scraper(session);
	ASSERT_TRUE(scraper.initialize(root.u8string() + '/'));
	auto art = item();
	art.requestedMedia = (1u << 1) | (1u << 5); // mix + unavailable fan art
	scraper.scrape(art);
	EXPECT_EQ(images, 1);
	EXPECT_FALSE(needsMedia(art, (1u << 1) | (1u << 5)));
	EXPECT_EQ(art.screenScraperMedia.count("fanart"), 0u);
}

TEST_F(ScreenScraperTest, DefinitivelyMissingCoverAdvancesToFallback)
{
	enum class Result { NoGame, NoMedias, NoCover, NotFound, NoMedia, TemporaryFailure };
	for (const auto result : {Result::NoGame, Result::NoMedias, Result::NoCover,
			Result::NotFound, Result::NoMedia, Result::TemporaryFailure})
	{
		SCOPED_TRACE(static_cast<int>(result));
		int images = 0;
		auto session = std::make_shared<Session>(credentials(),
			[&](const std::string& url, std::vector<u8>& bytes, std::string&) {
				if (url.find("ssuserInfos.php") != std::string::npos) return reply(bytes, {{"ssuser", user()}});
				if (url.find("jeuInfos.php") != std::string::npos)
				{
					if (result == Result::NoGame) return 404;
					auto details = game();
					if (result == Result::NoMedias) details.erase("medias");
					if (result == Result::NoCover) details["medias"].erase(0);
					return reply(bytes, {{"jeu", details}});
				}
				++images;
				if (result == Result::TemporaryFailure) return 500;
				if (result == Result::NotFound) return 404;
				const std::string missing = "NOMEDIA";
				bytes.assign(missing.begin(), missing.end());
				return 200;
			});
		session->login();
		ScreenScraper scraper(session);
		ASSERT_TRUE(scraper.initialize(root.u8string() + '/'));
		const std::string staleCover = (root / "deleted-cover.png").u8string();
		const std::string staleTitle = (root / "deleted-title.png").u8string();
		const auto liveMix = root / "local-mix.png";
		std::ofstream(liveMix).put('x');
		const u32 mix = artwork::mediaBit("miximage");
		auto art = item();
		art.requestedMedia |= mix;
		art.screenScraperId = 1234;
		art.screenScraperCheckedMedia = result == Result::TemporaryFailure ? mix : art.requestedMedia;
		art.screenScraperMedia = {{"cover", staleCover}, {"miximage", liveMix.u8string()}, {"title", staleTitle}};
		art.boxartPath = staleCover;
		art.offlineArtState = OfflineArtState::NoArtwork;
		if (result == Result::TemporaryFailure)
		{
			EXPECT_THROW(scraper.scrape(art), std::runtime_error);
			EXPECT_EQ(art.screenScraperCheckedMedia, mix);
			EXPECT_EQ(art.screenScraperMedia.at("cover"), staleCover);
			EXPECT_EQ(art.boxartPath, staleCover);
			EXPECT_EQ(ArtworkAdapter::nextProvider(art, coverMedia), 1);
		}
		else
		{
			scraper.scrape(art);
			EXPECT_FALSE(needsMedia(art, coverMedia));
			EXPECT_EQ(ArtworkAdapter::nextProvider(art, coverMedia), 2);
			EXPECT_EQ(art.screenScraperMedia.count("cover"), 0u);
			EXPECT_TRUE(art.boxartPath.empty());
			scraper.scrape(art);
		}
		EXPECT_EQ(art.screenScraperMedia.at("miximage"), liveMix.u8string());
		EXPECT_EQ(art.screenScraperMedia.at("title"), staleTitle);
		const bool requestsImage = result == Result::NotFound || result == Result::NoMedia || result == Result::TemporaryFailure;
		EXPECT_EQ(images, requestsImage ? 1 : 0);
	}
}

TEST_F(ScreenScraperTest, AutomaticCoverRequestIgnoresFullManualSelection)
{
	config::ScreenScraperMedia = static_cast<int>(allMedia);
	int images = 0;
	auto session = std::make_shared<Session>(credentials(), [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
		if (url.find("ssuserInfos.php") != std::string::npos) return reply(bytes, {{"ssuser", user()}});
		if (url.find("jeuRecherche.php") != std::string::npos) return reply(bytes, {{"jeux", json::array({game()})}});
		++images;
		EXPECT_NE(url.find("box-2D%28us%29"), std::string::npos);
		bytes = png();
		return 200;
	});
	session->login();
	ScreenScraper scraper(session);
	ASSERT_TRUE(scraper.initialize(root.u8string() + '/'));
	auto art = item(); // The same cover-only bit used by normal library requests.
	scraper.scrape(art);
	EXPECT_EQ(images, 1);
	EXPECT_EQ(art.screenScraperMedia.size(), 1u);
	EXPECT_EQ(art.screenScraperMedia.count("cover"), 1u);
}

TEST_F(ScreenScraperTest, FullDownloadIncludesRealSpinesAndAllMetadataSurvivesReload)
{
	int images = 0;
	auto session = std::make_shared<Session>(credentials(), [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
		if (url.find("ssuserInfos.php") != std::string::npos) return reply(bytes, {{"ssuser", user(12)}});
		if (url.find("jeuRecherche.php") != std::string::npos)
		{
			auto result = game();
			result["dates"].push_back({{"region", "jp"}, {"text", "1998-12-23"}});
			result["synopsis"] = json::array({{{"langue", "fr"}, {"text", "French description"}},
				{{"langue", "en"}, {"text", "English description"}}});
			result["editeur"] = {{"text", "Sega"}};
			result["genres"] = json::array({
				{{"id", "7"}, {"noms", json::array({{{"langue", "fr"}, {"text", "Plateforme"}},
					{{"langue", "en"}, {"text", "Platform"}}})}},
				{{"langue", "en"}, {"text", "Adventure"}}});
			result["medias"] = json::array();
			for (const auto& kind : mediaTypes)
				result["medias"].push_back({{"type", kind.type}, {"region", "us"}});
			return reply(bytes, {{"jeux", json::array({result})}});
		}
		++images;
		bytes = png();
		return 200;
	});
	session->login();
	ScreenScraper scraper(session);
	const std::string base = root.u8string() + '/';
	ASSERT_TRUE(scraper.initialize(base));
	auto art = item();
	art.requestedMedia = allMedia;
	scraper.scrape(art);
	EXPECT_EQ(images, static_cast<int>(mediaTypes.size()));
	EXPECT_EQ(art.screenScraperMedia.size(), mediaTypes.size());
	ASSERT_EQ(art.screenScraperMedia.count("spine"), 1u);
	EXPECT_NE(art.screenScraperMedia.at("spine").find("box-2D-side-us"), std::string::npos);
	ASSERT_EQ(art.screenScraperMedia.count("boxtexture"), 1u);
	EXPECT_NE(art.screenScraperMedia.at("boxtexture").find("box-texture-us"), std::string::npos);
	const GameBoxart restored(art.to_json(base), base);
	GameMedia display;
	display.fileName = art.fileName;
	display.name = display.fileName;
	restored.applyMetadata(display);
	EXPECT_EQ(display.name, "Sonic Adventure");
	EXPECT_EQ(display.desc, "English description");
	EXPECT_EQ(display.releaseDate, "1999-09-09");
	EXPECT_EQ(display.developer, "Sonic Team");
	EXPECT_EQ(display.publisher, "Sega");
	EXPECT_EQ(display.genre, "Platform / Adventure");
	EXPECT_EQ(display.players, "1");
	GameMedia local = display;
	local.name = "My custom title";
	local.desc = "My description";
	local.players = "1-4";
	local.releaseDate = "2000";
	restored.applyMetadata(local);
	EXPECT_EQ(local.name, "My custom title");
	EXPECT_EQ(local.desc, "My description");
	EXPECT_EQ(local.players, "1-4");
	EXPECT_EQ(local.releaseDate, "2000");
}

TEST_F(ScreenScraperTest, PartialMetadataResponseKeepsPreviousValues)
{
	auto session = std::make_shared<Session>(credentials(), [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
		if (url.find("ssuserInfos.php") != std::string::npos) return reply(bytes, {{"ssuser", user()}});
		auto result = game();
		result["developpeur"] = {{"text", ""}};
		result["editeur"] = {{"text", ""}};
		result["dates"] = json::array();
		result["genres"] = json::array();
		result["medias"] = json::array();
		return reply(bytes, {{"jeux", json::array({result})}});
	});
	session->login();
	ScreenScraper scraper(session);
	ASSERT_TRUE(scraper.initialize(root.u8string() + '/'));
	auto art = item();
	art.developer = "Sonic Team";
	art.publisher = "Sega";
	art.genre = "Platform";
	art.releaseDate = "1999-09-09";
	scraper.scrape(art);
	EXPECT_EQ(art.developer, "Sonic Team");
	EXPECT_EQ(art.publisher, "Sega");
	EXPECT_EQ(art.genre, "Platform");
	EXPECT_EQ(art.releaseDate, "1999-09-09");
}

TEST(ScreenScraperAccountTest, GuestAccessUsesInfrastructureWithoutPersonalCredentials)
{
	for (const auto& open : {json("0"), json(0)})
	{
		auto guestCredentials = credentials();
		guestCredentials.username.clear();
		guestCredentials.password.clear();
		int calls = 0;
		Session guest(guestCredentials, [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
			EXPECT_NE(url.find("&ssid=&sspassword="), std::string::npos);
			if (++calls == 1)
			{
				EXPECT_NE(url.find("ssinfraInfos.php"), std::string::npos);
				// Real infrastructure replies omit ssuser; this capacity is shared by all guests.
				return reply(bytes, {{"serveurs", {{"closefornomember", open}, {"maxthreadfornonmember", "256"}}}});
			}
			auto limits = user(2);
			limits["id"] = "";
			return reply(bytes, {{"ssuser", limits}});
		});
		guest.login();
		EXPECT_TRUE(guest.ready());
		EXPECT_FALSE(guest.status().personalAccount);
		EXPECT_EQ(guest.status().maxThreads, 1);
		EXPECT_EQ(guest.status().requestsPerDay, 0u);
		guest.requestJson("jeuRecherche.php", "&recherche=test");
		EXPECT_EQ(guest.status().maxThreads, 2);
		EXPECT_EQ(guest.status().requestsPerDay, 1000u);
	}
}

TEST(ScreenScraperAccountTest, RejectsClosedOrMalformedGuestInfrastructure)
{
	for (const auto& closed : {json("1"), json(1), json("invalid"), json(true), json(nullptr)})
	{
		auto guestCredentials = credentials();
		guestCredentials.username.clear();
		guestCredentials.password.clear();
		Session guest(guestCredentials, [&](const std::string&, std::vector<u8>& bytes, std::string&) {
			return reply(bytes, {{"serveurs", {{"closefornomember", closed}}}});
		});
		EXPECT_THROW(guest.login(), std::runtime_error);
		EXPECT_FALSE(guest.ready());
		EXPECT_FALSE(guest.status().connecting);
		EXPECT_EQ(guest.status().activeRequests, 0);
		if (closed == "1" || closed == 1)
			EXPECT_EQ(guest.status().message, "ScreenScraper is temporarily closed. Reconnect later.");
	}
	for (const auto& response : {json::object(), json{{"serveurs", json::object()}},
			json{{"serveurs", json::array()}}, json{{"ssuser", user()}}})
	{
		auto guestCredentials = credentials();
		guestCredentials.username.clear();
		guestCredentials.password.clear();
		Session guest(guestCredentials, [&](const std::string&, std::vector<u8>& bytes, std::string&) {
			return reply(bytes, response);
		});
		EXPECT_THROW(guest.login(), std::runtime_error);
		EXPECT_FALSE(guest.ready());
	}
}

TEST(ScreenScraperAccountTest, SignsInWithVerifiedIdentityWithoutThreadLimit)
{
	Session session(credentials(), [&](const std::string&, std::vector<u8>& bytes, std::string&) {
		auto account = user();
		account.erase("maxthreads");
		return reply(bytes, {{"ssuser", account}});
	});
	ASSERT_NO_THROW(session.login());
	const auto account = session.status();
	EXPECT_TRUE(account.connected);
	EXPECT_TRUE(account.personalAccount);
	EXPECT_EQ(account.maxThreads, 1);
}

TEST(ScreenScraperAccountTest, RefusesGuestFallbackAndDoesNotExposeTransportSecrets)
{
	Session guest(credentials(), [](const std::string&, std::vector<u8>& bytes, std::string&) {
		auto anonymous = user(1);
		anonymous["id"] = "";
		return reply(bytes, {{"ssuser", anonymous}});
	});
	EXPECT_THROW(guest.login(), std::runtime_error);
	EXPECT_FALSE(guest.ready());
	auto diagnosticCredentials = Credentials{"diagnostic-developer-id", "diagnostic-developer-password",
		"diagnostic-user-id", "diagnostic-user-password"};
	Session failure(diagnosticCredentials, [](const std::string& url, std::vector<u8>&, std::string&) -> int {
		throw std::runtime_error(url + "&exception=diagnostic-exception-detail");
	});
	try { failure.login(); FAIL(); }
	catch (const std::runtime_error& error)
	{
		const std::string message = error.what();
		EXPECT_NE(message.find("login"), std::string::npos);
		EXPECT_NE(message.find("transport failure"), std::string::npos);
		for (const std::string& privateValue : {"ssuserInfos.php", "diagnostic-developer-id",
				"diagnostic-developer-password", "diagnostic-user-id", "diagnostic-user-password",
				"diagnostic-exception-detail"})
			EXPECT_EQ(message.find(privateValue), std::string::npos);
		EXPECT_EQ(message, failure.status().message);
	}
	EXPECT_EQ(failure.status().message.find("diagnostic-user-password"), std::string::npos);
	EXPECT_EQ(failure.status().activeRequests, 0);
}

TEST(ScreenScraperAccountTest, ReportsSafeHttpAndInvalidJsonDiagnostics)
{
	const auto diagnosticCredentials = Credentials{"diagnostic-developer-id", "diagnostic-developer-password",
		"tester", "diagnostic-user-password"};
	auto expectSafe = [&](const std::string& message, const std::string& category,
			const std::string& endpoint, const std::string& parameter, const std::string& body) {
		EXPECT_NE(message.find(category), std::string::npos);
		for (const std::string& privateValue : std::initializer_list<std::string>{endpoint, parameter, body, "diagnostic-developer-id",
				"diagnostic-developer-password", "tester", "diagnostic-user-password"})
			if (!privateValue.empty())
				EXPECT_EQ(message.find(privateValue), std::string::npos);
	};

	const std::string privateEndpoint = "internal-private-endpoint.php";
	const std::string privateParameter = "diagnostic-request-parameter";
	Session httpFailure(diagnosticCredentials, [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
		if (url.find("ssuserInfos.php") != std::string::npos)
			return reply(bytes, {{"ssuser", user()}});
		return 500;
	});
	httpFailure.login();
	std::string httpMessage;
	try { httpFailure.requestJson(privateEndpoint, "&needle=" + privateParameter); FAIL(); }
	catch (const std::runtime_error& error) { httpMessage = error.what(); }
	expectSafe(httpMessage, "HTTP status 500 or network error", privateEndpoint, privateParameter, "");
	EXPECT_NE(httpMessage.find("other"), std::string::npos);
	EXPECT_EQ(httpMessage, httpFailure.status().message);

	const std::string knownEndpoint = "jeuRecherche.php";
	const std::string privateBody = "diagnostic-response-body";
	Session invalidJson(diagnosticCredentials, [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
		if (url.find("ssuserInfos.php") != std::string::npos)
			return reply(bytes, {{"ssuser", user()}});
		const std::string body = "invalid " + privateBody;
		bytes.assign(body.begin(), body.end());
		return 200;
	});
	invalidJson.login();
	std::string jsonMessage;
	try { invalidJson.requestJson(knownEndpoint, "&recherche=" + privateParameter); FAIL(); }
	catch (const std::runtime_error& error) { jsonMessage = error.what(); }
	expectSafe(jsonMessage, "invalid or oversized JSON", knownEndpoint, privateParameter, privateBody);
	EXPECT_NE(jsonMessage.find("game search"), std::string::npos);
	EXPECT_EQ(jsonMessage, invalidJson.status().message);
}

TEST(ScreenScraperAccountTest, FailedLoginAsksToReconnect)
{
	for (const int replyCode : {0, 200, 429, 500})
	{
		SCOPED_TRACE(replyCode);
		Session session(credentials(), [&](const std::string&, std::vector<u8>&, std::string&) {
			return replyCode;
		});
		EXPECT_THROW(session.login(), std::runtime_error);
		const auto account = session.status();
		EXPECT_FALSE(account.connecting);
		EXPECT_FALSE(account.connected);
		EXPECT_NE(account.message.find("Reconnect to try again."), std::string::npos);
	}
}

TEST(ScreenScraperAccountTest, RecoversTransientFailuresAfterValidatedReplies)
{
	int personalRequests = 0;
	Session personal(credentials(), [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
		if (url.find("ssuserInfos.php") != std::string::npos)
			return reply(bytes, {{"ssuser", user()}});
		return ++personalRequests == 1 ? 500 : reply(bytes, json::object());
	}, std::chrono::milliseconds(0));
	personal.login();
	EXPECT_THROW(personal.requestJson("jeuRecherche.php", ""), std::runtime_error);
	EXPECT_NE(personal.status().message.find("HTTP status 500 or network error"), std::string::npos);
	EXPECT_EQ(personal.requestJson("jeuRecherche.php", ""), json::object());
	EXPECT_EQ(personal.status().message, "Signed in to ScreenScraper.");

	auto guestCredentials = credentials();
	guestCredentials.username.clear();
	guestCredentials.password.clear();
	int guestRequests = 0;
	Session guest(guestCredentials, [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
		if (url.find("ssinfraInfos.php") != std::string::npos)
			return reply(bytes, {{"serveurs", {{"closefornomember", "0"}}}});
		return ++guestRequests == 1 ? 500 : 404;
	}, std::chrono::milliseconds(0));
	guest.login();
	EXPECT_THROW(guest.requestJson("jeuRecherche.php", ""), std::runtime_error);
	EXPECT_EQ(guest.requestJson("jeuRecherche.php", ""), json::object());
	EXPECT_EQ(guest.status().message, "Using ScreenScraper guest access.");
}

TEST(ScreenScraperAccountTest, ClearsArtworkFailureOnlyAfterValidOrMissingMedia)
{
	for (int result : {0, 1, 2, 3})
	{
		SCOPED_TRACE(result);
		int requests = 0;
		Session session(credentials(), [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
			if (url.find("ssuserInfos.php") != std::string::npos)
				return reply(bytes, {{"ssuser", user()}});
			if (++requests == 1) return 500;
			if (result == 2) return 404;
			if (result == 0) bytes = png();
			else
			{
				const std::string body = result == 1 ? "NOMEDIA" : "invalid image";
				bytes.assign(body.begin(), body.end());
			}
			return 200;
		}, std::chrono::milliseconds(0));
		session.login();
		EXPECT_THROW(session.requestImage(1234, "box-2D", "us"), std::runtime_error);
		if (result == 3)
		{
			EXPECT_THROW(session.requestImage(1234, "box-2D", "us"), std::runtime_error);
			EXPECT_NE(session.status().message.find("artwork response is invalid"), std::string::npos);
		}
		else
		{
			EXPECT_NO_THROW(session.requestImage(1234, "box-2D", "us"));
			EXPECT_EQ(session.status().message, "Signed in to ScreenScraper.");
		}
	}
}

TEST(ScreenScraperAccountTest, KeepsInvalidResponseAndPausedErrorMessagesAfterSuccess)
{
	int invalidRequests = 0;
	Session invalidJson(credentials(), [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
		if (url.find("ssuserInfos.php") != std::string::npos)
			return reply(bytes, {{"ssuser", user()}});
		if (++invalidRequests == 1)
			return 500;
		const std::string body = "invalid response";
		bytes.assign(body.begin(), body.end());
		return 200;
	}, std::chrono::milliseconds(0));
	invalidJson.login();
	EXPECT_THROW(invalidJson.requestJson("jeuRecherche.php", ""), std::runtime_error);
	EXPECT_THROW(invalidJson.requestJson("jeuRecherche.php", ""), std::runtime_error);
	EXPECT_NE(invalidJson.status().message.find("invalid or oversized JSON"), std::string::npos);

	const std::string writeFailure = "ScreenScraper could not save artwork. Check the writable data folder.";
	Session paused(credentials(), [](const std::string& url, std::vector<u8>& bytes, std::string&) {
		if (url.find("ssuserInfos.php") != std::string::npos)
			return reply(bytes, {{"ssuser", user()}});
		return reply(bytes, json::object());
	}, std::chrono::milliseconds(0));
	paused.login();
	paused.pause(writeFailure);
	EXPECT_EQ(paused.requestJson("jeuRecherche.php", ""), json::object());
	EXPECT_EQ(paused.status().message, writeFailure);
}

TEST(ScreenScraperAccountTest, OlderInFlightSuccessCannotClearNewerFailure)
{
	BlockedRequest blocked;
	int requests = 0;
	Session session(credentials(), [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
		if (url.find("ssuserInfos.php") != std::string::npos)
			return reply(bytes, {{"ssuser", user()}});
		if (++requests == 1)
		{
			blocked.wait();
			return reply(bytes, json::object());
		}
		return 500;
	}, std::chrono::milliseconds(0));
	session.login();
	auto olderRequest = std::async(std::launch::async, [&] {
		session.requestJson("jeuRecherche.php", "");
	});
	const bool olderRequestEntered = blocked.waitForEntry(std::chrono::seconds(1));
	if (!olderRequestEntered)
		blocked.release();
	ASSERT_TRUE(olderRequestEntered);
	std::this_thread::sleep_for(std::chrono::milliseconds(5));
	EXPECT_THROW(session.requestJson("jeuRecherche.php", ""), std::runtime_error);
	const std::string failureMessage = session.status().message;
	EXPECT_NE(failureMessage.find("HTTP status 500 or network error"), std::string::npos);
	blocked.release();
	EXPECT_NO_THROW(olderRequest.get());
	EXPECT_EQ(session.status().message, failureMessage);
}

TEST(ScreenScraperAccountTest, EnforcesDailyReservationsAndHandlesApiLimits)
{
	int calls = 0;
	Session session(credentials(), [&](const std::string&, std::vector<u8>& bytes, std::string&) {
		if (++calls == 1)
		{
			auto limits = user();
			limits["requeststoday"] = "999";
			limits.erase("maxrequestspermin");
			limits["maxrequestsperdmin"] = "500";
			return reply(bytes, {{"ssuser", limits}});
		}
		return reply(bytes, json::object());
	});
	session.login();
	EXPECT_EQ(session.status().requestsPerMinute, 500u);
	session.requestJson("jeuRecherche.php", "&recherche=test");
	EXPECT_THROW(session.requestJson("jeuRecherche.php", "&recherche=test"), std::runtime_error);
	EXPECT_EQ(calls, 2);
	EXPECT_FALSE(session.ready());
	for (int code : {401, 403, 423, 426, 429, 430, 431, 500})
	{
		int requests = 0;
		Session limited(credentials(), [&](const std::string&, std::vector<u8>& bytes, std::string&) {
			return ++requests == 1 ? reply(bytes, {{"ssuser", user()}}) : code;
		});
		limited.login();
		EXPECT_THROW(limited.requestJson("jeuRecherche.php", ""), std::runtime_error);
		EXPECT_FALSE(limited.ready());
		EXPECT_EQ(limited.status().activeRequests, 0);
	}
}

TEST(ScreenScraperAccountTest, SharesThreadAllowanceAcrossConcurrentRequests)
{
	for (int allowance : {1, 10, 12})
	{
		SCOPED_TRACE(allowance);
		std::atomic<int> active{0}, peak{0}, calls{0};
		std::mutex barrierMutex;
		std::condition_variable barrier;
		Session session(credentials(), [&](const std::string&, std::vector<u8>& bytes, std::string&) {
			if (++calls == 1) return reply(bytes, {{"ssuser", user(allowance)}});
			const int current = ++active;
			int oldPeak = peak;
			while (oldPeak < current && !peak.compare_exchange_weak(oldPeak, current)) { }
			{
				std::unique_lock<std::mutex> lock(barrierMutex);
				barrier.notify_all();
				barrier.wait_for(lock, std::chrono::seconds(1), [&] { return peak >= allowance; });
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
			--active;
			return reply(bytes, json::object());
		});
		session.login();
		std::vector<std::future<void>> work;
		for (int i = 0; i < allowance + 2; ++i)
			work.push_back(std::async(std::launch::async, [&] { session.requestJson("jeuRecherche.php", ""); }));
		for (auto& request : work) request.get();
		EXPECT_EQ(peak, allowance);
		EXPECT_EQ(session.status().activeRequests, 0);
		session.cancel();
		EXPECT_THROW(session.requestJson("jeuRecherche.php", ""), std::runtime_error);
		EXPECT_EQ(calls, allowance + 3);
	}
}

TEST(ScreenScraperAccountTest, SwitchingSessionWaitsForCancelledRequestsToFinish)
{
	std::promise<void> entered, release;
	auto enteredFuture = entered.get_future();
	auto releaseFuture = release.get_future();
	int calls = 0;
	Session session(credentials(), [&](const std::string&, std::vector<u8>& bytes, std::string&) {
		if (++calls == 1) return reply(bytes, {{"ssuser", user(1)}});
		entered.set_value();
		releaseFuture.wait();
		return reply(bytes, json::object());
	});
	session.login();
	auto request = std::async(std::launch::async, [&] { session.requestJson("jeuRecherche.php", ""); });
	EXPECT_EQ(enteredFuture.wait_for(std::chrono::seconds(1)), std::future_status::ready);
	session.cancel();
	auto idle = std::async(std::launch::async, [&] { session.waitUntilIdle(); });
	EXPECT_EQ(idle.wait_for(std::chrono::milliseconds(10)), std::future_status::timeout);
	release.set_value();
	EXPECT_THROW(request.get(), std::runtime_error);
	idle.get();
	EXPECT_EQ(session.status().activeRequests, 0);
}
} // namespace

class PipelineScraper : public Scraper
{
public:
	explicit PipelineScraper(std::function<void(GameBoxart&)> work) : work(std::move(work)) {}
	void scrape(GameBoxart& item) override { work(item); }
private:
	std::function<void(GameBoxart&)> work;
};

class ScreenScraperQueueTest : public ::testing::Test
{
protected:
	void SetUp() override
	{
		oldDataPath = get_writable_data_path("");
		root = std::filesystem::temp_directory_path() / ("hollycast-queue-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		std::filesystem::create_directories(root);
		set_user_data_dir(root.u8string());
		previousProvider = config::ArtworkProvider;
		previousSource = config::BoxartSourceMode;
		previousFetch = config::FetchBoxart;
		previousSelection = config::ScreenScraperMedia;
		previousBoxartPath = config::BoxartPath;
		config::BoxartPath = "";
		config::ArtworkProvider = 1;
		config::BoxartSourceMode = 0;
		config::FetchBoxart = false; // Exercise queue state without making network requests.
		config::ScreenScraperMedia = static_cast<int>(screenscraper::allMedia);
		boxart.databaseLoaded = true;
		media.path = "/games/test.chd";
		media.fileName = "test.chd";
		media.name = "Test";
	}
	void TearDown() override
	{
		++boxart.screenGeneration;
		boxart.artworkWake.notify_all();
		if (boxart.screenFetching.valid()) boxart.screenFetching.get();
		config::ArtworkProvider = previousProvider;
		config::BoxartSourceMode = previousSource;
		config::FetchBoxart = previousFetch;
		config::ScreenScraperMedia = previousSelection;
		config::BoxartPath = previousBoxartPath;
		set_user_data_dir(oldDataPath);
		std::filesystem::remove_all(root);
	}
	void seedPrepared(int count, int first = 0)
	{
		for (int i = first; i < first + count; ++i)
		{
			GameBoxart item;
			item.fileName = "Game " + std::to_string(i) + ".chd";
			item.gamePath = "/games/" + item.fileName;
			item.screenScraperId = 100 + i;
			item.region = GameBoxart::USA;
			item.workRevision = i + 1;
			item.offlineArtState = OfflineArtState::NoArtwork;
			item.requestedMedia = 3;
			item.busy = true;
			boxart.games[item.sourceKey()] = item;
			boxart.toFetch.push_back(item);
		}
	}
	std::shared_ptr<Session> mockSession(int threads, const Session::Transport& imageTransport, std::atomic<int>& lookups)
	{
		auto result = std::make_shared<Session>(credentials(), [=, &lookups](const std::string& url, std::vector<u8>& bytes, std::string& type) {
			if (url.find("ssuserInfos.php") != std::string::npos) return reply(bytes, {{"ssuser", user(threads)}});
			if (url.find("jeuInfos.php") != std::string::npos)
			{
				++lookups;
				auto response = game();
				response["id"] = std::to_string(std::stoul(url.substr(url.find("&gameid=") + 8)));
				return reply(bytes, {{"jeu", response}});
			}
			return imageTransport(url, bytes, type);
		});
		result->login();
		return result;
	}
	void run(const std::shared_ptr<Session>& session, std::unique_ptr<Scraper> launchbox = {}, std::unique_ptr<Scraper> tgdb = {})
	{
		boxart.runScreenScraperQueue(session, boxart.screenGeneration, root.u8string() + '/', std::move(launchbox), std::move(tgdb));
	}
	void startQueueAsync(const std::shared_ptr<Session>& session, std::unique_ptr<Scraper> launchbox = {},
			TheGamesDb::Transport tgdbTransport = {})
	{
		std::unique_ptr<Scraper> tgdb;
		if (tgdbTransport)
			tgdb = std::make_unique<TheGamesDb>(std::move(tgdbTransport), boxart.tgdbAuthorization);
		boxart.screenFetching = std::async(std::launch::async,
				[this, session, launchbox = std::move(launchbox), tgdb = std::move(tgdb)]() mutable {
					run(session, std::move(launchbox), std::move(tgdb));
				});
	}
	bool setOfflineArtState(const GameBoxart& item, OfflineArtState state)
	{
		std::lock_guard<std::mutex> lock(boxart.mutex);
		const auto record = boxart.games.find(item.sourceKey());
		if (record == boxart.games.end())
			return false;
		record->second.offlineArtState = state;
		return true;
	}
	bool runWithProducer(const std::shared_ptr<Session>& session, GameBoxart& preparing)
	{
		boxart.physicalWorking = true;
		boxart.screenFetching = std::async(std::launch::async, [&] { run(session); });
		const bool waiting = boxart.screenFetching.wait_for(std::chrono::milliseconds(20)) == std::future_status::timeout;
		{
			std::lock_guard<std::mutex> lock(boxart.mutex);
			finish(preparing);
			boxart.physicalWorking = false;
			boxart.artworkWake.notify_all();
		}
		boxart.screenFetching.get();
		return waiting;
	}
	void stopQueue()
	{
		std::lock_guard<std::mutex> lock(boxart.mutex);
		++boxart.screenGeneration;
		boxart.artworkWake.notify_all();
	}
	void addPreparedJob(int index)
	{
		std::lock_guard<std::mutex> lock(boxart.mutex);
		seedPrepared(1, index);
		boxart.artworkWake.notify_all();
	}
	void addLaunchBoxJob(int index)
	{
		std::lock_guard<std::mutex> lock(boxart.mutex);
		seedLaunchBoxJob(index);
		boxart.artworkWake.notify_all();
	}
	void seedLaunchBoxJob(int index)
	{
		seedPrepared(1, index);
		GameBoxart& queued = boxart.toFetch.back();
		queued.searchName = "Queue Refill Game";
		queued.uniqueId = "QUEUE-" + std::to_string(1000 + index);
		boxart.games.at(queued.sourceKey()).searchName = queued.searchName;
		boxart.games.at(queued.sourceKey()).uniqueId = queued.uniqueId;
	}
	bool stopAndJoinQueue()
	{
		stopQueue();
		const bool stopped = boxart.screenFetching.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
		// Wake a parked queue through its work predicate as well if cancellation failed.
		if (!stopped)
			boxart.setMediaBatchPending(true);
		boxart.screenFetching.get();
		if (!stopped)
			boxart.setMediaBatchPending(false);
		return stopped;
	}
	bool hasTransientLookups() const
	{
		return std::any_of(boxart.games.begin(), boxart.games.end(), [](const auto& item) { return !!item.second.screenScraperDetails; });
	}
	std::filesystem::path root;
	std::string oldDataPath, previousBoxartPath;
	void seedCachedCover(const std::string& path)
	{
		GameBoxart item;
		item.fileName = media.fileName; item.gamePath = media.path;
		item.offlineArtState = OfflineArtState::NoArtwork;
		item.launchboxMedia["cover"] = path;
		item.launchboxMedia["title"] = path;
		boxart.games[item.sourceKey()] = item;
	}
	bool runWithInventory(const std::shared_ptr<Session>& session, std::future<void>& firstCover)
	{
		boxart.setMediaBatchPending(true);
		boxart.screenFetching = std::async(std::launch::async, [&] { run(session); });
		const bool covered = firstCover.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
		const bool waiting = boxart.screenFetching.wait_for(std::chrono::milliseconds(20)) == std::future_status::timeout;
		{
			std::lock_guard<std::mutex> lock(boxart.mutex);
			seedPrepared(1, 1);
		}
		boxart.setMediaBatchPending(false);
		boxart.screenFetching.get();
		return covered && waiting;
	}
	bool finishCacheRefresh()
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (boxart.refreshPending() && std::chrono::steady_clock::now() < deadline)
		{
			boxart.startFetch();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		return !boxart.refreshPending();
	}
	GameBoxart queue(u32 mask = artwork::basicMedia)
	{
		return boxart.getBoxartAndQueue(media, false, mask);
	}
	GameBoxart takeWork()
	{
		GameBoxart item = boxart.toFetch.front();
		boxart.toFetch.erase(boxart.toFetch.begin());
		return item;
	}
	void finish(GameBoxart& item) {
		item.tgdbSearched = item.launchboxSearched = true;
		if (config::ArtworkProvider.get() != 0) {
			item.tgdbCheckedMedia = TheGamesDb::supportedMedia;
			item.launchboxCheckedMedia = LaunchBox::supportedMedia;
		}
		boxart.completeArtworkWork(item, true, item.arcade ? 0 : config::ArtworkProvider.get());
	}
	void seedArcadeRequest()
	{
		GameBoxart arcade;
		arcade.fileName = "arcade.zip";
		arcade.gamePath = "/games/arcade.zip";
		arcade.arcade = true;
		arcade.busy = true;
		boxart.games[arcade.sourceKey()] = arcade;
		boxart.toFetch.push_back(arcade);
	}
	const GameBoxart& record() { return boxart.games.at(queueKey); }
	size_t queued() { return boxart.toFetch.size(); }
	Boxart boxart;
	GameMedia media;
	std::string queueKey = "disc:/games/test.chd";
	int previousProvider = 0, previousSource = 0, previousSelection = 0;
	bool previousFetch = false;
};

TEST_F(ScreenScraperQueueTest, UnconfiguredGuestAccessRetainsPendingDreamcastRequests)
{
	if (screenscraper::developerConfigured())
		GTEST_SKIP() << "Requires an unprovisioned application identity.";
	config::FetchBoxart = true;
	seedPrepared(1);
	for (int i = 0; i < 3; ++i)
	{
		boxart.startFetch();
		EXPECT_EQ(queued(), 1u);
	}
}

TEST_F(ScreenScraperQueueTest, BasicLibraryQueuesCoverMixLogoAndMetadataRegardlessOfManualChoices)
{
	const auto automatic = queue();
	EXPECT_EQ(automatic.requestedMedia, artwork::basicMedia);
	EXPECT_EQ(queued(), 1u);
	EXPECT_EQ(takeWork().requestedMedia, artwork::basicMedia);
}

TEST_F(ScreenScraperQueueTest, FullMediaRequestSurvivesAnInFlightCoverJob)
{
	queue();
	auto coverJob = takeWork();
	queue(screenscraper::allMedia);
	EXPECT_EQ(queued(), 0u) << "The existing worker owns this revision";
	coverJob.offlineArtState = OfflineArtState::NoArtwork;
	coverJob.screenScraperSearched = true;
	coverJob.screenScraperCheckedMedia = screenscraper::coverMedia;
	finish(coverJob);
	ASSERT_EQ(queued(), 1u);
	auto expanded = takeWork();
	EXPECT_EQ(expanded.requestedMedia, screenscraper::allMedia & ~artwork::coverMedia);
	EXPECT_EQ(expanded.screenScraperCheckedMedia, screenscraper::coverMedia);
	EXPECT_TRUE(record().busy);
	expanded.screenScraperCheckedMedia = screenscraper::allMedia;
	finish(expanded);
	EXPECT_EQ(queued(), 0u);
	EXPECT_FALSE(record().busy);
	EXPECT_EQ(record().requestedMedia, 0u);
}

TEST_F(ScreenScraperQueueTest, TheGamesDbMergesExpandedMediaIntoAnInFlightCoverJob)
{
	config::ArtworkProvider = 0;
	queue();
	auto coverJob = takeWork();
	queue(artwork::allMedia);
	EXPECT_EQ(queued(), 0u);
	coverJob.offlineArtState = OfflineArtState::NoArtwork;
	coverJob.tgdbCheckedMedia = artwork::coverMedia;
	finish(coverJob);
	ASSERT_EQ(queued(), 1u);
	auto expanded = takeWork();
	EXPECT_EQ(expanded.requestedMedia, TheGamesDb::supportedMedia & ~artwork::coverMedia);
	expanded.tgdbCheckedMedia = TheGamesDb::supportedMedia;
	finish(expanded);
	EXPECT_EQ(queued(), 0u);
	EXPECT_FALSE(record().busy);
}

TEST_F(ScreenScraperQueueTest, RepeatedRequestsCoalesceBeforeAndDuringWork)
{
	for (int i = 0; i < 100; ++i) queue();
	ASSERT_EQ(queued(), 1u);
	auto job = takeWork();
	for (int i = 0; i < 100; ++i) queue(artwork::allMedia);
	EXPECT_EQ(queued(), 0u);
	job.offlineArtState = OfflineArtState::NoArtwork;
	job.screenScraperSearched = true;
	job.screenScraperCheckedMedia = artwork::allMedia;
	finish(job);
	config::FetchBoxart = true;
	for (int i = 0; i < 100; ++i) queue(artwork::allMedia);
	EXPECT_EQ(queued(), 0u) << "Remember unavailable categories instead of querying them repeatedly";
}

TEST_F(ScreenScraperQueueTest, CompletedCoversLeavePriorityQueueUntilInventoryFindsThemMissing)
{
	queue();
	auto job = takeWork();
	const auto path = root / "cover.png";
	std::ofstream(path) << "cover";
	job.offlineArtState = OfflineArtState::NoArtwork;
	job.screenScraperSearched = true; job.screenScraperId = 42;
	job.screenScraperCheckedMedia = artwork::coverMedia;
	job.screenScraperMedia["cover"] = path.string();
	finish(job);
	ASSERT_EQ(queued(), 1u) << "Mix image still needs downloading";
	std::filesystem::remove(path);
	EXPECT_EQ(boxart.downloadProgress().covers, 0u) << "Scheduling uses pending state, without polling files";
	config::FetchBoxart = true;
	queue();
	EXPECT_EQ(boxart.downloadProgress().covers, 1u) << "A new inventory request detects the deleted cover";
	EXPECT_EQ(queued(), 1u) << "Missing media is merged into the existing job";
}

TEST_F(ScreenScraperQueueTest, ExistingLocalAndOtherProviderMediaOnlyQueueMetadata)
{
	const auto mixes = root / "miximages";
	std::filesystem::create_directories(mixes);
	std::ofstream(mixes / "test.png") << "local mix";
	const auto cover = root / "cache" / "downloaded-cover.png";
	std::filesystem::create_directories(cover.parent_path());
	std::ofstream(cover) << "cached cover";
	seedCachedCover(cover.string());
	config::BoxartPath = root.string();
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
	while (!boxart.customMediaReady() && std::chrono::steady_clock::now() < deadline)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	ASSERT_TRUE(boxart.customMediaReady());
	config::FetchBoxart = true;
	queue();
	ASSERT_EQ(queued(), 1u);
	EXPECT_EQ(takeWork().requestedMedia, artwork::metadataMedia);
}

TEST_F(ScreenScraperQueueTest, IncrementalInventoryKeepsNewCoversAheadOfExtras)
{
	seedPrepared(1);
	std::atomic<int> covers{0}, extras{0}, lookups{0};
	std::atomic<bool> priority{true};
	std::promise<void> first;
	auto firstCover = first.get_future();
	auto session = mockSession(2, [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
		if (url.find("box-2D") != std::string::npos)
		{
			if (++covers == 1) first.set_value();
		}
		else { if (covers != 2) priority = false; ++extras; }
		bytes = png(); return 200;
	}, lookups);
	EXPECT_TRUE(runWithInventory(session, firstCover));
	EXPECT_TRUE(priority);
	EXPECT_EQ(covers, 2);
	EXPECT_EQ(extras, 2);
	EXPECT_EQ(lookups, 2);
}

TEST_F(ScreenScraperQueueTest, AddingAnotherGameAfterBulkRequestStillUsesOnlyBasicMedia)
{
	queue(screenscraper::allMedia);
	media.path = "/games/new.chd";
	media.fileName = "new.chd";
	const auto newlyAdded = queue();
	EXPECT_EQ(newlyAdded.requestedMedia, artwork::basicMedia);
}

TEST_F(ScreenScraperQueueTest, RetryingDreamcastMediaPreservesArcadeRequests)
{
	queue();
	seedArcadeRequest();
	boxart.retryArtworkMedia();
	ASSERT_EQ(queued(), 1u);
	EXPECT_TRUE(takeWork().arcade);
}

TEST_F(ScreenScraperQueueTest, AllPrimaryJobsFinishBeforeLaunchBoxAndAllLaunchBoxJobsBeforeTgdb)
{
	seedPrepared(4);
	std::atomic<int> covers{0}, mixes{0}, lookups{0};
	int launchboxCalls = 0, tgdbCalls = 0;
	auto session = mockSession(3, [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
		if (url.find("box-2D") != std::string::npos) { ++covers; return 404; }
		++mixes; bytes = png(); return 200;
	}, lookups);
	auto launchbox = std::make_unique<PipelineScraper>([&](GameBoxart& item) {
		EXPECT_EQ(covers, 4); EXPECT_EQ(mixes, 4);
		EXPECT_EQ(item.requestedMedia, artwork::coverMedia);
		++launchboxCalls;
		item.launchboxSearched = true; item.launchboxCheckedMedia |= artwork::coverMedia;
		item.developer = "Fallback must not replace Sonic Team";
	});
	auto tgdb = std::make_unique<PipelineScraper>([&](GameBoxart& item) {
		EXPECT_EQ(launchboxCalls, 4);
		EXPECT_EQ(item.requestedMedia, artwork::coverMedia);
		EXPECT_EQ(item.developer, "Sonic Team");
		++tgdbCalls;
		const auto image = root / (std::to_string(item.screenScraperId) + "-fallback.png");
		std::ofstream(image) << "cached cover";
		item.tgdbMedia["cover"] = image.string();
		item.tgdbCheckedMedia |= artwork::coverMedia;
	});
	run(session, std::move(launchbox), std::move(tgdb));
	EXPECT_EQ(launchboxCalls, 4); EXPECT_EQ(tgdbCalls, 4);
	EXPECT_EQ(queued(), 0u);
	EXPECT_EQ(boxart.downloadProgress().games, 0u);
}

TEST_F(ScreenScraperQueueTest, LaunchBoxFallbackKeepsBulkWritesAcrossQueueRefills)
{
	seedLaunchBoxJob(0);
	const json catalog = {{"version", 2}, {"downloaded_at", std::time(nullptr)},
		{"games", json::array({{{"id", 9002}, {"name", "Queue Refill Game"},
			{"platform", "Sega Dreamcast"}, {"aliases", json::array()},
			{"images", json::array({{{"file", "queue.png"}, {"region", "World"}, {"type", "Box - Front"}}})},
			{"metadata", json::object()}}})}};
	std::ofstream(root / "launchbox-catalog.json") << catalog.dump();
	std::atomic<int> imageDownloads{0}, lookups{0};
	std::atomic<bool> noSnapshotDuringFirstWrite{false};
	auto session = mockSession(1, [](const std::string&, std::vector<u8>&, std::string&) { return 404; }, lookups);
	auto launchbox = std::make_unique<LaunchBox>([&](const std::string&, std::vector<u8>& bytes, std::string& type) {
		if (++imageDownloads == 1)
		{
			noSnapshotDuringFirstWrite = !std::filesystem::exists(root / "launchbox-matches.json");
			addLaunchBoxJob(1);
		}
		type = "image/png";
		bytes = png();
		return 200;
	});
	run(session, std::move(launchbox));
	EXPECT_TRUE(noSnapshotDuringFirstWrite);
	EXPECT_EQ(1, imageDownloads) << "The second item should reuse the cached provider image";
	EXPECT_EQ(2, lookups);
	std::ifstream snapshot(root / "launchbox-matches.json");
	ASSERT_TRUE(snapshot);
	const json saved = json::parse(snapshot);
	EXPECT_EQ(2u, saved.at("matches").size());
	EXPECT_TRUE(saved.at("matches").contains("disc:serial:QUEUE-1000:2"));
	EXPECT_TRUE(saved.at("matches").contains("disc:serial:QUEUE-1001:2"));
}

TEST_F(ScreenScraperQueueTest, RejectedTgdbLeavesWorkPendingWhilePrimaryContinues)
{
	seedPrepared(1);
	std::atomic<int> lookups{0}, newCovers{0}, tgdbRequests{0};
	auto session = mockSession(1, [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
		if (url.find("box-2D") != std::string::npos)
		{
			if (url.find("jeuid=101&") == std::string::npos)
				return 404;
			++newCovers;
		}
		bytes = png();
		return 200;
	}, lookups);
	auto launchbox = std::make_unique<PipelineScraper>([](GameBoxart& item) {
		item.launchboxSearched = true;
		item.launchboxCheckedMedia |= artwork::coverMedia;
	});
	startQueueAsync(session, std::move(launchbox), [&](const std::string&, std::vector<u8>&, std::string&) {
		++tgdbRequests;
		return 401;
	});
	const auto waitUntilParked = [&](int expectedCovers) {
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
		while (std::chrono::steady_clock::now() < deadline)
		{
			if (boxart.theGamesDbAuthorizationRejected() && boxart.activeMediaProvider() == -1
					&& newCovers == expectedCovers)
				return true;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		return false;
	};
	const bool parked = waitUntilParked(0);
	addPreparedJob(1);
	const bool newWorkFinished = waitUntilParked(1);
	const bool stopped = stopAndJoinQueue();

	EXPECT_TRUE(parked);
	EXPECT_TRUE(newWorkFinished);
	EXPECT_TRUE(stopped);
	EXPECT_EQ(tgdbRequests, 1);
	ASSERT_EQ(queued(), 1u);
	const auto pending = takeWork();
	EXPECT_EQ(pending.screenScraperId, 100u);
	EXPECT_EQ(pending.tgdbCheckedMedia & artwork::coverMedia, 0u);
}

TEST_F(ScreenScraperQueueTest, SlowCoverDoesNotIdleOtherWorkersAndAllCoversPrecedeExtras)
{
	seedPrepared(6);
	std::atomic<int> covers{0}, extras{0}, lookups{0};
	std::atomic<bool> drainedWhileSlow{false}, coverPriority{true};
	std::mutex barrierMutex;
	std::condition_variable barrier;
	auto session = mockSession(2, [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
		if (url.find("box-2D") != std::string::npos)
		{
			if (url.find("jeuid=100&") != std::string::npos)
			{
				std::unique_lock<std::mutex> lock(barrierMutex);
				drainedWhileSlow = barrier.wait_for(lock, std::chrono::seconds(2), [&] { return covers == 5; });
			}
			++covers;
			barrier.notify_all();
		}
		else { if (covers != 6) coverPriority = false; ++extras; }
		bytes = png();
		return 200;
	}, lookups);
	run(session);
	EXPECT_TRUE(drainedWhileSlow);
	EXPECT_TRUE(coverPriority);
	EXPECT_EQ(covers, 6);
	EXPECT_EQ(extras, 6);
	EXPECT_EQ(lookups, 6) << "Cover and extra phases must share their sanitized lookup";
	EXPECT_EQ(queued(), 0u);
	EXPECT_EQ(boxart.downloadProgress().games, 0u);
	EXPECT_FALSE(hasTransientLookups());
}

TEST_F(ScreenScraperQueueTest, ProducerRefillsWorkersWithoutAnotherUiFrame)
{
	seedPrepared(1);
	auto preparing = takeWork();
	std::atomic<int> lookups{0};
	auto session = mockSession(1, [](const std::string&, std::vector<u8>& bytes, std::string&) { bytes = png(); return 200; }, lookups);
	EXPECT_TRUE(runWithProducer(session, preparing));
	EXPECT_EQ(lookups, 1);
	EXPECT_EQ(boxart.downloadProgress().games, 0u);
}

TEST_F(ScreenScraperQueueTest, SettingsGenerationStopsRefillAndPreservesRemainingDownloads)
{
	seedPrepared(4);
	std::atomic<int> downloads{0}, lookups{0};
	auto session = mockSession(1, [&](const std::string&, std::vector<u8>& bytes, std::string&) {
		if (++downloads == 1) stopQueue();
		bytes = png();
		return 200;
	}, lookups);
	run(session);
	EXPECT_EQ(downloads, 1);
	EXPECT_EQ(boxart.downloadProgress().covers, 3u);
	EXPECT_EQ(boxart.downloadProgress().games, 4u);
	run(session);
	EXPECT_EQ(downloads, 8);
	EXPECT_EQ(lookups, 4);
	EXPECT_EQ(boxart.downloadProgress().games, 0u);
}

TEST_F(ScreenScraperQueueTest, RefreshDoesNotWaitForScreenScraperAndAcceptsNewWork)
{
	media.path = "/games/Game 0.chd";
	media.fileName = "Game 0.chd";
	media.name = "Game 0";
	seedPrepared(1);
	BlockedRequest blocked;
	std::atomic<int> lookups{0};
	auto activeSession = mockSession(1, [&](const std::string&, std::vector<u8>& bytes, std::string&) {
		blocked.wait();
		bytes = png();
		return 200;
	}, lookups);
	startQueueAsync(activeSession);
	const bool requestEntered = blocked.waitForEntry(std::chrono::seconds(5));

	// Run refreshCache on a separate caller so a regression cannot hang this test.
	// The blocker is always released before either async future is joined.
	std::future<void> refresh;
	std::future<void> repeatedRefresh;
	bool refreshReturnedWhileBlocked = false;
	bool repeatedRefreshReturnedWhileBlocked = false;
	if (requestEntered)
	{
		refresh = std::async(std::launch::async, [&] { boxart.refreshCache(); });
		refreshReturnedWhileBlocked = refresh.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
		if (refreshReturnedWhileBlocked)
		{
			refresh.get();
			repeatedRefresh = std::async(std::launch::async, [&] { boxart.refreshCache(); });
			repeatedRefreshReturnedWhileBlocked = repeatedRefresh.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
		}
	}
	blocked.release();
	if (refresh.valid()) refresh.get();
	if (repeatedRefresh.valid()) repeatedRefresh.get();
	const bool refreshFinished = finishCacheRefresh();
	if (!refreshFinished)
		boxart.term(); // Reap refresh before TearDown touches screenFetching.

	EXPECT_TRUE(requestEntered) << "The ScreenScraper worker did not reach the mocked image request";
	EXPECT_TRUE(refreshReturnedWhileBlocked) << "Refresh waited for the active HTTP request";
	EXPECT_TRUE(repeatedRefreshReturnedWhileBlocked) << "A repeated refresh waited for the active HTTP request";
	EXPECT_TRUE(refreshFinished) << "The refresh worker did not finish after its request was released";
	if (!requestEntered || !refreshFinished)
		return;

	const GameBoxart refreshed = boxart.getCachedBoxart(media);
	EXPECT_TRUE(refreshed.screenScraperMedia.empty()) << "The stale in-flight result must not be published";

	// Mark the new offline scan as complete, then verify online work can be queued
	// and published after the refresh future has been reaped.
	config::FetchBoxart = true;
	EXPECT_TRUE(setOfflineArtState(refreshed, OfflineArtState::NoArtwork));
	const GameBoxart queued = queue(artwork::coverMedia | artwork::metadataMedia);
	ASSERT_TRUE(queued.busy);
	std::atomic<int> refreshedLookups{0};
	auto readySession = mockSession(1, [](const std::string&, std::vector<u8>& bytes, std::string&) {
		bytes = png();
		return 200;
	}, refreshedLookups);
	run(readySession);
	EXPECT_EQ(boxart.getCachedBoxart(media).screenScraperMedia.count("cover"), 1u);
}

// Opt in explicitly: ordinary test runs must never consume a user's API quota.
TEST(ScreenScraperLiveTest, DISABLED_ConnectsGuestWithoutPersonalCredentials)
{
	const char *output = std::getenv("HOLLYCAST_SCREENSCRAPER_LIVE_OUTPUT");
	if (!output || !*output)
		GTEST_SKIP() << "Opt in to a live guest connection check.";
	ASSERT_TRUE(screenscraper::developerConfigured());
	// Exercise automatic startup without a personal account or an explicit login.
	const auto session = screenscraper::currentSession();
	ASSERT_TRUE(session);
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
	auto account = screenscraper::status();
	while (account.connecting && std::chrono::steady_clock::now() < deadline)
	{
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
		account = screenscraper::status();
	}
	EXPECT_TRUE(account.connected) << account.message;
	EXPECT_FALSE(account.personalAccount);
	EXPECT_GT(account.maxThreads, 0);
	screenscraper::disconnect();
}

TEST(ScreenScraperLiveTest, DISABLED_RecoversPreviouslyUnmatchedDreamcastTitles)
{
	const char *output = std::getenv("HOLLYCAST_SCREENSCRAPER_LIVE_OUTPUT");
	if (!output || !*output) GTEST_SKIP() << "Set a live output directory for manual verification.";
	const auto session = screenscraper::currentSession();
	ASSERT_TRUE(session);
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
	auto account = screenscraper::status();
	while (account.connecting && std::chrono::steady_clock::now() < deadline)
	{
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
		account = screenscraper::status();
	}
	ASSERT_TRUE(account.connected) << account.message;
	ScreenScraper scraper(session);
	const std::string base = std::string(output) + '/';
	ASSERT_TRUE(scraper.initialize(base));
	struct Title { const char *file; const char *header; u32 id; u32 region; };
	const Title titles[] = {
		{"90 Minutes - Sega Championship Football (Europe).chd", "90MINUTES -SEGA CHAMPIONSHIP FOOTBALL-", 13696, GameBoxart::EUROPE},
		{"AeroWings 2 - Airstrike (USA).chd", "AEROWINGS 2 AIR STRIKE", 13738, GameBoxart::USA},
		{"Capcom vs. SNK (USA).chd", "CAPCOM VS SNK", 13565, GameBoxart::USA},
		{"Dragons Blood (Europe).chd", "DRAGONS_BLOOD", 13573, GameBoxart::EUROPE},
	};
	for (const auto& title : titles)
	{
		SCOPED_TRACE(title.file);
		GameBoxart art;
		art.fileName = title.file;
		art.name = title.file;
		art.searchName = title.header;
		art.region = title.region;
		art.requestedMedia = screenscraper::coverMedia;
		try { scraper.scrape(art); }
		catch (...) { FAIL() << session->status().message; }
		EXPECT_EQ(art.screenScraperId, title.id);
		EXPECT_EQ(art.screenScraperMedia.count("cover"), 1u);
		std::ofstream(std::filesystem::u8path(base + std::to_string(title.id) + "-result.json")) << art.to_json(base).dump(2);
		std::cout << "Live match: " << title.file << " -> " << art.screenScraperId << std::endl;
	}
	screenscraper::disconnect();
}

TEST(ScreenScraperLiveTest, DISABLED_DownloadsDreamcastMetadataAndArtwork)
{
	const char *output = std::getenv("HOLLYCAST_SCREENSCRAPER_LIVE_OUTPUT");
	if (!output || !*output)
		GTEST_SKIP() << "Set HOLLYCAST_SCREENSCRAPER_LIVE_OUTPUT for a manual live scrape.";
	ASSERT_TRUE(screenscraper::developerConfigured());
	const char *username = std::getenv("HOLLYCAST_SCREENSCRAPER_TEST_USER");
	const char *password = std::getenv("HOLLYCAST_SCREENSCRAPER_TEST_PASSWORD");
	screenscraper::connect(username ? username : "", password ? password : "");
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
	auto account = screenscraper::status();
	while (account.connecting && std::chrono::steady_clock::now() < deadline)
	{
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
		account = screenscraper::status();
	}
	ASSERT_TRUE(account.connected) << account.message;
	const auto session = screenscraper::currentSession();
	ScreenScraper scraper(session);
	const std::string base = std::string(output) + '/';
	ASSERT_TRUE(scraper.initialize(base));
	GameBoxart art;
	art.fileName = "Sonic Adventure (USA).chd";
	art.name = "Sonic Adventure";
	art.searchName = "SONIC ADVENTURE";
	art.region = GameBoxart::USA;
	art.requestedMedia = screenscraper::allMedia;
	try { scraper.scrape(art); }
	catch (...) { FAIL() << session->status().message; }
	ASSERT_NE(art.screenScraperId, 0u);
	EXPECT_FALSE(art.overview.empty());
	EXPECT_FALSE(art.releaseDate.empty());
	EXPECT_FALSE(art.developer.empty());
	EXPECT_FALSE(art.publisher.empty());
	EXPECT_FALSE(art.genre.empty());
	EXPECT_FALSE(art.players.empty());
	EXPECT_EQ(art.screenScraperMedia.count("cover"), 1u);
	EXPECT_EQ(art.screenScraperMedia.count("spine"), 1u);
	for (const auto& media : art.screenScraperMedia)
		EXPECT_TRUE(std::filesystem::is_regular_file(std::filesystem::u8path(media.second)));
	std::ofstream(std::filesystem::u8path(base + "live-result.json")) << art.to_json(base).dump(2);
	std::cout << "Live ScreenScraper: " << (account.personalAccount ? "personal account" : "guest")
		<< ", allowed threads=" << account.maxThreads << ", game=" << art.screenScraperId
		<< ", downloaded image types=" << art.screenScraperMedia.size() << std::endl;
	screenscraper::disconnect();
}

TEST_F(ScreenScraperTest, ConcurrentDiscEntriesShareDownloadsAndUnavailableResults)
{
	for (bool missing : {false, true})
	{
		std::atomic<int> images{0};
		std::mutex gateMutex;
		std::condition_variable gate;
		int lookups = 0;
		auto session = std::make_shared<Session>(credentials(), [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
			if (url.find("ssuserInfos.php") != std::string::npos) return reply(bytes, {{"ssuser", user(10)}});
			if (url.find("jeuInfos.php") != std::string::npos)
			{
				std::unique_lock<std::mutex> lock(gateMutex);
				++lookups; gate.notify_all();
				EXPECT_TRUE(gate.wait_for(lock, std::chrono::seconds(2), [&] { return lookups == 10; }));
				return reply(bytes, {{"jeu", game()}});
			}
			++images;
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
			bytes = missing ? std::vector<u8>{} : png();
			return missing ? 404 : 200;
		});
		session->login();
		ScreenScraper scraper(session);
		ASSERT_TRUE(scraper.initialize((root / (missing ? "missing" : "present")).string()));
		std::vector<GameBoxart> discs(10, item());
		for (size_t i = 0; i < discs.size(); ++i)
		{
			discs[i].gamePath += std::to_string(i);
			discs[i].screenScraperId = 1234;
		}
		scraper.scrape(discs);
		EXPECT_EQ(images, 1) << "Matching discs share the game/type/region image request";
		for (const auto& disc : discs)
		{
			EXPECT_FALSE(needsMedia(disc, coverMedia));
			if (!missing) EXPECT_EQ(disc.boxartPath, discs.front().boxartPath);
		}
		scraper.scrape(discs);
		EXPECT_EQ(images, 1);
		EXPECT_EQ(lookups, 10);
	}
}

TEST_F(ScreenScraperTest, UnrelatedImagesWithCollidingCacheHashesDownloadConcurrently)
{
	const std::string base = root.u8string() + '/';
	const auto oldLockSlot = [&](u32 id) {
		return std::hash<std::string>{}(base + "screenscraper/" + std::to_string(id) + "-box-2D-us.png") % 64;
	};
	const u32 firstId = 100;
	u32 secondId = firstId + 1;
	while (oldLockSlot(firstId) != oldLockSlot(secondId)) ++secondId;
	std::mutex gateMutex;
	std::condition_variable gate;
	int downloads = 0;
	bool overlapped = true;
	auto session = std::make_shared<Session>(credentials(), [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
		if (url.find("ssuserInfos.php") != std::string::npos) return reply(bytes, {{"ssuser", user(2)}});
		if (url.find("jeuInfos.php") != std::string::npos)
		{
			auto response = game();
			response["id"] = url.substr(url.find("&gameid=") + 8);
			return reply(bytes, {{"jeu", response}});
		}
		{
			std::unique_lock<std::mutex> lock(gateMutex);
			++downloads;
			gate.notify_all();
			if (!gate.wait_for(lock, std::chrono::seconds(2), [&] { return downloads == 2; })) overlapped = false;
		}
		bytes = png();
		return 200;
	});
	session->login();
	ScreenScraper scraper(session);
	ASSERT_TRUE(scraper.initialize(base));
	std::vector<GameBoxart> games(2, item());
	games[0].screenScraperId = firstId;
	games[1].screenScraperId = secondId;
	games[1].gamePath += "-other";
	scraper.scrape(games);
	EXPECT_TRUE(overlapped) << "Different cache paths must not share a lock held during network I/O";
	EXPECT_EQ(downloads, 2);
	EXPECT_NE(games[0].boxartPath, games[1].boxartPath);
	for (const auto& game : games) EXPECT_TRUE(std::filesystem::is_regular_file(game.boxartPath));
}

TEST_F(ScreenScraperTest, MetadataOnlyDoesNotDownloadImagesAndCompletesOnce)
{
	int lookups = 0, images = 0;
	auto session = std::make_shared<Session>(credentials(), [&](const std::string& url, std::vector<u8>& bytes, std::string&) {
		if (url.find("ssuserInfos.php") != std::string::npos) return reply(bytes, {{"ssuser", user()}});
		if (url.find("jeuRecherche.php") != std::string::npos)
		{
			++lookups; return reply(bytes, {{"jeux", json::array({game()})}});
		}
		++images; bytes = png(); return 200;
	});
	session->login();
	ScreenScraper scraper(session);
	ASSERT_TRUE(scraper.initialize(root.u8string() + '/'));
	auto art = item(); art.requestedMedia = artwork::metadataMedia;
	scraper.scrape(art); scraper.scrape(art);
	EXPECT_EQ(lookups, 1); EXPECT_EQ(images, 0);
	EXPECT_EQ(art.developer, "Sonic Team");
	EXPECT_EQ(art.screenScraperCheckedMedia, 0u);
	EXPECT_FALSE(screenscraper::needsMedia(art, artwork::metadataMedia));
}
