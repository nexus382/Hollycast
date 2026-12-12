// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <string_view>

namespace save_transfer::internet
{
// Use from a single worker thread. The cancellation flag must outlive the socket.
class RelaySocket
{
public:
	RelaySocket(bool sender, const std::string& code, const std::atomic<bool>& cancelled);
	~RelaySocket() noexcept;

	void send(std::string_view data, bool binary = true);
	std::string receive(std::chrono::steady_clock::time_point deadline, bool binary = true);
	void poll();

private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};
}
