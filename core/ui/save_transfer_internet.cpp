// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#include "save_transfer_internet.h"
#include "save_relay_socket.h"
#include "oslib/i18n.h"
#include "oslib/storage.h"

#include <openssl/err.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <openssl/ssl.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <thread>

namespace save_transfer::internet
{
namespace
{
using i18n::T;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr uint32_t maxSize = 0x7fffffff;
constexpr uint32_t chunkSize = 1024 * 1024;

void require(bool ok)
{
	if (!ok)
		throw std::runtime_error(T("Could not verify the secure connection. Update both devices and try a new code."));
}

std::string createCode()
{
	// Rejection sampling keeps all codes, including leading zeroes, equally likely.
	uint32_t value;
	do {
		require(RAND_bytes(reinterpret_cast<unsigned char *>(&value), sizeof(value)) == 1);
	} while (value >= 4200000000u);
	char code[9];
	std::snprintf(code, sizeof(code), "%08u", unsigned(value % 100000000));
	return code;
}

void ephemeralCertificate(SSL_CTX *ctx)
{
	std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> generator(
			EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr), EVP_PKEY_CTX_free);
	require(generator && EVP_PKEY_keygen_init(generator.get()) == 1
			&& EVP_PKEY_CTX_set_ec_paramgen_curve_nid(generator.get(), NID_X9_62_prime256v1) == 1);
	EVP_PKEY *raw = nullptr;
	require(EVP_PKEY_keygen(generator.get(), &raw) == 1);
	std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(raw, EVP_PKEY_free);
	std::unique_ptr<X509, decltype(&X509_free)> cert(X509_new(), X509_free);
	std::unique_ptr<X509_NAME, decltype(&X509_NAME_free)> name(X509_NAME_new(), X509_NAME_free);
	require(cert && X509_set_version(cert.get(), 2) == 1
			&& ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), 1) == 1
			&& X509_gmtime_adj(X509_getm_notBefore(cert.get()), 0)
			&& X509_gmtime_adj(X509_getm_notAfter(cert.get()), 3600)
			&& X509_set_pubkey(cert.get(), key.get()) == 1
			&& name && X509_NAME_add_entry_by_txt(name.get(), "CN", MBSTRING_ASC,
					reinterpret_cast<const unsigned char *>("Hollycast"), -1, -1, 0) == 1
			&& X509_set_subject_name(cert.get(), name.get()) == 1
			&& X509_set_issuer_name(cert.get(), name.get()) == 1
			&& X509_sign(cert.get(), key.get(), EVP_sha256()) > 0
			&& SSL_CTX_use_certificate(ctx, cert.get()) == 1
			&& SSL_CTX_use_PrivateKey(ctx, key.get()) == 1);
}

uint32_t number(std::string_view bytes)
{
	uint32_t value = 0;
	for (unsigned char byte : bytes)
		value = (value << 8) | byte;
	return value;
}

// WSS authenticates the relay. A second, ephemeral TLS session between the two
// devices keeps names and contents private from it. Authenticate that session
// with a number compared out of band, never with the public rendezvous code.
class Channel
{
public:
	Channel(RelaySocket& socket, bool sender, Progress& progress, const std::atomic<bool>& cancelled)
		: socket(socket)
	{
		progress.stage = Stage::Pairing;
		std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)> ctx(SSL_CTX_new(TLS_method()), SSL_CTX_free);
		require(ctx && SSL_CTX_set_min_proto_version(ctx.get(), TLS1_3_VERSION) == 1);
		if (sender)
		{
			ephemeralCertificate(ctx.get());
			SSL_CTX_set_num_tickets(ctx.get(), 0);
		}
		ssl.reset(SSL_new(ctx.get()));
		require(ssl != nullptr);
		SSL_set_bio(ssl.get(), BIO_new(BIO_s_mem()), BIO_new(BIO_s_mem()));
		require(SSL_get_rbio(ssl.get()) && SSL_get_wbio(ssl.get()));
		if (sender)
			SSL_set_accept_state(ssl.get());
		else
			SSL_set_connect_state(ssl.get());

		const auto handshakeDeadline = Clock::now() + 30s;
		for (;;)
		{
			ERR_clear_error();
			const int status = SSL_do_handshake(ssl.get());
			if (status == 1)
			{
				flush();
				break;
			}
			require(SSL_get_error(ssl.get(), status) == SSL_ERROR_WANT_READ);
			flush();
			refill(handshakeDeadline);
		}

		// Commit both random contributions before revealing either. A relay
		// substituting its own sessions cannot tune the comparison number after
		// learning the other device's contribution.
		std::string nonce(32, '\0');
		require(RAND_bytes(reinterpret_cast<unsigned char *>(nonce.data()), nonce.size()) == 1);
		write(digest(nonce));
		const auto commitment = read(SHA256_DIGEST_LENGTH, handshakeDeadline);
		write(nonce);
		const auto peer = read(nonce.size(), handshakeDeadline);
		require(digest(peer) == commitment && peer != nonce);
		const auto context = sender ? nonce + peer : peer + nonce;
		constexpr char label[] = "EXPORTER-Hollycast-Saves-v1";
		std::array<unsigned char, 4> check;
		require(SSL_export_keying_material(ssl.get(), check.data(), check.size(), label, sizeof(label) - 1,
				reinterpret_cast<const unsigned char *>(context.data()), context.size(), 1) == 1);
		progress.verification = number({reinterpret_cast<const char *>(check.data()), check.size()}) % 1000000;
		progress.stage = Stage::Verify;
		const auto approvalDeadline = Clock::now() + 5min;
		while (!progress.approved)
		{
			if (cancelled)
				throw std::runtime_error(T("Transfer cancelled."));
			if (Clock::now() >= approvalDeadline)
				throw std::runtime_error(T("Confirmation timed out. Create a new code and confirm on both devices."));
			socket.poll();
			std::this_thread::sleep_for(40ms);
		}
		write("OK");
		require(read(2, approvalDeadline) == "OK");
		progress.stage = Stage::Transferring;
	}

	void write(std::string_view data)
	{
		size_t written = 0;
		require(SSL_write_ex(ssl.get(), data.data(), data.size(), &written) == 1 && written == data.size());
		flush();
	}

	std::string read(size_t length, Clock::time_point deadline = Clock::now() + 45s)
	{
		std::string data(length, '\0');
		for (size_t offset = 0; offset < length;)
		{
			ERR_clear_error();
			size_t count = 0;
			const int status = SSL_read_ex(ssl.get(), data.data() + offset, length - offset, &count);
			if (status == 1)
				offset += count;
			else
			{
				require(SSL_get_error(ssl.get(), status) == SSL_ERROR_WANT_READ);
				flush();
				refill(deadline);
			}
		}
		return data;
	}

private:
	static std::string digest(const std::string& value)
	{
		std::string result(SHA256_DIGEST_LENGTH, '\0');
		require(SHA256(reinterpret_cast<const unsigned char *>(value.data()), value.size(),
				reinterpret_cast<unsigned char *>(result.data())) != nullptr);
		return result;
	}

	void flush()
	{
		BIO *out = SSL_get_wbio(ssl.get());
		char *data = nullptr;
		const long size = BIO_get_mem_data(out, &data);
		if (size > 0)
		{
			socket.send({data, static_cast<size_t>(size)});
			require(BIO_reset(out) == 1);
		}
	}

	void refill(Clock::time_point deadline)
	{
		auto frame = socket.receive(deadline);
		require(!frame.empty() && BIO_write(SSL_get_rbio(ssl.get()), frame.data(), int(frame.size())) == int(frame.size()));
	}

	RelaySocket& socket;
	std::unique_ptr<SSL, decltype(&SSL_free)> ssl{nullptr, SSL_free};
};
}

std::string normalizeCode(std::string_view input)
{
	std::string digits;
	for (char c : input)
	{
		if (c >= '0' && c <= '9' && digits.size() < 8)
			digits += c;
		else if (c != ' ' && c != '-' && c != '\n' && c != '\r' && c != '\t')
			return {};
	}
	return digits.size() == 8 ? digits : std::string();
}

void send(hostfs::File& input, Progress& progress, const std::atomic<bool>& cancelled)
{
	const auto size = input.size();
	if (size <= 0 || size > maxSize)
		throw std::runtime_error(T("Invalid save bundle size. Select fewer saves and try again."));
	progress.total = static_cast<uint32_t>(size);
	progress.stage = Stage::Connecting;
	const auto code = createCode();
	RelaySocket socket(true, code, cancelled);
	require(socket.receive(Clock::now() + 20s, false) == "ready");
	progress.code = std::stoul(code);
	progress.stage = Stage::Waiting;
	require(socket.receive(Clock::now() + 5min, false) == "paired");

	Channel channel(socket, true, progress, cancelled);
	std::array<char, 4> header;
	for (size_t i = 0; i < header.size(); ++i)
		header[i] = char(size >> (24 - i * 8));
	channel.write({header.data(), header.size()});
	std::string buffer(chunkSize, '\0');
	for (uint32_t offset = 0; offset < size;)
	{
		const auto count = std::min(chunkSize, uint32_t(size) - offset);
		if (input.read(buffer.data(), 1, count) != count || input.error())
			throw std::runtime_error(T("Could not read the prepared saves. Prepare them again."));
		channel.write({buffer.data(), count});
		offset += count;
		// One outstanding chunk bounds memory even when the receiver is much slower.
		require(channel.read(1)[0] == (offset == size ? 'F' : 'A'));
		progress.completed = offset;
	}
}

void download(const std::string& code, hostfs::File& output, Progress& progress, const std::atomic<bool>& cancelled)
{
	const auto digits = normalizeCode(code);
	if (digits.empty())
		throw std::runtime_error(T("Enter the sender's 8-digit Internet code. Both devices need the updated Hollycast."));
	progress.stage = Stage::Connecting;
	RelaySocket socket(false, digits, cancelled);
	require(socket.receive(Clock::now() + 20s, false) == "paired");
	Channel channel(socket, false, progress, cancelled);
	const uint32_t size = number(channel.read(4));
	require(size > 0 && size <= maxSize);
	progress.total = size;
	for (uint32_t offset = 0; offset < size;)
	{
		const auto data = channel.read(std::min(chunkSize, size - offset));
		if (output.write(data.data(), 1, data.size()) != data.size() || output.error())
			throw std::runtime_error(T("Could not save the download. Check free space and try again."));
		offset += uint32_t(data.size());
		progress.completed = offset;
		if (offset < size)
			channel.write("A");
	}
	if (!output.flush() || !output.close())
		throw std::runtime_error(T("Could not finish writing the download. Check free space and try again."));
	progress.stage = Stage::Checking;
	try {
		channel.write("F");
		socket.send("done", false);
	} catch (const std::runtime_error&) {
		// A lost last acknowledgement must not discard a complete download.
		// The normal bundle checks still run before the user sees the preview.
	}
}
}
