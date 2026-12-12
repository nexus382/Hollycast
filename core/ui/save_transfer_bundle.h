// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace hostfs { class File; }

namespace save_transfer
{
struct Entry
{
	std::string name;
	std::string path;
	uint64_t size;
	uint64_t offset = 0;
	uint32_t checksum = 0;
};

bool isVmuName(std::string_view name);
bool isStateName(std::string_view name);
void writeBundle(hostfs::File& output, const std::vector<Entry>& entries);
std::vector<Entry> readBundle(hostfs::File& input);
void extractEntry(hostfs::File& input, const Entry& entry, hostfs::File& output);
}
