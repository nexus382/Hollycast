// SPDX-License-Identifier: GPL-2.0-or-later
// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include <algorithm>
#include <cstdint>

class DisplayFramePacer
{
public:
	bool isDue(double target, double refreshPeriod) const
	{
		// Pick the nearest display tick for the next guest frame.
		return target + refreshPeriod / 2 >= nextDrawTarget;
	}

	void observe(double target, double refreshPeriod, std::uint64_t cycles,
			std::uint32_t fieldCycles, std::uint32_t clockRate)
	{
		// Without a new image, poll again on the next tick and retain the
		// previous guest sample across the gap.
		if (fieldCycles == 0)
		{
			nextDrawTarget = 0;
			return;
		}
		constexpr double maxLookahead = 1.0 / 25;
		const double fieldPeriod = double(fieldCycles) / clockRate;
		if (fieldPeriod > maxLookahead)
		{
			reset();
			return;
		}

		const bool continuous = fieldCycles == previousFieldCycles && cycles > previousCycles;
		const double elapsed = continuous ? double(cycles - previousCycles) / clockRate : fieldPeriod;
		const double guestTarget = previousFrameTarget + elapsed;
		// Keep guest phase through skipped images when host time also advanced.
		// Re-anchor when the display or guest clock has moved out of phase.
		const double phaseTolerance = std::max(fieldPeriod, refreshPeriod);
		if (!continuous || guestTarget < target - phaseTolerance || guestTarget > target + phaseTolerance)
			previousFrameTarget = target;
		else
			previousFrameTarget = guestTarget;

		// An observed slow cadence can change on the very next guest frame.
		// Include half a refresh so rounding does not shorten a regular 25 Hz cadence.
		nextDrawTarget = std::min(previousFrameTarget + elapsed, target + maxLookahead + refreshPeriod / 2);
		previousCycles = cycles;
		previousFieldCycles = fieldCycles;
	}

	void reset() { *this = {}; }

private:
	std::uint64_t previousCycles = 0;
	std::uint32_t previousFieldCycles = 0;
	double previousFrameTarget = 0;
	double nextDrawTarget = 0;
};
