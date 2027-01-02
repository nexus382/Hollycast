// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include "audiostream.h"
#include "cfg/option.h"

namespace audio::sdl {

constexpr int CallbackFrames = 256;
// The producer submits a full block at once. Leave room for that block
// even when one callback's worth of samples is still waiting to play.
constexpr int MinFrames = SAMPLE_COUNT + CallbackFrames;
constexpr int MinMs = (MinFrames * 1000 + OutputSampleRate / 2) / OutputSampleRate;
constexpr int MaxMs = 64;

// Keep this profile independent of aica.BufferSize, including per-game overrides.
inline config::Option<bool> lowLatency("LowLatency", false, "sdl2");
inline config::Option<int> bufferMs("LowLatencyBufferMs", MinMs, "sdl2");

inline int queueFrames(int ms)
{
	return std::max(MinFrames, (std::clamp(ms, MinMs, MaxMs) * OutputSampleRate + 500) / 1000);
}

} // namespace audio::sdl
