// Portions Copyright 2026 The Hollycast Authors
#include "gtest/gtest.h"
#include "types.h"
#include "emulator.h"
#include "hw/mem/addrspace.h"
#include "hw/sh4/modules/modules.h"
#include "hw/sh4/sh4_if.h"
#include "hw/sh4/sh4_mmr.h"
#include "hw/sh4/sh4_sched.h"

#include <array>
#include <vector>

class TimerTest : public ::testing::Test {
	void SetUp() override {
		ASSERT_TRUE(addrspace::reserve());
		// The shared emulator owns the timer registrations across hardware tests.
		emu.init();
		emu.dc_reset(true);
	}

protected:
	void tick(int ticks) {
		Sh4cntx.sh4_sched_next -= ticks;
		sh4_sched_tick(ticks);
	}
};

TEST_F(TimerTest, init)
{
	ASSERT_EQ(0xffffffff, tmu.read<u32>(TMU_TCNT0_addr));
	ASSERT_EQ(0xffffffff, tmu.read<u32>(TMU_TCNT1_addr));
	ASSERT_EQ(0xffffffff, tmu.read<u32>(TMU_TCNT2_addr));

	ASSERT_EQ(0xffffffff, tmu.read<u32>(TMU_TCOR0_addr));
	ASSERT_EQ(0xffffffff, tmu.read<u32>(TMU_TCOR1_addr));
	ASSERT_EQ(0xffffffff, tmu.read<u32>(TMU_TCOR2_addr));

	ASSERT_EQ(0, tmu.read<u16>(TMU_TCR0_addr));
	ASSERT_EQ(0, tmu.read<u16>(TMU_TCR1_addr));
	ASSERT_EQ(0, tmu.read<u16>(TMU_TCR2_addr));

	ASSERT_EQ(0, tmu.read<u8>(TMU_TSTR_addr));
}

TEST_F(TimerTest, precision)
{
	tmu.write<u32>(TMU_TCOR0_addr, 1000);
	tmu.write<u32>(TMU_TCNT0_addr, 1000);
	tmu.write<u8>(TMU_TSTR_addr, 1);

	ASSERT_EQ(1000, tmu.read<u32>(TMU_TCOR0_addr));
	ASSERT_EQ(1000, tmu.read<u32>(TMU_TCNT0_addr));
	ASSERT_EQ(1, tmu.read<u8>(TMU_TSTR_addr));
	ASSERT_EQ(0, tmu.read<u16>(TMU_TCR0_addr));

	tick(999 << 4);
	ASSERT_EQ(1, tmu.read<u32>(TMU_TCNT0_addr));
	ASSERT_EQ(0, tmu.read<u16>(TMU_TCR0_addr));

	tick(2 << 4);
	 // underflow flag
	ASSERT_EQ(0x0100, tmu.read<u16>(TMU_TCR0_addr));
	// counter reloaded with TCOR
	ASSERT_EQ(999, tmu.read<u32>(TMU_TCNT0_addr));

	Sh4cntx.cycle_counter -= 1 << 4;
	// current cycle counter taken into account for increased precision
	ASSERT_EQ(998, tmu.read<u32>(TMU_TCNT0_addr));
}

TEST_F(TimerTest, smallTCOR)
{
	for (int i = 0; i < 16; i++)
		tick(0x7fffffff);
	tmu.write<u32>(TMU_TCOR0_addr, 2);
	tmu.write<u32>(TMU_TCNT0_addr, 2);
	tmu.write<u8>(TMU_TSTR_addr, 1);

	tick(5 << 4);
	 // underflow flag
	ASSERT_EQ(0x0100, tmu.read<u16>(TMU_TCR0_addr));
	tmu.write<u16>(TMU_TCR0_addr, 0);
	ASSERT_EQ(0, tmu.read<u32>(TMU_TCNT0_addr));

	tick(1 << 4);
	 // underflow flag
	ASSERT_EQ(0x0100, tmu.read<u16>(TMU_TCR0_addr));
	ASSERT_EQ(1, tmu.read<u32>(TMU_TCNT0_addr));
}

TEST_F(TimerTest, underflow)
{
	tmu.write<u32>(TMU_TCOR0_addr, 100);
	tmu.write<u32>(TMU_TCNT0_addr, 100);
	tmu.write<u8>(TMU_TSTR_addr, 1);

	tick(100 << 4);
	// no underflow yet
	ASSERT_EQ(0, tmu.read<u16>(TMU_TCR0_addr));
	ASSERT_EQ(0, tmu.read<u32>(TMU_TCNT0_addr));

	Sh4cntx.cycle_counter -= 1 << 4;
	// this shouldn't affect the timer
	tmu.write<u8>(TMU_TSTR_addr, tmu.read<u8>(TMU_TSTR_addr));
	// now read to reload the timer
	ASSERT_EQ(99, tmu.read<u32>(TMU_TCNT0_addr));
	// underflow set
	ASSERT_EQ(0x100, tmu.read<u16>(TMU_TCR0_addr));
}

TEST_F(TimerTest, RecurringDeadlinesCompensateForJitterAndHonorCancellation)
{
	struct Trace
	{
		std::vector<std::array<int, 3>> events;
		int first = -1;
	} trace;
	auto callback = [](int tag, int cycles, int jitter, void *ptr) {
		auto& trace = *static_cast<Trace *>(ptr);
		trace.events.push_back({tag, cycles, jitter});
		if (tag == 2 && trace.events.size() == 4)
			sh4_sched_request(trace.first, -1);
		return tag == 1 ? 120 : 130;
	};
	trace.first = sh4_sched_register(1, callback, &trace);
	const int second = sh4_sched_register(2, callback, &trace);
	const u64 start = sh4_sched_now64();
	sh4_sched_request(trace.first, 80);
	sh4_sched_request(second, 80);
	tick(100);
	EXPECT_EQ(100, Sh4cntx.sh4_sched_next);
	tick(115);
	EXPECT_FALSE(sh4_sched_is_scheduled(trace.first));
	EXPECT_EQ(125, Sh4cntx.sh4_sched_next);
	tick(126);
	EXPECT_EQ(start + 341, sh4_sched_now64());
	const std::vector<std::array<int, 3>> expected{
		{1, 80, 20}, {2, 80, 20}, {1, 100, 15}, {2, 110, 5}, {2, 125, 1}
	};
	EXPECT_EQ(expected, trace.events);
	sh4_sched_unregister(second);
	sh4_sched_unregister(trace.first);
}

TEST_F(TimerTest, DeadlineDoesNotDisappearAtTheDisabledSentinel)
{
	sh4_sched_reset(true);
	tick(0x7fffffff);
	tick(0x7fffffff);
	EXPECT_EQ(0xfffffffeull, sh4_sched_now64());
	std::vector<std::array<int, 2>> events;
	int id = sh4_sched_register(0, [](int, int cycles, int jitter, void *ptr) {
		static_cast<decltype(events) *>(ptr)->push_back({cycles, jitter});
		return 20;
	}, &events);
	sh4_sched_request(id, 1);
	EXPECT_TRUE(sh4_sched_is_scheduled(id));
	EXPECT_EQ(2, Sh4cntx.sh4_sched_next);
	tick(3);
	EXPECT_EQ(19, Sh4cntx.sh4_sched_next);
	tick(24);
	EXPECT_EQ(0x100000019ull, sh4_sched_now64());
	const std::vector<std::array<int, 2>> expected{{2, 1}, {19, 5}};
	EXPECT_EQ(expected, events);
	sh4_sched_unregister(id);
}
