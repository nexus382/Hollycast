// SPDX-License-Identifier: GPL-2.0-or-later
// Portions Copyright 2026 The Hollycast Authors

#include <gtest/gtest.h>
#include <algorithm>
#include <limits>
#include "rend/vulkan/geometry_motion.h"

namespace
{
class GeometryMotionTest : public ::testing::Test
{
protected:
	void SetUp() override
	{
		scene.global_param_op.resize(2); // Background followed by a scene strip.
		auto& poly = scene.global_param_op.back();
		poly.init();
		poly.count = 3;
		poly.pcw.Texture = 1;
		poly.isp.DepthMode = 6;
		scene.idx = { 0, 1, 2 };
		scene.verts.resize(3);
		for (int i = 0; i < 3; ++i)
		{
			auto& v = scene.verts[i];
			v.u = i == 1 ? 1.f : 0.f;
			v.v = i == 2 ? 1.f : 0.f;
			v.x = 10.f + 30.f * v.u;
			v.y = 20.f + 30.f * v.v;
			v.z = 1.f + v.v;
		}
		transform[0][0] = transform[1][1] = 2.f;
		transform[3][0] = 100.f;
		transform[3][1] = 30.f;
	}

	void shift(float x = 4.f, float y = -4.f)
	{
		for (auto& v : scene.verts)
		{
			v.x += x;
			v.y += y;
		}
	}

	using Hints = std::array<u32, 4>;
	Hints update(u32 size = 510) { return tracker.update(scene, transform, size, size); }

	void addSurface(u32 texture, float x, float y, float depth = 0.f)
	{
		auto poly = scene.global_param_op[1];
		poly.first = static_cast<u32>(scene.idx.size());
		poly.tcw.full = texture;
		scene.global_param_op.push_back(poly);
		for (size_t i = 0; i < 3; ++i)
		{
			auto v = scene.verts[i];
			v.x += x;
			v.y += y;
			v.z += depth;
			scene.idx.push_back(static_cast<u32>(scene.verts.size()));
			scene.verts.push_back(v);
		}
	}

	void checkTemporaryBlocker(bool occludes)
	{
		// Submit the blocker only in the middle frame so it cannot win
		// a motion match and must be checked once in each frame position.
		auto& blocker = scene.global_param_op.back();
		tracker.reset();
		blocker.count = 0;
		update();
		shift();
		blocker.count = 3;
		const u32 expectedMotion = occludes ? 0u : 0x7888u;
		EXPECT_EQ(update()[0] & 0xffffu, expectedMotion);
		shift();
		blocker.count = 0;
		EXPECT_EQ(update()[0] & 0xffffu, expectedMotion);
	}

	rend_context scene {};
	glm::mat4 transform { 1.f };
	framegen::GeometryMotion tracker;
};

TEST_F(GeometryMotionTest, ProjectsAndPacksPreviousToCurrentInImagePixels)
{
	EXPECT_EQ(update(), Hints {});
	shift();
	// Centroid (140, 90) -> (148, 82), midpoint (144, 86) in a 510x510 image.
	EXPECT_EQ(update(), (Hints { 136u | 120u << 8 | 72u << 16 | 43u << 24 }));
	EXPECT_EQ(update(), Hints {});
	shift(-4.f, 4.f);
	EXPECT_EQ(update(), (Hints { 120u | 136u << 8 | 72u << 16 | 43u << 24 }));
}

TEST_F(GeometryMotionTest, ReseedsAfterDiscontinuity)
{
	update();
	shift();
	tracker.reset();
	EXPECT_EQ(update(), Hints {});
	shift();
	EXPECT_EQ(update(640), Hints {});
	shift();
	transform[3][0] += 1.f;
	EXPECT_EQ(update(640), Hints {});
	shift();
	EXPECT_NE(update(640), Hints {});
}

TEST_F(GeometryMotionTest, RejectsAmbiguousIdentitiesInEitherFrame)
{
	update();
	shift();
	scene.global_param_op.push_back(scene.global_param_op.back());
	EXPECT_EQ(update(), Hints {});
	shift();
	scene.global_param_op.pop_back();
	EXPECT_EQ(update(), Hints {});
	shift();
	scene.verts[1].u = 0.75f;
	EXPECT_EQ(update(), Hints {});
}

TEST_F(GeometryMotionTest, RejectsJumpsDeformationAndMalformedOrHudGeometry)
{
	update();
	shift(32.f, 0.f);
	EXPECT_EQ(update(), Hints {});
	scene.verts[1].x += 10.f;
	EXPECT_EQ(update(), Hints {});
	shift();
	scene.verts[2].z = 1.f;
	EXPECT_EQ(update(), Hints {});
	scene.idx[1] = UINT32_MAX;
	EXPECT_EQ(update(), Hints {});
	scene.idx[1] = 1;
	scene.verts[0].x = std::numeric_limits<float>::quiet_NaN();
	EXPECT_EQ(update(), Hints {});
	scene.global_param_op.back().first = UINT32_MAX;
	EXPECT_EQ(update(), Hints {});
}

TEST_F(GeometryMotionTest, BalancedRecoversFourRegionsAfterCollidingStripsReorder)
{
	// These texture words share slot 116 for the fixture's UVs.
	addSurface(193, 130.f, 0.f);
	addSurface(229, 0.f, 130.f);
	addSurface(244, 130.f, 130.f);
	EXPECT_EQ(update(), Hints {});
	std::reverse(scene.global_param_op.begin() + 1, scene.global_param_op.end());
	for (size_t i = 0; i < scene.verts.size(); ++i)
		scene.verts[i].x += float(i / 3 + 1);
	const auto hints = update();
	for (size_t i = 0; i < hints.size(); ++i)
		EXPECT_EQ(hints[i] & 0xffffu, 0x8080u + (i + 1) * 2);
}

TEST_F(GeometryMotionTest, RejectsTriplicateKeysUntilBothFramesAreUnambiguous)
{
	update();
	shift();
	EXPECT_NE(update(), Hints {});
	addSurface(0, 130.f, 0.f);
	addSurface(0, 0.f, 130.f);
	shift();
	EXPECT_EQ(update(), Hints {});
	scene.global_param_op.resize(2);
	shift();
	EXPECT_EQ(update(), Hints {});
	shift();
	EXPECT_NE(update(), Hints {});
}

TEST_F(GeometryMotionTest, BalancedFollowsUvCornersAcrossWindingChangesButRejectsDuplicates)
{
	update();
	shift();
	scene.idx = { 2, 2, 0, 1 };
	scene.global_param_op[1].count = 4;
	EXPECT_EQ(update()[0] & 0xffffu, 0x7888u);
	shift();
	scene.idx = { 1, 0, 2 };
	scene.global_param_op[1].count = 3;
	EXPECT_EQ(update()[0] & 0xffffu, 0x7888u);
	addSurface(0, 130.f, 0.f);
	shift();
	EXPECT_EQ(update(), Hints {});
}

TEST_F(GeometryMotionTest, BalancedSamplesBothEndsOfAMergedStrip)
{
	addSurface(0, 130.f, 0.f);
	for (size_t i = 3; i < 6; ++i)
		scene.verts[i].u += 0.25f;
	scene.idx = { 0, 1, 2, UINT32_MAX, 3, 3, 4, 5 };
	scene.global_param_op[1].count = 8;
	scene.global_param_op[2].count = 0;
	update();
	for (size_t i = 0; i < 6; ++i)
		scene.verts[i].x += i < 3 ? 4.f : -3.f;
	const auto hints = update();
	EXPECT_EQ(hints[0] & 0xffffu, 0x8088u);
	EXPECT_EQ(hints[1] & 0xffffu, 0x807au);
	scene.idx.back() = UINT32_MAX;
	shift();
	EXPECT_EQ(update()[1], 0u);
}

TEST_F(GeometryMotionTest, BalancedSkipsEmptyEntriesLeftByStripMerging)
{
	scene.global_param_op.resize(193);
	scene.global_param_op[2] = scene.global_param_op[1];
	scene.global_param_op[1].count = 0;
	update();
	shift();
	EXPECT_EQ(update()[0] & 0xffffu, 0x7888u);
}

TEST_F(GeometryMotionTest, BalancedRejectsChangedDepthWithUnchangedSum)
{
	update();
	shift();
	std::swap(scene.verts[0].z, scene.verts[2].z);
	EXPECT_EQ(update(), Hints {});
}

TEST_F(GeometryMotionTest, BalancedRejectsHiddenAndNewlyRevealedCentroids)
{
	addSurface(1, 0.f, 0.f, 3.f);
	checkTemporaryBlocker(true);
	std::swap(scene.idx[4], scene.idx[5]);
	checkTemporaryBlocker(true);
	shift();
	EXPECT_NE(update(), Hints {});
}

TEST_F(GeometryMotionTest, BalancedFallsBackToVisibleMotionWhenTheBestMatchIsCovered)
{
	addSurface(1, 40.f, 0.f, 1.f);
	addSurface(2, 40.f, 0.f, 4.f);
	scene.global_param_op.back().count = 0;
	update();
	shift();
	for (size_t i = 0; i < 3; ++i)
		scene.verts[i].x -= 6.f;
	scene.global_param_op.back().count = 3;
	EXPECT_EQ(update()[0] & 0xffffu, 0x787cu);
	shift();
	scene.global_param_op.back().count = 0;
	EXPECT_EQ(update()[0] & 0xffffu, 0x7888u);
}

TEST_F(GeometryMotionTest, BalancedKeepsCentroidOnBlockerEdgeInEitherWinding)
{
	// The target centroid is ten units right of its first vertex.
	addSurface(1, 10.f, 0.f, 3.f);
	checkTemporaryBlocker(false);
	std::swap(scene.idx[4], scene.idx[5]);
	checkTemporaryBlocker(false);
}

TEST_F(GeometryMotionTest, BalancedRequiresEntireBlockerInFrontOfCentroid)
{
	addSurface(1, 0.f, 0.f, 3.f);
	scene.verts.back().z = 4.f / 3.f; // Equal to the target centroid's reciprocal depth.
	checkTemporaryBlocker(false);
	scene.verts.back().z = 1.f;
	checkTemporaryBlocker(false);
}

TEST_F(GeometryMotionTest, BalancedIgnoresPotentiallyCulledOrClippedBlockers)
{
	addSurface(1, 0.f, 0.f, 3.f);
	auto& blocker = scene.global_param_op.back();
	blocker.isp.CullMode = 2;
	checkTemporaryBlocker(false);
	blocker.isp.CullMode = 3;
	checkTemporaryBlocker(false);
	blocker.isp.CullMode = 0;
	blocker.tileclip = 2u << 28;
	checkTemporaryBlocker(false);
	blocker.tileclip = 3u << 28;
	checkTemporaryBlocker(false);
}

TEST_F(GeometryMotionTest, BalancedPrefersNearerMotionOverLargeBackground)
{
	addSurface(1, 12.f, 12.f, 3.f);
	scene.verts[1].x += 80.f;
	scene.verts[2].y += 80.f;
	update();
	for (size_t i = 0; i < scene.verts.size(); ++i)
		scene.verts[i].x += i < 3 ? 4.f : -3.f;
	EXPECT_EQ(update()[0] & 0xffffu, 0x807au);
}
}
