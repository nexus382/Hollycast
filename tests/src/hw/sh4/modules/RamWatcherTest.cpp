// Portions Copyright 2026 The Hollycast Authors
#include "gtest/gtest.h"
#include "emulator.h"
#include "hw/mem/mem_watch.h"

#include <cstdlib>
#if GTEST_HAS_DEATH_TEST && !defined(_WIN32)
#include <csignal>
#include <sys/wait.h>
#endif

class RamWatcherTest : public ::testing::Test
{
protected:
	void SetUp() override
	{
		ASSERT_TRUE(addrspace::reserve());
		emu.init();
		mem_map_default();
		emu.dc_reset(true);
		ready = true;
		config::GGPOEnable = true;
	}

	void TearDown() override
	{
		if (ready)
		{
			memwatch::unprotect();
			memwatch::reset();
		}
		config::GGPOEnable = previousGgpo;
	}

private:
	const bool previousGgpo = config::GGPOEnable;
	bool ready = false;
};

TEST_F(RamWatcherTest, RecognizesRamMirrorsAndRejectsOtherRegions)
{
	const u32 offset = PAGE_SIZE + 4;
	EXPECT_EQ(addrspace::getRamOffset(&mem_b[offset]), offset);
	EXPECT_EQ(addrspace::getRamOffset(&mem_b[RAM_SIZE - 1]), RAM_SIZE - 1);
	EXPECT_EQ(addrspace::getRamOffset(&vram[offset]), u32(-1));
	EXPECT_EQ(addrspace::getRamOffset(&aica::aica_ram[offset]), u32(-1));
	EXPECT_EQ(addrspace::getRamOffset(&offset), u32(-1));
#ifndef __SWITCH__
	if (addrspace::virtmemEnabled())
	{
		auto *first = addrspace::ram_base + 0x0c000000;
		for (u32 mirror = 0; mirror < 0x04000000; mirror += RAM_SIZE)
			EXPECT_EQ(addrspace::getRamOffset(first + mirror + offset), offset);
		EXPECT_EQ(addrspace::getRamOffset(first + 0x04000000), u32(-1));
	}
#endif
}

TEST_F(RamWatcherTest, FirstWritesKeepSeparateRamVramAndAudioSnapshots)
{
	const u32 page = PAGE_SIZE;
	const u32 offset = page + 4;
	mem_b[offset] = 0x12;
	vram[offset] = 0x34;
	aica::aica_ram[offset] = 0x56;
	memwatch::protect();

	ASSERT_TRUE(memwatch::writeAccess(&mem_b[offset]));
	// The interpreter maps guest RAM mirrors to the canonical host mapping.
	addrspace::write8(0xac000000 + RAM_SIZE + offset, 0x78);
	EXPECT_EQ(mem_b[offset], 0x78);
	ASSERT_TRUE(memwatch::writeAccess(&vram[offset]));
	vram[offset] = 0x9a;
	ASSERT_TRUE(memwatch::writeAccess(&aica::aica_ram[offset]));
	aica::aica_ram[offset] = 0xbc;
	u32 unrelated = 0;
	EXPECT_FALSE(memwatch::writeAccess(&unrelated));

	memwatch::PageMap ram, video, audio;
	memwatch::ramWatcher.getPages(ram);
	memwatch::vramWatcher.getPages(video);
	memwatch::aramWatcher.getPages(audio);
	ASSERT_EQ(ram.size(), 1u);
	ASSERT_EQ(video.size(), 1u);
	ASSERT_EQ(audio.size(), 1u);
	ASSERT_EQ(ram.count(page), 1u);
	ASSERT_EQ(video.count(page), 1u);
	ASSERT_EQ(audio.count(page), 1u);
	EXPECT_EQ(ram.at(page).data[4], 0x12);
	EXPECT_EQ(video.at(page).data[4], 0x34);
	EXPECT_EQ(audio.at(page).data[4], 0x56);
}

#if GTEST_HAS_DEATH_TEST && !defined(_WIN32)
TEST_F(RamWatcherTest, ProtectsRamUntilFirstWriteIsHandled)
{
	const u32 offset = PAGE_SIZE + 4;
	// Run the write without the emulator fault handler in a child process so
	// the test can observe the OS page protection itself.
	EXPECT_EXIT({
		std::signal(SIGSEGV, SIG_DFL);
		std::signal(SIGBUS, SIG_DFL);
		memwatch::protect();
		volatile u8& target = mem_b[offset];
		target = 0xa5;
		std::_Exit(0);
	}, [](int status) {
		return WIFSIGNALED(status) && (WTERMSIG(status) == SIGSEGV || WTERMSIG(status) == SIGBUS);
	}, "");
}
#endif
