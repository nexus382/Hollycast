// Portions Copyright 2026 The Hollycast Authors
#include "gtest/gtest.h"
#include "chdconvert/chdconvert.h"
#include <libchdr/chd.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <set>

namespace {
namespace fs = std::filesystem;

class ChdConversionTest : public ::testing::Test
{
protected:
	fs::path root;
	chdconvert::ConversionOptions options;
	std::unique_ptr<chd_file, decltype(&chd_close)> image{nullptr, chd_close};
	std::string bytes;

	void SetUp() override
	{
		const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
		const auto path = fs::temp_directory_path() / ("hollycast-chd-" + std::to_string(nonce));
		ASSERT_TRUE(fs::create_directory(path));
		root = path;
		ASSERT_TRUE(fs::create_directory(root / "output"));
		options.outputDirectory = (root / "output").string();
		options.compressionProfile = chdconvert::CompressionProfile::Fast;
	}

	void TearDown() override
	{
		image.reset();
		if (!root.empty())
		{
			std::error_code error;
			fs::remove_all(root, error);
			EXPECT_FALSE(error) << error.message();
		}
	}

	void writeFile(const char *name, const std::string& data)
	{
		std::ofstream file(root / name, std::ios::binary);
		file.write(data.data(), data.size());
		file.close();
		ASSERT_TRUE(file.good()) << name;
	}

	chdconvert::ConversionResult convert(const char *name)
	{
		return chdconvert::runSingleConversion((root / name).string(), options);
	}

	void readBack(const char *source)
	{
		const auto result = convert(source);
		ASSERT_TRUE(result.success) << result.message;
		chd_file *file = nullptr;
		ASSERT_EQ(CHDERR_NONE, chd_open(result.outputPath.c_str(), CHD_OPEN_READ, nullptr, &file));
		image.reset(file);
		const auto *header = chd_get_header(file);
		ASSERT_NE(nullptr, header);
		ASSERT_GT(header->hunkbytes, 0u);
		ASSERT_LE(header->hunkbytes, 1024u * 1024);
		ASSERT_LE(header->logicalbytes, 8u * 1024 * 1024);
		std::vector<char> hunk(header->hunkbytes);
		for (uint32_t i = 0; bytes.size() < header->logicalbytes; ++i)
		{
			ASSERT_EQ(CHDERR_NONE, chd_read(file, i, hunk.data()));
			bytes.append(hunk.data(), std::min<size_t>(hunk.size(), header->logicalbytes - bytes.size()));
		}
	}

	void checkTrack(uint32_t tag, uint32_t index, const char *expected)
	{
		char metadata[256]{};
		ASSERT_EQ(CHDERR_NONE, chd_get_metadata(image.get(), tag, index, metadata, sizeof(metadata) - 1,
				nullptr, nullptr, nullptr));
		EXPECT_NE(std::string::npos, std::string(metadata).find(expected)) << metadata;
	}
};

TEST_F(ChdConversionTest, MixedFolderIncludesNestedGamesButNotCompanionTracks)
{
	fs::create_directories(root / "games" / "disc");
	writeFile("one.iso", std::string(2048, 'a'));
	writeFile("games/two.cdi", "invalid");
	writeFile("games/disc/track.iso", std::string(2048, 'b'));
	writeFile("games/disc/three.cue", "FILE \"track.iso\" BINARY\n  TRACK 01 MODE1/2048\n    INDEX 01 00:00:00\n");
	const auto found = chdconvert::collectConvertibleSources(root.string(), true);
	ASSERT_EQ(3u, found.size());
	for (const auto& path : found)
		EXPECT_NE("track.iso", fs::path(path).filename().string());
	EXPECT_FALSE(convert("games/two.cdi").success);
	EXPECT_FALSE(fs::exists(root / "two.chd"));
}

TEST_F(ChdConversionTest, CdiPreservesSessionPregapAndAudioOrder)
{
	// DiscJuggler v2 with one audio track and one bootable Mode 2 track.
	std::string data(150 * 2352, '\0');
	data += std::string("ab") + std::string(2350, 'c');
	data += std::string(150 * 2336, 'p') + std::string(2336, 'd');
	const uint32_t header = data.size();
	auto append = [&](uint32_t value, unsigned width = 4) {
		for (unsigned i = 0; i < width; ++i)
			data.push_back(static_cast<char>(value >> (8 * i)));
	};
	append(2, 2);
	for (unsigned session = 0; session < 2; ++session)
	{
		append(1, 2);
		append(0);
		for (int i = 0; i < 2; ++i)
			data.append("\0\0\1\0\0\0\xff\xff\xff\xff", 10);
		data.append(30, '\0');
		append(150);
		append(1);
		data.append(6, '\0');
		append(session ? 2 : 0);
		data.append(12, '\0');
		append(session ? 11401 : 0);
		append(151);
		data.append(16, '\0');
		append(session ? 1 : 2);
		data.append(29 + 12, '\0');
	}
	append(0x80000004);
	append(header);
	writeFile("game.cdi", data);
	ASSERT_NO_FATAL_FAILURE(readBack("game.cdi"));
	EXPECT_EQ("ba", bytes.substr(0, 2));
	checkTrack(CDROM_TRACK_METADATA2_TAG, 1, "PREGAP:150 PGTYPE:VMODE2 ");
	EXPECT_EQ(std::string(2336, 'd'), bytes.substr((4 + 150) * 2448, 2336));
}

TEST_F(ChdConversionTest, MissingFinalGdiTrack)
{
	writeFile("track.bin", std::string(2048, 'a'));
	writeFile("disc.gdi", "2\n1 0 4 2048 track.bin 0\n2 1 4 2048 missing.bin 0\n");
	const auto result = convert("disc.gdi");
	EXPECT_FALSE(result.success);
	EXPECT_NE(std::string::npos, result.message.find("missing.bin")) << result.message;
	EXPECT_TRUE(fs::is_empty(root / "output"));
}

TEST_F(ChdConversionTest, GdiSkipsPrefixAndCountsOnlyPayload)
{
	const std::string payload(2048, 'b');
	writeFile("track.bin", std::string(2048, 'a') + payload);
	writeFile("disc.gdi", "1\n1 0 4 2048 track.bin 2048\n");
	ASSERT_NO_FATAL_FAILURE(readBack("disc.gdi"));
	EXPECT_EQ(payload, bytes.substr(0, payload.size()));
	checkTrack(GDROM_TRACK_METADATA_TAG, 0, "FRAMES:1 PAD:0 ");
}

TEST_F(ChdConversionTest, BinMustBeReferencedByCue)
{
	writeFile("audio.bin", std::string(2352, 'a'));
	writeFile("other.bin", std::string(2352, 'b'));
	writeFile("disc.cue", "FILE \"audio.bin\" BINARY\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n");
	EXPECT_TRUE(chdconvert::planConversion((root / "audio.bin").string()).canRunNow);
	EXPECT_FALSE(chdconvert::planConversion((root / "other.bin").string()).canRunNow);
	EXPECT_FALSE(convert("other.bin").success);
	EXPECT_TRUE(fs::is_empty(root / "output"));
}

TEST_F(ChdConversionTest, FolderSkipsTrackFiles)
{
	writeFile("disc.bin", std::string(2352, 'a'));
	writeFile("disc.cue", "FILE \"disc.bin\" BINARY\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n");
	writeFile("data.iso", std::string(2048, 'd'));
	writeFile("data.cue", "FILE \"data.iso\" BINARY\n  TRACK 01 MODE1/2048\n    INDEX 01 00:00:00\n");
	writeFile("dvd.iso", std::string(2048, 'b'));
	writeFile("other.bin", std::string(2352, 'c'));
	for (bool recursive : {false, true})
	{
		const auto sources = chdconvert::collectConvertibleSources(root.string(), recursive);
		std::set<std::string> names;
		for (const auto& path : sources)
			names.insert(fs::path(path).filename().string());
		EXPECT_EQ(3u, sources.size());
		EXPECT_EQ((std::set<std::string>{"data.cue", "disc.cue", "dvd.iso"}), names);
	}
}

TEST_F(ChdConversionTest, AmbiguousBinRequiresExplicitCue)
{
	writeFile("track.bin", std::string(2352, 't'));
	for (const auto *name : {"first.cue", "second.cue"})
		writeFile(name, "FILE \"track.bin\" BINARY\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n");
	EXPECT_FALSE(convert("track.bin").success);
	EXPECT_TRUE(fs::is_empty(root / "output"));
}

TEST_F(ChdConversionTest, CancelledScanReturnsNoPartialBatch)
{
	writeFile("a.iso", std::string(2048, 'a'));
	writeFile("b.iso", std::string(2048, 'b'));
	int calls = 0;
	const auto sources = chdconvert::collectConvertibleSources(root.string(), false, [&] { return ++calls == 2; });
	EXPECT_EQ(2, calls);
	EXPECT_TRUE(sources.empty());
}

TEST_F(ChdConversionTest, GdiPreservesTrackGap)
{
	writeFile("first.bin", std::string(2048, 'a'));
	writeFile("last.bin", std::string(2048, 'b'));
	writeFile("disc.gdi", "2\n1 0 4 2048 first.bin 0\n2 4 4 2048 last.bin 0\n");
	ASSERT_NO_FATAL_FAILURE(readBack("disc.gdi"));
	checkTrack(GDROM_TRACK_METADATA_TAG, 0, "FRAMES:4 PAD:3 ");
	ASSERT_GE(bytes.size(), 5u * 2448);
	EXPECT_EQ('a', bytes[0]);
	EXPECT_EQ(std::string(3 * 2448, '\0'), bytes.substr(2448, 3 * 2448));
	EXPECT_EQ('b', bytes[4 * 2448]);
}

TEST_F(ChdConversionTest, EmbeddedAudioPregap)
{
	writeFile("audio.bin", std::string(4 * 2352, 'a') + std::string(2352, 'p') + std::string(2352, 'b'));
	writeFile("disc.cue", "FILE \"audio.bin\" BINARY\n"
			"  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n"
			"  TRACK 02 AUDIO\n    INDEX 00 00:00:04\n    INDEX 01 00:00:05\n");
	ASSERT_NO_FATAL_FAILURE(readBack("disc.cue"));
	checkTrack(CDROM_TRACK_METADATA2_TAG, 1, "PREGAP:1 PGTYPE:VAUDIO ");
	// CD CHDs use 2352 data bytes and 96 subchannel bytes per frame.
	ASSERT_GE(bytes.size(), 6u * 2448);
	EXPECT_EQ('p', bytes[4 * 2448]);
	EXPECT_EQ('b', bytes[5 * 2448]);
}

TEST_F(ChdConversionTest, PreflightValidatesTracksWithoutPublishing)
{
	writeFile("bad.gdi", "1\n1 0 4 2048 missing.bin 0\n");
	writeFile("bad.iso", std::string(2049, 'x'));
	writeFile("good.iso", std::string(2048, 'x'));
	EXPECT_FALSE(chdconvert::preflight((root / "bad.gdi").string(), options).success);
	EXPECT_FALSE(chdconvert::preflight((root / "bad.iso").string(), options).success);
	EXPECT_TRUE(chdconvert::preflight((root / "good.iso").string(), options).success);
	EXPECT_TRUE(fs::is_empty(root / "output"));
}

TEST_F(ChdConversionTest, CancelWhileParsingCue)
{
	std::string cue;
	for (int i = 0; i < 1000; ++i)
		cue += "REM comment\n";
	writeFile("long.cue", cue + "FILE \"audio.bin\" BINARY\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n");
	writeFile("audio.bin", std::string(2352, 'a'));
	int polls = 0;
	options.cancelCallback = [&] { return ++polls >= 25; };
	EXPECT_EQ(-4, chdconvert::preflight((root / "long.cue").string(), options).exitCode);
	EXPECT_TRUE(fs::is_empty(root / "output"));
}

TEST_F(ChdConversionTest, MixedFolderSkipsUnrelatedFilesAndPreservesAbandonedOutput)
{
	const auto abandoned = root / "output" / "disc.chd.tmp-123-456";
	std::ofstream(abandoned) << "preserve";
	for (int i = 0; i < 32; ++i)
	{
		const auto name = "game" + std::to_string(i);
		writeFile((name + ".iso").c_str(), std::string(2048, 'b'));
		writeFile((name + ".txt").c_str(), "notes");
	}
	writeFile("track.bin", std::string(2048, 'a'));
	writeFile("disc.gdi", "1\n1 0 4 2048 track.bin 0\n");
	writeFile("audio.bin", std::string(2352, 'a'));
	writeFile("music.cue", "FILE \"audio.bin\" BINARY\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n");
	const auto sources = chdconvert::collectConvertibleSources(root.string(), false);
	ASSERT_EQ(34u, sources.size());
	options.verify = true;
	for (const auto& source : sources)
	{
		ASSERT_TRUE(chdconvert::preflight(source, options).success) << source;
		const auto result = chdconvert::runSingleConversion(source, options);
		ASSERT_TRUE(result.success) << result.message;
		EXPECT_TRUE(fs::exists(source));
	}
	EXPECT_EQ(8u, fs::file_size(abandoned));
}

TEST_F(ChdConversionTest, CancelVerificationRemovesStagingFile)
{
	writeFile("verify.iso", std::string(129 * 2048, 'x'));
	options.verify = true;
	std::atomic<bool> cancel{false};
	options.progressCallback = [&](double, double, const std::string& phase) {
		if (phase == "Verifying CHD...")
			cancel = true;
	};
	options.cancelCallback = [&]() { return cancel.load(); };
	EXPECT_EQ(-4, convert("verify.iso").exitCode);
	EXPECT_TRUE(cancel.load());
	EXPECT_TRUE(fs::is_empty(root / "output"));
}

TEST_F(ChdConversionTest, EmptyIso)
{
	writeFile("disc.iso", "");
	EXPECT_FALSE(convert("disc.iso").success);
	EXPECT_TRUE(fs::is_empty(root / "output"));
}

TEST_F(ChdConversionTest, IsoRoundTripWithPartialFinalHunk)
{
	std::string data(9 * 2048, '\0');
	for (size_t i = 0; i < data.size(); ++i)
		data[i] = static_cast<char>(i % 251);
	writeFile("disc.iso", data);
	ASSERT_NO_FATAL_FAILURE(readBack("disc.iso"));
	EXPECT_EQ(data, bytes);
	// SHA-1 of the original 18,432 bytes, excluding the last hunk's padding.
	const uint8_t expected[] = {
		0xa1, 0x5e, 0xd5, 0xa8, 0xe5, 0x41, 0x2e, 0xa9, 0x65, 0x52,
		0x62, 0xb1, 0x14, 0x46, 0xed, 0x08, 0xdd, 0x39, 0xf8, 0xac
	};
	EXPECT_TRUE(std::equal(std::begin(expected), std::end(expected), chd_get_header(image.get())->rawsha1));
}

TEST_F(ChdConversionTest, AllProfilesRoundTrip)
{
	std::string data(17 * 2048, '\0');
	for (size_t i = 0; i < data.size(); ++i)
		data[i] = static_cast<char>(i % 47);
	writeFile("disc.iso", data);
	for (auto profile : {chdconvert::CompressionProfile::Fast, chdconvert::CompressionProfile::Balanced,
			chdconvert::CompressionProfile::HighCompression, chdconvert::CompressionProfile::MaxArchive})
	{
		SCOPED_TRACE(chdconvert::describeCompressionProfile(profile));
		options.verify = true;
		options.compressionProfile = profile;
		options.outputFileSuffix = "-" + std::to_string(static_cast<int>(profile));
		bytes.clear();
		ASSERT_NO_FATAL_FAILURE(readBack("disc.iso"));
		EXPECT_EQ(data, bytes);
	}
}

TEST_F(ChdConversionTest, ReusedHunkBuffersPreserveFinalSector)
{
	// Cross the 256-hunk work ring and end on a half hunk.
	std::string data(515 * 2048, '\0');
	for (size_t i = 0; i < data.size(); ++i)
		data[i] = static_cast<char>((i / 2048 + i % 31) % 251);
	writeFile("disc.iso", data);
	ASSERT_NO_FATAL_FAILURE(readBack("disc.iso"));
	EXPECT_TRUE(bytes == data);
}

TEST_F(ChdConversionTest, StandaloneDataCd)
{
	options.verify = true;
	options.isoAsCd = true;
	writeFile("data.iso", std::string(2048, 'c'));
	ASSERT_NO_FATAL_FAILURE(readBack("data.iso"));
	checkTrack(CDROM_TRACK_METADATA2_TAG, 0, "TYPE:MODE1 ");
	EXPECT_EQ(std::string(2048, 'c'), bytes.substr(0, 2048));
}

TEST_F(ChdConversionTest, ConcurrentGamesKeepVerificationAndCancellationSeparate)
{
	options.verify = true;
	options.compressionThreads = 2;
	const std::string data(1024 * 1024 + 2048, 'a');
	writeFile("first.iso", data);
	writeFile("second.iso", std::string(data.size(), 'b'));

	auto cancelled = std::async(std::launch::async, [&] {
		auto other = options;
		std::atomic<bool> cancel{false};
		other.cancelCallback = [&] { return cancel.load(); };
		other.progressCallback = [&](double, double, const std::string& phase) {
			if (phase == "Verifying CHD...")
				cancel.store(true);
		};
		return chdconvert::runSingleConversion((root / "second.iso").string(), other);
	});
	ASSERT_NO_FATAL_FAILURE(readBack("first.iso"));
	EXPECT_EQ(data, bytes);
	EXPECT_EQ(-4, cancelled.get().exitCode);
	for (const auto& entry : fs::directory_iterator(root / "output"))
		EXPECT_EQ("first.chd", entry.path().filename().string());
}

TEST_F(ChdConversionTest, CancelBeforePublication)
{
	writeFile("disc.iso", std::string(2048, 'a'));
	std::atomic<bool> cancel{false};
	options.progressCallback = [&](double fraction, double, const std::string&) { cancel = fraction == 1; };
	options.cancelCallback = [&]() { return cancel.load(); };
	const auto result = convert("disc.iso");
	EXPECT_TRUE(cancel.load());
	EXPECT_FALSE(result.success);
	EXPECT_TRUE(fs::is_empty(root / "output"));
}

TEST_F(ChdConversionTest, ExistingOutputIsPreserved)
{
	writeFile("disc.iso", std::string(2048, 'a'));
	writeFile("output/disc.chd", "original");
	EXPECT_FALSE(convert("disc.iso").success);
	std::ifstream file(root / "output/disc.chd", std::ios::binary);
	std::string contents;
	std::getline(file, contents, '\0');
	EXPECT_EQ("original", contents);
	EXPECT_EQ(8u, fs::file_size(root / "output/disc.chd"));
}

TEST_F(ChdConversionTest, OutputCreatedDuringCompressionIsPreserved)
{
	writeFile("disc.iso", std::string(2048, 'a'));
	options.progressCallback = [&](double fraction, double, const std::string&) {
		if (fraction == 1)
			writeFile("output/disc.chd", "created elsewhere");
	};
	EXPECT_FALSE(convert("disc.iso").success);
	std::ifstream file(root / "output/disc.chd", std::ios::binary);
	std::string contents;
	std::getline(file, contents, '\0');
	EXPECT_EQ("created elsewhere", contents);
	EXPECT_EQ(1, std::distance(fs::directory_iterator(root / "output"), fs::directory_iterator()));
}

TEST_F(ChdConversionTest, CancellationAfterCompressionStartsRemovesPartialOutput)
{
	writeFile("disc.iso", std::string(1024 * 2048, 'a'));
	std::atomic<bool> cancel{false};
	options.progressCallback = [&](double, double, const std::string& phase) { cancel = phase == "Compressing..."; };
	options.cancelCallback = [&]() { return cancel.load(); };
	const auto result = convert("disc.iso");
	EXPECT_TRUE(cancel.load());
	EXPECT_FALSE(result.success);
	EXPECT_EQ(-4, result.exitCode);
	EXPECT_TRUE(fs::is_empty(root / "output"));
}
} // namespace
