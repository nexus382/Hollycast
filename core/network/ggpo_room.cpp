// Portions Copyright 2026 The Hollycast Authors
#include "ggpo_room.h"
#include "ggpo_invite.h"
#include "play_server.h"
#include "ggponet.h"
#include "oslib/http_client.h"
#include "oslib/i18n.h"
#include <rtc/rtc.hpp>
#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>

namespace ggpo
{
using namespace std::chrono;
using i18n::T;

namespace
{
using Clock = steady_clock;
using Channel = std::shared_ptr<rtc::DataChannel>;

struct Link
{
	rtc::PeerConnection pc;
	Channel control;
	Channel packets;

	explicit Link(const rtc::Configuration& configuration) : pc(configuration)
	{
		// Pre-negotiated IDs keep both sides identical, including after an ICE restart.
		rtc::DataChannelInit init;
		init.negotiated = true;
		init.id = 0;
		control = pc.createDataChannel("hc-start", init);
		init.id = 1;
		init.reliability.unordered = true;
		init.reliability.maxRetransmits = 0;
		packets = pc.createDataChannel("hc-ggpo", init);
	}

	bool open() const { return control->isOpen() && packets->isOpen(); }
};

struct RoomError { const char *message; };

std::string readText(const Channel& channel)
{
	if (auto message = channel->receive())
	{
		auto text = std::get_if<std::string>(&*message);
		if (text == nullptr || text->empty() || text->size() > 256)
			throw RoomError{ T("Invalid room confirmation. Create a new invite.") };
		return *text;
	}
	return {};
}

std::string description(const std::string& code, const std::string& context, const std::string& sealed)
{
	const auto sdp = invite::open(code, context, sealed);
	if (sdp.empty())
		throw RoomError{ T("This invite or reply could not be verified. Ask for a new one.") };
	return sdp;
}
}

struct PrivateRoom::Impl
{
	const bool host;
	const Options options;
	std::mutex mutex;
	std::condition_variable changed;
	Progress state;
	std::string reply;
	bool approved = false;
	std::atomic<bool> cancelled{ false };
	std::atomic<bool> repairing{ false };
	std::atomic<bool> interrupted{ false };
	bool exchanged = false;
	std::shared_ptr<Link> link;
	Clock::time_point deadline;
	std::thread worker;

	Impl(bool host, Options options, std::string invitation)
		: host(host), options(std::move(options)), worker([this, invitation = std::move(invitation)] {
			try {
				run(invitation);
			} catch (const RoomError& e) {
				show(Stage::Failed, e.message);
			} catch (const std::exception&) {
				// Library exceptions may include SDP or TURN credentials.
				show(Stage::Failed, T("Private connection failed. Check the network or relay settings and try a new invite."));
			}
			repairing = false;
		}) {}

	~Impl()
	{
		cancel();
		worker.join();
	}

	void cancel()
	{
		std::lock_guard<std::mutex> lock(mutex);
		cancelled = true;
		changed.notify_all();
	}

	void show(Stage stage, const char *status, std::string share = {}, std::string check = {}, bool relay = false)
	{
		std::lock_guard<std::mutex> lock(mutex);
		state = { stage, status, std::move(share), std::move(check), relay };
	}

	void wait(milliseconds duration = milliseconds(20))
	{
		std::unique_lock<std::mutex> lock(mutex);
		if (!cancelled)
			changed.wait_for(lock, duration);
		if (cancelled || Clock::now() >= deadline)
			throw RoomError{ T("Private room timed out. Create a fresh invite.") };
	}

	std::string transfer(const std::string& id, const std::string& send = {}, bool locator = false)
	{
		if (id.empty())
			throw RoomError{ T("Could not prepare a private room.") };
		const auto url = options.server + "/v1/" + id;
		const auto started = Clock::now();
		for (int failures = 0;;)
		{
			if (cancelled || Clock::now() >= deadline)
				throw RoomError{ T("Private room timed out. Create a fresh invite.") };
			std::vector<u8> body;
			const int status = send.empty()
					? http::getRoomSignal(url, body, cancelled)
					: http::postNoReply(url, send, 3000);
			if (send.empty() && status == 200 && !body.empty())
				return std::string(body.begin(), body.end());
			if (!send.empty() && (status == 201 || status == 204))
				return send;
			if (status == 429)
				throw RoomError{ T("Too many room requests. Wait a minute, then create a new room.") };
			// A code is displayed only after registration. A missing locator is
			// an expired or mistyped code, not an answer still being prepared.
			if (locator && status == 404 && send.empty())
				throw RoomError{ T("Room not found. Check the eight digits or ask for a new code.") };
			if (locator && status == 409 && !send.empty())
				return {};
			if (status == 409)
				throw RoomError{ T("This invite has already been answered. Create a new one.") };
			if (send.empty() && status == 404)
				failures = 0;
			else if (++failures >= (repairing ? 12 : 3))
				throw RoomError{ T("Room service unavailable. Check the server address or use an invite without a server.") };
			// Back off when a host waits for someone to type a code. Keep
			// connection negotiation and recovery responsive.
			wait(!repairing && Clock::now() - started > seconds(10) ? milliseconds(3000) : milliseconds(900));
		}
	}

	std::string pair(std::string digits)
	{
		invite::PairingKey local;
		const auto publicKey = local.publicKey();
		if (publicKey.empty())
			throw RoomError{ T("Could not prepare a private room.") };
		// The eight digits only locate a public key. The server never receives
		// a usable invite, and a reused number has a different reply address.
		std::string first;
		for (int attempt = 0; attempt < 3; ++attempt)
		{
			if (host)
				digits = invite::createPairingCode();
			if (digits.empty())
				break;
			const auto id = invite::digest("Hollycast GGPO pairing v1 host:" + digits);
			first = transfer(id, host ? publicKey : "", true);
			if (!first.empty())
				break;
		}
		if (first.empty())
			throw RoomError{ T("Could not reserve a room code. Please try again.") };
		const auto answerId = invite::digest("Hollycast GGPO pairing v1 guest:" + digits + first);
		if (host)
			show(Stage::Share, T("Share this eight-digit code with Player 2. It expires in three minutes."), digits);
		const auto key = local.derive(host ? transfer(answerId) : first, digits, host);
		if (!invite::validCode(key))
			throw RoomError{ T("Could not verify this room. Ask for a new code.") };
		if (!host)
			transfer(answerId, publicKey);
		return key;
	}

	std::string gather(Link& current, const std::string& code, const std::string& context)
	{
		current.pc.setLocalDescription(host ? rtc::Description::Type::Offer : rtc::Description::Type::Answer);
		const auto limit = Clock::now() + seconds(15);
		while (current.pc.gatheringState() != rtc::PeerConnection::GatheringState::Complete)
		{
			if (Clock::now() >= limit)
				throw RoomError{ T("Could not find a network route. Check the connection and try again.") };
			wait();
		}
		auto local = current.pc.localDescription();
		if (!local || local->candidates().empty())
			throw RoomError{ T("No network route found for this room.") };
		const auto sealed = invite::seal(code, context, std::string(*local));
		if (sealed.empty())
			throw RoomError{ T("Could not protect the private invite.") };
		return sealed;
	}

	std::string waitForReply(const std::string& key, const std::string& context, const std::string& share)
	{
		for (;;)
		{
			std::string result;
			{
				std::lock_guard<std::mutex> lock(mutex);
				result.swap(reply);
			}
			if (result.compare(0, 5, "HC3R.") == 0)
			{
				auto sdp = invite::open(key, context, result.substr(5));
				if (!sdp.empty())
					return sdp;
			}
			if (!result.empty())
				show(Stage::EnterReply, T("That reply does not match. Paste Player 2's reply for this invite."), share);
			wait(milliseconds(100));
		}
	}

	std::string receive(const Channel& channel)
	{
		for (;;)
		{
			auto message = readText(channel);
			if (!message.empty())
				return message;
			if (!channel->isOpen())
				throw RoomError{ T("The other player left the room.") };
			wait();
		}
	}

	std::string connect(const std::string& key, std::string offer, unsigned attempt = 0, bool paired = false)
	{
		const bool manual = options.server.empty();
		const bool recovery = repairing.load();
		deadline = Clock::now() + seconds(recovery ? 50 : 180);
		show(Stage::Connecting, recovery ? T("Restoring the private connection...") : T("Finding a private connection..."));
		rtc::Configuration config;
		config.disableAutoNegotiation = true;
		config.maxMessageSize = 16384;
		if (!options.stun.empty())
			config.iceServers.emplace_back(options.stun);
		if (!options.turn.empty())
		{
			rtc::IceServer turn(options.turn);
			turn.username = options.username;
			turn.password = options.password;
			config.iceServers.emplace_back(turn);
		}

		const auto offerId = "offer/" + std::to_string(attempt);
		if (!host && !manual)
			offer = transfer(invite::mailbox(key, offerId));
		auto current = std::make_shared<Link>(config);
		if (host)
			offer = gather(*current, key, offerId);
		else
			current->pc.setRemoteDescription(rtc::Description(description(key, offerId, offer), "offer"));

		// Bind the reply to this exact offer, not just its room key.
		const auto hash = invite::digest(offer);
		if (hash.empty())
			throw RoomError{ T("Could not verify the invite.") };
		const auto context = "answer/" + hash;
		if (host)
		{
			if (!manual)
				transfer(invite::mailbox(key, offerId), offer);
			else
				show(Stage::EnterReply, T("Share this invite privately with Player 2."), key + "." + offer);
			std::string remote;
			if (manual)
				remote = waitForReply(key, context, key + "." + offer);
			else
			{
				const auto answer = transfer(invite::mailbox(key, context));
				remote = description(key, context, answer);
			}
			current->pc.setRemoteDescription(rtc::Description(remote, "answer"));
			show(Stage::Connecting, T("Connecting to Player 2..."));
		}
		else
		{
			const auto answer = gather(*current, key, context);
			if (manual)
				show(Stage::Share, T("Send this reply privately to Player 1."), "HC3R." + answer);
			else
				transfer(invite::mailbox(key, context), answer);
		}

		while (!current->open())
		{
			const auto connection = current->pc.state();
			if (connection == rtc::PeerConnection::State::Failed || connection == rtc::PeerConnection::State::Closed)
				throw RoomError{ T("No route to the other player. Check TURN relay settings and try a new invite.") };
			wait();
		}
		rtc::Candidate local, remote;
		const bool relay = current->pc.getSelectedCandidatePair(&local, &remote)
				&& (local.type() == rtc::Candidate::Type::Relayed || remote.type() == rtc::Candidate::Type::Relayed);
		auto& control = current->control;
		if (!recovery)
		{
			// Compare both authenticated DTLS identities before either game loads.
			auto localDesc = current->pc.localDescription();
			auto remoteDesc = current->pc.remoteDescription();
			if (!localDesc || !remoteDesc || !localDesc->fingerprint() || !remoteDesc->fingerprint())
				throw RoomError{ T("Could not verify the other player.") };
			const auto& first = host ? localDesc : remoteDesc;
			const auto& second = host ? remoteDesc : localDesc;
			std::string identities = first->fingerprint()->value + "/" + second->fingerprint()->value;
			if (paired)
			{
				// A lookup service could substitute public keys. Commit fresh
				// randomness on both sides before revealing it, so neither peer
				// can choose the comparison number after learning the other's.
				const auto nonce = invite::createCode();
				const auto commitment = invite::digest(nonce);
				if (nonce.empty() || commitment.empty())
					throw RoomError{ T("Could not verify the other player.") };
				control->send(commitment);
				const auto peerCommitment = receive(control);
				if (peerCommitment.size() != commitment.size() || peerCommitment == commitment)
					throw RoomError{ T("Could not verify the other player.") };
				control->send(nonce);
				const auto peerNonce = receive(control);
				if (!invite::validCode(peerNonce) || invite::digest(peerNonce) != peerCommitment)
					throw RoomError{ T("Could not verify the other player.") };
				identities += host ? nonce + peerNonce : peerNonce + nonce;
			}
			const auto check = invite::digest(identities);
			if (check.empty())
				throw RoomError{ T("Could not verify the other player.") };
			show(Stage::Verify, T("Compare this code with the other player before starting."), {},
					check.substr(0, 4) + "-" + check.substr(4, 4), relay);
			for (;;)
			{
				{
					std::lock_guard<std::mutex> lock(mutex);
					if (approved)
						break;
				}
				if (!current->open())
					throw RoomError{ T("The other player left the room.") };
				wait(milliseconds(100));
			}
			show(Stage::Connecting, T("Waiting for the other player to confirm..."));
		}
		// The first exchange establishes a private recovery key after approval.
		// On subsequent routes this exchange confirms the control channel works
		// in both directions, but the recovery key stays tied to the session.
		std::string next;
		if (host)
		{
			next = invite::createCode();
			if (next.empty())
				throw RoomError{ T("Could not prepare a private room.") };
			control->send(next);
			if (receive(control) != "ready")
				throw RoomError{ T("The other player did not confirm the room.") };
		}
		else
		{
			next = receive(control);
			if (!invite::validCode(next))
				throw RoomError{ T("Could not verify the other player.") };
			control->send("ready");
		}
		std::atomic_store(&link, current);
		show(Stage::Ready, relay ? T("Private room connected via relay") : T("Private room connected directly"), {}, {}, relay);
		return next;
	}

	void run(const std::string& invitation)
	{
		if (!playserver::validOrigin(options.server))
			throw RoomError{ T("Enter an HTTPS room server address without a path.") };
		const bool manual = options.server.empty();
		const auto dot = invitation.find('.');
		const bool fullInvite = dot != std::string::npos;
		const auto digits = invite::normalizePairingCode(invitation);
		const bool paired = !manual && (host || !digits.empty());
		std::string key;
		if (paired)
		{
			deadline = Clock::now() + seconds(180);
			show(Stage::Connecting, host ? T("Creating a room code...") : T("Looking for the room..."));
			key = pair(digits);
		}
		else
		{
			// Keep server-free invites and previously issued HC3 codes usable.
			key = host ? invite::createCode() : invitation.substr(0, dot);
			if (!invite::validCode(key) || (!host && fullInvite != manual))
				throw RoomError{ T("Enter an eight-digit room code or use a full invite without a server.") };
		}
		const std::string recoveryKey = connect(key, fullInvite ? invitation.substr(dot + 1) : "", 0, paired);
		if (manual)
			return;
		// Do not read the reliable channel until the guest has adopted the saves.
		// A one-way failure may interrupt only one GGPO peer. Ask its partner
		// over the surviving direction to gather fresh ICE addresses too.
		unsigned attempt = 0;
		while (!cancelled)
		{
			std::unique_lock<std::mutex> lock(mutex);
			changed.wait_for(lock, milliseconds(200), [&] { return cancelled || (exchanged && interrupted); });
			if (cancelled || !exchanged)
				continue;
			const auto current = std::atomic_load(&link);
			bool requested = false;
			if (current->control->isOpen())
				requested = readText(current->control) == "repair";
			if (!requested && (!interrupted || changed.wait_for(lock, seconds(3), [&] { return cancelled || !interrupted; })))
				continue;
			lock.unlock();
			if (!requested && current->control->isOpen())
				try {
					current->control->send("repair");
				} catch (const std::exception&) {
					// A fully broken route interrupts both GGPO peers independently.
				}
			repairing = true;
			try {
				// A queued "ready" may be lost along with the new route. Use the
				// original approved session key and unique attempt numbers so both
				// peers still agree on the next mailbox after a one-sided failure.
				connect(recoveryKey, {}, ++attempt);
				interrupted = false;
			} catch (...) {
				// Keep the old path and the monitor alive. A later attempt uses
				// fresh mailboxes, even if the previous POST reached the server.
				show(Stage::Failed, T("Could not restore the private connection. Waiting for the original route."));
			}
			repairing = false;
		}
	}
};

PrivateRoom::PrivateRoom(bool host, Options options, std::string invitation)
	: impl(std::make_unique<Impl>(host, std::move(options), std::move(invitation))) {}

PrivateRoom::~PrivateRoom() = default;

void PrivateRoom::cancel()
{
	impl->cancel();
}

PrivateRoom::Progress PrivateRoom::progress() const
{
	std::lock_guard<std::mutex> lock(impl->mutex);
	return impl->state;
}

void PrivateRoom::submitReply(std::string reply)
{
	std::lock_guard<std::mutex> lock(impl->mutex);
	impl->reply = std::move(reply);
	impl->changed.notify_all();
}

void PrivateRoom::approve()
{
	std::lock_guard<std::mutex> lock(impl->mutex);
	if (impl->state.stage == Stage::Verify)
		impl->approved = true;
	impl->changed.notify_all();
}

void PrivateRoom::interrupted(bool lost)
{
	std::lock_guard<std::mutex> lock(impl->mutex);
	impl->interrupted = lost;
	impl->changed.notify_all();
}

bool PrivateRoom::recovering() const
{
	return impl->repairing;
}

GGPODatagramTransport PrivateRoom::transport()
{
	return {
		impl.get(),
		[](void *ctx, const void *data, int size) {
			auto current = std::atomic_load(&static_cast<Impl *>(ctx)->link);
			try {
				// Stale input must not queue indefinitely behind a broken route.
				if (current && current->packets->isOpen() && current->packets->bufferedAmount() < 65536)
					current->packets->send(static_cast<const std::byte *>(data), size);
			} catch (const std::exception&) {
				// GGPO resends missing inputs after the transport recovers.
			}
		},
		[](void *ctx, void *data, int capacity) {
			auto current = std::atomic_load(&static_cast<Impl *>(ctx)->link);
			if (!current)
				return 0;
			if (auto message = current->packets->receive())
			{
				auto packet = std::get_if<rtc::binary>(&*message);
				if (packet && !packet->empty() && packet->size() <= static_cast<size_t>(capacity))
				{
					std::memcpy(data, packet->data(), packet->size());
					return static_cast<int>(packet->size());
				}
			}
			return 0;
		}
	};
}

void PrivateRoom::exchange(u32 protocol, const sessionstate::GameDigest& digest,
		const std::vector<sessionstate::Item>& saves, void (*adopt)(const std::vector<sessionstate::Item>&),
		const std::atomic<bool>& stop)
{
	const auto current = std::atomic_load(&impl->link);
	if (!current || !current->open())
		throw FlycastException(T("Private room closed. Create a new invite."));
	const auto& channel = current->control;
	const auto deadline = Clock::now() + seconds(60);
	const auto receive = [&]() -> rtc::message_variant {
		while (!stop && Clock::now() < deadline && channel->isOpen())
		{
			if (auto message = channel->receive())
				return std::move(*message);
			std::this_thread::sleep_for(milliseconds(5));
		}
		throw FlycastException(stop ? "" : T("Private room startup interrupted. Check both connections and try again."));
	};
	try {
		// Exchange the same game/BIOS/cable digest checked by the direct path.
		// No save bytes leave the host until both players have confirmed the room.
		const auto game = invite::digest(std::string(reinterpret_cast<const char *>(digest.data()), digest.size()));
		if (game.empty())
			throw FlycastException(T("Could not verify the game."));
		const std::string hello = std::to_string(protocol) + "/" + game;
		channel->send(hello);
		if (receive() != rtc::message_variant(hello))
			throw FlycastException(T("Check that both players use matching versions, game, BIOS and cable settings."));

		constexpr size_t chunk = 16384;
		std::vector<u8> bytes;
		if (impl->host)
		{
			if (!sessionstate::encode(saves, bytes))
				throw FlycastException(T("Could not prepare the starting saves."));
			for (size_t offset = 0; offset < bytes.size() && !stop; offset += chunk)
				channel->send(reinterpret_cast<const std::byte *>(bytes.data() + offset), std::min(chunk, bytes.size() - offset));
			if (stop)
				return;
			channel->send("end");
			if (receive() != rtc::message_variant(std::string("adopted")))
				throw FlycastException(T("Player 2 could not confirm the starting saves."));
		}
		else
		{
			for (;;)
			{
				auto message = receive();
				if (auto text = std::get_if<std::string>(&message); text && *text == "end")
					break;
				auto part = std::get_if<rtc::binary>(&message);
				// Quick sessions allow one flash and one VMU, each at most 256 KiB.
				if (!part || part->empty() || part->size() > chunk || bytes.size() + part->size() > 2 * 256 * 1024 + 22)
					throw FlycastException(T("Invalid starting saves from the host."));
				const auto *data = reinterpret_cast<const u8 *>(part->data());
				bytes.insert(bytes.end(), data, data + part->size());
			}
			std::vector<sessionstate::Item> items;
			if (!sessionstate::decode(bytes.data(), bytes.size(), items))
				throw FlycastException(T("Invalid starting saves from the host."));
			adopt(items);
			channel->send("adopted");
		}
		std::lock_guard<std::mutex> lock(impl->mutex);
		impl->exchanged = true;
		impl->changed.notify_all();
	} catch (const FlycastException&) {
		throw;
	} catch (const std::exception&) {
		throw FlycastException(T("Private room disconnected while transferring starting saves."));
	}
}
}
