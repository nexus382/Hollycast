// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include <openssl/evp.h>

#include <memory>
#include <string>

namespace ggpo::invite
{
std::string createCode() noexcept;
bool validCode(const std::string& code) noexcept;

std::string createPairingCode() noexcept;
std::string normalizePairingCode(const std::string& code) noexcept;

class PairingKey
{
public:
	PairingKey() noexcept;
	std::string publicKey() const noexcept;
	// The digits bind the pairing transcript. Only the X25519 secret supplies entropy.
	std::string derive(const std::string& peerPublicKey, const std::string& digits, bool host) const noexcept;

private:
	std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key{nullptr, EVP_PKEY_free};
};

// Both peers must use the same context of 1 to 256 bytes. Use distinct contexts
// for each mailbox, message role and attempt. The caller tracks consumed messages.
std::string mailbox(const std::string& code, const std::string& context) noexcept;
std::string seal(const std::string& code, const std::string& context, const std::string& plain) noexcept;
std::string open(const std::string& code, const std::string& context, const std::string& sealed) noexcept;
std::string digest(const std::string& value) noexcept;
}
