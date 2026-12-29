// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace graphics_compare::motion
{
inline std::size_t cacheBudget(std::uint64_t availableBytes)
{
	constexpr std::uint64_t mib = 1024 * 1024;
	// A platform without a memory estimate passes zero.
	return std::size_t(availableBytes == 0 ? 128 * mib : std::min(availableBytes / 6, 1024 * mib));
}

inline std::uint64_t rgbaBytes(int width, int height)
{
	return width > 0 && height > 0 ? std::uint64_t(width) * height * 4 : 0;
}

// Count complete sets only. Reduced playback reserves a full-size pause for each profile.
inline int frameLimit(int requested, std::uint64_t budgetBytes, std::uint64_t leftBytes,
		std::uint64_t rightBytes, std::uint64_t reserveBytes = 0, std::uint64_t thirdBytes = 0)
{
	if (requested <= 0 || !leftBytes || !rightBytes || reserveBytes >= budgetBytes)
		return 0;
	budgetBytes -= reserveBytes;
	if (leftBytes > budgetBytes || rightBytes > budgetBytes - leftBytes
			|| thirdBytes > budgetBytes - leftBytes - rightBytes)
		return 0;
	return int(std::min<std::uint64_t>(std::min(requested, 60), budgetBytes / (leftBytes + rightBytes + thirdBytes)));
}

inline double interval(std::uint64_t previous, std::uint64_t current, std::uint32_t fieldCycles,
		std::uint32_t clockHz)
{
	// Preserve multi-field frames. Missing timestamps or discontinuities (e.g. a
	// state load) should never leave a frame stuck on screen for several seconds.
	if (previous != 0 && current > previous && current - previous <= clockHz)
		return double(current - previous) / clockHz;
	return fieldCycles && fieldCycles <= clockHz / 25 ? double(fieldCycles) / clockHz : 1. / 60;
}

inline double duration(const std::vector<double>& offsets)
{
	if (offsets.size() < 2)
		return offsets.empty() ? 0. : 1. / 60;
	// The final presentation has no following sample. Repeat the last interval.
	return offsets.back() + (offsets.back() - offsets[offsets.size() - 2]);
}

// Offsets start at zero and increase by each recorded guest interval. Measure
// elapsed time from play/resume so missed UI updates never shift the timeline.
inline int frameAt(const std::vector<double>& offsets, int startFrame, double elapsedSeconds, double speed)
{
	if (offsets.empty())
		return -1;
	startFrame = std::clamp(startFrame, 0, int(offsets.size()) - 1);
	const double elapsed = std::max(0., elapsedSeconds * speed);
	// Allow one nanosecond of rounding at frame and loop boundaries.
	const double position = std::fmod(offsets[startFrame] + elapsed + 1e-9, duration(offsets));
	return int(std::upper_bound(offsets.begin(), offsets.end(), position) - offsets.begin()) - 1;
}
}
