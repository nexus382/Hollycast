/*
	Portions Copyright 2026 The Hollycast Authors

	This file is part of Hollycast.
*/
#pragma once

#include <cstdint>

namespace process_memory {

struct Stats {
	std::uint64_t residentBytes = 0;
	bool valid = false;
};

Stats queryCurrentProcess();
// Available physical memory in bytes, or zero if the OS cannot estimate it.
std::uint64_t availableBytes();

} // namespace process_memory
