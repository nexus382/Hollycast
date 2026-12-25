// Portions Copyright 2026 The Hollycast Authors
#include "network/ggpo_invite.h"
#include "gtest/gtest.h"

#include <random>

namespace
{
namespace invite = ggpo::invite;
constexpr char context[] = "offer:attempt-1";
constexpr char sdp[] = "v=0\r\ns=-\r\na=ice-ufrag:local\r\nm=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\n";
}

TEST(GgpoInviteTest, CodesAndMailboxesUseCanonicalEncoding)
{
	const std::string code = invite::createCode();
	ASSERT_TRUE(invite::validCode(code));
	EXPECT_EQ(26u, code.size());
	EXPECT_EQ("HC3-", code.substr(0, 4));
	const std::string otherCode = invite::createCode();
	ASSERT_TRUE(invite::validCode(otherCode));
	EXPECT_NE(code, otherCode);

	std::string invalid = code;
	invalid.back() = 'B'; // Nonzero base64url padding bits for a 16-byte secret.
	EXPECT_FALSE(invite::validCode(invalid));
	invalid.back() = '.';
	EXPECT_FALSE(invite::validCode(invalid));
	EXPECT_FALSE(invite::validCode(code + "="));
	EXPECT_FALSE(invite::validCode(code.substr(1)));
	EXPECT_TRUE(invite::mailbox(invalid, context).empty());

	const std::string address = invite::mailbox(code, context);
	EXPECT_EQ(64u, address.size());
	EXPECT_EQ(std::string::npos, address.find_first_not_of("0123456789abcdef"));
	EXPECT_EQ(address, invite::mailbox(code, context));
	EXPECT_NE(address, invite::mailbox(code, "offer:attempt-2"));
	EXPECT_NE(address, invite::mailbox(otherCode, context));
	EXPECT_EQ("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
			invite::digest("abc"));
}

TEST(GgpoInviteTest, SealedSdpAuthenticatesTheCodeAndContext)
{
	const std::string code = invite::createCode();
	const std::string otherCode = invite::createCode();
	ASSERT_TRUE(invite::validCode(otherCode));
	const std::string sealed = invite::seal(code, context, sdp);
	ASSERT_FALSE(sealed.empty());
	EXPECT_EQ(std::string::npos, sealed.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"));
	EXPECT_EQ(sdp, invite::open(code, context, sealed));
	EXPECT_TRUE(invite::open(otherCode, context, sealed).empty());
	EXPECT_TRUE(invite::open(code, "answer:attempt-1", sealed).empty());
	EXPECT_TRUE(invite::open(code, "offer:attempt-2", sealed).empty());
	const std::string again = invite::seal(code, context, sdp);
	EXPECT_NE(sealed, again);
	EXPECT_EQ(sdp, invite::open(code, context, again));

	std::string tampered = sealed;
	char& changed = tampered[tampered.size() / 2];
	changed = changed == 'A' ? 'B' : 'A';
	EXPECT_TRUE(invite::open(code, context, tampered).empty());
}

TEST(GgpoInviteTest, PairingCodesPreserveLeadingZeroes)
{
	const std::string generated = invite::createPairingCode();
	ASSERT_EQ(8u, generated.size());
	EXPECT_EQ(std::string::npos, generated.find_first_not_of("0123456789"));
	EXPECT_EQ(generated, invite::normalizePairingCode(generated));
	EXPECT_EQ("00012345", invite::normalizePairingCode("0001- 23 45"));
	for (const char *invalid : { "", "1234567", "123456789", " 12345678", "12345678-",
			"1234\t5678", "1234.5678", "1234a678", "1234567\xc2\xb2" })
		EXPECT_TRUE(invite::normalizePairingCode(invalid).empty());
}

TEST(GgpoInviteTest, PairingDerivesTheSameRoomKeyForBothPeers)
{
	const invite::PairingKey host;
	const invite::PairingKey guest;
	const invite::PairingKey other;
	const std::string hostPublic = host.publicKey();
	const std::string guestPublic = guest.publicKey();
	ASSERT_EQ(43u, hostPublic.size());
	ASSERT_EQ(43u, guestPublic.size());
	EXPECT_NE(hostPublic, guestPublic);
	EXPECT_EQ(std::string::npos, hostPublic.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"));

	const std::string roomKey = host.derive(guestPublic, "00123456", true);
	ASSERT_TRUE(invite::validCode(roomKey));
	EXPECT_EQ(roomKey, guest.derive(hostPublic, "00123456", false));
	const std::string sealed = invite::seal(roomKey, context, sdp);
	ASSERT_FALSE(sealed.empty());
	EXPECT_EQ(sdp, invite::open(guest.derive(hostPublic, "00123456", false), context, sealed));
	EXPECT_TRUE(invite::open(guest.derive(hostPublic, "00123457", false), context, sealed).empty());
	EXPECT_TRUE(invite::open(guest.derive(hostPublic, "00123456", true), context, sealed).empty());
	EXPECT_TRUE(invite::open(guest.derive(other.publicKey(), "00123456", false), context, sealed).empty());
}

TEST(GgpoInviteTest, PairingRejectsInvalidPublicKeysAndDigits)
{
	const invite::PairingKey host;
	const invite::PairingKey guest;
	const std::string guestPublic = guest.publicKey();
	ASSERT_EQ(43u, guestPublic.size());
	std::string invalidPadding = guestPublic;
	invalidPadding.back() = 'B';
	std::string highBit(43, 'A');
	highBit[41] = 'I';
	for (const std::string& invalid : { std::string(), guestPublic.substr(1), guestPublic + "=", host.publicKey(),
			invalidPadding, std::string(43, 'A'), highBit })
		EXPECT_TRUE(host.derive(invalid, "00123456", true).empty());
	for (const char *invalid : { "", "0123456", "000123456", "0012-3456", "0012345a" })
		EXPECT_TRUE(host.derive(guestPublic, invalid, true).empty());
}

TEST(GgpoInviteTest, PayloadAndContextSizesAreBounded)
{
	const std::string code = invite::createCode();
	std::string largeSdp = "v=0\r\ns=";
	largeSdp.resize(16384 - 2, 'x');
	largeSdp += "\r\n";
	const std::string maxContext(256, 'c');
	const std::string sealed = invite::seal(code, maxContext, largeSdp);
	ASSERT_FALSE(sealed.empty());
	EXPECT_LE(sealed.size(), 16384u);
	EXPECT_EQ(largeSdp, invite::open(code, maxContext, sealed));
	EXPECT_TRUE(invite::seal(code, maxContext, largeSdp + "x").empty());
	EXPECT_TRUE(invite::seal(code, context, "").empty());
	EXPECT_TRUE(invite::seal(code, "", sdp).empty());
	EXPECT_TRUE(invite::seal(code, maxContext + "c", sdp).empty());
	EXPECT_TRUE(invite::open(code, maxContext + "c", sealed).empty());
	EXPECT_TRUE(invite::mailbox(code, "").empty());
	EXPECT_TRUE(invite::mailbox(code, maxContext + "c").empty());

	for (const std::string& invalid : { std::string(), std::string("A"), std::string(36, 'A'),
			sealed + "=", sealed + ".", std::string(16385, 'A') })
		EXPECT_TRUE(invite::open(code, maxContext, invalid).empty());

	std::mt19937 random(0);
	for (char& byte : largeSdp)
		byte = static_cast<char>(random() & 0xff);
	EXPECT_TRUE(invite::seal(code, context, largeSdp).empty());
}
