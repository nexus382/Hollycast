// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include "session_state.h"
#include <memory>

struct GGPODatagramTransport;

namespace ggpo
{
class PrivateRoom
{
public:
	struct Options
	{
		// Empty uses an out-of-band offer/answer exchange, with no mailbox.
		std::string server;
		std::string stun;
		std::string turn;
		std::string username;
		std::string password;
	};

	enum class Stage { Connecting, Share, EnterReply, Verify, Ready, Failed };
	struct Progress
	{
		Stage stage = Stage::Connecting;
		std::string status;
		std::string share;
		std::string check;
		bool relay = false;
	};

	PrivateRoom(bool host, Options options, std::string invitation);
	~PrivateRoom();
	PrivateRoom(const PrivateRoom&) = delete;
	PrivateRoom& operator=(const PrivateRoom&) = delete;

	Progress progress() const;
	void submitReply(std::string reply);
	void approve();
	void cancel();
	void interrupted(bool lost);
	bool recovering() const;

	GGPODatagramTransport transport();
	void exchange(u32 protocol, const sessionstate::GameDigest& digest,
			const std::vector<sessionstate::Item>& saves, void (*adopt)(const std::vector<sessionstate::Item>&),
			const std::atomic<bool>& stop);

private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};
}
