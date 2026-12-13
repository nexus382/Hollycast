/*
	Portions Copyright 2026 The Hollycast Authors

	This file is part of Hollycast.
*/
#pragma once

#include <cstdint>
#ifdef HOLLYCAST_TEST_HARNESS
#include <optional>
#include <utility>
#endif

namespace performance_overlay {

#ifdef HOLLYCAST_TEST_HARNESS
struct HarnessMetrics {
	bool collecting = false;
	std::uint64_t sampledAtMs = 0;
	std::uint64_t sampleAgeMs = 0;
	std::optional<float> gameFps, outputFps, vblankHz, processCpuPercent, systemCpuPercent;
	std::optional<float> emulationSpeedPercent;
	std::optional<float> gpuBusyPercent, gpuRenderMs, frameAverageMs, frameMinimumMs, frameMaximumMs;
	std::optional<std::uint64_t> processResidentBytes;
	std::optional<std::pair<int, int>> renderSize, framebufferSize, viewportSize;
};
// The UI owner reads the same published values and validity gates as the OSD.
HarnessMetrics harnessMetrics();
#endif

int mode();
void draw();
// May be called from emulator lifecycle callbacks. UI-owned history is reset
// on the next draw; producers stop immediately while the emulator is paused.
void reset();

// Producers use this atomic gate before collecting diagnostics. It is
// intentionally independent of config access so disabled collection stays
// cheap on emulation and renderer hot paths.
bool isCollectionEnabled();
// CPU clock reads are only needed while the renderer CPU row is visible.
bool isPvrWorkRequested();
bool isRendererStatsRequested();
bool isResolutionRequested();

void resetSh4ThreadSample();
void clearSh4ThreadSample();
void recordSh4Vblank();
void recordPvrWork(std::uint64_t microseconds);
void recordRenderedResolution(int rawWidth, int rawHeight, int renderedWidth, int renderedHeight);
void recordOutputViewport(int width, int height);
void recordPresentedFrame();
// A completed guest display frame, independent of its graphics backend.
void recordGuestFrame();
bool isPresentationTimingRequested();
std::uint32_t getPresentationTimingEpoch();
// Asynchronous backends pass the actual monotonic display timestamp and the
// generation captured before submitting the frame. Zero or stale samples are ignored.
void recordPresentedFrameAt(std::uint64_t microseconds, std::uint32_t epoch);
void recordPvrScene(bool displayScene, std::uint32_t primitiveCount, std::uint32_t vertexCount);
void recordRendererPass(std::uint32_t count = 1);
void recordGpuTimingSample(std::uint64_t nanoseconds, std::uint32_t epoch);
void setGpuTimingSupported(bool supported);
bool isGpuTimingRequested();
std::uint32_t getGpuTimingEpoch();
void recordPvrRenderSchedule(std::uint32_t renderCycles);
void recordPvrFrameBudget(std::uint32_t frameCycles);
// Returns false when the thread CPU time cannot be read. Callers must skip
// their sample on failure instead of recording a 0 delta.
bool currentThreadCpuTimeMicroseconds(std::uint64_t& microseconds);

} // namespace performance_overlay
