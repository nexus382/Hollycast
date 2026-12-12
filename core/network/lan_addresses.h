// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <asio.hpp>
#include <algorithm>
#include <array>
#include <string>
#include <vector>
#ifdef _WIN32
#include <ws2tcpip.h>
#else
#include <net/if.h>
#ifdef __ANDROID__
#include "types.h"
#include "net_platform.h" // Includes the getifaddrs fallback before Android API 24.
#else
#include <ifaddrs.h>
#endif
#endif

namespace network {

inline std::vector<std::string> localIPv4Addresses()
{
	std::vector<std::string> addresses;
	auto add = [&](const sockaddr_in& address) {
		const asio::ip::address_v4 ip(ntohl(address.sin_addr.s_addr));
		if (!ip.is_loopback() && !ip.is_unspecified() && !ip.is_multicast())
			addresses.push_back(ip.to_string());
	};
#ifdef _WIN32
	asio::io_context io;
	asio::ip::udp::socket socket(io);
	asio::error_code socketError;
	socket.open(asio::ip::udp::v4(), socketError);
	std::array<INTERFACE_INFO, 64> interfaces;
	DWORD bytes = 0;
	if (!socketError && WSAIoctl(socket.native_handle(), SIO_GET_INTERFACE_LIST, nullptr, 0,
			interfaces.data(), sizeof(interfaces), &bytes, nullptr, nullptr) == 0)
		for (std::size_t i = 0; i < bytes / sizeof(INTERFACE_INFO); ++i)
			if ((interfaces[i].iiFlags & IFF_UP) && interfaces[i].iiAddress.Address.sa_family == AF_INET)
				add(interfaces[i].iiAddress.AddressIn);
#else
	ifaddrs *interfaces = nullptr;
	if (getifaddrs(&interfaces) == 0)
	{
		for (ifaddrs *it = interfaces; it != nullptr; it = it->ifa_next)
			if (it->ifa_addr != nullptr && (it->ifa_flags & IFF_UP) && it->ifa_addr->sa_family == AF_INET)
				add(*reinterpret_cast<sockaddr_in *>(it->ifa_addr));
		freeifaddrs(interfaces);
	}
#endif
	// Prefer the address used for outgoing traffic. Sorting private addresses
	// alone can put a WSL/VM adapter ahead of the Wi-Fi address a phone can reach.
	// UDP connect selects a local route without transmitting any packet.
	std::string preferred;
	asio::io_context routeContext;
	asio::ip::udp::socket routeSocket(routeContext);
	asio::error_code routeError;
	routeSocket.open(asio::ip::udp::v4(), routeError);
	if (!routeError)
		routeSocket.connect({ asio::ip::make_address_v4("1.1.1.1"), 9 }, routeError);
	if (!routeError)
	{
		const auto endpoint = routeSocket.local_endpoint(routeError);
		if (!routeError)
			preferred = endpoint.address().to_string();
	}
	// Prefer home LAN addresses over VPN/public/link-local interfaces.
	auto privateAddress = [](const std::string& address) {
		const auto ip = asio::ip::make_address_v4(address).to_uint();
		return (ip >> 24) == 10 || (ip >> 20) == 0xac1 || (ip >> 16) == 0xc0a8;
	};
	std::sort(addresses.begin(), addresses.end(), [&](const auto& a, const auto& b) {
		if ((a == preferred) != (b == preferred))
			return a == preferred;
		if (privateAddress(a) != privateAddress(b))
			return privateAddress(a);
		return a < b;
	});
	addresses.erase(std::unique(addresses.begin(), addresses.end()), addresses.end());
	return addresses;
}

} // namespace network
