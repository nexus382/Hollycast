// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#include "save_relay_socket.h"
#include "oslib/i18n.h"

// OpenSSL 4 made ASN.1 strings opaque. Exclude only Asio's obsolete RFC 2818
// verifier, since WebSocket++ still needs the legacy io_service aliases.
#include <openssl/opensslv.h>
#if OPENSSL_VERSION_NUMBER >= 0x40000000L && !defined(ASIO_NO_DEPRECATED)
#include <asio/detail/config.hpp>
#define ASIO_NO_DEPRECATED
#include <asio/ssl/rfc2818_verification.hpp>
#undef ASIO_NO_DEPRECATED
#endif

#include <websocketpp/client.hpp>
#ifdef HOLLYCAST_SAVE_RELAY_LOOPBACK
#include <websocketpp/config/asio_no_tls_client.hpp>
#else
#include <websocketpp/config/asio_client.hpp>
#include <openssl/err.h>
#include <openssl/x509v3.h>
#if defined(_WIN32)
#include <wincrypt.h>
#elif defined(__APPLE__)
#include <Security/Security.h>
#elif defined(__ANDROID__)
#include <filesystem>
#endif
#endif

#include <algorithm>
#include <deque>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace save_transfer::internet
{
namespace
{
using i18n::T;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr std::size_t maxFrameSize = 1114112;
constexpr std::size_t maxTextSize = 64;
constexpr std::size_t maxQueuedFrames = 8;
constexpr std::size_t maxQueuedBytes = 4 * 1024 * 1024;
constexpr auto connectTimeout = 15s;
constexpr auto sendTimeout = 15s;
constexpr auto cancelInterval = 50ms;

#ifdef HOLLYCAST_SAVE_RELAY_LOOPBACK
using BaseConfig = websocketpp::config::asio_client;
constexpr char relayUrl[] = "ws://127.0.0.1:8787";
#else
using BaseConfig = websocketpp::config::asio_tls_client;
constexpr char relayHost[] = HOLLYCAST_SAVE_RELAY_HOST;
constexpr char relayUrl[] = "wss://" HOLLYCAST_SAVE_RELAY_HOST;

constexpr bool validRelayHost(std::string_view host)
{
	constexpr std::string_view suffix = ".workers.dev";
	if (host.size() <= suffix.size() || host.size() > 253 || host.substr(host.size() - suffix.size()) != suffix)
		return false;
	std::size_t labelLength = 0;
	char previous = '.';
	for (char c : host)
	{
		if (c == '.')
		{
			if (labelLength == 0 || previous == '-')
				return false;
			labelLength = 0;
		}
		else
		{
			if ((!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '-')
					|| (c == '-' && labelLength == 0) || ++labelLength > 63)
				return false;
		}
		previous = c;
	}
	return true;
}

static_assert(validRelayHost(relayHost), "Set HOLLYCAST_SAVE_RELAY_HOST to the bare workers.dev hostname");

#if defined(_WIN32) || defined(__APPLE__)
struct CertificateDer
{
	explicit CertificateDer(X509* certificate) : size(i2d_X509(certificate, &data)) {}
	~CertificateDer() { OPENSSL_free(data); }

	unsigned char* data = nullptr;
	int size;
};

#ifdef _WIN32
bool verifyNativeChain(X509* leaf, STACK_OF(X509)* intermediates)
{
	const auto closeStore = [](HCERTSTORE store) { CertCloseStore(store, 0); };
	const std::unique_ptr<void, decltype(closeStore)> presented(
			CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, CERT_STORE_CREATE_NEW_FLAG, nullptr), closeStore);
	if (!presented)
		return false;
	for (int i = 0; i < sk_X509_num(intermediates); ++i)
	{
		const CertificateDer der(sk_X509_value(intermediates, i));
		if (der.size <= 0 || !CertAddEncodedCertificateToStore(presented.get(), X509_ASN_ENCODING,
				der.data, static_cast<DWORD>(der.size), CERT_STORE_ADD_USE_EXISTING, nullptr))
			return false;
	}
	const CertificateDer der(leaf);
	if (der.size <= 0)
		return false;
	const std::unique_ptr<const CERT_CONTEXT, decltype(&CertFreeCertificateContext)> certificate(
			CertCreateCertificateContext(X509_ASN_ENCODING, der.data, static_cast<DWORD>(der.size)),
			CertFreeCertificateContext);
	if (!certificate)
		return false;
	char serverAuth[] = szOID_PKIX_KP_SERVER_AUTH;
	LPSTR purposes[] = { serverAuth };
	CERT_CHAIN_PARA parameters{};
	parameters.cbSize = sizeof(parameters);
	parameters.RequestedUsage.Usage.cUsageIdentifier = 1;
	parameters.RequestedUsage.Usage.rgpszUsageIdentifier = purposes;
	PCCERT_CHAIN_CONTEXT chain = nullptr;
	// The peer supplies intermediates. Avoid network fetches inside the TLS callback.
	if (!CertGetCertificateChain(nullptr, certificate.get(), nullptr, presented.get(), &parameters,
			CERT_CHAIN_CACHE_ONLY_URL_RETRIEVAL, nullptr, &chain))
		return false;
	const std::unique_ptr<const CERT_CHAIN_CONTEXT, decltype(&CertFreeCertificateChain)> verified(
			chain, CertFreeCertificateChain);
	SSL_EXTRA_CERT_CHAIN_POLICY_PARA extra{};
	extra.cbSize = sizeof(extra);
	extra.dwAuthType = AUTHTYPE_SERVER;
	CERT_CHAIN_POLICY_PARA policy{};
	policy.cbSize = sizeof(policy);
	policy.pvExtraPolicyPara = &extra;
	CERT_CHAIN_POLICY_STATUS status{};
	status.cbSize = sizeof(status);
	return CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, verified.get(), &policy, &status)
			&& status.dwError == 0;
}
#else
struct ReleaseCF
{
	void operator()(CFTypeRef value) const { CFRelease(value); }
};

bool verifyNativeChain(X509* leaf, STACK_OF(X509)* intermediates)
{
	const std::unique_ptr<std::remove_pointer_t<CFMutableArrayRef>, ReleaseCF> certificates(
			CFArrayCreateMutable(kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks));
	if (!certificates)
		return false;
	auto addCertificate = [&](X509* certificate) {
		const CertificateDer der(certificate);
		if (der.size <= 0)
			return false;
		const std::unique_ptr<std::remove_pointer_t<CFDataRef>, ReleaseCF> bytes(
				CFDataCreate(kCFAllocatorDefault, der.data, der.size));
		if (!bytes)
			return false;
		const std::unique_ptr<std::remove_pointer_t<SecCertificateRef>, ReleaseCF> native(
				SecCertificateCreateWithData(kCFAllocatorDefault, bytes.get()));
		if (!native)
			return false;
		CFArrayAppendValue(certificates.get(), native.get());
		return true;
	};
	if (!addCertificate(leaf))
		return false;
	for (int i = 0; i < sk_X509_num(intermediates); ++i)
	{
		X509* certificate = sk_X509_value(intermediates, i);
		if (certificate != leaf && !addCertificate(certificate))
			return false;
	}
	const std::unique_ptr<std::remove_pointer_t<SecPolicyRef>, ReleaseCF> policy(SecPolicyCreateSSL(true,
			CFSTR(HOLLYCAST_SAVE_RELAY_HOST)));
	SecTrustRef trust = nullptr;
	if (!policy || SecTrustCreateWithCertificates(certificates.get(), policy.get(), &trust) != errSecSuccess)
		return false;
	const std::unique_ptr<std::remove_pointer_t<SecTrustRef>, ReleaseCF> nativeTrust(trust);
	return SecTrustSetNetworkFetchAllowed(nativeTrust.get(), false) == errSecSuccess
			&& SecTrustEvaluateWithError(nativeTrust.get(), nullptr);
}
#endif

int verifyCertificate(X509_STORE_CTX* store, void*)
{
	X509* leaf = X509_STORE_CTX_get0_cert(store);
	constexpr unsigned int flags = X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS | X509_CHECK_FLAG_NEVER_CHECK_SUBJECT;
	if (!leaf || X509_check_host(leaf, relayHost, sizeof(relayHost) - 1, flags, nullptr) != 1)
	{
		X509_STORE_CTX_set_error(store, X509_V_ERR_HOSTNAME_MISMATCH);
		return 0;
	}
	if (!verifyNativeChain(leaf, X509_STORE_CTX_get0_untrusted(store)))
	{
		X509_STORE_CTX_set_error(store, X509_V_ERR_CERT_UNTRUSTED);
		return 0;
	}
	return 1;
}
#endif

std::shared_ptr<asio::ssl::context> makeTlsContext()
{
	auto context = std::make_shared<asio::ssl::context>(asio::ssl::context::tls_client);
	SSL_CTX* native = context->native_handle();
	if (SSL_CTX_set_min_proto_version(native, TLS1_2_VERSION) != 1)
		throw std::runtime_error(T("Could not initialize secure save transfer."));
	SSL_CTX_set_options(native, SSL_OP_NO_COMPRESSION);
	context->set_verify_mode(asio::ssl::verify_peer);
#if defined(_WIN32) || defined(__APPLE__)
	SSL_CTX_set_cert_verify_callback(native, verifyCertificate, nullptr);
#else
	X509_VERIFY_PARAM* verify = SSL_CTX_get0_param(native);
	X509_VERIFY_PARAM_set_hostflags(verify, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS | X509_CHECK_FLAG_NEVER_CHECK_SUBJECT);
	if (X509_VERIFY_PARAM_set1_host(verify, relayHost, sizeof(relayHost) - 1) != 1)
		throw std::runtime_error(T("Could not initialize secure save transfer."));
#ifdef __ANDROID__
	// Android indexes these PEM files with the legacy subject hash. Load the files
	// directly, preferring the updatable Conscrypt store on newer devices.
	std::error_code error;
	std::filesystem::directory_iterator certs("/apex/com.android.conscrypt/cacerts", error);
	if (error || certs == std::filesystem::directory_iterator())
		certs = std::filesystem::directory_iterator("/system/etc/security/cacerts", error);
	bool loaded = false;
	for (; !error && certs != std::filesystem::directory_iterator(); certs.increment(error))
	{
		if (SSL_CTX_load_verify_locations(native, certs->path().c_str(), nullptr) == 1)
			loaded = true;
		else
			ERR_clear_error();
	}
	if (error || !loaded)
		throw std::runtime_error(T("Could not load the device certificates for secure save transfer."));
#else
	context->set_default_verify_paths();
#endif
#endif
	return context;
}
#endif

// WebSocket++ removes frames from get_buffered_amount() when a write starts.
// Observe the async write completion so the last frame survives socket teardown.
class RelayConnection : public websocketpp::transport::asio::connection<BaseConfig::transport_config>
{
	using Base = websocketpp::transport::asio::connection<BaseConfig::transport_config>;

public:
	using Base::Base;
	using Base::async_write;

	void async_write(const std::vector<websocketpp::transport::buffer>& buffers,
			websocketpp::transport::write_handler handler)
	{
		writing = true;
		Base::async_write(buffers, [this, handler = std::move(handler)](const websocketpp::lib::error_code& error) {
			writing = false;
			handler(error);
		});
	}

	bool writing = false;
};

struct RelayTransport : websocketpp::transport::asio::endpoint<BaseConfig::transport_config>
{
	using transport_con_type = RelayConnection;
};

struct RelayConfig : BaseConfig
{
	using transport_type = RelayTransport;
	static constexpr websocketpp::log::level alog_level = websocketpp::log::alevel::none;
	static constexpr websocketpp::log::level elog_level = websocketpp::log::elevel::none;
};

using Client = websocketpp::client<RelayConfig>;

const char* rejectionMessage(websocketpp::http::status_code::value status)
{
	switch (status)
	{
	case 404:
	case 410:
		return T("That transfer code was not found or has expired. Ask the sender for a new code.");
	case 409:
		return T("This transfer code is already in use. Start a new transfer or try again.");
	case 429:
		return T("The save relay received too many requests. Wait a moment and try again.");
	case 400:
	case 401:
	case 403:
		return T("The save relay rejected the connection. Check the transfer code and try again.");
	default:
		return T("Could not reach the save relay. Check your internet connection and try again.");
	}
}

const char* disconnectMessage(std::string_view reason)
{
	if (reason == "expired")
		return T("The transfer code expired. Start a new transfer.");
	return T("The save transfer disconnected. Check both connections and try again.");
}
}

struct RelaySocket::Impl
{
	explicit Impl(const std::atomic<bool>& cancelled) : cancelled(cancelled) {}

	~Impl()
	{
		// All application writes are drained by send(). Close locally without
		// waiting for a peer close frame or TLS shutdown acknowledgment.
		if (connection)
		{
			asio::error_code ignored;
			connection->get_raw_socket().close(ignored);
		}
		io.stop();
	}

	void connect(bool sender, const std::string& code)
	{
		checkCancelled();
		if (code.size() != 8 || !std::all_of(code.begin(), code.end(), [](char c) { return c >= '0' && c <= '9'; }))
			throw std::runtime_error(T("Enter the eight-digit transfer code."));
		const auto deadline = Clock::now() + connectTimeout;
		client.init_asio(&io);
		client.set_max_message_size(maxFrameSize);
		client.set_max_http_body_size(4096);
		client.set_open_handshake_timeout(std::chrono::duration_cast<std::chrono::milliseconds>(connectTimeout).count());
#ifndef HOLLYCAST_SAVE_RELAY_LOOPBACK
		std::shared_ptr<asio::ssl::context> context;
		try
		{
			context = makeTlsContext();
		}
		catch (const std::system_error&)
		{
			throw std::runtime_error(T("Could not initialize secure save transfer. Check the device certificates."));
		}
		// The TLS transport sends SNI using the URI hostname before handshaking.
		client.set_tls_init_handler([context = std::move(context)](websocketpp::connection_hdl) { return context; });
#endif
		websocketpp::lib::error_code error;
		connection = client.get_connection(std::string(relayUrl) + (sender ? "/v1/send" : "/v1/receive"), error);
		if (error || !connection)
			throw std::runtime_error(T("Could not open a connection to the save relay."));
		connection->replace_header("X-Hollycast-Code", code);
		connection->set_open_handler([this](websocketpp::connection_hdl) { opened = true; });
		connection->set_message_handler([this](websocketpp::connection_hdl, Client::message_ptr message) {
			onMessage(std::move(message));
		});
		connection->set_ping_handler([this](websocketpp::connection_hdl, const std::string&) {
			// Coalesce frequent pings while a response or data write is pending.
			const auto now = Clock::now();
			if (now < nextPong || connection->writing)
				return false;
			nextPong = now + cancelInterval;
			return true;
		});
		client.connect(connection);
		while (!opened)
		{
			checkFailure();
			pump(deadline, T("Connecting to the save relay timed out. Check your internet connection and try again."));
		}
		checkCancelled();
	}

	void onMessage(Client::message_ptr message)
	{
		if (!failure.empty())
			return;
		const std::string& payload = message->get_payload();
		if (message->get_opcode() == websocketpp::frame::opcode::text)
		{
			if (payload == "expired" || payload == "disconnected")
			{
				failure = disconnectMessage(payload);
				return;
			}
			if (payload != "ready" && payload != "paired")
			{
				failure = T("The save relay sent an unexpected response. Start a new transfer.");
				return;
			}
		}
		if (incoming.size() >= maxQueuedFrames || payload.size() > maxQueuedBytes - queuedBytes)
		{
			failure = T("The save relay sent too much data at once. Start a new transfer.");
			return;
		}
		queuedBytes += payload.size();
		incoming.push_back(std::move(message));
	}

	void checkCancelled() const
	{
		if (cancelled.load(std::memory_order_relaxed))
			throw std::runtime_error(T("Save transfer cancelled."));
	}

	void checkFailure() const
	{
		checkCancelled();
		if (!failure.empty())
			throw std::runtime_error(failure);
		if (connection->get_state() != websocketpp::session::state::closed)
			return;
		if (opened)
		{
			if (connection->get_local_close_code() == websocketpp::close::status::message_too_big)
				throw std::runtime_error(T("The save relay sent a message that was too large. Start a new transfer."));
			throw std::runtime_error(disconnectMessage(connection->get_remote_close_reason()));
		}
#ifndef HOLLYCAST_SAVE_RELAY_LOOPBACK
		using namespace websocketpp::transport::asio::socket;
		if (connection->get_ec() == make_error_code(error::tls_handshake_failed))
			throw std::runtime_error(T("Could not connect securely to the save relay. Check your device date, time, and certificates."));
#endif
		throw std::runtime_error(rejectionMessage(connection->get_response_code()));
	}

	void pump(Clock::time_point deadline, const char* timeout)
	{
		checkCancelled();
		const auto now = Clock::now();
		if (now >= deadline)
			throw std::runtime_error(timeout);
		if (io.stopped())
			throw std::runtime_error(disconnectMessage({}));
		io.run_one_until(std::min(deadline, now + cancelInterval));
	}

	const std::atomic<bool>& cancelled;
	// The endpoint and connection are destroyed before the context that owns
	// their pending network operations and its native async resolver.
	asio::io_context io;
	Client client;
	Client::connection_ptr connection;
	std::deque<Client::message_ptr> incoming;
	std::size_t queuedBytes = 0;
	Clock::time_point nextPong{};
	std::string failure;
	bool opened = false;
};

RelaySocket::RelaySocket(bool sender, const std::string& code, const std::atomic<bool>& cancelled)
	: impl(std::make_unique<Impl>(cancelled))
{
	impl->connect(sender, code);
}

RelaySocket::~RelaySocket() noexcept = default;

void RelaySocket::send(std::string_view data, bool binary)
{
	impl->checkFailure();
	if (data.empty() || data.size() > (binary ? maxFrameSize : maxTextSize))
		throw std::runtime_error(T("The save transfer message is too large or empty."));
	const auto deadline = Clock::now() + sendTimeout;
	const auto opcode = binary ? websocketpp::frame::opcode::binary : websocketpp::frame::opcode::text;
	if (impl->connection->send(data.data(), data.size(), opcode))
		throw std::runtime_error(disconnectMessage({}));
	while (impl->connection->writing || impl->connection->get_buffered_amount() != 0)
	{
		impl->pump(deadline, T("Sending to the save relay timed out. Check your connection and try again."));
		// The relay can close normally as it handles the receiver's final message.
		// A normal close after all writes finish is a successful send.
		if (!impl->connection->writing && impl->connection->get_buffered_amount() == 0
				&& !impl->connection->get_ec() && impl->failure.empty()
				&& impl->connection->get_remote_close_code() == websocketpp::close::status::normal)
		{
			impl->checkCancelled();
			return;
		}
		impl->checkFailure();
	}
}

std::string RelaySocket::receive(Clock::time_point deadline, bool binary)
{
	impl->checkCancelled();
	if (Clock::now() >= deadline)
		throw std::runtime_error(T("Waiting for the save transfer timed out. Check both devices and try again."));
	while (impl->incoming.empty())
	{
		impl->checkFailure();
		impl->pump(deadline, T("Waiting for the save transfer timed out. Check both devices and try again."));
	}
	impl->checkCancelled();
	auto message = std::move(impl->incoming.front());
	impl->incoming.pop_front();
	impl->queuedBytes -= message->get_payload().size();
	const auto opcode = binary ? websocketpp::frame::opcode::binary : websocketpp::frame::opcode::text;
	if (message->get_opcode() != opcode)
		throw std::runtime_error(T("The save relay sent an unexpected response. Start a new transfer."));
	return std::move(message->get_raw_payload());
}

void RelaySocket::poll()
{
	impl->checkFailure();
	for (std::size_t i = 0; i < maxQueuedFrames && impl->io.poll_one() != 0; ++i)
		impl->checkFailure();
}
}
