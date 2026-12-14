// SPDX-License-Identifier: GPL-2.0-or-later
// Portions Copyright 2026 The Hollycast Authors
#include "rend/frame_pacer.h"
#include <gtest/gtest.h>

using namespace std::chrono_literals;

TEST(FramePacer, PreservesPhaseAcrossSkippedFields)
{
	FramePacer pacer;
	const FramePacer::Clock::time_point start{};
	constexpr unsigned clockRate = 200'000'000;
	constexpr unsigned field = clockRate / 50;

	EXPECT_EQ(start + 20ms, pacer.schedule(start, field, field, clockRate));
	// A 25 FPS PAL game rendering every third image advances six fields.
	EXPECT_EQ(start + 140ms, pacer.schedule(start + 128ms, 7 * field, field, clockRate));
	EXPECT_EQ(start + 260ms, pacer.schedule(start + 245ms, 13 * field, field, clockRate));
	// A forward jump after loading a state must not hold the next image.
	EXPECT_EQ(start + 270ms, pacer.schedule(start + 270ms, 2 * clockRate, field, clockRate));
}
