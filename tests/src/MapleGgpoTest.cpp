// Portions Copyright 2026 The Hollycast Authors
#include "gtest/gtest.h"
#include "types.h"
#include "hw/mem/addrspace.h"
#include "hw/maple/maple_cfg.h"
#include "hw/maple/maple_devs.h"
#include "emulator.h"
#include "cfg/option.h"
#include "network/ggpo.h"

// Regression coverage for the GGPO session device profile: a netplay session
// must enumerate a standard pad on port B even when the saved configuration
// leaves it empty, and it must never rewrite the saved configuration.
class MapleGgpoTest : public ::testing::Test {
protected:
	void SetUp() override
	{
		if (!addrspace::reserve())
			die("addrspace::reserve failed");
		emu.init();
		emu.dc_reset(true);
	}

	void setTwoPlayerConfig()
	{
		using namespace config;
		MapleMainDevices[0] = MDT_SegaController;
		MapleExpansionDevices[0][0] = MDT_SegaVMU;
		MapleExpansionDevices[0][1] = MDT_SegaVMU;
		MapleMainDevices[1] = MDT_None;
		MapleExpansionDevices[1][0] = MDT_None;
		MapleExpansionDevices[1][1] = MDT_None;
	}
};

TEST_F(MapleGgpoTest, GgpoSessionAssignsControllerToPortB)
{
	config::Settings::instance().reset();
	setTwoPlayerConfig();
	config::GGPOEnable = true;

	mcfg_CreateDevices();
	u8 deviceTypes[MAPLE_PORTS * 6];
	mcfg_GetDeviceTypes(deviceTypes);
	mcfg_DestroyDevices();

	EXPECT_EQ(deviceTypes[0 * 6 + MAPLE_MAIN_DEV_IDX], MDT_SegaController);
	EXPECT_EQ(deviceTypes[1 * 6 + MAPLE_MAIN_DEV_IDX], MDT_SegaController);
	// The upgrade is session-scoped: the saved configuration is untouched.
	EXPECT_EQ((MapleDeviceType)config::MapleMainDevices[1], MDT_None);
}

TEST_F(MapleGgpoTest, PlayOnlineSetsBothRolesAndReleasesOverridesOnUnload)
{
	auto& options = config::Settings::instance();
	options.reset();
	setTwoPlayerConfig();
	config::EnableUPnP = true;
	config::BattleCableEnable = true;
	config::WidescreenGameHacks = true;
	for (bool host : { true, false })
	{
		ggpo::quickSession = { "192.168.1.20", host, true };
		ggpo::quickSession.apply();
		EXPECT_TRUE(config::GGPOEnable.get());
		EXPECT_EQ(config::ActAsServer.get(), host);
		EXPECT_EQ(config::NetworkServer.get(), "192.168.1.20");
		EXPECT_FALSE(config::EnableUPnP.get());
		EXPECT_FALSE(config::BattleCableEnable.get());
		EXPECT_FALSE(config::WidescreenGameHacks.get());
		EXPECT_TRUE(config::GGPOAutoDelay.get());
		EXPECT_EQ(config::GGPOAnalogAxes.get(), 2);
		EXPECT_EQ(config::MapleMainDevices[1].get(), MDT_SegaController);
		EXPECT_EQ(config::MapleExpansionDevices[0][0].get(), MDT_SegaVMU);
		EXPECT_EQ(config::MapleExpansionDevices[0][1].get(), MDT_None);
	}
	emu.unloadGame();
	EXPECT_FALSE(ggpo::quickSession.active());
	options.reset();
	setTwoPlayerConfig();
	ggpo::quickSession.apply();
	EXPECT_FALSE(config::GGPOEnable.get());
	EXPECT_EQ(config::MapleMainDevices[1].get(), MDT_None);
	EXPECT_EQ(config::MapleExpansionDevices[0][1].get(), MDT_SegaVMU);
}

TEST_F(MapleGgpoTest, OfflineSessionKeepsPortBEmpty)
{
	config::Settings::instance().reset();
	setTwoPlayerConfig();
	config::GGPOEnable = false;

	mcfg_CreateDevices();
	u8 deviceTypes[MAPLE_PORTS * 6];
	mcfg_GetDeviceTypes(deviceTypes);
	mcfg_DestroyDevices();

	EXPECT_EQ(deviceTypes[1 * 6 + MAPLE_MAIN_DEV_IDX], MDT_None);
}
