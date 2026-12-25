// Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#include "gtest/gtest.h"
#include "imgread/common.h"

#include <algorithm>
#include <cstring>

namespace
{
struct CountingFile final : hostfs::StdFile
{
	CountingFile(size_t sectors, u32 width, u8 marker = 1)
		: StdFile(nullptr), data(sectors * width)
	{
		for (size_t i = 0; i < sectors; ++i)
			std::fill_n(data.data() + i * width, width, marker + i);
	}

	int seek(s64 offset, int whence) override
	{
		++seeks;
		if (offset < 0 || static_cast<u64>(offset) > data.size() || whence != SEEK_SET)
			return -1;
		position = static_cast<size_t>(offset);
		return 0;
	}

	size_t read(void *buffer, size_t size, size_t count) override
	{
		++reads;
		const auto bytes = std::min(data.size() - position, size * count);
		if (bytes != 0)
			std::memcpy(buffer, data.data() + position, bytes);
		position += bytes;
		return bytes / size;
	}

	std::vector<u8> data;
	size_t position = 0;
	int seeks = 0, reads = 0;
};

CountingFile& addTrack(Disc& disc, u32 fad, u32 count, u32 width, u8 marker = 1)
{
	auto *file = new CountingFile(count, width, marker);
	Track track;
	track.StartFAD = fad;
	track.EndFAD = fad + count - 1;
	track.file = new RawTrackFile(file, 0, fad, width);
	disc.tracks.push_back(track);
	return *file;
}
}

TEST(RawTrackTest, ContiguousBatchesAndIndividualReadsOnlySeekOnReposition)
{
	for (u32 width : {2048, 2352})
	{
		Disc disc;
		auto& file = addTrack(disc, 45150, 1100, width);
		std::vector<u8> data(1024 * width);
		bool error = true;
		ASSERT_EQ(1024U, disc.ReadSectors(45150, 1024, data.data(), width, false, nullptr, &error));
		EXPECT_FALSE(error);
		EXPECT_TRUE(std::equal(data.begin(), data.end(), file.data.begin()));
		EXPECT_EQ(1, file.reads);
		EXPECT_EQ(1, file.seeks);
		for (u32 i = 1024; i < 1100; ++i)
		{
			ASSERT_EQ(1U, disc.ReadSectors(45150 + i, 1, data.data(), width));
			ASSERT_EQ(static_cast<u8>(1 + i), data[0]);
		}
		EXPECT_EQ(1, file.seeks);
		ASSERT_EQ(1U, disc.ReadSectors(45157, 1, data.data(), width));
		EXPECT_EQ(8U, data[0]);
		EXPECT_EQ(2, file.seeks);
	}
}

TEST(RawTrackTest, ShortBatchRetriesBySectorAndResynchronizes)
{
	Disc disc;
	auto& file = addTrack(disc, 150, 4, 2048);
	file.data.resize(2048 * 2 + 20);
	std::vector<u8> out(2048 * 4, 0xff);
	bool error = false;
	EXPECT_EQ(4U, disc.ReadSectors(150, 4, out.data(), 2048, false, nullptr, &error));
	EXPECT_TRUE(error);
	EXPECT_TRUE(std::equal(out.begin(), out.begin() + 4096, file.data.begin()));
	EXPECT_TRUE(std::all_of(out.begin() + 4096, out.end(), [](u8 byte) { return byte == 0; }));
	EXPECT_EQ(1U, disc.ReadSectors(151, 1, out.data(), 2048, false, nullptr, &error));
	EXPECT_FALSE(error);
	EXPECT_EQ(2U, out[0]);
}

TEST(RawTrackTest, HigherPriorityPregapAndLeadOutLimitTheFastPath)
{
	Disc disc;
	addTrack(disc, 150, 12, 2048);
	addTrack(disc, 153, 3, 2048, 41);
	disc.tracks.back().ReadStartFAD = 153;
	disc.tracks.back().StartFAD = 154;
	disc.LeadOut.StartFAD = 157;
	std::vector<u8> out(2048 * 8, 0xff);
	ASSERT_EQ(7U, disc.ReadSectors(150, 8, out.data(), 2048, true));
	const u8 expected[] = {1, 2, 3, 41, 42, 43, 7, 0xff};
	for (size_t i = 0; i < std::size(expected); ++i)
		EXPECT_EQ(expected[i], out[i * 2048]);
}

TEST(RawTrackTest, ModeConversionAndCancellationKeepSectorSemantics)
{
	Disc disc;
	auto& file = addTrack(disc, 150, 2, 2352);
	file.data[15] = 1;
	file.data[16] = 0xa1;
	file.data[2352 + 15] = 2;
	file.data[2352 + 24] = 0xb2;
	std::vector<u8> out(4096);
	ASSERT_EQ(2U, disc.ReadSectors(150, 2, out.data(), 2048));
	EXPECT_EQ(0xa1, out[0]);
	EXPECT_EQ(0xb2, out[2048]);
	EXPECT_EQ(1, file.seeks);

	LoadProgress progress{};
	progress.cancelled = true;
	out.resize(2 * 2352);
	EXPECT_THROW(disc.ReadSectors(150, 2, out.data(), 2352, false, &progress), LoadCancelledException);
	EXPECT_EQ(1, file.seeks);
}
