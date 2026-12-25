// Copyright 2026 The Hollycast Authors
// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#include "phone_vmu.h"

#ifdef HAVE_PHONE_VMU
#include "lan_addresses.h"
#include "phone_vmu_display.h"
#include "phone_vmu_link.h"
#include "phone_vmu_page.h"
#include "phone_vmu_player.h"
#include "phone_vmu_sync.h"
#include "oslib/http_server.h"
#include "rend/vmu_frame_store.h"
#include "deps/vmu-softvms/core.h"
#include "deps/nosleep/media.h"
#include "deps/qrcodegen/qrcodegen.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <ctime>
#include <cctype>
#include <cstring>
#include <mutex>
#include <optional>
#include <random>
#include <thread>

namespace phone_vmu
{
namespace
{
using Clock = std::chrono::steady_clock;

std::int64_t nowMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

bool validToken(const std::string& value)
{
	return value.size() == 32 && value.find_first_not_of("0123456789abcdef") == std::string::npos;
}

std::string sessionToken()
{
	std::random_device random;
	std::uniform_int_distribution<int> byte(0, 255);
	std::string token;
	for (int i = 0; i < 16; ++i)
	{
		int value = byte(random);
		token += "0123456789abcdef"[value >> 4];
		token += "0123456789abcdef"[value & 15];
	}
	return token;
}


// The versioned wire format mirrors PhoneVmuSync.changes. A patch can only
// replace sorted, disjoint ranges in an already acknowledged 128 KiB image.
constexpr std::size_t MaxPatchSize = 16 * 1024;

bool applyChanges(const std::string& patch, std::vector<std::uint8_t>& image)
{
	if (image.size() != CardSize || patch.empty() || patch[0] != 1 || patch.size() > MaxPatchSize)
		return false;
	const auto bytes = reinterpret_cast<const std::uint8_t *>(patch.data());
	std::size_t end = 0;
	for (std::size_t i = 1; i < patch.size();)
	{
		if (patch.size() - i < 4)
			return false;
		const std::size_t offset = bytes[i] | (bytes[i + 1] << 8) | (bytes[i + 2] << 16);
		const std::size_t length = bytes[i + 3] + 1;
		i += 4;
		if (offset < end || offset + length > image.size() || length > patch.size() - i)
			return false;
		std::memcpy(image.data() + offset, bytes + i, length);
		i += length;
		end = offset + length;
	}
	return true;
}

class CardStore
{
public:
	void publish(int index, std::size_t offset, const std::uint8_t *data, std::size_t size, bool full, bool writable = true)
	{
		if (index < 0 || index >= vmu_window::ScreenCount || data == nullptr
				|| offset > CardSize || size > CardSize - offset || (full && size != CardSize))
			return;
		std::lock_guard<std::mutex> lock(mutex);
		auto& card = cards[index];
		if (full)
		{
			card.data.resize(CardSize);
			card.writable = writable;
			card.source = data;
		}
		if (card.data.size() == CardSize)
		{
			std::copy_n(data, size, card.data.begin() + offset);
			invalidate(card);
		}
	}

	std::pair<std::vector<std::uint8_t>, std::string> snapshot(int index)
	{
		std::lock_guard<std::mutex> lock(mutex);
		return { cards[index].data, cards[index].revision };
	}

	bool hasCheckedOutCard()
	{
		std::lock_guard<std::mutex> lock(mutex);
		return std::any_of(cards.begin(), cards.end(), [](const auto& card) { return card.detached; });
	}

	void readStatus(Status& status)
	{
		std::lock_guard<std::mutex> lock(mutex);
		status.lastSyncSlot = lastSyncSlot;
		status.lastSyncTime = lastSyncTime;
		static_assert(SlotLabels.size() == vmu_window::ScreenCount);
		for (std::size_t index = 0; index < cards.size(); ++index)
		{
			const Card& card = cards[index];
			SlotState& state = status.slots[index];
			if (card.detached)
			{
				switch (card.state)
				{
				case Reply::accepted:
					state = SlotState::SyncPending;
					break;
				case Reply::internal_server_error:
					state = SlotState::SyncFailed;
					break;
				default:
					state = SlotState::OnPhone;
					break;
				}
			}
			else if (card.data.empty())
				state = SlotState::Empty;
			else
				state = card.writable ? SlotState::Available : SlotState::ReadOnly;
		}
	}

	Reply::status_type checkout(int index, const std::string& revision, const std::string& lease,
			bool force, const std::string& previousLease)
	{
		std::lock_guard<std::mutex> lock(mutex);
		auto& card = cards[index];
		if (!card.writable || card.data.empty())
			return Reply::forbidden;
		if (!previousLease.empty())
		{
			// A tab recovering ownership rotates only the lease. Keep the
			// queued operation or a completed return available for replay.
			if (card.lease != previousLease && card.lease != lease)
				return Reply::conflict;
			card.lease = lease;
			return Reply::ok;
		}
		if (card.detached && card.lease == lease)
			return Reply::ok; // Retrying a lost checkout response must not strand the VMU.
		// Force is the user's explicit conflict resolution: it may replace the
		// desktop revision, but never another phone's active ownership.
		if (card.detached || (!force && "\"" + card.revision + "\"" != revision))
			return Reply::conflict;
		card.lease = lease;
		card.operation.clear();
		card.patch.clear();
		card.base.clear();
		card.returning = false;
		card.detached = true;
		card.disconnectObserved = false;
		card.backupNeeded = true;
		card.state = Reply::ok;
		return Reply::ok;
	}

	Reply::status_type release(int index, const std::string& lease)
	{
		std::lock_guard<std::mutex> lock(mutex);
		auto& card = cards[index];
		if (!card.detached)
			return Reply::ok;
		if (card.lease != lease)
			return Reply::conflict;
		card.pending.clear();
		card.operation.clear();
		card.patch.clear();
		card.base.clear();
		card.lease.clear();
		card.detached = false;
		card.disconnectObserved = false;
		card.returning = false;
		card.backupNeeded = false;
		card.state = Reply::ok;
		return Reply::ok;
	}

	Reply::status_type queue(int index, const std::string& lease, const std::string& operation,
			const std::string& data, bool returning, const std::string& base)
	{
		std::lock_guard<std::mutex> lock(mutex);
		auto& card = cards[index];
		if (card.lease != lease)
			return Reply::conflict;
		if (card.operation == operation)
		{
			if (card.returning != returning)
				return Reply::conflict;
			if (!base.empty())
				return base == card.base && data == card.patch ? card.state : Reply::conflict;
			const auto& expected = card.state == Reply::ok ? card.data : card.pending;
			return expected.size() == data.size() && std::memcmp(expected.data(), data.data(), data.size()) == 0
					? card.state : Reply::conflict;
		}
		// Fixed-width hexadecimal sequence numbers reject delayed requests from
		// an earlier checkpoint even after a newer one has reached disk.
		if (operation < card.operation)
			return Reply::conflict;
		if (!card.detached)
			return Reply::conflict;
		if (card.state == Reply::accepted)
			return Reply::conflict;
		if (!base.empty())
		{
			if (card.state != Reply::ok || base != card.operation)
				return Reply::conflict;
			// The live card is checked again by process() before persisting
			// anything. A malformed body must never become a queued write.
			card.pending = card.data;
			if (!applyChanges(data, card.pending))
				return Reply::bad_request;
			card.patch = data;
		}
		else
		{
			card.pending.assign(data.begin(), data.end());
			card.patch.clear();
		}
		card.base = base;
		card.operation = operation;
		card.returning = returning;
		card.state = Reply::accepted;
		return Reply::accepted;
	}

	Reply::status_type syncStatus(int index, const std::string& lease, const std::string& operation)
	{
		std::lock_guard<std::mutex> lock(mutex);
		const auto& card = cards[index];
		if (card.lease != lease)
			return Reply::conflict;
		return card.operation == operation ? card.state : Reply::not_found;
	}

	bool process(int index, std::uint8_t *data, std::size_t size, bool writable,
			const std::function<bool(const std::uint8_t *, std::size_t, bool)>& persist)
	{
		if (index < 0 || index >= vmu_window::ScreenCount || data == nullptr || size != CardSize)
			return false;
		std::lock_guard<std::mutex> lock(mutex);
		auto& card = cards[index];
		if (card.source != data)
			return false;
		if (!card.detached)
			return false;
		// Also compare the live card: a save-state load or an in-flight Maple write
		// must invalidate the phone's ownership before any phone bytes reach disk.
		if (!writable || (card.state == Reply::accepted
				&& (card.data.size() != size || !std::equal(card.data.begin(), card.data.end(), data))))
		{
			card.data.assign(data, data + size);
			card.writable = writable;
			invalidate(card);
			return false;
		}
		if (!card.disconnectObserved)
		{
			card.disconnectObserved = true;
			return true;
		}
		if (card.state == Reply::accepted)
		{
			if (!persist(card.pending.data(), card.pending.size(), card.backupNeeded))
				card.state = Reply::internal_server_error;
			else
			{
				std::copy(card.pending.begin(), card.pending.end(), data);
				card.data.swap(card.pending);
				card.revision = std::to_string(++revision);
				card.backupNeeded = false;
				card.state = Reply::ok;
				// Record only writes persist() confirmed on disk.
				lastSyncSlot = index;
				{
					const std::time_t now = std::time(nullptr);
					std::tm local {};
#ifdef _WIN32
					localtime_s(&local, &now);
#else
					localtime_r(&now, &local);
#endif
					char text[32] = {};
					if (std::strftime(text, sizeof(text), "%H:%M:%S", &local) != 0)
						lastSyncTime = text;
				}
				card.detached = !card.returning;
				card.pending.clear();
			}
		}
		return card.detached;
	}

	void remove(int index, const std::uint8_t *data)
	{
		if (index < 0 || index >= vmu_window::ScreenCount)
			return;
		std::lock_guard<std::mutex> lock(mutex);
		// A replaced device can be destroyed after its successor publishes.
		// Match identity only; never dereference this non-owning pointer.
		if (cards[index].source == data)
			cards[index] = {};
	}

	void endSharing()
	{
		std::lock_guard<std::mutex> lock(mutex);
		for (auto& card : cards)
			invalidate(card);
	}

private:
	struct Card
	{
		std::vector<std::uint8_t> data;
		const std::uint8_t *source = nullptr;
		std::vector<std::uint8_t> pending;
		std::string revision;
		std::string lease;
		std::string operation;
		std::string base, patch; // Exact duplicate check even after a lost acknowledgement.
		Reply::status_type state = Reply::ok;
		bool writable = false;
		bool detached = false;
		bool disconnectObserved = false;
		bool returning = false;
		bool backupNeeded = true;
	};

	void invalidate(Card& card)
	{
		card.revision = std::to_string(++revision);
		card.lease.clear();
		card.operation.clear();
		card.pending.clear();
		card.patch.clear();
		card.base.clear();
		card.detached = false;
		card.state = Reply::conflict;
	}

	std::mutex mutex;
	std::array<Card, vmu_window::ScreenCount> cards;
	std::uint64_t revision = 0;
	int lastSyncSlot = -1;
	std::string lastSyncTime;
};

struct LinkRoom
{
	Reply::status_type handle(const Request& req, Reply& rep, bool offerRoute,
			const std::string& roomCode, const std::string& client, bool advertiseA1)
	{
		const auto now = Clock::now();
		if (!code.empty() && now >= expires)
			*this = {};
		// After the host has read the answer, only a fresh invitation can
		// negotiate another connection. Keep the old code long enough to
		// distinguish cancellation from an answer that has not arrived yet.
		const bool cancelled = answerRead && answer.empty();
		if (cancelled && code == roomCode)
			return Reply::conflict;
		if (offerRoute && req.method == "POST")
		{
			if (code.empty() || cancelled)
			{
				*this = { roomCode, client, {}, req.content, {}, now + std::chrono::seconds(120), advertiseA1 };
				return Reply::ok;
			}
			return code == roomCode && offerClient == client && offer == req.content ? Reply::ok : Reply::conflict;
		}
		if (code != roomCode)
			return Reply::not_found;
		if (req.method == "DELETE")
		{
			if (offerRoute)
			{
				if (client != offerClient)
					return Reply::forbidden;
				*this = {};
			}
			else
			{
				if (client != answerClient)
					return Reply::forbidden;
				answerClient.clear();
				answer.clear();
			}
			return Reply::ok;
		}
		if (req.method == "GET")
		{
			if (offerRoute == (client == offerClient))
				return Reply::forbidden;
			const std::string& description = offerRoute ? offer : answer;
			if (description.empty())
				return Reply::not_found;
			rep.setContent(description, "application/octet-stream");
			if (!offerRoute)
				answerRead = true;
			return Reply::ok;
		}
		if (client == offerClient)
			return Reply::forbidden;
		if (!answerClient.empty())
			return answerClient == client && answer == req.content ? Reply::ok : Reply::conflict;
		answerClient = client;
		answer = req.content;
		return Reply::ok;
	}

	std::string code;
	std::string offerClient;
	std::string answerClient;
	std::string offer;
	std::string answer;
	Clock::time_point expires;
	bool a1Offer = false;
	bool answerRead = false;
};

class Session
{
public:
	Session(vmu_window::FrameStore& frames, CardStore& cards, const std::string& token, int port)
		: cards(cards)
	{
		// The caller supplies the persisted pairing token and port so the
		// QR code and any bookmarked phone page stay valid across restarts.
		const std::string path = "/" + token + "/";
		server = std::make_unique<HttpServer>(io, "0.0.0.0", port, CardSize);
		for (const std::string& address : network::localIPv4Addresses())
			urls.push_back("http://" + address + ":" + std::to_string(server->port()) + path);
		if (urls.empty())
			throw std::runtime_error("No local network address found. Connect this device to Wi-Fi or Ethernet and try again.");
		server->addUriHandler("/", [this, &frames, &cards, path, qrPrefix = path + "link/qr/"](const Request& req, Reply& rep) {
			rep.addHeader("Cache-Control", "no-store");
			rep.addHeader("X-Content-Type-Options", "nosniff");
			rep.addHeader("Referrer-Policy", "no-referrer");
			rep.addHeader("Content-Security-Policy", "default-src 'none'; script-src 'self' 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'; media-src data:; frame-ancestors 'none'; base-uri 'none'");
			const auto header = [&](const std::string& name, bool *present = nullptr) {
				if (present != nullptr)
					*present = false;
				for (const auto& h : req.headers)
				{
					std::string lower = h.name;
					std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return std::tolower(c); });
					if (lower == name)
					{
						if (present != nullptr)
							*present = true;
						return h.value;
					}
				}
				return std::string();
			};
			if (req.uri == path + "link/pending")
			{
				const std::string origin = header("origin");
				if (req.method == "GET" && (origin.empty() || origin == "http://" + header("host"))
						&& linkRoom.a1Offer && Clock::now() < linkRoom.expires
						&& linkRoom.answerClient.empty() && !linkRoom.answerRead)
				{
					rep.setContent(linkRoom.code, "text/plain; charset=utf-8");
					rep.status = Reply::ok;
				}
				else
				{
					rep.setContent("");
					rep.status = Reply::not_found;
				}
				return;
			}
			const bool linkOffer = req.uri == path + "link/offer";
			if (linkOffer || req.uri == path + "link/answer")
			{
				const std::string roomCode = header("x-vmu-link");
				const std::string client = header("x-vmu-client");
				const std::string origin = header("origin");
				Reply::status_type result;
				if (!validToken(roomCode) || !validToken(client) || (!origin.empty() && origin != "http://" + header("host")))
					result = Reply::forbidden;
				else if (req.method != "GET" && req.method != "POST" && req.method != "DELETE")
				{
					rep.addHeader("Allow", "GET, POST, DELETE");
					result = Reply::method_not_allowed;
				}
				else if (req.method == "POST" && (header("content-type") != "application/octet-stream"
						|| req.content.empty() || req.content.size() > 16 * 1024))
					result = Reply::bad_request;
				else
					result = linkRoom.handle(req, rep, linkOffer, roomCode, client,
							linkOffer && req.method == "POST" && header("x-vmu-slot") == "0");
				if (result != Reply::ok || req.method != "GET")
					rep.setContent("");
				rep.status = result;
				return;
			}
			const bool checkout = req.uri.size() == path.size() + 10 && req.uri.compare(0, path.size() + 9, path + "checkout/") == 0;
			const bool release = req.uri.size() == path.size() + 9 && req.uri.compare(0, path.size() + 8, path + "release/") == 0;
			const bool sync = req.uri.size() == path.size() + 6 && req.uri.compare(0, path.size() + 5, path + "sync/") == 0;
			if ((checkout || release || sync) && req.uri.back() >= '0' && req.uri.back() <= '7')
			{
				// A non-simple content type plus a private lease header prevents a
				// third-party webpage from submitting writes through a paired browser.
				const std::string lease = header("x-vmu-lease");
				const std::string operation = header("x-vmu-operation");
				bool hasBase = false;
				const std::string base = sync ? header("x-vmu-base", &hasBase) : std::string();
				bool hasPreviousLease = false;
				const std::string previousLease = checkout ? header("x-vmu-previous-lease", &hasPreviousLease) : std::string();
				const std::string origin = header("origin");
				const bool sameOrigin = origin.empty() || origin == "http://" + header("host");
				Reply::status_type result;
				if (!validToken(lease) || !sameOrigin || (sync && !validToken(operation))
						|| (hasPreviousLease && !validToken(previousLease)))
					result = Reply::forbidden;
				else if (hasBase && (!validToken(base) || req.method != "POST" || req.content.size() > MaxPatchSize))
					result = Reply::bad_request;
				else if (sync && req.method == "GET")
					result = cards.syncStatus(req.uri.back() - '0', lease, operation);
				else if (req.method != "POST")
					result = Reply::method_not_allowed;
				else if (header("content-type") != "application/octet-stream"
						|| (!hasBase && req.content.size() != (sync ? CardSize : 1)))
					result = Reply::bad_request;
				else if (checkout)
					result = cards.checkout(req.uri.back() - '0', header("if-match"), lease,
							header("x-vmu-force") == "1", previousLease);
				else if (release)
					result = cards.release(req.uri.back() - '0', lease);
				else
					result = cards.queue(req.uri.back() - '0', lease, operation, req.content, header("x-vmu-return") == "1", base);
				if (sync && result == Reply::ok)
					rep.addHeader("X-VMU-Delta", "1");
				rep.setContent(result == Reply::ok ? "saved" : result == Reply::accepted ? "pending" : "VMU sync unavailable");
				rep.status = result;
			}
			else if (req.method != "GET")
			{
				rep.addHeader("Allow", "GET");
				rep.setContent("Only GET is supported.");
				rep.status = Reply::method_not_allowed;
			}
			else if (req.uri == path)
			{
				rep.setContent(page, "text/html; charset=utf-8");
			}
			else if (req.uri == path + "vmu-core.js")
				rep.setContent(standaloneCore, "text/javascript; charset=utf-8");
			else if (req.uri == path + "vmu-player.js")
				rep.setContent(standalonePlayer, "text/javascript; charset=utf-8");
			else if (req.uri == path + "vmu-sync.js")
				rep.setContent(cardSync, "text/javascript; charset=utf-8");
			else if (req.uri == path + "vmu-display.js")
				rep.setContent(displaySettings, "text/javascript; charset=utf-8");
			else if (req.uri == path + "vmu-link.js")
				rep.setContent(vmuLink, "text/javascript; charset=utf-8");
			else if (req.uri.size() == qrPrefix.size() + 32 && req.uri.compare(0, qrPrefix.size(), qrPrefix) == 0
					&& validToken(req.uri.substr(qrPrefix.size())))
			{
				// A PC can open the page on loopback. Encode a published LAN
				// address so the same invitation also works on a second device.
				const std::string requestedUrl = "http://" + header("host") + path;
				const auto advertised = std::find(urls.begin(), urls.end(), requestedUrl);
				const std::string url = (advertised == urls.end() ? urls.front() : *advertised)
						+ "#vmu-link=" + req.uri.substr(qrPrefix.size());
				const auto qr = qrcodegen::QrCode::encodeText(url.c_str(), qrcodegen::QrCode::Ecc::MEDIUM);
				std::string modules;
				for (int y = 0; y < qr.getSize(); ++y)
					for (int x = 0; x < qr.getSize(); ++x)
						if (qr.getModule(x, y))
							modules += "M" + std::to_string(x) + " " + std::to_string(y) + "h1v1h-1z";
				rep.setContent("{\"url\":\"" + url + "\",\"size\":" + std::to_string(qr.getSize())
						+ ",\"path\":\"" + modules + "\"}", "application/json");
			}
			else if (req.uri == path + "vmu-core.LICENSE")
				rep.setContent(standaloneLicense, "text/plain; charset=utf-8");
			else if (req.uri == path + "wake-media.js")
				rep.setContent(wakeMedia, "text/javascript; charset=utf-8");
			else if (req.uri.size() == path.size() + 6 && req.uri.compare(0, path.size() + 5, path + "card/") == 0
					&& req.uri.back() >= '0' && req.uri.back() <= '7')
			{
				const auto [card, revision] = cards.snapshot(req.uri.back() - '0');
				if (card.empty())
				{
					rep.setContent("No VMU card is available for this slot. Start a game or open a VMU game file on your phone.");
					rep.status = Reply::not_found;
				}
				else
				{
					rep.addHeader("ETag", "\"" + revision + "\"");
					rep.setContent(std::string(card.begin(), card.end()), "application/octet-stream");
				}
			}
			else if (req.uri.size() == path.size() + 7 && req.uri.compare(0, path.size() + 6, path + "frame/") == 0
					&& req.uri.back() >= '0' && req.uri.back() <= '7')
			{
				const int index = req.uri.back() - '0';
				auto& cached = lcdCache[index];
				if (const auto frame = frames.snapshotIfChanged(index, cached.revision))
					cached.update(*frame);
				rep.addHeader("ETag", cached.etag);
				if (header("if-none-match") == cached.etag)
				{
					rep.setContent("");
					rep.status = Reply::not_modified;
					lastFrameRequest = nowMs();
					return;
				}
				rep.setContent(cached.data, "application/octet-stream");
				lastFrameRequest = nowMs();
			}
			else
			{
				rep.setContent("Open the address shown in Hollycast's Connect Phone settings.");
				rep.status = Reply::not_found;
			}
		});
		running = true;
		worker = std::thread([this] {
			try { io.run(); }
			catch (const std::exception& e)
			{
				std::lock_guard<std::mutex> lock(errorMutex);
				error = e.what();
			}
			running = false;
		});
	}

	~Session()
	{
		io.stop();
		if (worker.joinable())
			worker.join();
	}

	Status status()
	{
		std::lock_guard<std::mutex> lock(errorMutex);
		const auto lastRequest = lastFrameRequest.load();
		return { running.load(), lastRequest != 0 && nowMs() - lastRequest < 3000, urls, error };
	}

private:
	struct CachedLcd
	{
		void update(const vmu_window::Frame& frame)
		{
			constexpr int width = vmu_window::LcdWidth;
			constexpr int height = vmu_window::LcdHeight;
			// A status byte followed by top-down 48x32 monochrome rows, LSB first.
			std::string packed(1 + width * height / 8, '\0');
			packed[0] = frame.active ? 1 : 0;
			if (frame.active)
				for (int y = 0; y < height; ++y)
					for (int x = 0; x < width; ++x)
					{
						const auto pixel = frame.pixels[(height - 1 - y) * width + x];
						const int i = y * width + x;
						if ((pixel & 0x00ffffff) == 0 && (pixel & 0xff000000) != 0)
							packed[1 + i / 8] |= 1 << (i % 8);
					}
			// Use the bytes sent over HTTP so equivalent publishes retain their validator.
			if (packed != data)
			{
				std::uint64_t hash = 14695981039346656037ull;
				for (const unsigned char byte : packed)
					hash = (hash ^ byte) * 1099511628211ull;
				etag = "\"f" + std::to_string(hash) + "\"";
				data = std::move(packed);
			}
			revision = frame.revision;
		}

		std::optional<std::uint64_t> revision;
		std::string data;
		std::string etag;
	};

	CardStore& cards;
	// Signaling and LCD response state are only accessed by the server's io thread.
	LinkRoom linkRoom;
	std::array<CachedLcd, vmu_window::ScreenCount> lcdCache;
	// Destroy the server and all outstanding operations before the context.
	asio::io_context io;
	std::unique_ptr<HttpServer> server;
	std::thread worker;
	std::atomic<bool> running { false };
	std::atomic<std::int64_t> lastFrameRequest { 0 };
	std::vector<std::string> urls;
	std::mutex errorMutex;
	std::string error;
};

struct Service
{
	vmu_window::FrameStore frames;
	CardStore cards;
	std::unique_ptr<Session> session;
	std::string error;
	std::string pairingToken;
	int pairingPort = 0;
};

Service& service()
{
	static Service instance;
	return instance;
}
}

void setPairing(const std::string& token, int port)
{
	if (validToken(token))
		service().pairingToken = token;
	if (port == 0 || (port >= 1024 && port <= 65535))
		service().pairingPort = port;
}

std::string pairingToken()
{
	return service().pairingToken;
}

void start()
{
	stop();
	if (service().pairingToken.empty())
		service().pairingToken = sessionToken();
	try { service().session = std::make_unique<Session>(service().frames, service().cards,
			service().pairingToken, service().pairingPort); }
	catch (const std::exception& e) { service().error = e.what(); }
}

bool hasCheckedOutCard()
{
	return service().cards.hasCheckedOutCard();
}

void stop()
{
	service().session.reset();
	service().cards.endSharing();
	service().error.clear();
}

std::string regeneratePairing()
{
	const bool wasRunning = service().session != nullptr;
	stop();
	service().pairingToken = sessionToken();
	if (wasRunning)
		start();
	return service().pairingToken;
}

Status status()
{
	if (!service().session)
		return { false, false, {}, service().error };
	auto result = service().session->status();
	service().cards.readStatus(result);
	return result;
}

void publishScreen(int index, const std::uint32_t *pixels, bool active)
{
	service().frames.publish(index, pixels, active);
}

void publishCard(int index, const std::uint8_t *data, std::size_t size, bool writable)
{
	service().cards.publish(index, 0, data, size, true, writable);
}

void updateCard(int index, std::size_t offset, const std::uint8_t *data, std::size_t size)
{
	service().cards.publish(index, offset, data, size, false);
}

void unpublishCard(int index, const std::uint8_t *data)
{
	service().cards.remove(index, data);
}

bool syncCard(int index, std::uint8_t *data, std::size_t size, bool writable,
		const std::function<bool(const std::uint8_t *, std::size_t, bool)>& persist)
{
	return service().cards.process(index, data, size, writable, persist);
}
}
#endif
