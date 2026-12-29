// Portions Copyright 2026 The Hollycast Authors
#include "network/ggpo_lan.h"
#include "types.h"
#include "network/net_platform.h"
#include "gtest/gtest.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <thread>

namespace
{
struct UdpSocket
{
	~UdpSocket()
	{
		if (VALID(fd))
			closesocket(fd);
	}

	sock_t fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
};
}

TEST(GgpoLanTest, DirectAddressMatchesTheRoleAndLeavesRoomForTheSavePort)
{
	EXPECT_TRUE(ggpo::validQuickPeer("192.168.1.30", true));
	EXPECT_TRUE(ggpo::validQuickPeer("192.168.1.30", false));
	EXPECT_FALSE(ggpo::validQuickPeer("192.168.1.30:19716", true));
	EXPECT_TRUE(ggpo::validQuickPeer("192.168.1.30:19716", false));
	EXPECT_TRUE(ggpo::validQuickPeer("127.0.0.1:65534", false));
	for (const char *peer : { "", "192.168.0.999", "0.0.0.0", "224.0.0.1", "255.255.255.255",
			"10.0.0.1:", "10.0.0.1:0", "10.0.0.1:65535", "10.0.0.1:2x", "10.0.0.1:1:2" })
		EXPECT_FALSE(ggpo::validQuickPeer(peer, false)) << peer;
}

TEST(GgpoLanTest, HostListsProbesAndRepliesOnlyToAnApprovedAddressWithAValidPort)
{
	ggpo::LanDiscovery host(ggpo::LanDiscovery::Role::Host);
	ASSERT_TRUE(host.available());
	UdpSocket guest;
	ASSERT_TRUE(VALID(guest.fd));
	ASSERT_TRUE(set_recv_timeout(guest.fd, 100));
	sockaddr_in destination{};
	destination.sin_family = AF_INET;
	destination.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	destination.sin_port = htons(19715);
	std::array<char, 16> probe = { 'H', 'C', 'L', 'N', 1, 1, 1, 2, 3, 4, 5, 6, 7, 8, 0, 0 };
	const auto sendProbe = [&](int size) {
		return sendto(guest.fd, probe.data(), size, 0,
			reinterpret_cast<const sockaddr*>(&destination), sizeof(destination));
	};

	// Allow the loopback datagram to arrive before changing approval or port.
	// A single nonblocking poll can run before delivery on macOS runners.
	const auto pump = [&](const char *approved = "", int port = 0) {
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
		do {
			host.poll(approved, port);
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		} while (std::chrono::steady_clock::now() < deadline);
	};
	const auto expectNoReply = [&] {
		std::array<char, 17> unexpected{};
		EXPECT_LT(recvfrom(guest.fd, unexpected.data(), unexpected.size(), 0, nullptr, nullptr), 0);
	};

	ASSERT_EQ(15, sendProbe(15));
	pump("127.0.0.1", 19713);
	expectNoReply();
	EXPECT_TRUE(host.peers().empty());

	ASSERT_EQ(16, sendProbe(16));
	pump();
	expectNoReply();
	EXPECT_EQ((std::vector<std::string>{ "127.0.0.1" }), host.peers());

	++probe[6];
	ASSERT_EQ(16, sendProbe(16));
	pump("127.0.0.2", 19713);
	expectNoReply();

	++probe[6];
	ASSERT_EQ(16, sendProbe(16));
	pump("127.0.0.1", 19715);
	expectNoReply();

	++probe[6];
	ASSERT_EQ(16, sendProbe(16));
	pump("127.0.0.1", 19716);

	std::array<char, 17> response{};
	sockaddr_in sender{};
	socklen_t senderLength = sizeof(sender);
	ASSERT_EQ(16, recvfrom(guest.fd, response.data(), response.size(), 0,
		reinterpret_cast<sockaddr*>(&sender), &senderLength));
	EXPECT_EQ(19715, ntohs(sender.sin_port));
	probe[5] = 2;
	probe[14] = static_cast<char>(19716 >> 8);
	probe[15] = static_cast<char>(19716 & 0xff);
	EXPECT_TRUE(std::equal(probe.begin(), probe.end(), response.begin()));
}
