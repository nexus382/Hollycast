// Portions Copyright 2026 The Hollycast Authors
#include "gtest/gtest.h"

#include "emulator.h"
#include "hw/maple/maple_cfg.h"
#include "hw/maple/maple_devs.h"
#include "hw/naomi/naomi_cart.h"
#include "hw/naomi/naomi_roms.h"
#include "input/gamepad_device.h"
#include "input/mapping.h"
#include "network/ggpo_input.h"

#include <array>
#include <cstring>

extern u8 *EEPROM;

namespace {

const Game *findNaomiGame(const char *name)
{
	for (int i = 0; Games[i].name != nullptr; i++)
		if (strcmp(Games[i].name, name) == 0)
			return &Games[i];
	return nullptr;
}

class ExtraButtonsGamepadStub : public GamepadDevice
{
public:
	ExtraButtonsGamepadStub() : GamepadDevice(0, "ExtraButtonsGamepadStub")
	{
		set_maple_port(0);
		input_mapper = getDefaultMapping();
	}

	std::shared_ptr<InputMapping> getDefaultMapping() override
	{
		auto mapping = std::make_shared<InputMapping>();
		mapping->set_button(DC_BTN_9, 90);
		mapping->set_button(DC_BTN_10, 91);
		mapping->set_button(DC_BTN_11, 92);
		mapping->set_button(DC_BTN_12, 93);
		mapping->set_button(DC_BTN_13, 94);
		mapping->set_button(DC_BTN_14, 95);
		mapping->set_axis(DC_BTN_9, 42, true);
		return mapping;
	}
};

// Read JVS digital inputs via Maple MIE transmit (0x17) and receive (0x15).
void checkJvsDigitalInputs(maple_device& mie, u32 pressed, u16 expectedP1, u16 expectedP2)
{
	SCOPED_TRACE(pressed);
	mapleInputState[0].kcode = ~pressed;
	u32 tx[5] {};
	auto *request = reinterpret_cast<u8 *>(tx);
	request[0] = MDC_JVSCommand;
	request[4] = 0x17;
	request[10] = 1;		// node 1 on channel 0
	request[11] = 3;		// payload length
	request[12] = 0x20;	// read digital inputs
	request[13] = 2;		// players
	request[14] = 2;		// bytes per player

	u32 reply[64] {};
	ASSERT_GE(mie.RawDma(tx, sizeof(tx), reply), 4u);
	ASSERT_EQ(reply[0] & 0xff, MDRS_JVSReply);

	u32 rx[3] {};
	request = reinterpret_cast<u8 *>(rx);
	request[0] = MDC_JVSCommand;
	request[4] = 0x15;
	// Skip the Maple and MIE headers (23 bytes) and the 3-byte node header.
	constexpr u32 offset = 23 + 3;
	ASSERT_GE(mie.RawDma(rx, sizeof(rx), reply), offset + 10);
	ASSERT_EQ(reply[0] & 0xff, MDRS_JVSReply);
	const u8 *jvs = reinterpret_cast<const u8 *>(reply) + offset;
	ASSERT_EQ(jvs[0], 0xE0);
	ASSERT_EQ(jvs[3], 1); // JVS status OK
	ASSERT_EQ(jvs[4], 1); // 0x20 report OK
	EXPECT_EQ((u16(jvs[6]) << 8) | jvs[7], expectedP1);
	EXPECT_EQ((u16(jvs[8]) << 8) | jvs[9], expectedP2);
}

class NaomiExtraButtonsTest : public ::testing::Test
{
protected:
	int savedSystem = DC_PLATFORM_DREAMCAST;
	InputDescriptors *savedInputs = nullptr;
	std::string savedGameId;
	bool savedSlave = false;
	int savedDrivingSimSlave = 0;
	u8 *savedEeprom = EEPROM;
	std::array<u32, 4> savedKeys{};
	std::array<MapleInputState, 4> savedState{};

	void SetUp() override
	{
		savedSystem = settings.platform.system;
		savedInputs = NaomiGameInputs;
		savedGameId = settings.content.gameId;
		savedSlave = settings.naomi.slave;
		savedDrivingSimSlave = settings.naomi.drivingSimSlave;

		settings.platform.system = DC_PLATFORM_NAOMI;
		settings.content.gameId.clear();
		settings.naomi.slave = false;
		settings.naomi.drivingSimSlave = 0;
		for (int i = 0; i < 4; i++)
		{
			savedKeys[i] = kcode[i];
			savedState[i] = mapleInputState[i];
			kcode[i] = ~0u;
			mapleInputState[i] = {};
		}
	}

	void TearDown() override
	{
		settings.platform.system = savedSystem;
		NaomiGameInputs = savedInputs;
		settings.content.gameId = savedGameId;
		settings.naomi.slave = savedSlave;
		settings.naomi.drivingSimSlave = savedDrivingSimSlave;
		EEPROM = savedEeprom;
		for (int i = 0; i < 4; i++)
		{
			kcode[i] = savedKeys[i];
			mapleInputState[i] = savedState[i];
		}
	}
};

} // namespace

TEST_F(NaomiExtraButtonsTest, GamepadExtraButtonsUpdateKcode)
{
	ExtraButtonsGamepadStub gamepad;

	const DreamcastKey keys[] = { DC_BTN_9, DC_BTN_10, DC_BTN_11, DC_BTN_12, DC_BTN_13, DC_BTN_14 };
	for (u32 i = 0; i < std::size(keys); i++)
	{
		gamepad.gamepad_btn_input(90 + i, true);
		EXPECT_EQ(kcode[0], ~static_cast<u32>(keys[i]));
		gamepad.gamepad_btn_input(90 + i, false);
		EXPECT_EQ(kcode[0], ~0u);
	}

	// Analog axis mapped to extra digital button
	gamepad.gamepad_axis_input(42, 30000);
	EXPECT_EQ(kcode[0], ~static_cast<u32>(DC_BTN_9));
	gamepad.clearButtonMapping(0, DC_BTN_9);
	EXPECT_EQ(kcode[0], ~0u);
}

TEST_F(NaomiExtraButtonsTest, MushikingCardKeepsLegacyPlayerRouting)
{
	const Game *game = findNaomiGame("mushi2k4");
	ASSERT_NE(game, nullptr);
	ASSERT_NE(game->inputs, nullptr);
	NaomiGameInputs = game->inputs;
	settings.content.gameId = "MUSHIKING";
	auto mie = MIE::Create();
	ASSERT_NE(mie, nullptr);

	// With a P1 action, the cabinet reserves the second port for P1 remaps.
	mapleInputState[1].kcode = ~static_cast<u32>(DC_BTN_A);
	constexpr u16 dispenserReady = NAOMI_START_KEY;
	checkJvsDigitalInputs(*mie, 0, dispenserReady, NAOMI_BTN0_KEY);
	checkJvsDigitalInputs(*mie, DC_BTN_INSERT_CARD, dispenserReady, 0);
	mapleInputState[1].kcode = ~0u;
	checkJvsDigitalInputs(*mie, DC_BTN_X, dispenserReady, NAOMI_BTN0_KEY);
}

TEST_F(NaomiExtraButtonsTest, VonotQmButtonNameAndJvsOutput)
{
	const Game *vonot = findNaomiGame("vonot");
	ASSERT_NE(vonot, nullptr);
	ASSERT_NE(vonot->inputs, nullptr);
	NaomiGameInputs = vonot->inputs;

	EXPECT_STREQ(GetCurrentGameButtonName(DC_BTN_A), "L TRIGGER");
	EXPECT_STREQ(GetCurrentGameButtonName(DC_BTN_B), "L TURBO");
	EXPECT_STREQ(GetCurrentGameButtonName(DC_BTN_C), "R TRIGGER");
	EXPECT_STREQ(GetCurrentGameButtonName(DC_BTN_9), "QM");
	EXPECT_EQ(GetCurrentGameButtonName(DC_BTN_INSERT_CARD), nullptr);

	auto mie = MIE::Create();
	ASSERT_NE(mie, nullptr);
	checkJvsDigitalInputs(*mie, 0, 0, 0);
	checkJvsDigitalInputs(*mie, DC_BTN_9, NAOMI_BTN2_KEY, 0);
	checkJvsDigitalInputs(*mie, DC_BTN_C, 0, NAOMI_BTN0_KEY);
	checkJvsDigitalInputs(*mie, DC_BTN_INSERT_CARD, 0, 0);
}

#ifdef NAOMI_MULTIBOARD
TEST_F(NaomiExtraButtonsTest, DrvsimExtraButtonsAndAlwaysOn)
{
	const Game *drvsim = findNaomiGame("sgdrvsim");
	ASSERT_NE(drvsim, nullptr);
	ASSERT_NE(drvsim->inputs, nullptr);
	NaomiGameInputs = drvsim->inputs;

	EXPECT_STREQ(GetCurrentGameButtonName(DC_BTN_9), "Shift 1");
	EXPECT_STREQ(GetCurrentGameButtonName(DC_BTN_10), "Washer");
	EXPECT_STREQ(GetCurrentGameButtonName(DC_BTN_11), "Hazard");
	EXPECT_STREQ(GetCurrentGameButtonName(DC_BTN_12), "Wiper Lo");
	// Always-on unmappable buttons must not show up on user-mappable controls
	EXPECT_EQ(GetCurrentGameButtonName(DC_BTN_RELOAD), nullptr);
	EXPECT_EQ(GetCurrentGameButtonName(DC_BTN_INSERT_CARD), nullptr);

	auto mie = MIE::Create();
	ASSERT_NE(mie, nullptr);
	constexpr u16 alwaysOn = NAOMI_BTN2_KEY | NAOMI_DOWN_KEY; // BELT and IG-ON
	checkJvsDigitalInputs(*mie, 0, 0, alwaysOn);
	checkJvsDigitalInputs(*mie, DC_BTN_9, 0, alwaysOn | NAOMI_BTN1_KEY);
	checkJvsDigitalInputs(*mie, DC_BTN_10, 0, alwaysOn | NAOMI_UP_KEY);
	checkJvsDigitalInputs(*mie, DC_BTN_11, 0, alwaysOn | NAOMI_RIGHT_KEY);
	checkJvsDigitalInputs(*mie, DC_BTN_12, 0, alwaysOn | NAOMI_START_KEY);
}
#endif

TEST(GgpoInputsTest, ExtraButtonsAndTriggersRoundTrip)
{
	constexpr auto layout = ggpo::ButtonLayout::ExtendedArcade;
	constexpr u32 base = DC_BTN_A | DC_BTN_START | DC_BTN_INSERT_CARD;
	// The first four bytes must be sufficient, even for simultaneous buttons.
	for (u32 extra = 0; extra < 64; ++extra)
	{
		const u32 pressed = base | (extra << 18);
		ggpo::Inputs packet{};
		packet.setButtons(layout, ~pressed, 0x3fff, 0x4000);
		ggpo::Inputs received{};
		std::memcpy(&received, &packet, sizeof(u32));
		u16 left = 0, right = 0;
		EXPECT_EQ(received.getButtons(layout, left, right), ~pressed);
		EXPECT_EQ(left, 0u);
		EXPECT_EQ(right, 0xffffu);
	}
}

TEST(GgpoInputsTest, LegacyArcadeButtonsRemainIndependentOfTriggersAndPeripherals)
{
	constexpr auto layout = ggpo::ButtonLayout::Arcade;
	ggpo::Inputs packet{};
	packet.setButtons(layout, ~static_cast<u32>(DC_BTN_A | DC_BTN_9 | DC_BTN_10), 0x4000, 0);
	u32 wire;
	std::memcpy(&wire, &packet, sizeof(wire));
	EXPECT_EQ(wire, DC_BTN_A | (1u << 18));
	for (u32 auxiliary : { 0x005u, 0xa50u }) // mouse buttons and keyboard modifiers
	{
		packet.auxiliary = auxiliary;
		u16 left = 0, right = 0;
		EXPECT_EQ(packet.getButtons(layout, left, right), ~static_cast<u32>(DC_BTN_A));
		EXPECT_EQ(left, 0xffffu);
		EXPECT_EQ(right, 0u);
	}
}

TEST(GgpoInputsTest, DreamcastAnalogTriggersRemainIndependentOfArcadeButtons)
{
	constexpr auto layout = ggpo::ButtonLayout::Dreamcast;
	ggpo::Inputs packet{};
	packet.setButtons(layout, ~static_cast<u32>(DC_BTN_A | DC_BTN_9 | DC_BTN_14), 0x4312, 0xac00);
	u16 left = 0, right = 0;
	EXPECT_EQ(packet.getButtons(layout, left, right), ~static_cast<u32>(DC_BTN_A));
	EXPECT_EQ(left, 0x4343u);
	EXPECT_EQ(right, 0xacacu);
}
