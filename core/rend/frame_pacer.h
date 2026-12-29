// SPDX-License-Identifier: GPL-2.0-or-later
// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>

class FramePacer
{
public:
	using Clock = std::chrono::steady_clock;

	// Use the guest field period for the clock, not the noisy time between renders.
	// A stale swap interval can survive a transition to a slower scene.
	static float stableFrameTimeMs(std::uint32_t fieldCycles, int swapInterval,
			float averageRenderCycles, std::uint32_t clockRate)
	{
		if (!fieldCycles || swapInterval <= 0 || !clockRate)
			return 0.f;
		const double frameCycles = double(fieldCycles) * swapInterval;
		if (!(averageRenderCycles >= frameCycles * 0.95 && averageRenderCycles <= frameCycles * 1.05))
			return 0.f;
		return static_cast<float>(1000.0 * frameCycles / clockRate);
	}

	// Both ordinary and interpolated frames use the same platform timer.
	static void waitUntil(Clock::time_point deadline);

	// Advance from the previous target so small wake-up errors do not build up.
	// Preserve the cadence through small misses and cap the hold to one guest field.
	Clock::time_point schedule(Clock::time_point now, std::uint64_t cycles,
			std::uint32_t fieldCycles, std::uint32_t clockRate)
	{
		if (fieldCycles == 0 || fieldCycles > clockRate / 25)
		{
			reset();
			return now;
		}

		const auto guestDuration = [clockRate](std::uint64_t ticks) {
			return std::chrono::duration<double>(static_cast<double>(ticks) / clockRate);
		};
		const auto fieldDuration = std::chrono::duration_cast<Clock::duration>(guestDuration(fieldCycles));
		const std::uint64_t elapsed = cycles > lastCycles ? cycles - lastCycles : 0;
		if (fieldCycles != lastFieldCycles)
			// Establish room for normal submission jitter when starting a new cadence.
			deadline = now + fieldDuration;
		else if (elapsed == 0)
			deadline = now;
		else
		{
			// Frame skipping can legitimately put many fields between images. Compare
			// guest progress with real elapsed time so a slow, steady cadence is
			// preserved. A large jump ahead (e.g. loading a state) rebases at once.
			const auto guestTime = guestDuration(elapsed);
			const auto lead = guestTime - (now - deadline);
			// Moving the timeline on each small miss can slow shared-thread emulation.
			if (lead < -fieldDuration || lead > std::chrono::milliseconds(500))
				deadline = now;
			else
				deadline = std::min(deadline + std::chrono::duration_cast<Clock::duration>(guestTime),
						now + fieldDuration);
		}

		lastCycles = cycles;
		lastFieldCycles = fieldCycles;
		return std::max(deadline, now);
	}

	void reset() { lastFieldCycles = 0; }

private:
	Clock::time_point deadline{};
	std::uint64_t lastCycles = 0;
	std::uint32_t lastFieldCycles = 0;
};
