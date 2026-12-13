// Portions Copyright 2026 The Hollycast Authors
#pragma once

#ifdef HOLLYCAST_TEST_HARNESS
#include "ui/test_harness_research_trace.h"

namespace test_harness::research {

template<typename T, typename Writer>
inline void interpreterStore(u32 pc, Writer write, u32 address, T value)
{
	if (!watchArmed.load(std::memory_order_relaxed))
	{
		write(address, value);
		return;
	}
	const PendingStore pending = beginStore(address, sizeof(T));
	write(address, value);
	// A fault unwinds before the watch can report a successful instruction.
	if (pending.ram != nullptr)
		finishStore(pending, pc, address, sizeof(T));
}

} // namespace test_harness::research

// ReadNexOp advances PC by two even during a nested branch or RTE delay slot.
#define SH4_STORE(type, writer, address, value) \
	test_harness::research::interpreterStore<type>(ctx->pc - 2, writer, address, value)
#else
#define SH4_STORE(type, writer, address, value) writer(address, static_cast<type>(value))
#endif
