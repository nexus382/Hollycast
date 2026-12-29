// Portions Copyright 2026 The Hollycast Authors
#include "ggpo_lan.h"
#include "types.h"
#include "net_platform.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <random>
#include <stdexcept>

namespace ggpo
{
namespace
{
using Clock = std::chrono::steady_clock;
constexpr int discoveryPort = 19715;
constexpr size_t maxPeers = 16;
constexpr int maxDatagramsPerPoll = 32;
constexpr std::array<char, 5> protocol = { 'H', 'C', 'L', 'N', 1 };
constexpr char probeType = 1;
constexpr char replyType = 2;
constexpr size_t nonceOffset = protocol.size() + 1;
constexpr size_t nonceSize = 8;
constexpr size_t portOffset = nonceOffset + nonceSize;
constexpr size_t packetSize = portOffset + 2;

bool validGameplayPort(int port)
{
	return port == 19713 || port == 19716;
}

bool lanAddress(in_addr address)
{
	const auto ip = ntohl(address.s_addr);
	return (ip >> 24) == 10 || (ip >> 24) == 127
		|| (ip >> 20) == 0xac1 || (ip >> 16) == 0xc0a8 || (ip >> 16) == 0xa9fe;
}
}

bool validQuickPeer(const std::string& peer, bool host)
{
	// Player 1 learns the guest port during the save exchange. Player 2
	// needs room for both the host's UDP port and the following TCP port.
	const auto colon = peer.find(':');
	if (colon != std::string::npos)
	{
		if (host)
			return false;
		const char *end = peer.data() + peer.size();
		int port = 0;
		const auto parsed = std::from_chars(peer.data() + colon + 1, end, port);
		if (parsed.ec != std::errc() || parsed.ptr != end || port < 1 || port >= 65535)
			return false;
	}
	in_addr address{};
	if (peer.find('\0') != std::string::npos || inet_pton(AF_INET, peer.substr(0, colon).c_str(), &address) != 1)
		return false;
	const auto first = ntohl(address.s_addr) >> 24;
	return first != 0 && first < 224;
}

struct LanDiscovery::Impl
{
	explicit Impl(Role role) : role(role)
	{
		std::copy(protocol.begin(), protocol.end(), probe.begin());
		probe[protocol.size()] = probeType;
		if (role == Role::Guest)
		{
			// A fresh nonce keeps late replies from an earlier search out of this dialog.
			try
			{
				std::uniform_int_distribution<unsigned int> byte(0, 255);
				std::random_device random;
				for (size_t i = 0; i < nonceSize; ++i)
					probe[nonceOffset + i] = static_cast<char>(byte(random));
			}
			catch (const std::runtime_error&)
			{
				return;
			}
		}
#ifdef _WIN32
		WSADATA data;
		winsockStarted = WSAStartup(MAKEWORD(2, 2), &data) == 0;
		if (!winsockStarted)
			return;
#endif
		socketFd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
		if (!VALID(socketFd))
			return;

		int enabled = 1;
		if (role == Role::Guest
			&& setsockopt(socketFd, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&enabled), sizeof(enabled)) != 0)
			return;
#ifdef _WIN32
		if (role == Role::Host
			&& setsockopt(socketFd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&enabled), sizeof(enabled)) != 0)
			return;
		u_long nonBlocking = 1;
		if (ioctlsocket(socketFd, FIONBIO, &nonBlocking) != 0)
			return;
#else
		const int flags = fcntl(socketFd, F_GETFL);
		if (flags < 0 || fcntl(socketFd, F_SETFL, flags | O_NONBLOCK) != 0)
			return;
#endif
		sockaddr_in local{};
		local.sin_family = AF_INET;
		local.sin_addr.s_addr = htonl(INADDR_ANY);
		local.sin_port = htons(role == Role::Host ? discoveryPort : 0);
		ready = bind(socketFd, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) == 0;
		if (ready && role == Role::Host)
			enableNetworkBroadcast(true);
	}

	~Impl()
	{
		if (ready && role == Role::Host)
			enableNetworkBroadcast(false);
		if (VALID(socketFd))
			closesocket(socketFd);
#ifdef _WIN32
		if (winsockStarted)
			WSACleanup();
#endif
	}

	void remember(const std::string& peer, Clock::time_point now)
	{
		const auto existing = std::find(peers.begin(), peers.end(), peer);
		if (existing != peers.end())
			lastSeen[existing - peers.begin()] = now;
		else if (peers.size() < maxPeers)
		{
			lastSeen[peers.size()] = now;
			peers.push_back(peer);
		}
	}

	Role role;
	sock_t socketFd = INVALID_SOCKET;
	bool ready = false;
#ifdef _WIN32
	bool winsockStarted = false;
#endif
	std::array<char, packetSize> probe{};
	Clock::time_point nextProbe = Clock::time_point::min();
	std::vector<std::string> peers;
	std::array<Clock::time_point, maxPeers> lastSeen{};
};

LanDiscovery::LanDiscovery(Role role) : impl(std::make_unique<Impl>(role)) {}
LanDiscovery::~LanDiscovery() = default;

bool LanDiscovery::available() const
{
	return impl->ready;
}

const std::vector<std::string>& LanDiscovery::peers() const
{
	return impl->peers;
}

void LanDiscovery::poll(const std::string& approvedGuest, int gameplayPort)
{
	auto& state = *impl;
	if (!state.ready)
		return;

	const auto now = Clock::now();
	for (size_t i = state.peers.size(); i > 0; --i)
	{
		if (now - state.lastSeen[i - 1] < std::chrono::seconds(5))
			continue;
		state.peers.erase(state.peers.begin() + i - 1);
		std::move(state.lastSeen.begin() + i, state.lastSeen.begin() + state.peers.size() + 1,
			state.lastSeen.begin() + i - 1);
	}

	if (state.role == Role::Guest && now >= state.nextProbe)
	{
		state.nextProbe = now + std::chrono::seconds(1);
		sockaddr_in broadcast{};
		broadcast.sin_family = AF_INET;
		broadcast.sin_port = htons(discoveryPort);
		broadcast.sin_addr.s_addr = htonl(INADDR_BROADCAST);
		sendto(state.socketFd, state.probe.data(), state.probe.size(), 0,
			reinterpret_cast<const sockaddr*>(&broadcast), sizeof(broadcast));
	}

	for (int i = 0; i < maxDatagramsPerPoll; ++i)
	{
		// Leave a byte beyond the expected size so truncated oversized packets fail validation.
		std::array<char, packetSize + 1> packet;
		sockaddr_in sender{};
		socklen_t senderLength = sizeof(sender);
		const auto received = recvfrom(state.socketFd, packet.data(), packet.size(), 0,
			reinterpret_cast<sockaddr*>(&sender), &senderLength);
		if (received < 0)
		{
#ifdef _WIN32
			if (get_last_error() == WSAEMSGSIZE)
				continue;
#endif
			break;
		}
		if (received != static_cast<int>(packetSize) || senderLength != static_cast<socklen_t>(sizeof(sender)) || sender.sin_family != AF_INET
			|| sender.sin_port == 0 || !lanAddress(sender.sin_addr)
			|| !std::equal(protocol.begin(), protocol.end(), packet.begin()))
			continue;

		char address[INET_ADDRSTRLEN];
		if (inet_ntop(AF_INET, &sender.sin_addr, address, sizeof(address)) == nullptr)
			continue;

		const int port = (static_cast<unsigned char>(packet[portOffset]) << 8)
			| static_cast<unsigned char>(packet[portOffset + 1]);
		if (state.role == Role::Host)
		{
			if (packet[protocol.size()] != probeType || port != 0)
				continue;
			state.remember(address, now);
			if (approvedGuest == address && validGameplayPort(gameplayPort))
			{
				packet[protocol.size()] = replyType;
				packet[portOffset] = static_cast<char>(gameplayPort >> 8);
				packet[portOffset + 1] = static_cast<char>(gameplayPort & 0xff);
				sendto(state.socketFd, packet.data(), packetSize, 0,
					reinterpret_cast<const sockaddr*>(&sender), senderLength);
			}
		}
		else if (packet[protocol.size()] == replyType && ntohs(sender.sin_port) == discoveryPort && validGameplayPort(port)
			&& std::equal(state.probe.begin() + nonceOffset, state.probe.begin() + portOffset, packet.begin() + nonceOffset))
			state.remember(std::string(address) + ':' + std::to_string(port), now);
	}
}
}
