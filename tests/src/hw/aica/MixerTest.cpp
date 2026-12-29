// Copyright 2026 The Hollycast Authors
#include "gtest/gtest.h"
#include "cfg/option.h"
#include "emulator.h"
#include "hw/aica/aica_if.h"
#include "hw/aica/sgc_if.h"
#include "hw/mem/addrspace.h"
#include "serialize.h"

#include <algorithm>
#include <array>
#include <vector>

namespace
{
class MixerTest : public ::testing::Test
{
protected:
	using Stereo = std::array<s16, 2>;
	const Stereo silence{};
	const bool oldDsp = config::DSPEnabled;

	void SetUp() override
	{
		ASSERT_TRUE(addrspace::reserve());
		emu.init();
		emu.dc_reset(true);
		config::DSPEnabled = false;
		aica::writeAicaReg<u16>(0x2800, 15);
	}

	void TearDown() override
	{
		config::DSPEnabled = oldDsp;
		emu.dc_reset(true);
	}

	Stereo sample()
	{
		Stereo pcm;
		aica::sgc::boardSample(pcm[0], pcm[1]);
		return pcm;
	}

	void play(unsigned voice, s16 value, bool loop)
	{
		const u32 base = voice * 128;
		const u16 address = 0x1000 + voice * 256;
		std::fill_n(reinterpret_cast<s16 *>(&aica::aica_ram[address]), 128, value);
		aica::writeAicaReg<u16>(base + 4, address);
		aica::writeAicaReg<u16>(base + 12, 128);
		aica::writeAicaReg<u16>(base + 16, 31);
		aica::writeAicaReg<u16>(base + 36, 0xf00);
		aica::writeAicaReg<u16>(base + 40, 0x60);
		aica::writeAicaReg<u16>(base, loop ? 0xc200 : 0xc000);
	}

	std::vector<u8> snapshot()
	{
		Serializer measure;
		aica::sgc::serialize(measure);
		std::vector<u8> bytes(measure.size());
		Serializer writer(bytes.data(), bytes.size());
		aica::sgc::serialize(writer);
		return bytes;
	}
};

TEST_F(MixerTest, RestoresHighVoiceAfterMixingSilence)
{
	EXPECT_EQ(silence, sample());
	const auto quiet = snapshot();
	play(63, 1024, true);
	const Stereo tone{1024, 1024};
	EXPECT_EQ(tone, sample());
	const auto playing = snapshot();

	Deserializer quietReader(quiet.data(), quiet.size());
	aica::sgc::deserialize(quietReader);
	EXPECT_EQ(silence, sample());
	Deserializer playingReader(playing.data(), playing.size());
	aica::sgc::deserialize(playingReader);
	EXPECT_EQ(tone, sample());
}

TEST_F(MixerTest, EndingOneStreamDoesNotSkipAnother)
{
	play(63, 1024, true);
	play(0, 512, false);
	const Stereo both{1536, 1536}, remaining{1024, 1024};
	for (int i = 0; i < 128; ++i)
		EXPECT_EQ(both, sample()) << i;
	for (int i = 0; i < 256; ++i)
		EXPECT_EQ(remaining, sample()) << i;
	play(0, 512, false);
	EXPECT_EQ(both, sample());
}

TEST_F(MixerTest, FilterCanBeEnabledAndBypassedWithoutRestartingTheVoice)
{
	const Stereo tone{1024, 1024};
	play(1, 1024, true);
	ASSERT_EQ(tone, sample());
	// With zeroed filter levels the low-pass output stays silent.
	aica::writeAicaReg<u16>(128 + 40, 0x40);
	for (int i = 0; i < 8; ++i)
		EXPECT_EQ(silence, sample());
	aica::writeAicaReg<u16>(128 + 40, 0x60);
	EXPECT_EQ(tone, sample());
}
} // namespace
