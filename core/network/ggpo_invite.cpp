// Portions Copyright 2026 The Hollycast Authors
#include "ggpo_invite.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <memory>
#include <string_view>

namespace ggpo::invite
{
namespace
{
constexpr std::string_view codePrefix = "HC3-";
constexpr size_t secretSize = 16;
constexpr size_t codeSize = codePrefix.size() + (secretSize * 4 + 2) / 3;
constexpr size_t maxContextSize = 256;
constexpr size_t maxPlainSize = 16384;
constexpr size_t maxSealedSize = 16384;
constexpr int nonceSize = 12;
constexpr int tagSize = 16;
constexpr size_t maxCompressedSize = maxSealedSize / 4 * 3 - nonceSize - tagSize;
constexpr std::string_view base64UrlAlphabet =
	"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
constexpr std::string_view mailboxDomain = "Hollycast GGPO invite v3 mailbox:";
constexpr std::string_view encryptionKeyDomain = "Hollycast GGPO invite v3 encryption key";
constexpr std::string_view sdpDomain = "Hollycast GGPO invite v3 SDP:";
constexpr std::string_view pairingDomain = "Hollycast GGPO pairing v1 room key:";
constexpr size_t pairingDigits = 8;
constexpr size_t x25519Size = 32;

using Hash = std::array<unsigned char, SHA256_DIGEST_LENGTH>;
using Cipher = std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)>;
using KeyContext = std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)>;
using X25519Bytes = std::array<unsigned char, x25519Size>;

bool isDigit(char ch)
{
	return ch >= '0' && ch <= '9';
}

const unsigned char *bytes(std::string_view value)
{
	return reinterpret_cast<const unsigned char *>(value.data());
}

unsigned char *bytes(std::string& value)
{
	return reinterpret_cast<unsigned char *>(value.data());
}

std::string encodeBase64(std::string_view value)
{
	std::string encoded(4 * ((value.size() + 2) / 3) + 1, '\0');
	if (EVP_EncodeBlock(bytes(encoded), bytes(value), static_cast<int>(value.size())) <= 0)
		return {};
	encoded.resize((value.size() * 4 + 2) / 3);
	for (char& ch : encoded)
	{
		if (ch == '+')
			ch = '-';
		else if (ch == '/')
			ch = '_';
	}
	return encoded;
}

std::string decodeBase64(std::string_view value)
{
	if (value.empty() || value.size() % 4 == 1 || value.find_first_not_of(base64UrlAlphabet) != std::string_view::npos)
		return {};
	std::string padded(value);
	padded.resize((value.size() + 3) / 4 * 4, '=');
	for (char& ch : padded)
	{
		if (ch == '-')
			ch = '+';
		else if (ch == '_')
			ch = '/';
	}
	std::string decoded(padded.size() / 4 * 3, '\0');
	if (EVP_DecodeBlock(bytes(decoded), bytes(padded), static_cast<int>(padded.size())) < 0)
		return {};
	decoded.resize(value.size() * 3 / 4);
	// EVP_DecodeBlock accepts nonzero padding bits. Require one spelling per value.
	if (std::string_view(encodeBase64(decoded)) != value)
		return {};
	return decoded;
}

std::string codeSecret(std::string_view code)
{
	if (code.size() != codeSize || code.substr(0, codePrefix.size()) != codePrefix)
		return {};
	return decodeBase64(code.substr(codePrefix.size()));
}

bool validContext(const std::string& context)
{
	return !context.empty() && context.size() <= maxContextSize;
}

bool hmac(std::string_view secret, std::string_view value, Hash& hash)
{
	return HMAC(EVP_sha256(), secret.data(), static_cast<int>(secret.size()), bytes(value), value.size(),
			hash.data(), nullptr) != nullptr;
}

std::string hex(const Hash& hash)
{
	constexpr char digits[] = "0123456789abcdef";
	std::string encoded(hash.size() * 2, '\0');
	for (size_t i = 0; i < hash.size(); ++i)
	{
		encoded[i * 2] = digits[hash[i] >> 4];
		encoded[i * 2 + 1] = digits[hash[i] & 0xf];
	}
	return encoded;
}
}

std::string createCode() noexcept try
{
	std::string secret(secretSize, '\0');
	if (RAND_bytes(bytes(secret), static_cast<int>(secret.size())) != 1)
		return {};
	const std::string encoded = encodeBase64(secret);
	return encoded.empty() ? std::string() : std::string(codePrefix) + encoded;
}
catch (...)
{
	return {};
}

bool validCode(const std::string& code) noexcept try
{
	return !codeSecret(code).empty();
}
catch (...)
{
	return false;
}

std::string createPairingCode() noexcept try
{
	constexpr uint32_t combinations = 100000000;
	constexpr uint32_t limit = std::numeric_limits<uint32_t>::max() / combinations * combinations;
	uint32_t random;
	// Reject the partial range so every eight-digit string has the same probability.
	do
	{
		if (RAND_bytes(reinterpret_cast<unsigned char *>(&random), sizeof(random)) != 1)
			return {};
	}
	while (random >= limit);
	random %= combinations;
	std::string digits(pairingDigits, '0');
	for (auto digit = digits.rbegin(); digit != digits.rend(); ++digit)
	{
		*digit = static_cast<char>('0' + random % 10);
		random /= 10;
	}
	return digits;
}
catch (...)
{
	return {};
}

std::string normalizePairingCode(const std::string& code) noexcept try
{
	if (code.empty() || !isDigit(code.front()) || !isDigit(code.back()))
		return {};
	std::string digits;
	for (char ch : code)
	{
		if (isDigit(ch))
		{
			if (digits.size() == pairingDigits)
				return {};
			digits += ch;
		}
		else if (ch != ' ' && ch != '-')
			return {};
	}
	return digits.size() == pairingDigits ? digits : std::string();
}
catch (...)
{
	return {};
}

PairingKey::PairingKey() noexcept
{
	KeyContext context(EVP_PKEY_CTX_new_id(EVP_PKEY_X25519, nullptr), EVP_PKEY_CTX_free);
	if (!context || EVP_PKEY_keygen_init(context.get()) != 1)
		return;
	EVP_PKEY *generated = nullptr;
	if (EVP_PKEY_keygen(context.get(), &generated) == 1)
		key.reset(generated);
	else
		EVP_PKEY_free(generated);
}

std::string PairingKey::publicKey() const noexcept try
{
	std::string raw(x25519Size, '\0');
	size_t size = raw.size();
	if (!key || EVP_PKEY_get_raw_public_key(key.get(), bytes(raw), &size) != 1 || size != raw.size())
		return {};
	return encodeBase64(raw);
}
catch (...)
{
	return {};
}

std::string PairingKey::derive(const std::string& peerPublicKey, const std::string& digits, bool host) const noexcept try
{
	if (!key || peerPublicKey.size() != (x25519Size * 4 + 2) / 3
			|| digits.size() != pairingDigits || !std::all_of(digits.begin(), digits.end(), isDigit))
		return {};
	const std::string peer = decodeBase64(peerPublicKey);
	std::string local(x25519Size, '\0');
	size_t size = local.size();
	if (peer.size() != x25519Size || EVP_PKEY_get_raw_public_key(key.get(), bytes(local), &size) != 1
			|| size != local.size() || peer == local)
		return {};

	// Reject aliases of X25519 points by requiring the coordinate to be below 2^255 - 19.
	const unsigned char *coordinate = bytes(std::string_view(peer));
	if (coordinate[31] > 0x7f || (coordinate[31] == 0x7f && coordinate[0] >= 0xed
			&& std::all_of(coordinate + 1, coordinate + 31, [](unsigned char byte) { return byte == 0xff; })))
		return {};
	decltype(key) peerKey(EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, coordinate, peer.size()), EVP_PKEY_free);
	KeyContext context(EVP_PKEY_CTX_new(key.get(), nullptr), EVP_PKEY_CTX_free);
	if (!peerKey || !context || EVP_PKEY_derive_init(context.get()) != 1
			|| EVP_PKEY_derive_set_peer(context.get(), peerKey.get()) != 1)
		return {};

	// Fixed-width fields keep the transcript unambiguous. Host order is shared by both peers.
	std::string transcript(pairingDomain);
	transcript.resize(pairingDomain.size() + x25519Size);
	transcript += host ? local : peer;
	transcript += host ? peer : local;
	transcript += digits;
	unsigned char *secret = bytes(transcript) + pairingDomain.size();
	size = x25519Size;
	constexpr X25519Bytes zero{};
	Hash hash;
	const bool success = EVP_PKEY_derive(context.get(), secret, &size) == 1
			&& size == x25519Size && CRYPTO_memcmp(secret, zero.data(), zero.size()) != 0
			&& EVP_Digest(transcript.data(), transcript.size(), hash.data(), nullptr, EVP_sha256(), nullptr) == 1;
	OPENSSL_cleanse(secret, x25519Size);
	if (!success)
		return {};
	const std::string encoded = encodeBase64(std::string_view(reinterpret_cast<const char *>(hash.data()), secretSize));
	return encoded.empty() ? std::string() : std::string(codePrefix) + encoded;
}
catch (...)
{
	return {};
}

std::string mailbox(const std::string& code, const std::string& context) noexcept try
{
	if (!validContext(context))
		return {};
	const std::string secret = codeSecret(code);
	Hash address;
	if (secret.empty() || !hmac(secret, std::string(mailboxDomain) + context, address))
		return {};
	return hex(address);
}
catch (...)
{
	return {};
}

std::string seal(const std::string& code, const std::string& context, const std::string& plain) noexcept try
{
	if (!validContext(context) || plain.empty() || plain.size() > maxPlainSize)
		return {};
	const std::string secret = codeSecret(code);
	Hash key;
	if (secret.empty() || !hmac(secret, encryptionKeyDomain, key))
		return {};

	std::string compressed(maxCompressedSize, '\0');
	uLongf compressedSize = static_cast<uLongf>(compressed.size());
	if (compress2(bytes(compressed), &compressedSize, bytes(plain), static_cast<uLong>(plain.size()), Z_DEFAULT_COMPRESSION) != Z_OK)
		return {};

	// The envelope is nonce || ciphertext || tag. GCM uses a 96-bit nonce and
	// preserves the compressed length. Leave room for EVP's block output buffer.
	std::string envelope(nonceSize + compressedSize + tagSize + EVP_MAX_BLOCK_LENGTH, '\0');
	unsigned char *output = bytes(envelope);
	if (RAND_bytes(output, nonceSize) != 1)
		return {};
	const std::string aad = std::string(sdpDomain) + context;
	Cipher cipher(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
	int size = 0;
	int cipherSize = 0;
	int finalSize = 0;
	if (!cipher || EVP_EncryptInit_ex(cipher.get(), EVP_aes_256_gcm(), nullptr, key.data(), output) != 1
			|| EVP_EncryptUpdate(cipher.get(), nullptr, &size, bytes(aad), static_cast<int>(aad.size())) != 1
			|| EVP_EncryptUpdate(cipher.get(), output + nonceSize, &cipherSize, bytes(compressed), static_cast<int>(compressedSize)) != 1
			|| EVP_EncryptFinal_ex(cipher.get(), output + nonceSize + cipherSize, &finalSize) != 1
			|| cipherSize + finalSize != static_cast<int>(compressedSize)
			|| EVP_CIPHER_CTX_ctrl(cipher.get(), EVP_CTRL_GCM_GET_TAG, tagSize, output + nonceSize + compressedSize) != 1)
		return {};
	envelope.resize(nonceSize + compressedSize + tagSize);
	return encodeBase64(envelope);
}
catch (...)
{
	return {};
}

std::string open(const std::string& code, const std::string& context, const std::string& sealed) noexcept try
{
	if (!validContext(context) || sealed.size() > maxSealedSize)
		return {};
	const std::string secret = codeSecret(code);
	Hash key;
	if (secret.empty() || !hmac(secret, encryptionKeyDomain, key))
		return {};
	std::string envelope = decodeBase64(sealed);
	if (envelope.size() <= nonceSize + tagSize)
		return {};
	const auto cipherSize = static_cast<int>(envelope.size() - nonceSize - tagSize);
	unsigned char *input = bytes(envelope);
	const std::string aad = std::string(sdpDomain) + context;
	std::string compressed(cipherSize + EVP_MAX_BLOCK_LENGTH, '\0');
	unsigned char *output = bytes(compressed);
	Cipher cipher(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
	int size = 0;
	int compressedSize = 0;
	int finalSize = 0;
	if (!cipher || EVP_DecryptInit_ex(cipher.get(), EVP_aes_256_gcm(), nullptr, key.data(), input) != 1
			|| EVP_DecryptUpdate(cipher.get(), nullptr, &size, bytes(aad), static_cast<int>(aad.size())) != 1
			|| EVP_DecryptUpdate(cipher.get(), output, &compressedSize, input + nonceSize, cipherSize) != 1
			|| EVP_CIPHER_CTX_ctrl(cipher.get(), EVP_CTRL_GCM_SET_TAG, tagSize, input + nonceSize + cipherSize) != 1
			|| EVP_DecryptFinal_ex(cipher.get(), output + compressedSize, &finalSize) != 1
			|| compressedSize + finalSize != cipherSize)
		return {};

	// Authenticate before inflating. Reject oversized output and trailing input.
	std::string plain(maxPlainSize, '\0');
	z_stream stream{};
	stream.next_in = output;
	stream.avail_in = cipherSize;
	stream.next_out = bytes(plain);
	stream.avail_out = static_cast<uInt>(plain.size());
	if (inflateInit(&stream) != Z_OK)
		return {};
	const bool complete = inflate(&stream, Z_FINISH) == Z_STREAM_END && stream.avail_in == 0;
	const auto plainSize = stream.total_out;
	inflateEnd(&stream);
	if (!complete)
		return {};
	plain.resize(plainSize);
	return plain;
}
catch (...)
{
	return {};
}

std::string digest(const std::string& value) noexcept try
{
	Hash hash;
	if (EVP_Digest(value.data(), value.size(), hash.data(), nullptr, EVP_sha256(), nullptr) != 1)
		return {};
	return hex(hash);
}
catch (...)
{
	return {};
}
}
