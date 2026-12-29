// Portions Copyright 2026 The Hollycast Authors
#include <gtest/gtest.h>

#include "../../shell/libretro/libretro_helpers.h"

TEST(LibretroHelpersTest, SerializePaddingIsZeroedWithoutChangingPayload)
{
	unsigned char buffer[] = { 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc };
	clearSerializePadding(buffer, sizeof(buffer), 3);

	EXPECT_EQ(buffer[0], 0x12);
	EXPECT_EQ(buffer[1], 0x34);
	EXPECT_EQ(buffer[2], 0x56);
	EXPECT_EQ(buffer[3], 0);
	EXPECT_EQ(buffer[4], 0);
	EXPECT_EQ(buffer[5], 0);
}

TEST(LibretroHelpersTest, SerializePaddingHandlesExactFitAndNullBuffer)
{
	unsigned char buffer[] = { 0x12, 0x34, 0x56 };
	clearSerializePadding(buffer, sizeof(buffer), sizeof(buffer));
	clearSerializePadding(nullptr, 4, 1);
	EXPECT_EQ(buffer[0], 0x12);
	EXPECT_EQ(buffer[1], 0x34);
	EXPECT_EQ(buffer[2], 0x56);
}
