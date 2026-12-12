// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#include "save_transfer_lan.h"

#ifdef HAVE_SAVE_TRANSFER_LAN
#include "network/lan_addresses.h"
#include "oslib/storage.h"

#include <array>
#include <atomic>
#include <chrono>
#include <exception>
#include <random>
#include <stdexcept>
#include <thread>

namespace save_transfer::lan
{
namespace
{
using asio::ip::tcp;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr std::uint32_t MaxSize = 0x7fffffff;
constexpr auto PairingTime = 5min;
constexpr auto TransferTime = 30min;
constexpr auto IoTime = 10s;
constexpr char Hex[] = "0123456789abcdef";
constexpr char Accepted = '1';
constexpr char Staged = '2';

bool allowed(asio::ip::address_v4 address)
{
	const auto ip = address.to_uint();
	return address.is_loopback() || (ip >> 24) == 10 || (ip >> 20) == 0xac1
			|| (ip >> 16) == 0xc0a8 || (ip >> 16) == 0xa9fe;
}

bool allowed(const tcp::endpoint& endpoint)
{
	return endpoint.address().is_v4() && allowed(endpoint.address().to_v4());
}

std::string newToken()
{
	std::random_device random;
	std::uniform_int_distribution<unsigned> nibble(0, 15);
	std::string token(32, '0');
	for (char& digit : token)
		digit = Hex[nibble(random)];
	return token;
}

struct Pairing
{
	tcp::endpoint endpoint;
	std::string token;
};

Pairing parseCode(const std::string& code)
{
	const auto invalid = [] { return std::runtime_error("Copy the full local code from Receive on the other device. For a web link, choose Receive and Internet instead."); };
	if (code.size() < 36 || code.size() > 54)
		throw invalid();
	const auto first = code.find(':');
	const auto second = code.rfind(':');
	if (first == std::string::npos || first == second || second - first > 6
			|| second - first < 2 || code.size() - second != 33)
		throw invalid();

	asio::error_code error;
	const std::string addressText = code.substr(0, first);
	const auto address = asio::ip::make_address_v4(addressText, error);
	if (error || !allowed(address) || address.to_string() != addressText)
		throw invalid();

	unsigned port = 0;
	for (std::size_t i = first + 1; i < second; ++i)
	{
		if (code[i] < '0' || code[i] > '9')
			throw invalid();
		port = port * 10 + (code[i] - '0');
	}
	const std::string token = code.substr(second + 1);
	if (port == 0 || port > 65535 || code[first + 1] == '0'
			|| token.find_first_not_of(Hex) != std::string::npos)
		throw invalid();
	return {{address, static_cast<unsigned short>(port)}, token};
}

class TransferIo
{
public:
	asio::io_context context;
	Clock::time_point deadline = Clock::now() + PairingTime;
	explicit TransferIo(const std::atomic<bool>& cancelled) : cancelled(cancelled) {}
	const std::atomic<bool>& cancelled;

	template<typename Socket, typename Start>
	asio::error_code run(Socket& socket, Clock::time_point until, Start start)
	{
		context.restart();
		asio::error_code result;
		bool complete = false;
		start([&](const asio::error_code& error, auto...) {
			result = error;
			complete = true;
		});
		while (!complete && !cancelled && Clock::now() < until)
			context.run_for(std::min(Clock::duration(100ms), until - Clock::now()));
		if (!complete)
		{
			asio::error_code ignored;
			socket.close(ignored);
			context.restart();
			context.run();
			return cancelled ? asio::error::operation_aborted : asio::error::timed_out;
		}
		return result;
	}

	asio::error_code read(tcp::socket& socket, asio::mutable_buffer buffer)
	{
		return run(socket, ioDeadline(), [&](auto handler) { asio::async_read(socket, buffer, handler); });
	}

	asio::error_code write(tcp::socket& socket, asio::const_buffer buffer)
	{
		return run(socket, ioDeadline(), [&](auto handler) { asio::async_write(socket, buffer, handler); });
	}

private:
	Clock::time_point ioDeadline() const { return std::min(deadline, Clock::now() + IoTime); }
};

void checked(const asio::error_code& error)
{
	if (error == asio::error::operation_aborted)
		throw std::runtime_error("Local transfer cancelled.");
	if (error == asio::error::timed_out || error == asio::error::connection_refused
			|| error == asio::error::host_unreachable || error == asio::error::network_unreachable)
		throw std::runtime_error("Could not reach the other device. Connect both devices to the same network, keep Receive open and copy a fresh local code.");
	if (error)
		throw std::runtime_error("LAN transfer connection failed: " + error.message());
}
}

struct Receiver::Impl
{
	std::atomic<bool> cancelled{false};
	TransferIo io{cancelled};
	tcp::acceptor acceptor;
	std::unique_ptr<hostfs::File> output;
	const std::string token = newToken();
	std::vector<std::string> codes;
	std::exception_ptr failure;
	std::atomic<bool> done{false};
	std::thread worker;

	explicit Impl(std::unique_ptr<hostfs::File> stageFile)
		: acceptor(io.context, {tcp::v4(), 0}), output(std::move(stageFile))
	{
		const std::string suffix = ':' + std::to_string(acceptor.local_endpoint().port()) + ':' + token;
		for (const auto& address : network::localIPv4Addresses())
			if (allowed(asio::ip::make_address_v4(address)))
				codes.push_back(address + suffix);
		if (codes.empty())
			throw std::runtime_error("No local network found. Connect to Wi-Fi or Ethernet, or choose Internet.");
		worker = std::thread([this] {
			try
			{
				receive();
			}
			catch (...)
			{
				failure = std::current_exception();
			}
			output.reset();
			asio::error_code ignored;
			acceptor.close(ignored);
			done = true;
		});
	}

	~Impl()
	{
		cancelled = true;
		if (worker.joinable())
			worker.join();
	}

	void receive()
	{
		while (!io.cancelled && Clock::now() < io.deadline)
		{
			tcp::socket socket(io.context);
			const auto accepted = io.run(acceptor, io.deadline,
					[&](auto handler) { acceptor.async_accept(socket, handler); });
			if (accepted == asio::error::timed_out || io.cancelled)
				break;
			checked(accepted);
			asio::error_code error;
			const auto remote = socket.remote_endpoint(error);
			if (error || !allowed(remote))
				continue;
			const auto local = socket.local_endpoint(error);
			if (error || !allowed(local))
				continue;

			std::array<char, 32> supplied{};
			if (io.read(socket, asio::buffer(supplied)))
				continue;
			unsigned difference = 0;
			for (std::size_t i = 0; i < supplied.size(); ++i)
				difference |= supplied[i] ^ token[i];
			if (difference != 0)
				continue;

			// Consume the pairing code as soon as a peer proves it knows it.
			acceptor.close();
			io.deadline = Clock::now() + TransferTime;
			receiveBundle(socket);
			return;
		}
		throw std::runtime_error("The local code expired. Start receiving again to get a new code.");
	}

	void receiveBundle(tcp::socket& socket)
	{
		checked(io.write(socket, asio::buffer(&Accepted, 1)));
		std::array<std::uint8_t, 4> header{};
		checked(io.read(socket, asio::buffer(header)));
		std::uint32_t remaining = 0;
		for (auto byte : header)
			remaining = (remaining << 8) | byte;
		if (remaining == 0 || remaining > MaxSize)
			throw std::runtime_error("Invalid LAN transfer size.");

		std::array<char, 64 * 1024> buffer;
		while (remaining > 0)
		{
			const auto size = std::min<std::size_t>(buffer.size(), remaining);
			checked(io.read(socket, asio::buffer(buffer.data(), size)));
			if (output->write(buffer.data(), 1, size) != size)
				throw std::runtime_error("Could not write the received bundle.");
			remaining -= static_cast<std::uint32_t>(size);
		}
		// Require the sender to end its stream at the declared byte count.
		if (io.read(socket, asio::buffer(buffer.data(), 1)) != asio::error::eof)
			throw std::runtime_error("LAN transfer did not end at the declared size.");
		const bool flushed = output->flush();
		const bool closed = output->close();
		if (!flushed || !closed)
			throw std::runtime_error("Could not finish writing the received bundle.");
		checked(io.write(socket, asio::buffer(&Staged, 1)));
	}
};

Receiver::Receiver(std::unique_ptr<hostfs::File> output) : impl(std::make_unique<Impl>(std::move(output))) {}
Receiver::~Receiver() = default;

const std::vector<std::string>& Receiver::codes() const { return impl->codes; }
bool Receiver::ready() const { return impl->done.load(); }

void Receiver::finish()
{
	impl->worker.join();
	if (impl->failure)
		std::rethrow_exception(impl->failure);
}

void validateCode(const std::string& code)
{
	parseCode(code);
}

void send(const std::string& code, hostfs::File& input, const std::atomic<bool>& cancelled)
{
	const auto pairing = parseCode(code);
	const auto size = input.size();
	if (size <= 0 || size > MaxSize || input.seek(0, SEEK_SET) != 0)
		throw std::runtime_error("The bundle cannot be read or exceeds the LAN transfer size limit.");

	TransferIo io(cancelled);
	tcp::socket socket(io.context);
	checked(io.run(socket, Clock::now() + IoTime,
			[&](auto handler) { socket.async_connect(pairing.endpoint, handler); }));
	checked(io.write(socket, asio::buffer(pairing.token)));
	char reply = 0;
	const auto response = io.read(socket, asio::buffer(&reply, 1));
	if (response == asio::error::eof || response == asio::error::connection_reset)
		throw std::runtime_error("The receiver rejected this code. Copy its latest local code and try again.");
	checked(response);
	if (reply != Accepted)
		throw std::runtime_error("The receiver rejected this code. Copy its latest local code and try again.");
	io.deadline = Clock::now() + TransferTime;

	std::uint32_t remaining = static_cast<std::uint32_t>(size);
	const std::array<std::uint8_t, 4> header{{
		static_cast<std::uint8_t>(remaining >> 24), static_cast<std::uint8_t>(remaining >> 16),
		static_cast<std::uint8_t>(remaining >> 8), static_cast<std::uint8_t>(remaining)
	}};
	checked(io.write(socket, asio::buffer(header)));
	std::array<char, 64 * 1024> buffer;
	while (remaining > 0)
	{
		const auto count = std::min<std::size_t>(buffer.size(), remaining);
		if (input.read(buffer.data(), 1, count) != count)
			throw std::runtime_error("Could not read the bundle for LAN transfer.");
		checked(io.write(socket, asio::buffer(buffer.data(), count)));
		remaining -= static_cast<std::uint32_t>(count);
	}
	asio::error_code error;
	socket.shutdown(tcp::socket::shutdown_send, error);
	checked(error);
	checked(io.read(socket, asio::buffer(&reply, 1)));
	if (reply != Staged)
		throw std::runtime_error("The receiver did not confirm the staged bundle.");
}
}
#endif
