// Portions Copyright 2026 The Hollycast Authors
#include "rend/vulkan/adaptive_resolution.h"

#include <gtest/gtest.h>
#include <limits>

namespace
{
void feed(adaptive_resolution::Controller& controller, float gpuMs, int count, float targetMs = 16.f)
{
	for (int i = 0; i < count; ++i)
		controller.observe(gpuMs, targetMs);
}
}

TEST(AdaptiveResolutionTest, SustainedLoadReducesResolutionWithCooldown)
{
	adaptive_resolution::Controller controller;
	feed(controller, 18.f, 4);
	EXPECT_EQ(100, controller.scalePercent());
	feed(controller, 18.f, 1);
	EXPECT_EQ(95, controller.scalePercent());

	feed(controller, 18.f, 18);
	EXPECT_EQ(95, controller.scalePercent());
	feed(controller, 18.f, 4);
	EXPECT_EQ(95, controller.scalePercent());
	feed(controller, 18.f, 1);
	EXPECT_EQ(90, controller.scalePercent());
}

TEST(AdaptiveResolutionTest, HeadroomRestoresResolutionWithoutExceedingCeiling)
{
	adaptive_resolution::Controller controller;
	feed(controller, 18.f, 5);
	ASSERT_EQ(95, controller.scalePercent());
	feed(controller, 10.f, 18);
	feed(controller, 10.f, 29);
	EXPECT_EQ(95, controller.scalePercent());
	feed(controller, 10.f, 1);
	EXPECT_EQ(97, controller.scalePercent());

	feed(controller, 10.f, 45);
	feed(controller, 10.f, 30);
	EXPECT_EQ(99, controller.scalePercent());
	feed(controller, 10.f, 45);
	feed(controller, 10.f, 30);
	EXPECT_EQ(100, controller.scalePercent());
	feed(controller, 10.f, 60);
	EXPECT_EQ(100, controller.scalePercent());
	feed(controller, 18.f, 5);
	EXPECT_EQ(95, controller.scalePercent());
}

TEST(AdaptiveResolutionTest, MinimumPercentIsClampedAndDoesNotBlockRecovery)
{
	adaptive_resolution::Controller controller;
	controller.setMinimumPercent(1);
	EXPECT_EQ(50, controller.minimumPercent());
	for (int scale = 100; scale > 50; scale -= 5)
	{
		feed(controller, 18.f, 5);
		feed(controller, 18.f, 18);
	}
	EXPECT_EQ(50, controller.scalePercent());

	feed(controller, 18.f, 5);
	EXPECT_EQ(50, controller.scalePercent());
	feed(controller, 10.f, 30);
	EXPECT_EQ(52, controller.scalePercent());

	controller.setMinimumPercent(120);
	EXPECT_EQ(100, controller.minimumPercent());
	EXPECT_EQ(100, controller.scalePercent());
}

TEST(AdaptiveResolutionTest, InvalidSamplesDoNotChangeTheScale)
{
	adaptive_resolution::Controller controller;
	feed(controller, 18.f, 5);
	ASSERT_EQ(95, controller.scalePercent());
	EXPECT_FALSE(controller.observe(0.f, 16.f).has_value());
	EXPECT_FALSE(controller.observe(18.f, 0.f).has_value());
	EXPECT_FALSE(controller.observe(std::numeric_limits<float>::infinity(), 16.f).has_value());
	EXPECT_FALSE(controller.observe(18.f, std::numeric_limits<float>::quiet_NaN()).has_value());
	EXPECT_EQ(95, controller.scalePercent());
}

TEST(AdaptiveResolutionTest, ReservesOneShareOfFrameForUnmeasuredPasses)
{
	using adaptive_resolution::sceneBudgetMs;
	EXPECT_FLOAT_EQ(1000.f / 60.f, sceneBudgetMs(false, 0, false, false));
	EXPECT_FLOAT_EQ(40.f, sceneBudgetMs(true, 2, false, false));
	EXPECT_FLOAT_EQ(15.f, sceneBudgetMs(false, 1, true, false));
	EXPECT_FLOAT_EQ(36.f, sceneBudgetMs(true, 2, false, true));
	EXPECT_FLOAT_EQ(36.f, sceneBudgetMs(true, 2, true, true));
}

TEST(AdaptiveResolutionTest, SevereLoadNeedsConsecutiveSamplesAndRespectsFloor)
{
	adaptive_resolution::Controller controller;
	controller.setMinimumPercent(86);
	feed(controller, 24.f, 2);
	feed(controller, 16.f, 1);
	feed(controller, 24.f, 2);
	ASSERT_EQ(100, controller.scalePercent());
	EXPECT_EQ(90, controller.observe(24.f, 16.f));
	feed(controller, 24.f, 8);
	ASSERT_EQ(90, controller.scalePercent());
	feed(controller, 24.f, 3);
	EXPECT_EQ(86, controller.scalePercent());
	feed(controller, 24.f, 60);
	EXPECT_EQ(86, controller.scalePercent());
}

TEST(AdaptiveResolutionTest, SustainedMissesSurviveJitterButAlternatingFramesStayStable)
{
	adaptive_resolution::Controller controller;
	for (int i = 0; i < 30; ++i)
	{
		controller.observe(18.f, 16.f);
		controller.observe(16.f, 16.f);
	}
	ASSERT_EQ(100, controller.scalePercent());
	feed(controller, 18.f, 3);
	feed(controller, 16.f, 1);
	feed(controller, 18.f, 3);
	EXPECT_EQ(95, controller.scalePercent());
}

TEST(AdaptiveResolutionTest, RecoveryCooldownDoesNotHideRenewedOverload)
{
	adaptive_resolution::Controller controller;
	feed(controller, 18.f, 5);
	feed(controller, 10.f, 18 + 30);
	ASSERT_EQ(97, controller.scalePercent());
	feed(controller, 24.f, 4); // Outstanding timings from the old extent.
	ASSERT_EQ(97, controller.scalePercent());
	feed(controller, 24.f, 3);
	EXPECT_EQ(87, controller.scalePercent());
}

TEST(AdaptiveResolutionTest, PressureRespectsUserFloorAndRecoversGradually)
{
	adaptive_resolution::Controller controller;
	controller.setMinimumPercent(85);
	controller.setPressure(1);
	EXPECT_EQ(90, controller.scalePercent());
	controller.setPressure(2);
	ASSERT_EQ(85, controller.scalePercent());
	feed(controller, 10.f, 90);
	ASSERT_EQ(85, controller.scalePercent());
	controller.setPressure(0);
	for (int i = 0; i < 29; ++i)
	{
		controller.setPressure(0);
		controller.observe(10.f, 16.f);
	}
	ASSERT_EQ(85, controller.scalePercent());
	EXPECT_EQ(87, controller.observe(10.f, 16.f));
	controller.setPressure(2);
	controller.reset();
	EXPECT_EQ(100, controller.scalePercent());
	EXPECT_EQ(67, controller.minimumPercent());
}
