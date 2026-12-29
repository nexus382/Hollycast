// SPDX-License-Identifier: GPL-2.0-or-later
// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>

class FrameGenPacing
{
public:
	using Clock = std::chrono::steady_clock;
	enum class BudgetSample { None, Software, Swappy };

	static bool eligible(double frameTimeMs, bool automatic, int maxFps, double refreshHz, bool vsync)
	{
		if (!(frameTimeMs > 0 && frameTimeMs <= 100)
				|| (maxFps != 60 && maxFps != 90 && maxFps != 120))
			return false;
		const double fps = 1000.0 / frameTimeMs;
		if (automatic && std::abs(fps - 30) > 0.5 && std::abs(fps - 25) > 0.5)
			return false;
		// The ceiling never changes the emulated clock or adds extra copies.
		// Allow fractional NTSC rates and rounded display mode reports.
		return 2 * fps <= maxFps + 0.5
				&& (!vsync || (std::isfinite(refreshHz) && 2 * fps <= refreshHz + 0.5));
	}

	// Swappy rounds a fractional number of refresh cycles up, which can slow
	// the guest (e.g. 60 fps requested on a 90 Hz surface becomes 45 fps).
	static bool swappyCompatible(double frameTimeMs, double refreshHz)
	{
		const double cycles = std::round(refreshHz * frameTimeMs / 2000.0);
		return cycles >= 1 && std::abs(refreshHz / cycles - 2000.0 / frameTimeMs) <= 0.5;
	}

	void reset() { *this = {}; }

	// True means this real image must seed fresh provider history. A missing
	// real present or a change of cadence also breaks the interpolation pair.
	bool begin(double frameTimeMs, Clock::time_point now, bool fixed = false)
	{
		if (!(frameTimeMs > 0 && frameTimeMs <= 100))
		{
			reset();
			return true;
		}
		const auto half = std::chrono::nanoseconds(std::llround(frameTimeMs * 500000.0));
		const bool restart = state != State::Ready || fixed != fixedPacing
				|| std::chrono::abs(half - interval) > interval / 100
				|| now < lastReal || now - lastReal > half * 3;
		interval = half;
		fixedPacing = fixed;
		late = false;
		if (restart)
		{
			midpoint.reset();
			previousSwappyPair = false;
			state = State::Seeding;
			return true;
		}
		// A new pair needs both sources. Start its timeline when the second
		// arrives, otherwise the very first midpoint would always look late.
		if (!midpoint)
			midpoint = std::max(now, lastReal + interval);
		state = State::Pending;
		return false;
	}

	std::optional<Clock::time_point> midpointDeadline(Clock::time_point now) const
	{
		if (state != State::Pending || std::max(now, lastReal + interval / 2) > *midpoint + interval / 2)
			return std::nullopt;
		return std::max(*midpoint, lastReal + interval / 2);
	}

	void presentedMidpoint(Clock::time_point now)
	{
		if (state != State::Pending)
			return;
		// Auto shares a late midpoint's error between the two adjacent gaps.
		// Preserve the long-term phase in either mode and never catch up by
		// immediately submitting the real frame after a blocking present.
		const auto correction = fixedPacing ? Clock::duration::zero() : (now - *midpoint) / 2;
		real = std::max(*midpoint + interval + correction, now + interval / 2);
		state = State::Paired;
	}

	Clock::time_point realDeadline() const { return state == State::Paired ? real : Clock::time_point{}; }

	// Check both submissions before the software pacer sleeps. One pair
	// contributes at most one miss, even if both submissions were late.
	void recordReady(Clock::time_point now, Clock::time_point due)
	{
		if (now > due + interval / 4)
			late = true;
	}

	bool budgetLimited() const { return limited; }

	void presentedReal(Clock::time_point now, BudgetSample sample = BudgetSample::None)
	{
		const bool paired = state == State::Paired;
		// Only a prepared midpoint supplies a sample. If it was dropped to
		// protect the real frame, charge the miss even without a submission.
		if (sample == BudgetSample::Software)
			observeBudget(!paired || late);
		// Swappy owns the phase and can block inside present. Compare whole
		// pairs locally so fractional surface rates cannot accumulate drift.
		else if (sample == BudgetSample::Swappy && paired && previousSwappyPair)
			observeBudget(now - lastReal > 2 * interval + interval / 4);
		previousSwappyPair = paired && sample == BudgetSample::Swappy;
		if (paired)
			*midpoint += 2 * interval;
		else
			midpoint.reset();
		lastReal = now;
		state = State::Ready;
	}

	std::uint64_t outputIntervalNs() const { return interval.count(); }

private:
	void observeBudget(bool missed)
	{
		// Three misses in five pairs trim optional work. Require sustained
		// headroom before trying full quality again (about 2 s at 30 Hz).
		constexpr unsigned recovery = 60;
		if (missed)
		{
			pressure = std::min(pressure + 4, recovery);
			if (!limited && pressure >= 10)
			{
				limited = true;
				pressure = recovery;
			}
		}
		else if (pressure && --pressure == 0)
			limited = false;
	}

	enum class State { Empty, Seeding, Ready, Pending, Paired };
	State state = State::Empty;
	bool fixedPacing = false;
	bool previousSwappyPair = false;
	bool late = false;
	bool limited = false;
	unsigned pressure = 0;
	std::chrono::nanoseconds interval{};
	Clock::time_point lastReal{}, real{};
	std::optional<Clock::time_point> midpoint;
};
