// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include "test_harness_protocol.h"

namespace test_harness::research {

// Call on the main thread while offline Dreamcast emulation is paused.
Json memoryCommand(const Json& args);
void clearMemorySearch();

enum class ScanComparison { Unknown, Equal, Changed, Unchanged, Increased, Decreased, IncreasedBy, DecreasedBy };

struct InspectorScanRequest
{
	ScanComparison comparison;
	std::uint32_t value = 0;
	std::uint32_t limit;
	std::uint32_t skip = 0;
	bool resultsOnly = false;
	std::uint32_t offset = 0;
	std::uint32_t length = 0;
	std::uint32_t width = 0;
};

// A zero length refines the active scan using the Inspector's search engine.
Json scanInspectorMemory(const InspectorScanRequest& request);

} // namespace test_harness::research
