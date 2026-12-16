// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>

namespace hostfs { class File; }

namespace save_transfer::internet
{
enum class Stage { Preparing, Connecting, Waiting, Pairing, Verify, Transferring, Checking };

struct Progress
{
	std::atomic<Stage> stage{Stage::Preparing};
	std::atomic<unsigned> code{0};
	std::atomic<unsigned> verification{0};
	std::atomic<bool> approved{false};
	std::atomic<uint32_t> total{0};
	std::atomic<uint32_t> completed{0};
};

std::string normalizeCode(std::string_view input);
void send(hostfs::File& input, Progress& progress, const std::atomic<bool>& cancelled);
// Final acknowledgement follows a successful flush and close of the temporary file.
void download(const std::string& code, hostfs::File& output, Progress& progress, const std::atomic<bool>& cancelled);
}
