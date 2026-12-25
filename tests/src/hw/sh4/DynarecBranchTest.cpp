// Copyright 2026 The Hollycast Authors
#include "types.h"
#if FEAT_SHREC == DYNAREC_JIT && HOST_CPU == CPU_ARM64

#include "gtest/gtest.h"
#include "cfg/option.h"
#include "emulator.h"
#include "hw/sh4/sh4_core.h"
#include "hw/sh4/sh4_mem.h"
#include "hw/sh4/sh4_sched.h"
#include "oslib/oslib.h"

namespace
{
class DynarecBranchTest : public ::testing::Test
{
protected:
	static constexpr u32 start = 0x8c010000;
	bool dynarec = config::DynarecEnabled;
	bool ggpo = config::GGPOEnable;
	int stopEvent = -1;

	void SetUp() override
	{
		os_InstallFaultHandler();
		ASSERT_TRUE(addrspace::reserve());
		emu.init();
		config::DynarecEnabled = true;
		config::GGPOEnable = false;
		mem_map_default();
		emu.dc_reset(true);
		stopEvent = sh4_sched_register(0, [](int, int, int, void*) {
			emu.getSh4Executor()->Stop();
			return 0;
		});
	}

	void TearDown() override
	{
		if (stopEvent != -1)
		{
			sh4_sched_unregister(stopEvent);
			emu.dc_reset(true);
		}
		os_UninstallFaultHandler();
		config::DynarecEnabled = dynarec;
		config::GGPOEnable = ggpo;
		setDefaultRoundingMode();
	}

	void program(u32 pc, u16 compare, u16 branch)
	{
		// For delayed branches the slot replaces T *after* the branch
		// decision. Both exits set r3 and spin until the scheduler stops us.
		const u16 instructions[] = {
			compare, u16(branch | 4), u16(branch & 0x400 ? 0x3110 : 0x0009), // cmp/eq r1,r1 or nop
			0xe301, 0xa003, 0x0009, 0x0009, // mov #1,r3; bra done; nop; nop
			0xe302, 0x0009,                 // mov #2,r3; nop
			0xaffe, 0x0009                  // done: bra done; nop
		};
		for (u16 op : instructions)
		{
			addrspace::write16(pc, op);
			pc += 2;
		}
	}
};

TEST_F(DynarecBranchTest, IntegerComparisonsKeepTAndBothLinkedExits)
{
	struct Comparison
	{
		u16 opcode;
		bool (*test)(u32, u32);
	};
	const Comparison comparisons[] = {
		{0x2128, [](u32 a, u32 b) { return (a & b) == 0; }}, // tst
		{0x3120, [](u32 a, u32 b) { return a == b; }},
		{0x3123, [](u32 a, u32 b) { return s32(a) >= s32(b); }},
		{0x3127, [](u32 a, u32 b) { return s32(a) > s32(b); }},
		{0x3122, [](u32 a, u32 b) { return a >= b; }},
		{0x3126, [](u32 a, u32 b) { return a > b; }}
	};
	const u16 branches[] = {0x8900, 0x8b00, 0x8d00, 0x8f00}; // bt, bf, bt/s, bf/s
	u32 pc = start;
	for (auto compare : comparisons)
		for (u16 branch : branches)
		{
			program(pc, compare.opcode, branch);
			pc += 32;
		}

	pc = start;
	auto *cpu = emu.getSh4Executor();
	for (auto compare : comparisons)
		for (u16 branch : branches)
		{
			SCOPED_TRACE(compare.opcode);
			SCOPED_TRACE(branch);
			for (u32 a : {0u, 1u, 2u, ~0u, 0x80000000u, 1u, 0u})
			{
				Sh4cntx.pc = pc;
				Sh4cntx.r[1] = a;
				Sh4cntx.r[2] = 1;
				Sh4cntx.r[3] = 0;
				Sh4cntx.cycle_counter = SH4_TIMESLICE;
				sh4_sched_request(stopEvent, 1);
				cpu->Start();
				cpu->Run();
				const bool t = compare.test(a, 1);
				const bool taken = branch & 0x200 ? !t : t;
				ASSERT_EQ(taken ? 2u : 1u, Sh4cntx.r[3]) << a;
				ASSERT_EQ((branch & 0x400) != 0 || t, Sh4cntx.sr.T != 0);
			}
			pc += 32;
		}
}
} // namespace
#endif
