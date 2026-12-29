// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include <algorithm>
#include <cmath>
#include <optional>

namespace adaptive_resolution
{
constexpr float sceneBudgetMs(bool pal, int swapInterval, bool fastEdge, bool mixedResolution)
{
	// The timestamp pair covers the screen pass only. Leave some of the
	// frame for final scaling and RTT work without stacking two penalties.
	const float frameMs = (pal ? 20.f : 1000.f / 60.f) * std::max(1, swapInterval);
	return fastEdge || mixedResolution ? frameMs * 0.9f : frameMs;
}

class Controller
{
public:
	int scalePercent() const { return scalePercent_; }
	int minimumPercent() const { return minimumPercent_; }

	void setMinimumPercent(int minimumPercent)
	{
		minimumPercent = std::clamp(minimumPercent, 50, 100);
		if (minimumPercent_ == minimumPercent)
			return;
		minimumPercent_ = minimumPercent;
		applyLimits();
	}

	void setPressure(int pressure)
	{
		const int limit = pressure >= 2 ? 80 : pressure == 1 ? 90 : 100;
		if (limit == pressureCeiling_)
			return;
		pressureCeiling_ = limit;
		applyLimits();
	}

	void reset()
	{
		*this = Controller{};
	}

	std::optional<int> observe(float gpuMs, float targetMs)
	{
		if (!std::isfinite(gpuMs) || !std::isfinite(targetMs) || gpuMs <= 0.f || targetMs <= 0.f)
			return std::nullopt;

		const bool canReduce = downCooldown_ == 0 && scalePercent_ > minimumPercent_;
		const bool canRestore = upCooldown_ == 0 && scalePercent_ < ceiling();
		if (downCooldown_ > 0)
			--downCooldown_;
		if (upCooldown_ > 0)
			--upCooldown_;

		if (gpuMs > targetMs * 1.05f)
		{
			fastSamples_ = 0;
			if (canReduce)
			{
				severeSamples_ = gpuMs > targetMs * 1.35f ? severeSamples_ + 1 : 0;
				if (severeSamples_ >= 3)
					return changeScale(-10, 8, 18);
				if (++slowSamples_ >= 5)
					return changeScale(-5, 18, 18);
			}
		}
		else if (gpuMs < targetMs * 0.8f)
		{
			slowSamples_ = severeSamples_ = 0;
			if (canRestore && ++fastSamples_ >= 30)
				return changeScale(2, pendingSamples, 45);
		}
		else
		{
			// A single in-budget frame should not erase sustained pressure.
			severeSamples_ = 0;
			slowSamples_ = std::max(0, slowSamples_ - 1);
			fastSamples_ = std::max(0, fastSamples_ - 1);
		}
		return std::nullopt;
	}

private:
	// At most four timing queries can still describe the previous extent.
	static constexpr int pendingSamples = 4;

	int ceiling() const { return std::max(minimumPercent_, pressureCeiling_); }

	void applyLimits()
	{
		const int delay = scalePercent_ < minimumPercent_ || scalePercent_ > ceiling() ? pendingSamples : 0;
		changeScale(0, delay, delay);
	}

	int changeScale(int delta, int downCooldown, int upCooldown)
	{
		scalePercent_ = std::clamp(scalePercent_ + delta, minimumPercent_, ceiling());
		slowSamples_ = severeSamples_ = fastSamples_ = 0;
		downCooldown_ = downCooldown;
		upCooldown_ = upCooldown;
		return scalePercent_;
	}

	int scalePercent_ = 100;
	int minimumPercent_ = 67;
	int pressureCeiling_ = 100;
	int slowSamples_ = 0;
	int severeSamples_ = 0;
	int fastSamples_ = 0;
	int downCooldown_ = 0;
	int upCooldown_ = 0;
};
}
