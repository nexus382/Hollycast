// Portions Copyright 2026 The Hollycast Authors

#include "gtest/gtest.h"
#include "types.h"
#include "cfg/ini.h"
#include "cfg/cfg.h"
#include "cheats.h"
#include "emulator.h"
#include "reios/reios.h"
#include "hw/sh4/sh4_mem.h"

class CheatManagerTest : public ::testing::Test {
protected:
	void SetUp() override
	{
		if (!addrspace::reserve())
			die("addrspace::reserve failed");
		emu.init();
	}
};

TEST_F(CheatManagerTest, BootFeatureAvailability)
{
	const ip_meta_t saved = ip_meta;
	CheatManager mgr;
	memcpy(ip_meta.area_symbols, "  E     ", 8);
	memcpy(ip_meta.product_version, "V1.009", 6);
	mgr.reset("MK-5102250");
	EXPECT_EQ("Widescreen: NATIVE + PATCH\n60 FPS: NO", mgr.availabilityMessage());

	memcpy(ip_meta.product_version, "V1.050", 6);
	mgr.reset("MK-5114950");
	EXPECT_EQ("Widescreen: NATIVE\n60 FPS: PATCH", mgr.availabilityMessage());
	memcpy(ip_meta.product_version, "V1.000", 6);
	mgr.reset("MK-5114950");
	EXPECT_EQ("Widescreen: NATIVE\n60 FPS: NO", mgr.availabilityMessage());

	memcpy(ip_meta.area_symbols, " U      ", 8);
	mgr.reset("MK-51000");
	EXPECT_NE(std::string::npos, mgr.availabilityMessage().find("60 FPS: NO"));
	mgr.reset("MK-51117");
	EXPECT_EQ("Widescreen: PATCH\n60 FPS: NATIVE", mgr.availabilityMessage());
	mgr.reset("MK-57020");
	EXPECT_EQ("Widescreen: NATIVE\n60 FPS: NO", mgr.availabilityMessage());
	mgr.reset("T1404N");
	EXPECT_EQ("Widescreen: NATIVE\n60 FPS: NATIVE", mgr.availabilityMessage());

	memcpy(ip_meta.area_symbols, "J       ", 8);
	mgr.reset("T38706M");
	EXPECT_EQ("Widescreen: NO\n60 FPS: NATIVE", mgr.availabilityMessage());
	memcpy(ip_meta.area_symbols, "  E     ", 8);
	mgr.reset("T38706M");
	EXPECT_EQ("Widescreen: NO\n60 FPS: NO", mgr.availabilityMessage());
	mgr.reset("T40210D 50");
	EXPECT_EQ("Widescreen: NATIVE + PATCH\n60 FPS: NO", mgr.availabilityMessage());
	ip_meta = saved;
}

TEST_F(CheatManagerTest, TestLoad)
{
	FILE *fp = fopen("test.cht", "w");
	const char *s = R"(
cheat0_address = "1234"
cheat0_address_bit_position = "0"
cheat0_big_endian = "false"
cheat0_cheat_type = "1"
cheat0_code = ""
cheat0_desc = "widescreen"
cheat0_dest_address = "7890"
cheat0_enable = "false"
cheat0_handler = "1"
cheat0_memory_search_size = "5"
cheat0_repeat_add_to_address = "4"
cheat0_repeat_add_to_value = "16"
cheat0_repeat_count = "3"
cheat0_value = "5678"
cheats = "1"
)";
	fputs(s, fp);
	fclose(fp);

	CheatManager mgr;
	mgr.reset("TESTGAME");
	mgr.loadCheatFile("test.cht");
	ASSERT_EQ(1, (int)mgr.cheatCount());
	ASSERT_EQ("widescreen", mgr.cheatDescription(0));
	ASSERT_FALSE(mgr.cheatEnabled(0));
	mgr.enableCheat(0, true);
	ASSERT_TRUE(mgr.cheatEnabled(0));
	mgr.enableCheat(0, false);
	ASSERT_FALSE(mgr.cheatEnabled(0));

	ASSERT_EQ(1234u, mgr.cheats[0].address);
	ASSERT_EQ(5678u, mgr.cheats[0].value);
	ASSERT_EQ(Cheat::Type::setValue, mgr.cheats[0].type);
	ASSERT_EQ(32u, mgr.cheats[0].size);
	ASSERT_EQ(3u, mgr.cheats[0].repeatCount);
	ASSERT_EQ(4u, mgr.cheats[0].repeatAddressIncrement);
	ASSERT_EQ(16u, mgr.cheats[0].repeatValueIncrement);
	ASSERT_EQ(7890u, mgr.cheats[0].destAddress);
}

TEST_F(CheatManagerTest, TestGameShark)
{
	CheatManager mgr;
	mgr.reset("TESTGS1");
	mgr.addGameSharkCheat("cheat1", "00123456 deadc0d3");
	ASSERT_EQ("cheat1", mgr.cheats[0].description);
	ASSERT_EQ(Cheat::Type::setValue, mgr.cheats[0].type);
	ASSERT_EQ(0x123456u, mgr.cheats[0].address);
	ASSERT_EQ(0xdeadc0d3u, mgr.cheats[0].value);
	ASSERT_EQ(8u, mgr.cheats[0].size);
	ASSERT_EQ(1u, mgr.cheats[0].repeatCount);

	mgr.reset("TESTGS2");
	mgr.addGameSharkCheat("cheat2", " 01222222\ndeadc0d3 ");
	ASSERT_EQ(Cheat::Type::setValue, mgr.cheats[0].type);
	ASSERT_EQ(0x222222u, mgr.cheats[0].address);
	ASSERT_EQ(0xdeadc0d3u, mgr.cheats[0].value);
	ASSERT_EQ(16u, mgr.cheats[0].size);
	ASSERT_EQ(1u, mgr.cheats[0].repeatCount);

	mgr.reset("TESTGS3");
	mgr.addGameSharkCheat("cheat3", "\n02333333 \t baadf00d\n");
	ASSERT_EQ(Cheat::Type::setValue, mgr.cheats[0].type);
	ASSERT_EQ(0x333333u, mgr.cheats[0].address);
	ASSERT_EQ(0xbaadf00du, mgr.cheats[0].value);
	ASSERT_EQ(32u, mgr.cheats[0].size);
	ASSERT_EQ(1u, mgr.cheats[0].repeatCount);

	mgr.reset("TESTGS4");
	mgr.addGameSharkCheat("cheat4", "\n03010042 \t 0c444444\n");
	ASSERT_EQ(Cheat::Type::increase, mgr.cheats[0].type);
	ASSERT_EQ(0x444444u, mgr.cheats[0].address);
	ASSERT_EQ(0x42u, mgr.cheats[0].value);
	ASSERT_EQ(8u, mgr.cheats[0].size);
	ASSERT_EQ(1u, mgr.cheats[0].repeatCount);

	mgr.reset("TESTGS5");
	mgr.addGameSharkCheat("cheat5", "\n03041984 \t 0c555555\n");
	ASSERT_EQ(Cheat::Type::decrease, mgr.cheats[0].type);
	ASSERT_EQ(0x555555u, mgr.cheats[0].address);
	ASSERT_EQ(0x1984u, mgr.cheats[0].value);
	ASSERT_EQ(16u, mgr.cheats[0].size);
	ASSERT_EQ(1u, mgr.cheats[0].repeatCount);

	mgr.reset("TESTGS6");
	mgr.addGameSharkCheat("cheat6", "03000003 0c666666 11111111 22222222 33333333");
	ASSERT_EQ(3u, mgr.cheats.size());
	ASSERT_EQ(Cheat::Type::setValue, mgr.cheats[0].type);
	ASSERT_EQ(0x666666u, mgr.cheats[0].address);
	ASSERT_EQ(0x11111111u, mgr.cheats[0].value);
	ASSERT_EQ(32u, mgr.cheats[0].size);
	ASSERT_EQ(1u, mgr.cheats[0].repeatCount);
	ASSERT_EQ(Cheat::Type::setValue, mgr.cheats[1].type);
	ASSERT_EQ(0x66666au, mgr.cheats[1].address);
	ASSERT_EQ(0x22222222u, mgr.cheats[1].value);
	ASSERT_EQ(32u, mgr.cheats[1].size);
	ASSERT_EQ(1u, mgr.cheats[1].repeatCount);
	ASSERT_EQ(Cheat::Type::setValue, mgr.cheats[2].type);
	ASSERT_EQ(0x66666eu, mgr.cheats[2].address);
	ASSERT_EQ(0x33333333u, mgr.cheats[2].value);
	ASSERT_EQ(32u, mgr.cheats[0].size);
	ASSERT_EQ(1u, mgr.cheats[0].repeatCount);

	mgr.reset("TESTGS7");
	mgr.addGameSharkCheat("cheat7", "04aaaaaa 00020002 11111111");
	ASSERT_EQ(Cheat::Type::setValue, mgr.cheats[0].type);
	ASSERT_EQ(0xaaaaaau, mgr.cheats[0].address);
	ASSERT_EQ(0x11111111u, mgr.cheats[0].value);
	ASSERT_EQ(32u, mgr.cheats[0].size);
	ASSERT_EQ(2u, mgr.cheats[0].repeatCount);
	ASSERT_EQ(2u, mgr.cheats[0].repeatAddressIncrement);
	ASSERT_EQ(0u, mgr.cheats[0].repeatValueIncrement);

	mgr.reset("TESTGS8");
	mgr.addGameSharkCheat("cheat8", "05bbbbbb 8ccccccc 00000010");
	ASSERT_EQ(Cheat::Type::copy, mgr.cheats[0].type);
	ASSERT_EQ(0xbbbbbbu, mgr.cheats[0].address);
	ASSERT_EQ(8u, mgr.cheats[0].size);
	ASSERT_EQ(0x10u, mgr.cheats[0].repeatCount);
	ASSERT_EQ(0xccccccu, mgr.cheats[0].destAddress);

	mgr.reset("TESTGS9");
	mgr.addGameSharkCheat("cheat9", "0d123456 0000ffff");
	ASSERT_EQ(Cheat::Type::runNextIfEq, mgr.cheats[0].type);
	ASSERT_EQ(0x123456u, mgr.cheats[0].address);
	ASSERT_EQ(0xffffu, mgr.cheats[0].value);
	ASSERT_EQ(16u, mgr.cheats[0].size);
	ASSERT_EQ(1u, mgr.cheats[0].repeatCount);

	mgr.reset("TESTGS10");
	mgr.addGameSharkCheat("cheat10", "0d654321" "00031984");
	ASSERT_EQ(Cheat::Type::runNextIfGt, mgr.cheats[0].type);
	ASSERT_EQ(0x654321u, mgr.cheats[0].address);
	ASSERT_EQ(0x1984u, mgr.cheats[0].value);
	ASSERT_EQ(16u, mgr.cheats[0].size);
	ASSERT_EQ(1u, mgr.cheats[0].repeatCount);

	mgr.reset("TESTGS11");
	mgr.addGameSharkCheat("cheat11", "0e021111 00123456 02222222 22222222 01111111 00001111");
	ASSERT_EQ(Cheat::Type::runNextIfEq, mgr.cheats[0].type);
	ASSERT_EQ(0x123456u, mgr.cheats[0].address);
	ASSERT_EQ(0x1111u, mgr.cheats[0].value);
	ASSERT_EQ(16u, mgr.cheats[0].size);
	ASSERT_EQ(1u, mgr.cheats[0].repeatCount);
	ASSERT_EQ(Cheat::Type::setValue, mgr.cheats[1].type);
	ASSERT_EQ(0x222222u, mgr.cheats[1].address);
	ASSERT_EQ(0x22222222u, mgr.cheats[1].value);
	ASSERT_EQ(32u, mgr.cheats[1].size);
	ASSERT_EQ(1u, mgr.cheats[1].repeatCount);
	ASSERT_EQ(Cheat::Type::setValue, mgr.cheats[2].type);
	ASSERT_EQ(0x111111u, mgr.cheats[2].address);
	ASSERT_EQ(0x1111u, mgr.cheats[2].value);
	ASSERT_EQ(16u, mgr.cheats[2].size);
	ASSERT_EQ(1u, mgr.cheats[2].repeatCount);
}


TEST_F(CheatManagerTest, TestGameSharkError)
{
	CheatManager mgr;
	EXPECT_THROW(mgr.addGameSharkCheat("error", "00"), FlycastException);
	EXPECT_THROW(mgr.addGameSharkCheat("error", "001234560000000"), FlycastException);
	EXPECT_THROW(mgr.addGameSharkCheat("error", "00 123456 00000000"), FlycastException);

	EXPECT_THROW(mgr.addGameSharkCheat("error", "00123456 "), FlycastException);
	EXPECT_THROW(mgr.addGameSharkCheat("error", " 01123456 "), FlycastException);
	EXPECT_THROW(mgr.addGameSharkCheat("error", " 02123456 "), FlycastException);
	EXPECT_THROW(mgr.addGameSharkCheat("error", " 03000002 00123456 00000001"), FlycastException);

	EXPECT_THROW(mgr.addGameSharkCheat("error", " 03013456"), FlycastException);
	EXPECT_THROW(mgr.addGameSharkCheat("error", " 03023456"), FlycastException);
	EXPECT_THROW(mgr.addGameSharkCheat("error", " 03033456"), FlycastException);
	EXPECT_THROW(mgr.addGameSharkCheat("error", " 03043456"), FlycastException);
	EXPECT_THROW(mgr.addGameSharkCheat("error", " 03050000 8c123456"), FlycastException);
	EXPECT_THROW(mgr.addGameSharkCheat("error", " 03060000 8c123456"), FlycastException);

	EXPECT_THROW(mgr.addGameSharkCheat("error", " 04654321 00030004"), FlycastException);
	EXPECT_THROW(mgr.addGameSharkCheat("error", " 05654321 8c111111"), FlycastException);

	EXPECT_THROW(mgr.addGameSharkCheat("error", " 0d0FFFFF"), FlycastException);
	EXPECT_THROW(mgr.addGameSharkCheat("error", " 0e0FFFFF"), FlycastException);
}

TEST_F(CheatManagerTest, TestSave)
{
	CheatManager mgr;
	mgr.reset("TESTSAVE");
	mgr.addGameSharkCheat("cheat1", "00010000 000000d3");
	mgr.addGameSharkCheat("cheat2", "01020000 0000c0d3");
	mgr.addGameSharkCheat("cheat3", "02030000 deadc0d3");
	mgr.addGameSharkCheat("cheat4", "03000004 8c040000 00000001 00000002 00000003 00000004");
	mgr.addGameSharkCheat("cheat5", "030100ff 8c050000");
	mgr.addGameSharkCheat("cheat6", "0304ffff 8c060000");

	mgr.loadCheatFile(config::loadStr("cheats", "TESTSAVE"));
	ASSERT_EQ(Cheat::Type::setValue, mgr.cheats[0].type);
	ASSERT_EQ(0x010000u, mgr.cheats[0].address);
	ASSERT_EQ(0xd3u, mgr.cheats[0].value);
	ASSERT_EQ(8u, mgr.cheats[0].size);
	ASSERT_EQ(1u, mgr.cheats[0].repeatCount);
	ASSERT_EQ(Cheat::Type::setValue, mgr.cheats[1].type);
	ASSERT_EQ(0x020000u, mgr.cheats[1].address);
	ASSERT_EQ(0xc0d3u, mgr.cheats[1].value);
	ASSERT_EQ(16u, mgr.cheats[1].size);
	ASSERT_EQ(Cheat::Type::setValue, mgr.cheats[2].type);
	ASSERT_EQ(0x030000u, mgr.cheats[2].address);
	ASSERT_EQ(0xdeadc0d3u, mgr.cheats[2].value);
	ASSERT_EQ(32u, mgr.cheats[2].size);

	ASSERT_EQ(Cheat::Type::setValue, mgr.cheats[3].type);
	ASSERT_EQ(0x040000u, mgr.cheats[3].address);
	ASSERT_EQ(1u, mgr.cheats[3].value);
	ASSERT_EQ(32u, mgr.cheats[3].size);
	ASSERT_EQ(Cheat::Type::setValue, mgr.cheats[4].type);
	ASSERT_EQ(0x040004u, mgr.cheats[4].address);
	ASSERT_EQ(2u, mgr.cheats[4].value);
	ASSERT_EQ(32u, mgr.cheats[4].size);
	ASSERT_EQ(Cheat::Type::setValue, mgr.cheats[5].type);
	ASSERT_EQ(0x040008u, mgr.cheats[5].address);
	ASSERT_EQ(3u, mgr.cheats[5].value);
	ASSERT_EQ(32u, mgr.cheats[5].size);
	ASSERT_EQ(Cheat::Type::setValue, mgr.cheats[6].type);
	ASSERT_EQ(0x04000cu, mgr.cheats[6].address);
	ASSERT_EQ(4u, mgr.cheats[6].value);
	ASSERT_EQ(32u, mgr.cheats[6].size);

	ASSERT_EQ(Cheat::Type::increase, mgr.cheats[7].type);
	ASSERT_EQ(0x050000u, mgr.cheats[7].address);
	ASSERT_EQ(0xffu, mgr.cheats[7].value);
	ASSERT_EQ(8u, mgr.cheats[7].size);
	ASSERT_EQ(Cheat::Type::decrease, mgr.cheats[8].type);
	ASSERT_EQ(0x060000u, mgr.cheats[8].address);
	ASSERT_EQ(0xffffu, mgr.cheats[8].value);
	ASSERT_EQ(16u, mgr.cheats[8].size);
}

TEST_F(CheatManagerTest, TestSubBytePatch)
{
	FILE *fp = fopen("test.cht", "w");
	const char *s = R"(
cheat0_address = "0x10000"
cheat0_address_bit_position = "0xF0"
cheat0_big_endian = "false"
cheat0_cheat_type = "1"
cheat0_desc = "patch 4 MSB bits"
cheat0_handler = "1"
cheat0_memory_search_size = "2"
cheat0_repeat_count = "1"
cheat0_value = "0xCF"
cheat1_address = "0x10001"
cheat1_address_bit_position = "0x03"
cheat1_big_endian = "false"
cheat1_cheat_type = "1"
cheat1_desc = "patch 2 LSB bits"
cheat1_handler = "1"
cheat1_memory_search_size = "1"
cheat1_repeat_count = "1"
cheat1_value = "0xFE"
cheats = "2"
)";
	fputs(s, fp);
	fclose(fp);

	CheatManager mgr;
	mgr.reset("TESTSUB8");
	mgr.loadCheatFile("test.cht");
	mem_map_default();
	emu.dc_reset(true);

	mgr.enableCheat(0, true);
	WriteMem8_nommu(0x8c010000, 0xFA);
	mgr.apply();
	ASSERT_EQ(0xCA, ReadMem8_nommu(0x8c010000));
	WriteMem8_nommu(0x8c010000, 0);
	mgr.apply();
	ASSERT_EQ(0xC0, ReadMem8_nommu(0x8c010000));

	mgr.enableCheat(1, true);
	WriteMem8_nommu(0x8c010001, 0xC8);
	mgr.apply();
	ASSERT_EQ(0xCA, ReadMem8_nommu(0x8c010001));
	WriteMem8_nommu(0x8c010001, 0);
	mgr.apply();
	ASSERT_EQ(2, ReadMem8_nommu(0x8c010001));

}

TEST_F(CheatManagerTest, TestInvalidSearchSize)
{
	// memory_search_size selects the access width (1 << n). Values outside the
	// valid range must be rejected at load, not loaded with a wrong width.
	const char *sizes[] = { "-1", "31", "6" };
	const char *gameIds[] = { "TESTSZ_NEG1", "TESTSZ_31", "TESTSZ_6" };
	for (int i = 0; i < 3; i++)
	{
		FILE *fp = fopen("test.cht", "w");
		char buf[2048];
		snprintf(buf, sizeof(buf),
			"cheat0_address = \"0x10000\"\n"
			"cheat0_address_bit_position = \"0\"\n"
			"cheat0_big_endian = \"false\"\n"
			"cheat0_cheat_type = \"1\"\n"
			"cheat0_code = \"\"\n"
			"cheat0_desc = \"bad size\"\n"
			"cheat0_dest_address = \"0x20000\"\n"
			"cheat0_enable = \"false\"\n"
			"cheat0_handler = \"1\"\n"
			"cheat0_memory_search_size = \"%s\"\n"
			"cheat0_repeat_add_to_address = \"0\"\n"
			"cheat0_repeat_add_to_value = \"0\"\n"
			"cheat0_repeat_count = \"1\"\n"
			"cheat0_value = \"0xAB\"\n"
			"cheats = \"1\"\n",
			sizes[i]);
		fputs(buf, fp);
		fclose(fp);

		CheatManager mgr;
		mgr.reset(gameIds[i]);
		mgr.loadCheatFile("test.cht");
		ASSERT_EQ(0, (int)mgr.cheatCount());
	}
}

TEST_F(CheatManagerTest, TestNegativeRepeatCount)
{
	// A negative repeat_count must be rejected at load, not wrapped into a
	// huge valid-looking count.
	FILE *fp = fopen("test.cht", "w");
	const char *s = R"(
cheat0_address = "0x10000"
cheat0_address_bit_position = "0"
cheat0_big_endian = "false"
cheat0_cheat_type = "1"
cheat0_desc = "negative repeat"
cheat0_dest_address = "0x20000"
cheat0_enable = "false"
cheat0_handler = "1"
cheat0_memory_search_size = "5"
cheat0_repeat_add_to_address = "1"
cheat0_repeat_add_to_value = "0"
cheat0_repeat_count = "-1"
cheat0_value = "0xAB"
cheats = "1"
)";
	fputs(s, fp);
	fclose(fp);

	CheatManager mgr;
	mgr.reset("TESTNEGREPEAT");
	mgr.loadCheatFile("test.cht");
	ASSERT_EQ(0, (int)mgr.cheatCount());
}

TEST_F(CheatManagerTest, TestFileEnableLoadsDisabled)
{
	// The file's enable flag must not auto-enable the cheat on load.
	FILE *fp = fopen("test.cht", "w");
	const char *s = R"(
cheat0_address = "0x10000"
cheat0_address_bit_position = "0"
cheat0_big_endian = "false"
cheat0_cheat_type = "1"
cheat0_desc = "enabled in file"
cheat0_dest_address = "0x20000"
cheat0_enable = "true"
cheat0_handler = "1"
cheat0_memory_search_size = "5"
cheat0_repeat_count = "1"
cheat0_value = "0xAB"
cheats = "1"
)";
	fputs(s, fp);
	fclose(fp);

	CheatManager mgr;
	mgr.reset("TESTENABLE");
	mgr.loadCheatFile("test.cht");
	ASSERT_EQ(1, (int)mgr.cheatCount());
	ASSERT_FALSE(mgr.cheatEnabled(0));
}

TEST_F(CheatManagerTest, TestInvalidCheatType)
{
	// An out-of-range cheat_type must be rejected at load.
	FILE *fp = fopen("test.cht", "w");
	const char *s = R"(
cheat0_address = "0x10000"
cheat0_address_bit_position = "0"
cheat0_big_endian = "false"
cheat0_cheat_type = "99"
cheat0_desc = "bad type"
cheat0_dest_address = "0x20000"
cheat0_enable = "false"
cheat0_handler = "1"
cheat0_memory_search_size = "5"
cheat0_repeat_count = "1"
cheat0_value = "0xAB"
cheats = "1"
)";
	fputs(s, fp);
	fclose(fp);

	CheatManager mgr;
	mgr.reset("TESTBADTYPE");
	mgr.loadCheatFile("test.cht");
	ASSERT_EQ(0, (int)mgr.cheatCount());
}

TEST_F(CheatManagerTest, TestSpanPastRamRejected)
{
	// The repeat/copy span runs from the start offset over RAM_SIZE, so a
	// span reaching past RAM_SIZE must not load. RAM offsets with u64 checked
	// arithmetic, no wraparound.
	char buf[2048];
	FILE *fp;

	// Control: a single 32-bit write ending exactly at RAM_SIZE fits and loads.
	fp = fopen("test.cht", "w");
	snprintf(buf, sizeof(buf),
		"cheat0_address = \"%u\"\n"
		"cheat0_address_bit_position = \"0\"\n"
		"cheat0_big_endian = \"false\"\n"
		"cheat0_cheat_type = \"1\"\n"
		"cheat0_desc = \"last slot\"\n"
		"cheat0_dest_address = \"0x20000\"\n"
		"cheat0_enable = \"false\"\n"
		"cheat0_handler = \"1\"\n"
		"cheat0_memory_search_size = \"5\"\n"
		"cheat0_repeat_add_to_address = \"1\"\n"
		"cheat0_repeat_add_to_value = \"0\"\n"
		"cheat0_repeat_count = \"1\"\n"
		"cheat0_value = \"0xAB\"\n"
		"cheats = \"1\"\n",
		RAM_SIZE - 4);
	fputs(buf, fp);
	fclose(fp);

	CheatManager mgr;
	mgr.reset("TESTSPAN_OK");
	mgr.loadCheatFile("test.cht");
	ASSERT_EQ(1, (int)mgr.cheatCount());

	// Repeat: the second write would land at RAM_SIZE, past the end.
	fp = fopen("test.cht", "w");
	snprintf(buf, sizeof(buf),
		"cheat0_address = \"%u\"\n"
		"cheat0_address_bit_position = \"0\"\n"
		"cheat0_big_endian = \"false\"\n"
		"cheat0_cheat_type = \"1\"\n"
		"cheat0_desc = \"repeat past end\"\n"
		"cheat0_dest_address = \"0x20000\"\n"
		"cheat0_enable = \"false\"\n"
		"cheat0_handler = \"1\"\n"
		"cheat0_memory_search_size = \"5\"\n"
		"cheat0_repeat_add_to_address = \"1\"\n"
		"cheat0_repeat_add_to_value = \"0\"\n"
		"cheat0_repeat_count = \"2\"\n"
		"cheat0_value = \"0xAB\"\n"
		"cheats = \"1\"\n",
		RAM_SIZE - 4);
	fputs(buf, fp);
	fclose(fp);

	mgr.reset("TESTSPAN_REPEAT");
	mgr.loadCheatFile("test.cht");
	ASSERT_EQ(0, (int)mgr.cheatCount());

	// Copy: dest_address near the end with a count that runs past it.
	fp = fopen("test.cht", "w");
	snprintf(buf, sizeof(buf),
		"cheat0_address = \"0x100\"\n"
		"cheat0_address_bit_position = \"0\"\n"
		"cheat0_big_endian = \"false\"\n"
		"cheat0_cheat_type = \"8\"\n"
		"cheat0_desc = \"copy past end\"\n"
		"cheat0_dest_address = \"%u\"\n"
		"cheat0_enable = \"false\"\n"
		"cheat0_handler = \"1\"\n"
		"cheat0_memory_search_size = \"3\"\n"
		"cheat0_repeat_add_to_address = \"0\"\n"
		"cheat0_repeat_add_to_value = \"0\"\n"
		"cheat0_repeat_count = \"4\"\n"
		"cheat0_value = \"0xAB\"\n"
		"cheats = \"1\"\n",
		RAM_SIZE - 2);
	fputs(buf, fp);
	fclose(fp);

	mgr.reset("TESTSPAN_COPY");
	mgr.loadCheatFile("test.cht");
	ASSERT_EQ(0, (int)mgr.cheatCount());
}

TEST_F(CheatManagerTest, TestHardcoreBlocksApply)
{
	// A cheat enabled while hardcore is off must not write once hardcore is on.
	FILE *fp = fopen("test.cht", "w");
	const char *s = R"(
cheat0_address = "0x10000"
cheat0_address_bit_position = "0"
cheat0_big_endian = "false"
cheat0_cheat_type = "1"
cheat0_desc = "hardcore probe"
cheat0_dest_address = "0x20000"
cheat0_enable = "false"
cheat0_handler = "1"
cheat0_memory_search_size = "3"
cheat0_repeat_count = "1"
cheat0_value = "0xAB"
cheats = "1"
)";
	fputs(s, fp);
	fclose(fp);

	const bool prevHardcore = settings.raHardcoreMode;
	settings.raHardcoreMode = false;
	CheatManager mgr;
	mgr.reset("TESTHARDCORE");
	mgr.loadCheatFile("test.cht");
	ASSERT_EQ(1, (int)mgr.cheatCount());

	mem_map_default();
	emu.dc_reset(true);

	mgr.enableCheat(0, true);
	WriteMem8_nommu(0x8c010000, 0);
	mgr.apply();
	const u8 wroteWhileOff = ReadMem8_nommu(0x8c010000);

	WriteMem8_nommu(0x8c010000, 0);
	settings.raHardcoreMode = true;
	mgr.apply();
	const u8 wroteWhileOn = ReadMem8_nommu(0x8c010000);

	settings.raHardcoreMode = prevHardcore;

	// Control: apply writes with hardcore off, and must not write with it on.
	ASSERT_EQ(0xAB, wroteWhileOff);
	ASSERT_EQ(0, wroteWhileOn);
}

TEST_F(CheatManagerTest, TestMixedSkipImport)
{
	CheatManager mgr;
	mgr.reset("TESTMIXED");
	// 0-type (8-bit) and 1-type (16-bit) are supported; the 6-type word is
	// well-formed but unsupported, so it is skipped instead of throwing.
	EXPECT_FALSE(mgr.addGameSharkCheat("mixed", "00111111 000000AB 06123456 02222222 0000CDEF"));
	ASSERT_EQ(2, (int)mgr.cheatCount());
	EXPECT_TRUE(mgr.cheatAt(0).incompleteImport);
	EXPECT_TRUE(mgr.cheatAt(1).incompleteImport);
	mgr.loadCheatFile(config::loadStr("cheats", "TESTMIXED"));
	ASSERT_EQ(2, (int)mgr.cheatCount());
	EXPECT_TRUE(mgr.cheatAt(0).incompleteImport);
	EXPECT_TRUE(mgr.cheatAt(1).incompleteImport);
	ASSERT_EQ("mixed", mgr.cheatDescription(0));
	ASSERT_EQ("mixed", mgr.cheatDescription(1));

	const bool prevHardcore = settings.raHardcoreMode;
	settings.raHardcoreMode = false;
	mem_map_default();
	emu.dc_reset(true);
	mgr.enableCheat(0, true);
	mgr.enableCheat(1, true);
	WriteMem8_nommu(0x8C111111, 0);
	WriteMem16_nommu(0x8C222222, 0);
	mgr.apply();
	ASSERT_EQ(0xAB, ReadMem8_nommu(0x8C111111));
	ASSERT_EQ(0xCDEF, ReadMem16_nommu(0x8C222222));
	settings.raHardcoreMode = prevHardcore;
}

TEST_F(CheatManagerTest, TestMasterCodeImport)
{
	CheatManager mgr;
	mgr.reset("TESTMASTER");
	// 071000XX is a master code: no throw, emits no cheat, and following
	// valid codes still import.
	mgr.addGameSharkCheat("master", "07100005 02123456 DEADBEEF");
	ASSERT_EQ(1, (int)mgr.cheatCount());
	ASSERT_EQ("master", mgr.cheatDescription(0));

	const bool prevHardcore = settings.raHardcoreMode;
	settings.raHardcoreMode = false;
	mem_map_default();
	emu.dc_reset(true);
	mgr.enableCheat(0, true);
	WriteMem32_nommu(0x8C123456, 0);
	mgr.apply();
	ASSERT_EQ(0xDEADBEEF, ReadMem32_nommu(0x8C123456));
	settings.raHardcoreMode = prevHardcore;
}

TEST_F(CheatManagerTest, TestMasterCodeChangesDecryption)
{
	CheatManager mgr;
	mgr.reset("TESTMASTER_ENCRYPTED");
	// Mode eight leaves the payload unrotated and uses seed 1 for the encrypted word.
	mgr.addGameSharkCheat("master", "07100002 10527921 00001234");
	ASSERT_EQ(1u, mgr.cheatCount());
	const Cheat& cheat = mgr.cheatAt(0);
	EXPECT_EQ(Cheat::Type::setValue, cheat.type);
	EXPECT_EQ(16u, cheat.size);
	EXPECT_EQ(0x100000u, cheat.address);
	EXPECT_EQ(0x1234u, cheat.value);
}

TEST_F(CheatManagerTest, TestGlobalGateBlocksWrite)
{
	// 0xC global enable: if the value at the gate address is not the gate
	// value, no other code is applied this frame.
	const bool prevHardcore = settings.raHardcoreMode;
	settings.raHardcoreMode = false;
	CheatManager mgr;
	mgr.reset("TESTGATEC");
	mgr.addGameSharkCheat("gate", "0C100000 DEADBEEF 00120000 000000AB");
	ASSERT_EQ(2, (int)mgr.cheatCount());

	mem_map_default();
	emu.dc_reset(true);
	mgr.enableCheat(0, true);
	mgr.enableCheat(1, true);

	WriteMem32_nommu(0x8C100000, 0);
	WriteMem8_nommu(0x8C120000, 0x11);
	mgr.apply();
	ASSERT_EQ(0x11, ReadMem8_nommu(0x8C120000));

	WriteMem32_nommu(0x8C100000, 0xDEADBEEF);
	WriteMem8_nommu(0x8C120000, 0x11);
	mgr.apply();
	ASSERT_EQ(0xAB, ReadMem8_nommu(0x8C120000));

	settings.raHardcoreMode = prevHardcore;
}

TEST_F(CheatManagerTest, TestWriteOnceLatchesAndRoundTrip)
{
	// 0xF 16-bit write-once: first apply writes, later applies do not
	// rewrite even after RAM changed underneath.
	const bool prevHardcore = settings.raHardcoreMode;
	settings.raHardcoreMode = false;
	CheatManager mgr;
	mgr.reset("TESTWRITEONCE");
	mgr.addGameSharkCheat("once", "0F100000 0000ABCD");
	ASSERT_EQ(1, (int)mgr.cheatCount());

	mem_map_default();
	emu.dc_reset(true);
	mgr.enableCheat(0, true);
	WriteMem16_nommu(0x8C100000, 0);
	mgr.apply();
	ASSERT_EQ(0xABCD, ReadMem16_nommu(0x8C100000));

	WriteMem16_nommu(0x8C100000, 0x1234);
	mgr.apply();
	ASSERT_EQ(0x1234, ReadMem16_nommu(0x8C100000));

	mgr.enableCheat(0, false);
	mgr.enableCheat(0, true);
	mgr.apply();
	ASSERT_EQ(0xABCD, ReadMem16_nommu(0x8C100000));

	// Save+load round-trip preserves the code.
	std::string path = config::loadStr("cheats", "TESTWRITEONCE");
	mgr.saveCheatFile(path);
	CheatManager reloaded;
	reloaded.reset("TESTWRITEONCE2");
	reloaded.loadCheatFile(path);
	ASSERT_EQ(1, (int)reloaded.cheatCount());

	settings.raHardcoreMode = prevHardcore;
}

TEST_F(CheatManagerTest, TestTruncatedGateWriteOnceThrows)
{
	// New 0xC/0xF branches: a gate/write-once line without its value word
	// is truncated and must still throw (existing error tests already
	// cover the 0/1/2/3/4/5/0D/0E forms).
	CheatManager mgr;
	EXPECT_THROW(mgr.addGameSharkCheat("error", "0C123456"), FlycastException);
	EXPECT_THROW(mgr.addGameSharkCheat("error", "0F123456"), FlycastException);
}

TEST_F(CheatManagerTest, TestDelayBlocksThenAllows)
{
	// 0xB delay gates all following non-builtIn codes for its window:
	// the first apply() after the delay code is seen must not write,
	// then the write goes through once the delay has elapsed.
	const bool prevHardcore = settings.raHardcoreMode;
	settings.raHardcoreMode = false;
	CheatManager mgr;
	mgr.reset("TESTDELAY");
	mgr.addGameSharkCheat("delay", "0B000100 00120000 000000AB");
	ASSERT_EQ(2, (int)mgr.cheatCount());

	mem_map_default();
	emu.dc_reset(true);
	mgr.enableCheat(0, true);
	mgr.enableCheat(1, true);
	WriteMem8_nommu(0x8C120000, 0x11);
	WriteMem8_nommu(0x8C000000, 0x5A);
	mgr.apply();
	ASSERT_EQ(0x11, ReadMem8_nommu(0x8C120000));
	bool wrote = false;
	for (int frame = 0; frame < 10 && !wrote; frame++)
	{
		WriteMem8_nommu(0x8C120000, 0x11);
		mgr.apply();
		wrote = ReadMem8_nommu(0x8C120000) == 0xAB;
	}
	ASSERT_TRUE(wrote);
	ASSERT_EQ(0x5A, ReadMem8_nommu(0x8C000000));

	mgr.enableCheat(0, false);
	mgr.enableCheat(0, true);
	WriteMem8_nommu(0x8C120000, 0x11);
	mgr.apply();
	EXPECT_EQ(0x11, ReadMem8_nommu(0x8C120000));

	settings.raHardcoreMode = prevHardcore;
}

TEST_F(CheatManagerTest, TestUnsupportedNibblesSkipped)
{
	// 6/8/9/A have no proven Dreamcast semantics in this build: each word
	// is skipped without throwing and emits no cheat.
	const char *codes[] = { "06123456", "08123456", "09123456", "0a123456" };
	const char *gameIds[] = { "TESTSKIP_6", "TESTSKIP_8", "TESTSKIP_9", "TESTSKIP_A" };
	for (int i = 0; i < 4; i++)
	{
		CheatManager mgr;
		mgr.reset(gameIds[i]);
		mgr.addGameSharkCheat("skip", codes[i]);
		ASSERT_EQ(0, (int)mgr.cheatCount());
	}

	// A supported code after a skipped word still imports.
	CheatManager mgr;
	mgr.reset("TESTSKIP_MIX");
	mgr.addGameSharkCheat("mix", "08123456 02222222 0000CDEF");
	ASSERT_EQ(1, (int)mgr.cheatCount());
}

TEST_F(CheatManagerTest, TestUnsupported03SubcodeSkipped)
{
	// Only 0300..0306 have proven semantics; subcode 7 is well-formed but
	// unsupported, so the single word is skipped without throwing.
	CheatManager mgr;
	mgr.reset("TESTSKIP03");
	mgr.addGameSharkCheat("skip03", "03070042");
	ASSERT_EQ(0, (int)mgr.cheatCount());

	CheatManager mgr2;
	mgr2.reset("TESTSKIP03MIX");
	mgr2.addGameSharkCheat("mix03", "03070042 02222222 0000CDEF");
	ASSERT_EQ(1, (int)mgr2.cheatCount());
}

TEST_F(CheatManagerTest, TestNonProven07And0BFormsSkipped)
{
	// Only 071000XX sets the decrypt mode and only 0B0XXXXX is a proven
	// delay; other 07xxxxxx words and 0B words with a set middle nibble
	// are skipped without throwing.
	CheatManager mgr;
	mgr.reset("TESTSKIP07");
	mgr.addGameSharkCheat("skip07", "07123456");
	ASSERT_EQ(0, (int)mgr.cheatCount());

	CheatManager mgr2;
	mgr2.reset("TESTSKIP0B");
	mgr2.addGameSharkCheat("skip0b", "0B400000");
	ASSERT_EQ(0, (int)mgr2.cheatCount());
}

TEST_F(CheatManagerTest, TestUnsupportedConditionalThrows)
{
	// 0D/0E conditional digits are only 0..3 (Eq/Neq/Lt/Gt); Z >= 4 has
	// no proven meaning and still throws, as in TestGameSharkError.
	CheatManager mgr;
	// 0D: second word >> 16 is Z.
	EXPECT_THROW(mgr.addGameSharkCheat("error", "0D123456 0004FFFF"), FlycastException);
	// 0E: second word >> 24 is Z.
	EXPECT_THROW(mgr.addGameSharkCheat("error", "0E021111 04123456"), FlycastException);
}

TEST_F(CheatManagerTest, TestPlainType4ImportUnchanged)
{
	// Plain codes never take the decrypt branch, so the encryption
	// refactor must leave their import and apply behavior unchanged.
	const bool prevHardcore = settings.raHardcoreMode;
	settings.raHardcoreMode = false;
	CheatManager mgr;
	mgr.reset("TESTPLAIN4");
	mgr.addGameSharkCheat("plain4", "04aaaaaa 00020002 11111111");
	ASSERT_EQ(1, (int)mgr.cheatCount());
	ASSERT_EQ("plain4", mgr.cheatDescription(0));

	mem_map_default();
	emu.dc_reset(true);
	mgr.enableCheat(0, true);
	WriteMem32_nommu(0x8CAAAAAA, 0);
	WriteMem32_nommu(0x8CAAAAB2, 0);
	mgr.apply();
	ASSERT_EQ(0x11111111u, ReadMem32_nommu(0x8CAAAAAA));
	ASSERT_EQ(0x11111111u, ReadMem32_nommu(0x8CAAAAB2));

	settings.raHardcoreMode = prevHardcore;
}

TEST_F(CheatManagerTest, TestNewTypesSaveLoadRoundTrip)
{
	// Save/load must preserve the count for the new enum types:
	// globalGate (9), writeOnce (10), delay (11).
	CheatManager mgr;
	mgr.reset("TESTROUNDTRIP");
	mgr.addGameSharkCheat("gate", "0C100000 DEADBEEF 00120000 000000AB");
	mgr.addGameSharkCheat("once", "0F100001 00000CDE");
	mgr.addGameSharkCheat("delay", "0B000100");
	ASSERT_EQ(4, (int)mgr.cheatCount());

	std::string path = config::loadStr("cheats", "TESTROUNDTRIP");
	mgr.saveCheatFile(path);
	CheatManager reloaded;
	reloaded.reset("TESTROUNDTRIP2");
	reloaded.loadCheatFile(path);
	ASSERT_EQ(4, (int)reloaded.cheatCount());
}

TEST_F(CheatManagerTest, TestSkippedWordDoesNotRedirectCondition)
{
	CheatManager mgr;
	mgr.reset("TESTSKIP_CONDITION");
	mgr.addGameSharkCheat("mixed", "0D100000 00000001 06123456 00120000 000000AB");
	ASSERT_EQ(1u, mgr.cheatCount());
	EXPECT_EQ(Cheat::Type::setValue, mgr.cheatAt(0).type);
	EXPECT_EQ(0x120000u, mgr.cheatAt(0).address);
}

TEST_F(CheatManagerTest, TestConditionRespectsSavedImportBoundary)
{
	CheatManager mgr;
	mgr.reset("TEST_CONDITION_BOUNDARY");
	mgr.addGameSharkCheat("terminal condition", "0D100000 00000001");
	mgr.addGameSharkCheat("other import", "00120000 000000AB");
	mgr.loadCheatFile(config::loadStr("cheats", "TEST_CONDITION_BOUNDARY"));
	ASSERT_EQ(2u, mgr.cheatCount());
	ASSERT_TRUE(mgr.cheatAt(0).groupEnd);

	mem_map_default();
	emu.dc_reset(true);
	mgr.enableCheat(0, true);
	mgr.enableCheat(1, true);
	WriteMem16_nommu(0x8C100000, 0);
	WriteMem8_nommu(0x8C120000, 0);
	mgr.apply();
	EXPECT_EQ(0xAB, ReadMem8_nommu(0x8C120000));
}

TEST_F(CheatManagerTest, TestMalformedFileMarksOnlyAffectedGroupIncomplete)
{
	FILE *fp = fopen("test.cht", "w");
	ASSERT_NE(nullptr, fp);
	fputs(R"(
cheat0_address = "0x100000"
cheat0_cheat_type = "1"
cheat0_group_start = "true"
cheat0_memory_search_size = "3"
cheat1_address = "0x100001"
cheat1_cheat_type = "99"
cheat1_group_end = "true"
cheat2_address = "0x100002"
cheat2_cheat_type = "1"
cheat2_group_start = "true"
cheat2_group_end = "true"
cheat2_memory_search_size = "3"
cheats = "3"
)", fp);
	fclose(fp);

	CheatManager mgr;
	mgr.reset("TEST_FILE_PARTIAL_GROUP");
	mgr.loadCheatFile("test.cht");
	ASSERT_EQ(2u, mgr.cheatCount());
	EXPECT_TRUE(mgr.cheatAt(0).incompleteImport);
	EXPECT_FALSE(mgr.cheatAt(1).incompleteImport);
}

TEST_F(CheatManagerTest, TestAppendPreservesLegacyBoundary)
{
	FILE *fp = fopen("test.cht", "w");
	ASSERT_NE(nullptr, fp);
	fputs(R"(
cheat0_address = "0x100000"
cheat0_cheat_type = "4"
cheat0_desc = "same name"
cheat0_memory_search_size = "4"
cheat0_value = "1"
cheats = "1"
)", fp);
	fclose(fp);

	CheatManager mgr;
	mgr.reset("TEST_FILE_LEGACY_BOUNDARY");
	mgr.loadCheatFile("test.cht");
	ASSERT_TRUE(mgr.addGameSharkCheat("same name", "00120000 000000AB"));
	mgr.loadCheatFile("test.cht");
	ASSERT_EQ(2u, mgr.cheatCount());
	EXPECT_FALSE(mgr.cheatAt(0).groupStart);
	EXPECT_FALSE(mgr.cheatAt(0).groupEnd);
	EXPECT_TRUE(mgr.cheatAt(1).groupStart);
	EXPECT_TRUE(mgr.cheatAt(1).groupEnd);

	mem_map_default();
	emu.dc_reset(true);
	mgr.enableCheat(0, true);
	mgr.enableCheat(1, true);
	WriteMem16_nommu(0x8C100000, 0);
	WriteMem8_nommu(0x8C120000, 0);
	mgr.apply();
	EXPECT_EQ(0xAB, ReadMem8_nommu(0x8C120000));
}

TEST_F(CheatManagerTest, TestInvalidGameSharkSpanRollsBackImport)
{
	CheatManager mgr;
	mgr.reset("TEST_IMPORT_ROLLBACK");
	mgr.addGameSharkCheat("existing", "00100000 00000001");
	EXPECT_THROW(mgr.addGameSharkCheat("invalid", "00120000 000000AB 05120000 8C130000 FFFFFFFF"), FlycastException);
	ASSERT_EQ(1u, mgr.cheatCount());
	EXPECT_EQ("existing", mgr.cheatDescription(0));
}

TEST_F(CheatManagerTest, TestRealWorldSonicAdventureCodes)
{
	// Real encrypted Action Replay codes for Sonic Adventure [US].
	// Source: Ethereal Games, Sonic Adventure Action Replay Codes [US]
	// https://etherealgames.com/sega-dreamcast/s/sonic-adventure/action-replay-codes-us/
	// (codejunkies list via user link).
	// V1.0: D3D8989A 000003E7 (999 rings), 86D39645 00000009 (infinite
	// lives), 274F7B2C 00000101, 49DA07A0 00000101, 7E1DCB6B 00000101,
	// BD4E21C8 00000000, 2087A25F 000000FF.
	// V1.1: 4DDA049D 000003E7, E3E703C0 00000009, 234F3811 00000000,
	// 8D134C2A 000000FF, C473FF81 00000101, E5F700ED 00000101,
	// 255F7B3C 00000101.
	// Each pair is one AR code: encrypted address word + plain value word.
	const char *codes[] = {
		"D3D8989A 000003E7", "86D39645 00000009", "274F7B2C 00000101",
		"49DA07A0 00000101", "7E1DCB6B 00000101", "BD4E21C8 00000000",
		"2087A25F 000000FF", "4DDA049D 000003E7", "E3E703C0 00000009",
		"234F3811 00000000", "8D134C2A 000000FF", "C473FF81 00000101",
		"E5F700ED 00000101", "255F7B3C 00000101" };

	// (1) Each code individually imports without throwing and adds >= 1 cheat.
	CheatManager mgr;
	mgr.reset("TESTSA_IND");
	for (int i = 0; i < 14; i++)
	{
		const size_t before = mgr.cheatCount();
		EXPECT_NO_THROW(mgr.addGameSharkCheat("sonic", codes[i]));
		EXPECT_GE((int)mgr.cheatCount() - (int)before, 1);
	}

	// (2) Decrypted 999-rings code (V1.0) is a sane 16-bit setValue.
	// decryptCode(0xD3D8989A, something=6): seed index 0xD (Seeds[13]),
	// rotations for bits 4|2 give 0x026268F6, XOR seed&0x0FFFFFFF gives
	// 0x01752BE4 (code 1 = 16-bit write, addr 0x752BE4); value 0x3E7 = 999.
	const bool prevHardcore = settings.raHardcoreMode;
	settings.raHardcoreMode = false;
	CheatManager rings;
	rings.reset("TESTSA_RINGS");
	const size_t ringsBase = rings.cheatCount();
	rings.addGameSharkCheat("sonic-999-rings", codes[0]);
	ASSERT_EQ(1, (int)rings.cheatCount() - (int)ringsBase);
	ASSERT_EQ("sonic-999-rings", rings.cheatDescription(ringsBase));
	ASSERT_LT(0x752BE4u, 0x1000000u);

	mem_map_default();
	emu.dc_reset(true);
	rings.enableCheat(ringsBase, true);
	WriteMem16_nommu(0x8C752BE4, 0x0005);
	WriteMem8_nommu(0x8C752BE6, 0x33);
	WriteMem8_nommu(0x8C752BE7, 0x44);
	rings.apply();
	// Exact 999 from 5: setValue (increase would give 1004, decrease wraps).
	ASSERT_EQ(0x03E7, ReadMem16_nommu(0x8C752BE4));
	ASSERT_EQ(0xE7, ReadMem8_nommu(0x8C752BE4));
	ASSERT_EQ(0x03, ReadMem8_nommu(0x8C752BE5));
	// Neighbors untouched: width is exactly 16, in {8, 16, 32}.
	ASSERT_EQ(0x33, ReadMem8_nommu(0x8C752BE6));
	ASSERT_EQ(0x44, ReadMem8_nommu(0x8C752BE7));
	// Rewrites on a later frame: setValue, not 16-bit write-once.
	WriteMem16_nommu(0x8C752BE4, 0x1234);
	rings.apply();
	ASSERT_EQ(0x03E7, ReadMem16_nommu(0x8C752BE4));

	settings.raHardcoreMode = prevHardcore;

	// (3) All 14 codes as ONE combined string import without throwing.
	CheatManager all;
	all.reset("TESTSA_ALL");
	const size_t allBefore = all.cheatCount();
	EXPECT_NO_THROW(all.addGameSharkCheat("sonic-all",
		"D3D8989A 000003E7 86D39645 00000009 274F7B2C 00000101 49DA07A0 00000101 "
		"7E1DCB6B 00000101 BD4E21C8 00000000 2087A25F 000000FF 4DDA049D 000003E7 "
		"E3E703C0 00000009 234F3811 00000000 8D134C2A 000000FF C473FF81 00000101 "
		"E5F700ED 00000101 255F7B3C 00000101"));
	EXPECT_GE((int)all.cheatCount() - (int)allBefore, 14);
}
