// Portions Copyright 2026 The Hollycast Authors
#include "gtest/gtest.h"
#include "imgread/common.h"
#include "hw/gdrom/gdrom_if.h"
#include "hw/gdrom/gdromv3.h"
#include <memory>

extern Disc *disc;

class GdromSubcodeTest : public ::testing::Test {
protected:
	void SetUp() override
	{
		testDisc.reset(OpenDisc(FLYCAST_TEST_FILES "/test_cues/subcode/subcode.cue"));
		ASSERT_NE(nullptr, testDisc);
		disc = testDisc.get();
		cdda.status = cdda_t::NoInfo;
	}

	void TearDown() override
	{
		disc = previousDisc;
		cdda = previousCdda;
	}

	Disc *const previousDisc = disc;
	const cdda_t previousCdda = cdda;
	std::unique_ptr<Disc> testDisc;
	u8 reply[100] {};
};

TEST_F(GdromSubcodeTest, MediaCatalogNumber)
{
	ASSERT_EQ(0x18u, gd_get_subcode(2, 150, reply));
	ASSERT_EQ(0x15, reply[1]);	// No audio status
	ASSERT_EQ(2, reply[4]);		// Format code
	ASSERT_EQ(0x80, reply[8]);	// MCVal
	ASSERT_EQ(0, memcmp(&reply[9], "0731453345927", 13));
}

TEST_F(GdromSubcodeTest, NoMediaCatalogNumber)
{
	disc->catalog.clear();

	ASSERT_EQ(0x18u, gd_get_subcode(2, 150, reply));
	ASSERT_EQ(0, reply[8]);		// MCVal
	ASSERT_EQ(0, memcmp(&reply[9], "0000000000000", 13));
}

TEST_F(GdromSubcodeTest, Isrc)
{
	// Audio track with ISRC USPR39640267
	ASSERT_EQ(0x18u, gd_get_subcode(3, 150, reply));
	ASSERT_EQ(0x15, reply[1]);	// No audio status
	ASSERT_EQ(3, reply[4]);		// Format code
	ASSERT_EQ(0x80, reply[8]);	// TCVal
	const u8 isrc[12] = {
		0x25, 0x23, 0x20, 0x22, 0x03,				// U S P R 3: 6-bit subcode Q characters
		0x39, 0x36, 0x34, 0x30, 0x32, 0x36, 0x37	// 9 6 4 0 2 6 7
	};
	ASSERT_EQ(0, memcmp(&reply[9], isrc, sizeof(isrc)));
}

TEST_F(GdromSubcodeTest, NoIsrc)
{
	// The second audio track shares a file with the first. The data track has its own file.
	ASSERT_EQ(3u, disc->tracks.size());
	const u8 isrc[12] = { 0, 0, 0, 0, 0, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30 };
	for (u32 fad : { 152u, 154u })
	{
		ASSERT_EQ(0x18u, gd_get_subcode(3, fad, reply));
		EXPECT_EQ(0, reply[8]);
		EXPECT_EQ(0, memcmp(&reply[9], isrc, sizeof(isrc)));
	}
}

TEST_F(GdromSubcodeTest, PausedAudioSelectsCurrentTrack)
{
	cdda.status = cdda_t::Paused;
	cdda.CurrAddr.FAD = 150;
	ASSERT_EQ(0x18u, gd_get_subcode(3, 154, reply));
	EXPECT_EQ(0x12, reply[1]);
	EXPECT_EQ(0x80, reply[8]);
}

TEST_F(GdromSubcodeTest, InvalidMetadata)
{
	disc->catalog = "073145334592X";
	ASSERT_EQ(0x18u, gd_get_subcode(2, 150, reply));
	EXPECT_EQ(0, reply[8]);
	EXPECT_EQ(0, memcmp(&reply[9], "0000000000000", 13));

	ASSERT_FALSE(disc->tracks.empty());
	disc->tracks[0].isrc = "USPR3964026X";
	ASSERT_EQ(0x18u, gd_get_subcode(3, 150, reply));
	EXPECT_EQ(0, reply[8]);
	EXPECT_EQ(0x30, reply[20]);
}
