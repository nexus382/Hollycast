// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include "network/dcnet_endpoint.h"
#include <atomic>
#include <chrono>
#include <string>

namespace dcnet
{
inline constexpr auto PbaProbeTimeout = std::chrono::seconds(15);
inline constexpr auto SegaRallyProbeTimeout = std::chrono::seconds(5);

// Availability only: these handshakes neither join a game nor publish counts.
// A failed check means unreachable from this client, not necessarily offline.
bool probePba(const std::string& host = PublicHost, unsigned short port = PppPort,
		std::chrono::milliseconds timeout = PbaProbeTimeout, const std::atomic<bool> *cancelled = nullptr);
bool probeSegaRally(const std::string& host = PublicHost, unsigned short port = SegaRallyPort,
		std::chrono::milliseconds timeout = SegaRallyProbeTimeout, const std::atomic<bool> *cancelled = nullptr);
}
