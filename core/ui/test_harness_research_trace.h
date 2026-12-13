// Portions Copyright 2026 The Hollycast Authors
#pragma once

#ifdef HOLLYCAST_TEST_HARNESS
#include "test_harness_protocol.h"
#include "types.h"
#include <atomic>

namespace test_harness::research {

Json traceCommand(const Json& args);
void cancelTraces();

extern std::atomic<bool> watchArmed;
extern std::atomic<bool> frameArmed;

// A command may cancel and re-arm a watch between the two halves of a store.
struct PendingStore
{
	const u8 *ram = nullptr;
	u64 generation = 0;
	std::array<u8, 8> before {};
};
PendingStore beginStore(u32 address, u32 width);
void finishStore(const PendingStore& pending, u32 pc, u32 address, u32 width);

void renderStart(bool hasContext);
void renderComplete(int jitter);
void selectFramebuffer(bool secondField, u32 oldAddress, u32 newAddress);
enum class DisplayBoundary { VBlankStart, Refresh };
void displayBoundary(DisplayBoundary boundary);

} // namespace test_harness::research
#endif
