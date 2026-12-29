// SPDX-License-Identifier: GPL-2.0-or-later
// Portions Copyright 2026 The Hollycast Authors
#include "rend/vulkan/framegen_pacing.h"

#include <gtest/gtest.h>
#include <limits>

namespace
{
using namespace std::chrono_literals;
using Time = FrameGenPacing::Clock::time_point;
using BudgetSample = FrameGenPacing::BudgetSample;
constexpr Time start{};

TEST(FrameGenPacingTest, AutoAcceptsPalAndNtscAtHalfRateOnly)
{
	EXPECT_TRUE(FrameGenPacing::eligible(40, true, 60, 50, true));
	EXPECT_TRUE(FrameGenPacing::eligible(1001.0 / 30, true, 60, 59.94, true));
	EXPECT_TRUE(FrameGenPacing::eligible(1000.0 / 30, true, 60, 59.94, true));
	EXPECT_FALSE(FrameGenPacing::eligible(20, true, 120, 120, true));
	EXPECT_FALSE(FrameGenPacing::eligible(1000.0 / 60, true, 120, 120, true));
	EXPECT_FALSE(FrameGenPacing::eligible(1000.0 / 27, true, 60, 60, true));
	EXPECT_FALSE(FrameGenPacing::eligible(0, false, 60, 60, true));
	EXPECT_FALSE(FrameGenPacing::eligible(std::numeric_limits<double>::quiet_NaN(), false, 60, 60, true));
}

TEST(FrameGenPacingTest, OneMidpointMustFitBothTheCeilingAndFifo)
{
	EXPECT_FALSE(FrameGenPacing::eligible(1000.0 / 45, false, 60, 120, true));
	EXPECT_TRUE(FrameGenPacing::eligible(1000.0 / 45, false, 90, 90, true));
	EXPECT_FALSE(FrameGenPacing::eligible(20, false, 90, 120, true));
	EXPECT_TRUE(FrameGenPacing::eligible(20, false, 120, 100, true));
	EXPECT_TRUE(FrameGenPacing::eligible(1000.0 / 60, false, 120, 119.88, true));
	EXPECT_FALSE(FrameGenPacing::eligible(1000.0 / 60, false, 120, 60, true));
	EXPECT_TRUE(FrameGenPacing::eligible(1000.0 / 60, false, 120, 60, false));
	EXPECT_FALSE(FrameGenPacing::eligible(1000.0 / 60, false, 90, 60, false));
	EXPECT_FALSE(FrameGenPacing::eligible(1000.0 / 30, false, 60, 0, true));
}

TEST(FrameGenPacingTest, SwappyNeedsWholeRefreshCycles)
{
	EXPECT_TRUE(FrameGenPacing::swappyCompatible(1001.0 / 30, 60));
	EXPECT_TRUE(FrameGenPacing::swappyCompatible(1000.0 / 30, 119.88));
	EXPECT_TRUE(FrameGenPacing::swappyCompatible(40, 100));
	EXPECT_FALSE(FrameGenPacing::swappyCompatible(40, 60));
	EXPECT_FALSE(FrameGenPacing::swappyCompatible(1000.0 / 30, 90));
	EXPECT_FALSE(FrameGenPacing::swappyCompatible(1000.0 / 60, 60));
}

TEST(FrameGenPacingTest, SeedsThenProducesExactlyOneMidpointPerRealImage)
{
	FrameGenPacing pacing;
	ASSERT_TRUE(pacing.begin(1001.0 / 30, start));
	EXPECT_EQ(16683333u, pacing.outputIntervalNs());
	EXPECT_FALSE(pacing.midpointDeadline(start));
	pacing.presentedReal(start);
	const auto half = 16683333ns;
	for (int i = 1; i <= 120; ++i)
	{
		const auto due = start + 2 * i * half;
		ASSERT_FALSE(pacing.begin(1001.0 / 30, due));
		ASSERT_EQ(due, pacing.midpointDeadline(due));
		pacing.presentedMidpoint(due);
		EXPECT_FALSE(pacing.midpointDeadline(due));
		EXPECT_EQ(due + half, pacing.realDeadline());
		pacing.presentedReal(due + half + 1ms);
		EXPECT_EQ(Time{}, pacing.realDeadline());
	}
}

TEST(FrameGenPacingTest, AutoSharesJitterAndFixedMaintainsPhase)
{
	for (bool fixed : { false, true })
	{
		FrameGenPacing pacing;
		ASSERT_TRUE(pacing.begin(40, start, fixed));
		pacing.presentedReal(start);
		ASSERT_FALSE(pacing.begin(40, start + 8ms, fixed));
		EXPECT_EQ(start + 20ms, pacing.midpointDeadline(start + 8ms));
		pacing.presentedMidpoint(start + 24ms);
		EXPECT_EQ(start + (fixed ? 40ms : 42ms), pacing.realDeadline());
		pacing.presentedReal(pacing.realDeadline());
		ASSERT_FALSE(pacing.begin(40, start + 51ms, fixed));
		EXPECT_EQ(start + 60ms, pacing.midpointDeadline(start + 51ms));
	}
}

TEST(FrameGenPacingTest, MissedSlotsPrioritizeTheRealFrameAndRecover)
{
	FrameGenPacing pacing;
	pacing.begin(40, start);
	pacing.presentedReal(start);
	ASSERT_FALSE(pacing.begin(40, start + 40ms));
	EXPECT_FALSE(pacing.midpointDeadline(start + 51ms));
	EXPECT_EQ(Time{}, pacing.realDeadline());
	pacing.presentedReal(start + 52ms);
	ASSERT_FALSE(pacing.begin(40, start + 80ms));
	EXPECT_EQ(start + 80ms, pacing.midpointDeadline(start + 80ms));
	// A blocking queue present must not bunch the real frame behind it.
	pacing.presentedMidpoint(start + 103ms);
	EXPECT_GE(pacing.realDeadline(), start + 113ms);
}

TEST(FrameGenPacingTest, BudgetCountsLateWorkOncePerPairAndIgnoresSoftwareSleep)
{
	FrameGenPacing pacing;
	pacing.begin(40, start);
	pacing.presentedReal(start);
	auto due = start + 20ms;
	const auto pair = [&](bool midpointLate, bool realLate) {
		ASSERT_FALSE(pacing.begin(40, due - 1ms));
		ASSERT_EQ(due, pacing.midpointDeadline(due - 1ms));
		// The same present times can result from late work or late wakeups.
		pacing.recordReady(due + (midpointLate ? 6ms : -1ms), due);
		pacing.presentedMidpoint(due + 6ms);
		const auto real = pacing.realDeadline();
		pacing.recordReady(real + (realLate ? 6ms : -1ms), real);
		pacing.presentedReal(real + 6ms, BudgetSample::Software);
		due += 40ms;
	};
	for (int i = 0; i < 8; ++i)
		pair(false, false);
	EXPECT_FALSE(pacing.budgetLimited());
	pair(true, true);
	pair(false, false);
	pair(true, false);
	pair(false, false);
	EXPECT_FALSE(pacing.budgetLimited());
	pair(false, true);
	ASSERT_TRUE(pacing.budgetLimited());
	for (int i = 0; i < 59; ++i)
		pair(false, false);
	EXPECT_TRUE(pacing.budgetLimited());
	pair(false, false);
	EXPECT_FALSE(pacing.budgetLimited());
}

TEST(FrameGenPacingTest, DroppedMidpointsCountButHistorySeedsDoNot)
{
	FrameGenPacing pacing;
	pacing.begin(40, start);
	pacing.presentedReal(start);
	for (int i = 1; i <= 6; ++i)
	{
		const auto due = start + 40ms * i;
		ASSERT_FALSE(pacing.begin(40, due));
		ASSERT_FALSE(pacing.midpointDeadline(due + 11ms));
		pacing.presentedReal(due + 11ms, i <= 3 ? BudgetSample::None : BudgetSample::Software);
		EXPECT_EQ(i == 6, pacing.budgetLimited());
	}
	pacing.reset();
	EXPECT_FALSE(pacing.budgetLimited());
}

TEST(FrameGenPacingTest, SwappyBudgetUsesConsecutiveRealPresentsWithoutPhaseDrift)
{
	FrameGenPacing pacing;
	pacing.begin(40, start);
	pacing.presentedReal(start);
	auto now = start;
	const auto pair = [&](std::chrono::microseconds elapsed) {
		ASSERT_FALSE(pacing.begin(40, now + 1ms));
		pacing.presentedMidpoint(now + elapsed / 2);
		now += elapsed;
		pacing.presentedReal(now, BudgetSample::Swappy);
	};
	for (int i = 0; i < 120; ++i)
		pair(40200us);
	EXPECT_FALSE(pacing.budgetLimited());
	// A fresh history image breaks the sequence, even after a long stall.
	ASSERT_TRUE(pacing.begin(40, now + 100ms));
	now += 100ms;
	pacing.presentedReal(now);
	for (int i = 0; i < 3; ++i)
		pair(50ms);
	EXPECT_FALSE(pacing.budgetLimited());
	pair(50ms);
	EXPECT_TRUE(pacing.budgetLimited());
}

TEST(FrameGenPacingTest, DiscontinuitiesInvalidateHistory)
{
	FrameGenPacing pacing;
	pacing.begin(40, start);
	pacing.presentedReal(start);
	EXPECT_TRUE(pacing.begin(40, start + 90ms));
	pacing.presentedReal(start + 90ms);
	EXPECT_TRUE(pacing.begin(20, start + 100ms));
	pacing.presentedReal(start + 100ms);
	EXPECT_TRUE(pacing.begin(20, start + 110ms, true));
	EXPECT_TRUE(pacing.begin(20, start + 120ms, true)); // Prior real frame never presented.
	pacing.presentedReal(start + 120ms);
	EXPECT_TRUE(pacing.begin(20, start + 100ms, true));
	pacing.reset();
	EXPECT_EQ(0u, pacing.outputIntervalNs());
	EXPECT_FALSE(pacing.midpointDeadline(start));
	EXPECT_TRUE(pacing.begin(20, start));
}
}
