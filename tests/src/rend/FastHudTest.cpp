// Portions Copyright 2026 The Hollycast Authors
#include <gtest/gtest.h>
#include <limits>

#include "rend/vulkan/fast_hud.h"

namespace
{
class FastHudTest : public ::testing::Test
{
protected:
	void SetUp() override
	{
		projection[0][0] = 2.f / 640;
		projection[1][1] = 2.f / 480;
		scene.verts.resize(4);
		for (unsigned i = 0; i < 4; ++i)
		{
			auto& v = scene.verts[i];
			v.x = 20.f + (i & 1) * 16;
			v.y = 30.f + (i >> 1) * 12;
			v.z = 1.f;
			v.u = (i & 1) * 0.25f;
			v.v = (i >> 1) * 0.25f;
		}
		scene.idx = { 0, 1, 2, 3 };
	}

	bool matches(bool triangleList = false) const
	{
		return fast_hud::isSpriteBatch(scene, 0, static_cast<u32>(scene.idx.size()), triangleList, projection);
	}

	rend_context scene {};
	glm::mat4 projection { 1.f };
};

TEST_F(FastHudTest, AcceptsMergedStripsAndRotatedSortedTriangles)
{
	EXPECT_TRUE(matches());
	scene.idx = { 0, 1, 2, 3, UINT32_MAX, 3, 2, 1, 0 };
	EXPECT_TRUE(matches());
	scene.idx = { 2, 0, 1, 3, 2, 1 };
	EXPECT_TRUE(matches(true));
	scene.idx = { 2, 0, 1, 3, 0, 1 };
	EXPECT_FALSE(matches(true));
}

TEST_F(FastHudTest, MarksSeparateGlyphsAcrossDuplicatedWindingIndices)
{
	for (size_t i = 0; i < 8; ++i)
	{
		auto v = scene.verts[i];
		v.x += 80.f;
		scene.verts.push_back(v);
	}
	scene.idx = { 0, 1, 2, 3, UINT32_MAX, 7, 7, 6, 5, 4, UINT32_MAX, 8, 9, 10, 11 };
	ASSERT_TRUE(matches());
	std::array<u32, 20> tiles {};
	fast_hud::markSprites(tiles, scene, 0, static_cast<u32>(scene.idx.size()), false, glm::mat4(1.f), 640, 480);
	EXPECT_EQ(tiles[1], (1u << 1) | (1u << 5) | (1u << 9));
	scene.idx = { 0, 0, 1, 2 };
	EXPECT_FALSE(matches());
	scene.idx = { 0, 0, 1, 2, 3, 2 };
	EXPECT_FALSE(matches(true));
}

TEST_F(FastHudTest, RejectsInvalidIndicesAndIncompletePrimitives)
{
	EXPECT_FALSE(fast_hud::isSpriteBatch(scene, UINT32_MAX, 4, false, projection));
	EXPECT_FALSE(fast_hud::isSpriteBatch(scene, 1, 4, false, projection));
	EXPECT_FALSE(matches(true));
	scene.idx.push_back(UINT32_MAX);
	EXPECT_FALSE(matches());
	scene.idx = { 0, 1, 2, 4 };
	EXPECT_FALSE(matches());
}

TEST_F(FastHudTest, RejectsPerspectiveShearedAndOversizedSprites)
{
	scene.verts[3].z = 2.f;
	EXPECT_FALSE(matches());
	scene.verts[3].z = 1.f;
	scene.verts[3].x += 1.f;
	EXPECT_FALSE(matches());
	scene.verts[3].x -= 1.f;
	scene.verts[3].u = std::numeric_limits<float>::quiet_NaN();
	EXPECT_FALSE(matches());
	scene.verts[3].u = scene.verts[1].u;
	scene.verts[3].y = scene.verts[2].y = 300.f;
	EXPECT_FALSE(matches());
}

TEST_F(FastHudTest, RejectsTilingAndLargeBatches)
{
	scene.verts[1].u = scene.verts[3].u = 2.f;
	EXPECT_FALSE(matches());
	scene.verts[1].u = scene.verts[3].u = 0.25f;
	scene.verts[1].x = scene.verts[3].x = 340.f;
	scene.verts[2].y = scene.verts[3].y = 126.f;
	EXPECT_TRUE(matches());
	scene.idx = { 0, 1, 2, 3, UINT32_MAX, 0, 1, 2, 3, UINT32_MAX, 0, 1, 2, 3 };
	EXPECT_FALSE(matches());
}

TEST_F(FastHudTest, ClipsHudTilesAndHandlesSortedVertices)
{
	std::array<u32, 20> tiles {};
	ASSERT_TRUE(matches());
	fast_hud::markSprites(tiles, scene, 0, 4, false, glm::mat4(1.f), 640, 480);
	EXPECT_EQ(tiles[1], 2u);
	EXPECT_EQ(tiles[0] | tiles[2], 0u);
	scene.idx = { 2, 0, 1, 3, 2, 1 };
	ASSERT_TRUE(matches(true));
	glm::mat4 viewport(1.f);
	viewport[3][0] = 612.f;
	fast_hud::markSprites(tiles, scene, 0, 6, true, viewport, 640, 480);
	EXPECT_EQ(tiles[1], 0x80000002u);
	viewport[3][0] = -64.f;
	fast_hud::markSprites(tiles, scene, 0, 6, true, viewport, 640, 480);
	EXPECT_EQ(tiles[1], 0x80000002u);
}
}
