// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>

namespace input_timing {
using Microseconds = std::int64_t;

inline Microseconds now()
{
	return std::chrono::duration_cast<std::chrono::microseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
}

// A new collection interval invalidates presses from a previous game or menu.
inline std::atomic<Microseconds> enabledSince {0};
// Pair the P1 A timestamp with the button snapshot taken for Maple.
inline std::mutex mutex;
inline Microseconds pressed = 0;

struct Sample
{
	Microseconds press = 0;
	Microseconds poll = 0;
};

// Maple and PVR enqueue run on the emulation thread. Carry the sample in
// the queued message so older frames cannot take credit for a new press.
inline Sample pending;

// Only the graphics thread updates and displays these values.
inline Sample latest;
inline Microseconds present = 0;
}
