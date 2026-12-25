// Portions Copyright 2026 The Hollycast Authors
#include "gtest/gtest.h"
#include "network/ggpo_room.h"
#include "network/play_server.h"
#include "ggponet.h"
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <future>
#include <thread>

namespace
{
using Room = ggpo::PrivateRoom;
using Stage = Room::Stage;
using namespace std::chrono_literals;

template<typename Predicate>
bool waitFor(Predicate predicate)
{
	const auto limit = std::chrono::steady_clock::now() + 15s;
	while (!predicate())
	{
		if (std::chrono::steady_clock::now() >= limit)
			return false;
		std::this_thread::sleep_for(10ms);
	}
	return true;
}

bool reached(Room& room, Stage expected)
{
	return waitFor([&] {
		auto stage = room.progress().stage;
		return stage == expected || stage == Stage::Failed;
	}) && room.progress().stage == expected;
}

TEST(GgpoRoomTest, RestrictsSignalingToExplicitOrigins)
{
	EXPECT_TRUE(playserver::validOrigin(""));
	EXPECT_TRUE(playserver::validOrigin("https://rooms.example.com:443"));
	EXPECT_TRUE(playserver::validOrigin("http://127.0.0.1:19718"));
	for (const char *url : { "http://example.com", "http://127.0.0.1.example.com", "https://host:0",
			"https://host:65536", "https://user@host", "https://host/path", "https://host#key", "https://" })
		EXPECT_FALSE(playserver::validOrigin(url)) << url;
	Room invalid(false, {}, "HC3-invalid");
	EXPECT_TRUE(reached(invalid, Stage::Failed));
}

void checkPacket(GGPODatagramTransport from, GGPODatagramTransport to)
{
	const char sent[] = "ggpo";
	char received[64]{};
	from.send(from.context, sent, sizeof(sent));
	int size = 0;
	ASSERT_TRUE(waitFor([&] {
		size = to.receive(to.context, received, sizeof(received));
		return size != 0;
	}));
	ASSERT_EQ(size, sizeof(sent));
	EXPECT_EQ(std::memcmp(sent, received, sizeof(sent)), 0);
}

void exerciseRoom(const std::string& server)
{
	// No external STUN or TURN traffic in tests. Both peers use local candidates.
	Room::Options options;
	options.server = server;
	Room host(true, options, "");
	ASSERT_TRUE(reached(host, server.empty() ? Stage::EnterReply : Stage::Share)) << host.progress().status;
	auto invitation = host.progress().share;
	ASSERT_FALSE(invitation.empty());
	if (!server.empty())
	{
		ASSERT_EQ(invitation.size(), 8u);
		ASSERT_EQ(invitation.find_first_not_of("0123456789"), std::string::npos);
		invitation.insert(4, " ");
	}
	Room guest(false, options, invitation);
	if (server.empty())
	{
		ASSERT_TRUE(reached(guest, Stage::Share)) << guest.progress().status;
		host.submitReply("HC3R.invalid");
		std::this_thread::sleep_for(150ms);
		EXPECT_EQ(host.progress().stage, Stage::EnterReply);
		host.submitReply(guest.progress().share);
	}
	ASSERT_TRUE(reached(host, Stage::Verify)) << host.progress().status;
	ASSERT_TRUE(reached(guest, Stage::Verify)) << guest.progress().status;
	ASSERT_FALSE(host.progress().check.empty());
	EXPECT_EQ(host.progress().check, guest.progress().check);
	EXPECT_TRUE(host.progress().share.empty());
	EXPECT_TRUE(guest.progress().share.empty());
	host.approve();
	ASSERT_TRUE(reached(host, Stage::Connecting));
	EXPECT_EQ(guest.progress().stage, Stage::Verify);
	guest.approve();
	ASSERT_TRUE(reached(host, Stage::Ready)) << host.progress().status;
	ASSERT_TRUE(reached(guest, Stage::Ready)) << guest.progress().status;

	std::atomic<bool> stop{ false };
	const sessionstate::GameDigest digest{ 1, 2, 3 };
	std::vector<sessionstate::Item> saves{
		{ sessionstate::KIND_FLASH, 0, 0, std::vector<u8>(128 * 1024, 7) },
		{ sessionstate::KIND_VMU, 0, 0, std::vector<u8>(128 * 1024, 9) }
	};
	auto sender = std::async(std::launch::async, [&] { host.exchange(1, digest, saves, nullptr, stop); });
	try {
		guest.exchange(1, digest, {}, [](const std::vector<sessionstate::Item>& items) {
			ASSERT_EQ(items.size(), 2u);
			EXPECT_EQ(items[0].data, std::vector<u8>(128 * 1024, 7));
			EXPECT_EQ(items[1].data, std::vector<u8>(128 * 1024, 9));
		}, stop);
	} catch (...) {
		stop = true;
		throw;
	}
	sender.get();

	auto player1 = host.transport();
	auto player2 = guest.transport();
	checkPacket(player1, player2);
	checkPacket(player2, player1);
	// A second repair must use fresh mailboxes while the first ones are still live.
	for (int repair = 0; !server.empty() && repair < 2; ++repair)
	{
		// Keep the original GGPO transport handles while changing ICE routes.
		// Only one player sees packet loss. The other must follow the repair.
		host.interrupted(true);
		ASSERT_TRUE(waitFor([&] { return host.recovering() || guest.recovering(); }));
		ASSERT_TRUE(waitFor([&] { return !host.recovering() && !guest.recovering()
				&& host.progress().stage == Stage::Ready && guest.progress().stage == Stage::Ready; }));
		checkPacket(player1, player2);
		checkPacket(player2, player1);
	}
}

TEST(GgpoRoomTest, ManualInviteAndReply)
{
	exerciseRoom({});
}

TEST(GgpoRoomTest, LocalRoomServiceAndRecovery)
{
	if (!std::getenv("HOLLYCAST_TEST_LOCAL_ROOMS"))
		GTEST_SKIP() << "Start tools/netplay/rooms.mjs and set HOLLYCAST_TEST_LOCAL_ROOMS to run this integration test.";
	exerciseRoom("http://127.0.0.1:19718");
}
}
