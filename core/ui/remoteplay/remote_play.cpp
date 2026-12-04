/*
	Portions Copyright 2026 The Hollycast Authors

	This file is part of Flycast.

    Flycast is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    Flycast is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Flycast.  If not, see <https://www.gnu.org/licenses/>.
*/
// Remote Play server: one listening socket serving the phone page (HTTP),
// an MJPEG video stream and phone controller input (WebSocket, RFC 6455).
// Capture stays on the render thread; encoding runs on the capture worker.
// The server binds localhost by default; a Cloudflare quick tunnel (or an
// explicit LAN bind) is how phones reach it. A session PIN gates login.
#include "remote_play.h"
#include "remote_play_page.h"
#include "fishing_rod_page.h"
#include "remote_play_protocol.h"
#include "cloudflare_tunnel.h"
#include "cfg/option.h"
#include "h264_encoder.h"
#include "webrtc_peer.h"
#include "audio_stream.h"
#include "hw/maple/maple_if.h"
#include "hw/pvr/Renderer_if.h"
#include "input/remote_gamepad.h"
#include "log/Log.h"
#include "network/net_platform.h"
#include "ui/gui.h"
#include "ui/settings.h"

#include <stb_image_write.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <condition_variable>
#include <future>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <system_error>
#include <thread>
#include <unordered_map>

#ifndef _WIN32
#include <poll.h>
#endif

namespace remoteplay {
namespace {

using Clock = std::chrono::steady_clock;
constexpr size_t maxClients = 32;
constexpr size_t maxHeaderBytes = 64 * 1024;
constexpr size_t maxBodyBytes = 4 * 1024;
constexpr auto requestTimeout = std::chrono::seconds(10);
constexpr size_t maxLoginGuards = 256;
constexpr auto loginGuardDuration = std::chrono::minutes(1);
constexpr auto joinTimeout = std::chrono::seconds(10);
constexpr auto pingInterval = std::chrono::seconds(3);
constexpr auto pongTimeout = std::chrono::seconds(8);
constexpr auto phoneInputTimeout = std::chrono::seconds(3);
constexpr auto rodRumbleInterval = std::chrono::milliseconds(50);

std::atomic<bool> running { false };
std::mutex lifecycleMutex;
sock_t listenSocket = INVALID_SOCKET;
std::thread acceptThread;
std::thread captureThread;

std::mutex stateMutex;
std::string sessionPin;
std::string startError;
int sessionPort = 0;
PhoneController sessionPhoneController = PhoneController::None;
int sessionPhonePort = -1;
bool secureSessionCookie = false;
struct PlayerSession
{
	int player;
	Clock::time_point joinDeadline;
};
std::unordered_map<std::string, PlayerSession> sessions;
PlayerSlots slots;
std::array<std::shared_ptr<RemoteGamepad>, 4> pads;

struct LoginGuard
{
	int failures = 0;
	Clock::time_point expiresAt {};
};
std::mutex loginMutex;
std::unordered_map<std::string, LoginGuard> loginGuards;

std::mutex clientsMutex;
std::condition_variable clientsCv;
std::set<sock_t> clientSockets;
std::atomic<int> streamViewers { 0 };

std::mutex frameMutex;
std::condition_variable frameCv;
std::string latestJpeg;
u64 latestSeq = 0;

struct CaptureRequest
{
	std::vector<u8> rgb;
	int width = 0;
	int height = 0;
#if defined(__ANDROID__) && defined(HOLLYCAST_HAVE_WEBRTC)
	std::function<bool(int, int, const std::function<void()>&)> submit;
#endif
	std::promise<bool> result;
};
std::mutex captureMutex;
std::shared_ptr<CaptureRequest> pendingCapture;

bool sendAll(sock_t sock, const char *data, size_t len)
{
#ifdef MSG_NOSIGNAL
	constexpr int flags = MSG_NOSIGNAL;
#else
	constexpr int flags = 0;
#endif
	while (len > 0)
	{
		int sent = (int)send(sock, data, (int)std::min<size_t>(len, 1 << 20), flags);
		if (sent <= 0)
			return false;
		data += sent;
		len -= sent;
	}
	return true;
}
bool sendAll(sock_t sock, const std::string& s) { return sendAll(sock, s.data(), s.size()); }

void setNoDelay(sock_t sock)
{
	int on = 1;
	setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, (const char *)&on, sizeof(on));
}

std::string makeToken()
{
	std::random_device rd;
	std::string out;
	static const char hex[] = "0123456789abcdef";
	for (int i = 0; i < 32; i++)
		out += hex[rd() & 0xF];
	return out;
}

std::string makePin()
{
	std::random_device rd;
	char buf[8];
	snprintf(buf, sizeof(buf), "%06u", (unsigned)(rd() % 1000000));
	return buf;
}

struct HttpRequest
{
	std::string method;
	std::string path;	// without query
	std::string query;
	std::map<std::string, std::string> headers;	// lower-case keys
	std::string body;
	std::string clientIp;
};

std::string lowerCase(std::string s)
{
	for (char& c : s) c = (char)std::tolower((unsigned char)c);
	return s;
}

std::string headerValue(const HttpRequest& req, const char *name)
{
	auto it = req.headers.find(name);
	return it == req.headers.end() ? "" : it->second;
}

bool phoneOriginAllowed(const HttpRequest& req)
{
	const std::string origin = headerValue(req, "origin");
	if (secureSessionCookie)
	{
		const auto tunnel = tunnelStatus();
		return tunnel.state == TunnelState::Running && origin == tunnel.publicUrl;
	}
	const std::string host = headerValue(req, "host");
	return !host.empty() && origin == "http://" + host;
}

// Wait for input without setting a socket receive timeout. The WebSocket
// heartbeat can then reuse the socket after a readiness timeout on Winsock.
int waitForInput(sock_t sock, Clock::time_point deadline)
{
	for (;;)
	{
		const auto wait = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
		if (wait.count() <= 0)
			return 0;
#ifdef _WIN32
		fd_set readSet;
		FD_ZERO(&readSet);
		FD_SET(sock, &readSet);
		timeval timeout { (long)(wait.count() / 1000), (long)(wait.count() % 1000 * 1000) };
		return select(0, &readSet, nullptr, nullptr, &timeout);
#else
		pollfd readSocket { sock, POLLIN, 0 };
		const int ready = poll(&readSocket, 1, (int)wait.count());
		if (ready >= 0 || errno != EINTR)
			return ready;
#endif
	}
}

// Read one HTTP request within a single deadline for headers and body.
bool readRequest(sock_t sock, HttpRequest& req)
{
	const auto deadline = Clock::now() + requestTimeout;
	std::string data;
	char buf[8192];
	size_t headEnd;
	while ((headEnd = data.find("\r\n\r\n")) == std::string::npos)
	{
		if (data.size() == maxHeaderBytes || waitForInput(sock, deadline) <= 0)
			return false;
		int n = (int)recv(sock, buf, (int)std::min(sizeof(buf), maxHeaderBytes - data.size()), 0);
		if (n <= 0)
			return false;
		data.append(buf, n);
	}
	std::string head = data.substr(0, headEnd);
	size_t lineEnd = head.find("\r\n");
	std::string line = head.substr(0, lineEnd);
	size_t sp1 = line.find(' ');
	size_t sp2 = line.rfind(' ');
	if (sp1 == std::string::npos || sp2 == sp1)
		return false;
	req.method = line.substr(0, sp1);
	std::string target = line.substr(sp1 + 1, sp2 - sp1 - 1);
	size_t q = target.find('?');
	req.path = q == std::string::npos ? target : target.substr(0, q);
	req.query = q == std::string::npos ? "" : target.substr(q + 1);
	size_t pos = lineEnd == std::string::npos ? head.size() : lineEnd + 2;
	while (pos < head.size())
	{
		size_t eol = head.find("\r\n", pos);
		std::string hline = head.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
		size_t colon = hline.find(':');
		if (colon == std::string::npos || colon == 0 || hline.find_first_of(" \t") < colon)
			return false;
		std::string name = lowerCase(hline.substr(0, colon));
		if (name == "transfer-encoding" || (name == "content-length" && req.headers.count(name) != 0))
			return false;
		size_t first = hline.find_first_not_of(" \t", colon + 1);
		size_t last = hline.find_last_not_of(" \t");
		req.headers[name] = first == std::string::npos ? "" : hline.substr(first, last - first + 1);
		if (eol == std::string::npos)
			break;
		pos = eol + 2;
	}
	size_t contentLength = 0;
	auto length = req.headers.find("content-length");
	if (length != req.headers.end())
	{
		if (length->second.empty())
			return false;
		for (char digit : length->second)
		{
			if (digit < '0' || digit > '9')
				return false;
			contentLength = contentLength * 10 + (digit - '0');
			if (contentLength > maxBodyBytes)
				return false;
		}
	}
	req.body = data.substr(headEnd + 4, contentLength);
	while (req.body.size() < contentLength)
	{
		if (waitForInput(sock, deadline) <= 0)
			return false;
		int n = (int)recv(sock, buf, (int)std::min(sizeof(buf), contentLength - req.body.size()), 0);
		if (n <= 0)
			return false;
		req.body.append(buf, n);
	}
	return true;
}

void sendResponse(sock_t sock, int code, const char *status, const std::string& contentType,
		const std::string& body, const std::string& extraHeaders = "")
{
	std::string head = "HTTP/1.1 " + std::to_string(code) + " " + status + "\r\n"
		"Content-Type: " + contentType + "\r\n"
		"Content-Length: " + std::to_string(body.size()) + "\r\n"
		"Cache-Control: no-store\r\n"
		"X-Content-Type-Options: nosniff\r\n" + extraHeaders + "Connection: close\r\n\r\n";
	sendAll(sock, head);
	if (!body.empty())
		sendAll(sock, body);
}

std::string sessionToken(const HttpRequest& req)
{
	std::string cookie = headerValue(req, "cookie");
	size_t p = cookie.find("rp_session=");
	if (p == std::string::npos)
		return {};
	std::string token = cookie.substr(p + 11);
	return token.substr(0, token.find_first_of("; \t"));
}

// Must be called with stateMutex held so expiration and seat reuse are atomic.
void expireJoiningSessions(Clock::time_point now)
{
	for (auto it = sessions.begin(); it != sessions.end();)
	{
		if (it->second.joinDeadline <= now)
		{
			slots.release(it->second.player);
			it = sessions.erase(it);
		}
		else
			++it;
	}
}

int sessionPlayer(const HttpRequest& req)
{
	const std::string token = sessionToken(req);
	std::lock_guard<std::mutex> lock(stateMutex);
	auto it = sessions.find(token);
	return it == sessions.end() || it->second.joinDeadline <= Clock::now() ? -1 : it->second.player;
}

bool updateLoginGuard(const std::string& clientIp, bool validPin)
{
	std::lock_guard<std::mutex> lock(loginMutex);
	const auto now = Clock::now();
	auto it = loginGuards.find(clientIp);
	if (it != loginGuards.end())
	{
		if (it->second.expiresAt <= now)
		{
			loginGuards.erase(it);
			it = loginGuards.end();
		}
		else if (it->second.failures >= 5)
			return false;
	}
	if (validPin)
		return true;
	if (it == loginGuards.end())
	{
		if (loginGuards.size() >= maxLoginGuards)
		{
			for (auto expired = loginGuards.begin(); expired != loginGuards.end();)
			{
				if (expired->second.expiresAt <= now)
					expired = loginGuards.erase(expired);
				else
					++expired;
			}
			if (loginGuards.size() >= maxLoginGuards)
				return false;
		}
		it = loginGuards.emplace(clientIp, LoginGuard {}).first;
	}
	++it->second.failures;
	it->second.expiresAt = now + loginGuardDuration;
	return true;
}

void handleLogin(sock_t sock, const HttpRequest& req)
{
	std::string pin;
	detail::jsonString(req.body, "pin", pin);
	int requested = -1;
	double playerNum = -1;
	if (detail::jsonNumber(req.body, "player", playerNum))
	{
		if (sessionPhonePort >= 0 && (!std::isfinite(playerNum) || std::floor(playerNum) != playerNum || playerNum < 0))
			requested = 4;
		else if (playerNum >= 0)
			requested = playerNum < 4 ? (int)playerNum : 4;
	}
	std::string expected;
	{
		std::lock_guard<std::mutex> lock(stateMutex);
		expected = sessionPin;
	}
	const bool validPin = pinMatches(pin, expected);
	if (!updateLoginGuard(req.clientIp, validPin))
	{
		sendResponse(sock, 429, "Too Many Requests", "application/json", "{\"error\":\"Too many failed attempts. Wait a minute and try again.\"}");
		return;
	}
	if (!validPin)
	{
		sendResponse(sock, 403, "Forbidden", "application/json", "{\"error\":\"Wrong PIN.\"}");
		return;
	}
	if ((requested >= 0 || sessionPhoneController == PhoneController::SteeringWheel)
			&& sessionPhonePort >= 0 && requested != sessionPhonePort)
	{
		sendResponse(sock, 400, "Bad Request", "application/json",
				sessionPhoneController == PhoneController::FishingRod
				? "{\"error\":\"This player has no phone rod. Scan the QR code for the fishing controller in Hollycast.\"}"
				: "{\"error\":\"This player has no phone wheel. Scan the QR code for the steering wheel in Hollycast.\"}");
		return;
	}
	const std::string token = makeToken();
	int slot;
	{
		std::lock_guard<std::mutex> lock(stateMutex);
		const auto now = Clock::now();
		expireJoiningSessions(now);
		slot = slots.claim(sessionPhonePort < 0 ? requested : sessionPhonePort);
		if (slot >= 0)
			sessions.emplace(token, PlayerSession { slot, now + joinTimeout });
	}
	if (slot < 0)
	{
		sendResponse(sock, 409, "Conflict", "application/json", sessionPhonePort >= 0
			? (sessionPhoneController == PhoneController::SteeringWheel
				? "{\"error\":\"Another wheel page is using this port. Close the other tab and tap Connect again.\"}"
				: "{\"error\":\"Another rod page is using this port. Close the other tab and tap Connect again, or restart the phone rod in Hollycast and scan the new QR code.\"}")
			: requested >= 0 ? "{\"error\":\"That controller is in use. If you just disconnected, retry in a few seconds.\"}"
							 : "{\"error\":\"All four controller slots are in use.\"}");
		return;
	}
	{
		std::lock_guard<std::mutex> lock(loginMutex);
		loginGuards.erase(req.clientIp);
	}
	std::string cookie = "Set-Cookie: rp_session=" + token + "; HttpOnly; SameSite=Strict; Path=/";
	if (secureSessionCookie)
		cookie += "; Secure";
	cookie += "\r\n";
	sendResponse(sock, 200, "OK", "application/json", "{\"player\":" + std::to_string(slot) + "}", cookie);
}

void handleStream(sock_t sock)
{
	setNoDelay(sock);
	streamViewers++;
	std::string head = "HTTP/1.1 200 OK\r\nContent-Type: multipart/x-mixed-replace; boundary=frame\r\n"
		"Cache-Control: no-store\r\nConnection: close\r\n\r\n";
	bool ok = sendAll(sock, head);
	u64 lastSent = 0;
	while (ok && running)
	{
		std::string jpeg;
		u64 seq = 0;
		{
			std::unique_lock<std::mutex> lock(frameMutex);
			if (!frameCv.wait_for(lock, std::chrono::seconds(5), [&] { return latestSeq != lastSent || !running; }))
				continue;
			if (!running)
				break;
			jpeg = latestJpeg;
			seq = latestSeq;
		}
		if (jpeg.empty() || seq == lastSent)
			continue;
		lastSent = seq;
		std::string part = "--frame\r\nContent-Type: image/jpeg\r\nContent-Length: "
			+ std::to_string(jpeg.size()) + "\r\n\r\n";
		ok = sendAll(sock, part) && sendAll(sock, jpeg) && sendAll(sock, "\r\n");
	}
	streamViewers--;
}

// A phone can only be seen by a game if a controller device exists on its
// maple port. Ports 2-4 default to "None", so create a Sega Controller there
// when a phone connects (same live-reconnect the Settings page performs).
void ensureControllerDevice(int slot)
{
	gui_runOnUiThread([slot] {
		if (config::MapleMainDevices[slot] == MDT_None)
		{
			config::MapleMainDevices[slot] = MDT_SegaController;
			if (game_started && settings.platform.isConsole())
			{
				maple_ReconnectDevices();
				reset_vmus();
			}
		}
	});
}

void releasePlayerSession(int player)
{
	std::lock_guard<std::mutex> lock(stateMutex);
	for (auto it = sessions.begin(); it != sessions.end();)
	{
		if (it->second.player == player)
			it = sessions.erase(it);
		else
			++it;
	}
	slots.release(player);
}

void handleWebSocket(sock_t sock, const HttpRequest& req)
{
	const bool rodMode = sessionPhoneController == PhoneController::FishingRod;
	const bool wheelMode = sessionPhoneController == PhoneController::SteeringWheel;
	const bool streaming = sessionPhoneController == PhoneController::None;
	std::string key = headerValue(req, "sec-websocket-key");
	if (key.empty())
	{
		sendResponse(sock, 400, "Bad Request", "text/plain", "Missing Sec-WebSocket-Key");
		return;
	}
	const std::string token = sessionToken(req);
	int player = -1;
	bool attached = false;
	{
		std::lock_guard<std::mutex> lock(stateMutex);
		expireJoiningSessions(Clock::now());
		auto it = sessions.find(token);
		if (it != sessions.end())
		{
			player = it->second.player;
			attached = slots.connect(player);
			if (attached)
				it->second.joinDeadline = Clock::time_point::max();
		}
	}
	if (player < 0)
	{
		sendResponse(sock, 401, "Unauthorized", "text/plain", "Log in first.");
		return;
	}
	if (!attached)
	{
		sendResponse(sock, 409, "Conflict", "text/plain", "Controller already connected");
		return;
	}
	std::string handshake = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
		"Sec-WebSocket-Accept: " + webSocketAcceptKey(key) + "\r\n\r\n";
	if (!sendAll(sock, handshake))
	{
		releasePlayerSession(player);
		return;
	}
	setNoDelay(sock);
	if (streaming)
		ensureControllerDevice(player);
	auto pad = pads[player];
	if (rodMode)
		pad->takeRumbleDuration();
	// WebRTC signaling sends happen on libdatachannel threads while pongs
	// are sent here: serialize socket writes through one mutex.
	auto sendMutex = std::make_shared<std::mutex>();
	auto alive = std::make_shared<std::atomic<bool>>(true);
	auto inputMutex = std::make_shared<std::mutex>();
	auto directInputActive = std::make_shared<bool>(!wheelMode);
	auto applyInput = [pad, alive, inputMutex, directInputActive](const std::string& message) {
		std::lock_guard<std::mutex> lock(*inputMutex);
		RemoteInputEvent event;
		if (*alive && *directInputActive && pad && parseRemoteInputMessage(message, event)) pad->applyEvent(event);
	};
	auto sendFrame = [sock, sendMutex, alive](WsOpcode opcode, const std::string& payload) {
		std::lock_guard<std::mutex> lock(*sendMutex);
		if (!*alive)
			return false;
		if (sendAll(sock, wsEncodeFrame(opcode, payload)))
			return true;
		*alive = false;
		shutdown(sock, SHUT_RDWR);
		return false;
	};
	auto sendText = [sendFrame](const std::string& text) {
		sendFrame(WsOpcode::Text, text);
	};
	if ((streaming && webrtcAvailable()) || (wheelMode && webrtcInputAvailable()))
	{
		sendText("{\"t\":\"rtc-ready\"}");
		rtcSessionStart(player, sendText, applyInput, wheelMode);
	}
	std::string buffer;
	std::string message;
	WsOpcode fragmentedOpcode = WsOpcode::Continuation;
	// A lost Wi-Fi path can leave TCP open. Browser Pong replies do not
	// depend on JavaScript timers, even when input is sent over WebRTC.
	auto nextPing = Clock::now() + pingInterval;
	auto pongDeadline = Clock::time_point::max();
	auto inputDeadline = Clock::now() + phoneInputTimeout;
	auto nextRumble = Clock::now();
	unsigned pingSequence = 0;
	std::string pendingPing;
	char buf[4096];
	while (running && *alive)
	{
		const auto now = Clock::now();
		if (now >= pongDeadline || (!streaming && now >= inputDeadline))
			break;
		if (rodMode && now >= nextRumble)
		{
			// The socket thread owns network writes. The Maple thread only
			// publishes the most recent vibration command.
			const int duration = pad->takeRumbleDuration();
			if (duration >= 0 && !sendFrame(WsOpcode::Text,
					"{\"t\":\"rumble\",\"duration\":" + std::to_string(duration) + "}"))
				break;
			nextRumble = now + rodRumbleInterval;
		}
		if (pendingPing.empty() && now >= nextPing)
		{
			pendingPing = std::to_string(++pingSequence);
			if (!sendFrame(WsOpcode::Ping, pendingPing))
				break;
			pongDeadline = now + pongTimeout;
		}
		auto wakeAt = pendingPing.empty() ? nextPing : pongDeadline;
		if (rodMode)
			wakeAt = std::min(wakeAt, nextRumble);
		if (!streaming)
			wakeAt = std::min(wakeAt, inputDeadline);
		const int ready = waitForInput(sock, wakeAt);
		if (ready == 0)
			continue;
		if (ready < 0)
			break;
		int n = (int)recv(sock, buf, sizeof(buf), 0);
		if (n <= 0)
			break;
		buffer.append(buf, n);
		bool dead = false;
		while (!buffer.empty())
		{
			WsFrame frame;
			int used = wsParseFrame((const u8 *)buffer.data(), buffer.size(), frame);
			if (used == 0)
				break;
			if (used < 0) { dead = true; break; }
			buffer.erase(0, used);
			if (frame.opcode == WsOpcode::Close) { dead = true; break; }
			if (frame.opcode == WsOpcode::Ping)
			{
				if (!sendFrame(WsOpcode::Pong, frame.payload)) { dead = true; break; }
				continue;
			}
			if (frame.opcode == WsOpcode::Pong)
			{
				if (!pendingPing.empty() && frame.payload == pendingPing && Clock::now() < pongDeadline)
				{
					pendingPing.clear();
					pongDeadline = Clock::time_point::max();
					nextPing = Clock::now() + pingInterval;
				}
				continue;
			}
			const bool continuation = frame.opcode == WsOpcode::Continuation;
			const bool fragmented = fragmentedOpcode != WsOpcode::Continuation;
			if (continuation != fragmented || frame.payload.size() > maxWsMessageBytes - message.size())
			{
				dead = true;
				break;
			}
			const WsOpcode opcode = continuation ? fragmentedOpcode : frame.opcode;
			message += frame.payload;
			fragmentedOpcode = frame.fin ? WsOpcode::Continuation : opcode;
			if (!frame.fin)
				continue;
			if (opcode == WsOpcode::Binary)
			{
				message.clear();
				continue;
			}
			if (wheelMode && message.size() <= 128)
			{
				std::string type;
				if (detail::jsonString(message, "t", type) && type == "wheel-route-fence")
				{
					std::lock_guard<std::mutex> lock(*inputMutex);
					*directInputActive = true;
					sendText("{\"t\":\"wheel-route-ready\"}");
					message.clear();
					continue;
				}
				if (type == "wheel-route-fallback")
				{
					// Ignore late data-channel messages once the browser resumes
					// WebSocket input, including delayed presses after a release.
					std::lock_guard<std::mutex> lock(*inputMutex);
					*directInputActive = false;
					if (pad) pad->releaseAll();
					message.clear();
					continue;
				}
			}
			if ((streaming || wheelMode) && message.find("\"rtc\"") != std::string::npos && message.find("\"kind\"") != std::string::npos)
			{
				rtcSessionHandleMessage(player, message);
				message.clear();
				continue;
			}
			RemoteInputEvent event;
			if (parseRemoteInputMessage(message, event, rodMode))
			{
				if (event.type == RemoteInputEvent::Type::Ping)
					sendText("{\"t\":\"pong\"}");
				else if (rodMode)
				{
					if (event.type == RemoteInputEvent::Type::Rod)
						inputDeadline = Clock::now() + phoneInputTimeout;
					pad->applyEvent(event);
				}
				else if (pad != nullptr)
				{
					if (wheelMode)
						inputDeadline = Clock::now() + phoneInputTimeout;
					std::lock_guard<std::mutex> lock(*inputMutex);
					if (*alive)
						pad->applyEvent(event);
				}
			}
			else if (wheelMode && message.size() <= 512)
			{
				// Browser Pong replies can continue even if the page stops running.
				std::string inputType;
				if (detail::jsonString(message, "t", inputType) && inputType == "keepalive")
					inputDeadline = Clock::now() + phoneInputTimeout;
			}
			message.clear();
		}
		if (dead)
			break;
	}
	{
		std::lock_guard<std::mutex> lock(*sendMutex);
		*alive = false;
	}
	if (streaming || wheelMode)
		rtcSessionStop(player);
	if (pad != nullptr)
	{
		std::lock_guard<std::mutex> lock(*inputMutex);
		pad->releaseAll();
	}
	// The phone is gone: free its controller slot and end its sessions.
	releasePlayerSession(player);
}

void appendJpeg(void *context, void *data, int size)
{
	auto *out = (std::string *)context;
	out->append((const char *)data, size);
}

// Grab the last rendered frame on the UI thread (GPU readback must happen
// there) as RGB24. False when the renderer has no frame yet (e.g. while a
// game loads); callers then publish nothing rather than a black frame,
// which would make the phone stream flash between real frames.
struct StreamSettings
{
	int width;
	int fps;
	int bitrateKbps;
	int jpegQuality;
};
std::mutex streamSettingsMutex;
StreamSettings streamSettings {};

bool requestCapture(const std::shared_ptr<CaptureRequest>& state)
{
	auto future = state->result.get_future();
	{
		std::lock_guard<std::mutex> lock(captureMutex);
		pendingCapture = state;
	}
	bool got = false;
	if (future.wait_for(std::chrono::milliseconds(500)) == std::future_status::ready)
		got = future.get();
	else
	{
		bool inProgress;
		{
			std::lock_guard<std::mutex> lock(captureMutex);
			inProgress = pendingCapture != state;
			if (!inProgress)
				pendingCapture.reset();
		}
#if defined(__ANDROID__) && defined(HOLLYCAST_HAVE_WEBRTC)
		// A surface callback borrows worker state. Wait only if the renderer took it.
		if (inProgress && state->submit)
			got = future.get();
#endif
	}
	return got;
}

bool captureRgb(int width, std::vector<u8>& rgb, int& w, int& h)
{
	auto state = std::make_shared<CaptureRequest>();
	state->width = width;
	if (!requestCapture(state) || state->width <= 0 || state->height <= 0
			|| state->rgb.size() < (size_t)state->width * state->height * 3)
		return false;
	rgb = std::move(state->rgb);
	w = state->width;
	h = state->height;
	return true;
}

bool encodeJpeg(const std::vector<u8>& rgb, int w, int h, int quality, std::string& out)
{
	out.clear();
	return stbi_write_jpg_to_func(appendJpeg, &out, w, h, 3, rgb.data(), quality) != 0;
}

std::string blackJpeg(int width)
{
	int bh = width * 9 / 16;
	std::vector<u8> pixels((size_t)width * bh * 3, 0);
	std::string out;
	stbi_write_jpg_to_func(appendJpeg, &out, width, bh, 3, pixels.data(), 70);
	return out;
}

void captureLoop()
{
	bool haveRealFrame = false;
	std::unique_ptr<H264Encoder> encoder;
	// Keep RTP timestamps continuous when replacing the encoder on a live track.
	const auto epoch = std::chrono::steady_clock::now();
	const auto sendSample = [epoch](const std::vector<u8>& sample, bool keyframe) {
		auto elapsed = std::chrono::steady_clock::now() - epoch;
		uint32_t timestamp = (uint32_t)(std::chrono::duration<double>(elapsed).count() * 90000.0);
		rtcPushSample(sample, keyframe, timestamp);
	};
#if defined(__ANDROID__) && defined(HOLLYCAST_HAVE_WEBRTC)
	std::unique_ptr<H264Encoder> surfaceEncoder;
	int surfaceWidth = 0, surfaceHeight = 0, surfaceFps = 0, surfaceBitrate = 0;
#endif
	int encoderWidth = 0, encoderHeight = 0, encoderFps = 0, encoderBitrate = 0;
	// Short per-session averages for diagnosing host delay without logging each frame.
	const bool traceLatency = std::getenv("HOLLYCAST_REMOTE_PLAY_TIMING") != nullptr;
	double captureTotal = 0, encodeTotal = 0, encodeMax = 0;
	unsigned timingFrames = 0;
	while (running)
	{
		bool wantJpeg = streamViewers > 0;
		bool wantRtc = rtcAnySession();
		if (!wantJpeg && !wantRtc)
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
			continue;
		}
		auto frameStart = std::chrono::steady_clock::now();
		StreamSettings settings;
		{
			std::lock_guard<std::mutex> lock(streamSettingsMutex);
			settings = streamSettings;
		}
		std::vector<u8> rgb;
		int w = 0, h = 0;
		bool usedSurface = false;
#if defined(__ANDROID__) && defined(HOLLYCAST_HAVE_WEBRTC)
		if (wantRtc && !wantJpeg)
		{
			if (surfaceEncoder && !surfaceEncoder->drain())
			{
				WARN_LOG(NETWORK, "Android Remote Play surface encoder stopped; using RGB capture");
				surfaceEncoder.reset();
			}
			auto request = std::make_shared<CaptureRequest>();
			request->width = settings.width;
			request->submit = [&](int width, int height, const std::function<void()>& draw) {
				if (width != surfaceWidth || height != surfaceHeight || settings.fps != surfaceFps
						|| settings.bitrateKbps != surfaceBitrate)
				{
					surfaceEncoder.reset();
					encoder.reset();
					encoderWidth = 0;
					surfaceWidth = width;
					surfaceHeight = height;
					surfaceFps = settings.fps;
					surfaceBitrate = settings.bitrateKbps;
					surfaceEncoder = H264Encoder::createSurface(width, height, surfaceFps, surfaceBitrate, sendSample);
				}
				if (!surfaceEncoder)
					return false;
				if (!surfaceEncoder->submitSurfaceFrame(draw))
				{
					surfaceEncoder.reset();
					return false;
				}
				return true;
			};
			usedSurface = requestCapture(request);
			if (usedSurface)
			{
				if (rtcTakeKeyframeRequest())
					surfaceEncoder->requestKeyframe();
				if (!surfaceEncoder->drain(8000))
				{
					WARN_LOG(NETWORK, "Android Remote Play surface encoder stopped; using RGB capture");
					surfaceEncoder.reset();
					usedSurface = false;
				}
			}
			// A paused or skipped render can miss a capture request. Keep the
			// established surface encoder rather than starting a second stream.
			usedSurface = surfaceEncoder != nullptr;
		}
		else if (surfaceEncoder)
		{
			surfaceEncoder.reset();
			surfaceWidth = 0;
		}
#endif
		bool gotFrame = !usedSurface && captureRgb(settings.width, rgb, w, h);
		if (gotFrame)
			haveRealFrame = true;
		else if (!haveRealFrame && wantJpeg)
		{
			// Black placeholder only until the first real frame arrives.
			std::string jpeg = blackJpeg(settings.width);
			if (!jpeg.empty())
			{
				std::lock_guard<std::mutex> lock(frameMutex);
				latestJpeg = std::move(jpeg);
				latestSeq++;
			}
			frameCv.notify_all();
		}
		if (gotFrame && wantJpeg)
		{
			std::string jpeg;
			if (encodeJpeg(rgb, w, h, settings.jpegQuality, jpeg) && !jpeg.empty())
			{
				std::lock_guard<std::mutex> lock(frameMutex);
				latestJpeg = std::move(jpeg);
				latestSeq++;
			}
			frameCv.notify_all();
		}
		if (gotFrame && wantRtc && h264EncoderAvailable())
		{
			if (w != encoderWidth || h != encoderHeight || settings.fps != encoderFps
					|| settings.bitrateKbps != encoderBitrate)
			{
				encoder.reset();
				encoderWidth = w;
				encoderHeight = h;
				encoderFps = settings.fps;
				encoderBitrate = settings.bitrateKbps;
				encoder = H264Encoder::create(w, h, settings.fps, settings.bitrateKbps,
					sendSample);
				if (!encoder)
					WARN_LOG(NETWORK, "Remote Play could not start H.264 encoding at %dx%d, %d fps, %d kbps",
							w, h, settings.fps, settings.bitrateKbps);
			}
			if (encoder != nullptr)
			{
				if (rtcTakeKeyframeRequest())
					encoder->requestKeyframe();
				if (traceLatency)
				{
					using Milliseconds = std::chrono::duration<double, std::milli>;
					const auto encodeStart = std::chrono::steady_clock::now();
					encoder->encodeRgb(rgb.data(), w, h);
					const double encode = Milliseconds(std::chrono::steady_clock::now() - encodeStart).count();
					captureTotal += Milliseconds(encodeStart - frameStart).count();
					encodeTotal += encode;
					encodeMax = std::max(encodeMax, encode);
					if (++timingFrames == 120)
					{
						NOTICE_LOG(NETWORK, "Remote Play host timing: capture wait %.1f ms, encode and send %.1f ms (max %.1f ms), %dx%d",
								captureTotal / timingFrames, encodeTotal / timingFrames, encodeMax, w, h);
						captureTotal = encodeTotal = encodeMax = 0;
						timingFrames = 0;
					}
				}
				else
					encoder->encodeRgb(rgb.data(), w, h);
			}
		}
		auto elapsed = std::chrono::steady_clock::now() - frameStart;
		auto target = std::chrono::milliseconds(1000 / settings.fps);
		if (elapsed < target)
			std::this_thread::sleep_for(target - elapsed);
	}
}

void handleClient(sock_t sock, std::string clientIp)
{
	HttpRequest req;
	req.clientIp = clientIp;
	if (readRequest(sock, req))
	{
		const bool rodMode = sessionPhoneController == PhoneController::FishingRod;
		const bool wheelMode = sessionPhoneController == PhoneController::SteeringWheel;
		const bool streaming = sessionPhoneController == PhoneController::None;
		if (rodMode && req.method == "GET" && req.path == "/rod")
			sendResponse(sock, 200, "OK", "text/html; charset=utf-8", fishingRodPage);
		else if (!streaming && (req.path == "/api/login" || req.path == "/ws") && !phoneOriginAllowed(req))
			sendResponse(sock, 403, "Forbidden", "text/plain",
					rodMode ? "Open the fishing rod page first." : "Open the steering wheel page first.");
		else if (req.method == "GET" && ((streaming && req.path == "/") || (wheelMode && req.path == "/wheel")))
			sendResponse(sock, 200, "OK", "text/html; charset=utf-8", remotePlayPage());
		else if (req.method == "POST" && req.path == "/api/login")
			handleLogin(sock, req);
		else if (req.method == "GET" && req.path == "/api/status")
		{
			const int player = sessionPlayer(req);
			if (player < 0)
				sendResponse(sock, 401, "Unauthorized", "application/json", "{\"error\":\"Not logged in.\"}");
			else
				sendResponse(sock, 200, "OK", "application/json",
					"{\"player\":" + std::to_string(player) + ",\"players\":" + std::to_string(slots.usedCount()) + "}");
		}
		else if (streaming && req.method == "GET" && req.path == "/stream.mjpg")
		{
			if (sessionPlayer(req) < 0)
				sendResponse(sock, 401, "Unauthorized", "text/plain", "Log in first.");
			else
				handleStream(sock);
		}
		else if (req.method == "GET" && req.path == "/ws")
			handleWebSocket(sock, req);
		else
			sendResponse(sock, 404, "Not Found", "text/plain", "Not found.");
	}
	{
		std::lock_guard<std::mutex> lock(clientsMutex);
		closesocket(sock);
		clientSockets.erase(sock);
		clientsCv.notify_all();
	}
}

void acceptLoop()
{
	while (running)
	{
		sockaddr_in addr {};
		socklen_t addrLen = sizeof(addr);
		sock_t client = accept(listenSocket, (sockaddr *)&addr, &addrLen);
#ifndef _WIN32
		if (VALID(client))
			fcntl(client, F_SETFD, FD_CLOEXEC);
#endif
		if (!VALID(client))
		{
			if (running)
				std::this_thread::sleep_for(std::chrono::milliseconds(50));
			continue;
		}
		char ip[INET_ADDRSTRLEN] = {};
		inet_ntop(AF_INET, &addr.sin_addr, ip, sizeof(ip));
#if !defined(MSG_NOSIGNAL) && defined(SO_NOSIGPIPE)
		const int noSigPipe = 1;
		setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &noSigPipe, sizeof(noSigPipe));
#endif
		if (!set_send_timeout(client, 2000))
		{
			closesocket(client);
			continue;
		}
		{
			std::lock_guard<std::mutex> lock(clientsMutex);
			if (clientSockets.size() >= maxClients)
			{
				closesocket(client);
				continue;
			}
			clientSockets.insert(client);
		}
		try
		{
			std::thread(handleClient, client, std::string(ip)).detach();
		}
		catch (const std::system_error& error)
		{
			WARN_LOG(NETWORK, "Could not start Remote Play client handler: %s", error.what());
			std::lock_guard<std::mutex> lock(clientsMutex);
			closesocket(client);
			clientSockets.erase(client);
		}
	}
}
} // namespace

void updateStreamSettings()
{
	const std::lock_guard<std::mutex> lock(streamSettingsMutex);
	streamSettings = {
		std::clamp((int)config::RemotePlayWidth, minStreamWidth, maxStreamWidth),
		std::clamp((int)config::RemotePlayFps, 5, 60),
		std::clamp((int)config::RemotePlayBitrateKbps, minVideoBitrateKbps, maxVideoBitrateKbps),
		std::clamp((int)config::RemotePlayJpegQuality, minJpegQuality, maxJpegQuality)
	};
	setAudioStreamingEnabled(config::RemotePlaySendAudio);
}

void capturePresentedFrame()
{
	std::shared_ptr<CaptureRequest> request;
	{
		std::lock_guard<std::mutex> lock(captureMutex);
		request.swap(pendingCapture);
	}
	if (request == nullptr)
		return;
	bool captured = false;
	try {
#if defined(__ANDROID__) && defined(HOLLYCAST_HAVE_WEBRTC)
		if (request->submit)
		{
			captured = running && renderer && renderer->SubmitRemotePlaySurface(request->width, request->submit);
		}
		else
#endif
		captured = running && renderer != nullptr
			&& renderer->GetLastFrameForRemotePlay(request->rgb, request->width, request->height);
	} catch (const std::exception& e) {
		WARN_LOG(RENDERER, "Remote Play capture failed: %s", e.what());
	}
	request->result.set_value(captured);
}

static bool startServer(bool bindLan, int phonePort, PhoneController controller, std::string& error)
{
	if (running)
	{
		if (controller == sessionPhoneController && phonePort == sessionPhonePort
				&& (phonePort < 0 || secureSessionCookie == !bindLan))
			return true;
		error = "Stop the active phone controller session first.";
		return false;
	}
	const auto fail = [&](std::string message) {
		error = std::move(message);
		std::lock_guard<std::mutex> lock(stateMutex);
		startError = error;
		return false;
	};
#ifdef _WIN32
	WSADATA wsa;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
		return fail("Could not initialize Windows networking.");
#endif
	const int port = std::clamp((int)config::RemotePlayPort, 1, 65535);
	listenSocket = socket(AF_INET, SOCK_STREAM, 0);
	if (!VALID(listenSocket))
	{
#ifdef _WIN32
		WSACleanup();
#endif
		return fail("Could not create a network socket.");
	}
#ifndef _WIN32
	// Children (cloudflared) must not inherit this socket across fork/exec:
	// an orphaned tunnel process would keep the port bound after we exit,
	// and the next Hollycast could never start Remote Play again.
	fcntl(listenSocket, F_SETFD, FD_CLOEXEC);
#endif
	const int enabled = 1;
#ifdef _WIN32
	const int bindOption = SO_EXCLUSIVEADDRUSE;
#else
	const int bindOption = SO_REUSEADDR;
#endif
	sockaddr_in addr {};
	addr.sin_family = AF_INET;
	addr.sin_port = htons((u16)port);
	addr.sin_addr.s_addr = bindLan ? INADDR_ANY : htonl(INADDR_LOOPBACK);
	if (setsockopt(listenSocket, SOL_SOCKET, bindOption, (const char *)&enabled, sizeof(enabled)) != 0
			|| bind(listenSocket, (sockaddr *)&addr, sizeof(addr)) != 0 || listen(listenSocket, 16) != 0)
	{
		closesocket(listenSocket);
		listenSocket = INVALID_SOCKET;
#ifdef _WIN32
		WSACleanup();
#endif
		return fail("Could not listen on port " + std::to_string(port) + ". Is another program using it?");
	}
	{
		std::lock_guard<std::mutex> lock(stateMutex);
		sessionPin = makePin();
		sessionPort = port;
		sessionPhoneController = controller;
		sessionPhonePort = phonePort;
		secureSessionCookie = !bindLan;
		sessions.clear();
		startError.clear();
	}
	slots.reset();
	{
		std::lock_guard<std::mutex> lock(frameMutex);
		latestJpeg.clear();
		latestSeq = 0;
	}
	for (int i = 0; i < 4; i++)
	{
		if (phonePort >= 0 && i != phonePort)
			continue;
		pads[i] = std::make_shared<RemoteGamepad>(i, controller);
		GamepadDevice::Register(pads[i]);
	}
	if (controller == PhoneController::None)
		updateStreamSettings();
	running = true;
	if (controller == PhoneController::None)
		startAudioStreaming();
	acceptThread = std::thread(acceptLoop);
	if (controller == PhoneController::None)
		captureThread = std::thread(captureLoop);
	return true;
}

static void stopServer()
{
	if (!running && !VALID(listenSocket))
		return;
	running = false;
	// Stop the helper and any readiness request before waiting for sockets.
	tunnelStop();
	if (sessionPhonePort < 0)
		stopAudioStreaming();
	frameCv.notify_all();
	if (VALID(listenSocket))
	{
		shutdown(listenSocket, SHUT_RDWR);
		closesocket(listenSocket);
	}
	if (acceptThread.joinable())
		acceptThread.join();
	listenSocket = INVALID_SOCKET;
	{
		// Handlers own the close and must finish releasing pads before restart.
		std::unique_lock<std::mutex> lock(clientsMutex);
		for (sock_t client : clientSockets)
			shutdown(client, SHUT_RDWR);
		clientsCv.wait(lock, [] { return clientSockets.empty(); });
	}
	if (captureThread.joinable())
		captureThread.join();
	for (int i = 0; i < 4; i++)
	{
		if (pads[i] != nullptr)
		{
			if (sessionPhoneController != PhoneController::FishingRod)
				pads[i]->releaseAll();
			GamepadDevice::Unregister(pads[i]);
			pads[i].reset();
		}
	}
	slots.reset();
	{
		std::lock_guard<std::mutex> lock(stateMutex);
		sessions.clear();
		sessionPin.clear();
		sessionPhoneController = PhoneController::None;
		sessionPhonePort = -1;
	}
	{
		std::lock_guard<std::mutex> lock(loginMutex);
		loginGuards.clear();
	}
#ifdef _WIN32
	WSACleanup();
#endif
}

bool serverStart(bool bindLan, std::string& error)
{
	std::lock_guard<std::mutex> lock(lifecycleMutex);
	return startServer(bindLan, -1, PhoneController::None, error);
}

PhoneController phoneControllerForPort(int maplePort)
{
	if (maplePort < 0 || maplePort >= 4 || (game_started && !settings.platform.isConsole()))
		return PhoneController::None;
	switch (config::MapleMainDevices[maplePort].get())
	{
	case MDT_FishingController: return PhoneController::FishingRod;
	case MDT_SegaController:
	case MDT_RacingController: return PhoneController::SteeringWheel;
	default: return PhoneController::None;
	}
}

bool phoneServerStart(bool bindLan, int maplePort, PhoneController controller, std::string& error)
{
	std::lock_guard<std::mutex> lock(lifecycleMutex);
	if (controller == PhoneController::None || controller != phoneControllerForPort(maplePort))
	{
		error = controller == PhoneController::FishingRod
				? "Select a Fishing Controller for that Dreamcast port first."
				: "Select a Controller or Racing Controller for that Dreamcast port first.";
		return false;
	}
	return startServer(bindLan, maplePort, controller, error);
}

void serverStop()
{
	std::lock_guard<std::mutex> lock(lifecycleMutex);
	if (sessionPhonePort < 0)
		stopServer();
}

void phoneServerStop()
{
	std::lock_guard<std::mutex> lock(lifecycleMutex);
	if (sessionPhonePort >= 0)
		stopServer();
}

bool serverIsRunning()
{
	std::lock_guard<std::mutex> lock(stateMutex);
	return running && sessionPhonePort < 0;
}

ServerStatus serverStatus()
{
	ServerStatus out;
	{
		std::lock_guard<std::mutex> lock(stateMutex);
		out.running = running;
		out.port = sessionPort;
		out.phoneController = sessionPhoneController;
		out.phonePort = sessionPhonePort;
		expireJoiningSessions(Clock::now());
		out.players = slots.snapshot();
		if (running)
			out.pin = sessionPin;
		out.error = startError;
	}
	return out;
}

ServerStatus phoneServerStatus()
{
	auto status = serverStatus();
	return status.phonePort >= 0 ? status : ServerStatus{};
}

} // namespace remoteplay
