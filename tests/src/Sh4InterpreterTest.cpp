/*
	Copyright 2021 flyinghead
	Portions Copyright 2026 The Hollycast Authors

	This file is part of Flycast.

    Flycast is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    Flycast is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Flycast.  If not, see <https://www.gnu.org/licenses/>.
 */
#include "sh4_ops.h"
#include "sh4_test_fenv.h"
#if defined(HOLLYCAST_SH4_MAPPED_AVAILABLE) && !defined(STRICT_MODE)
#include "hw/sh4/interpr/sh4_mapped_registry.h"
#include "hw/sh4/interpr/sh4_opcodes.h"
#endif
#include "cfg/option.h"
#include "debug/assembly_debugger.h"
#include "emulator.h"
#include "hw/sh4/sh4_core.h"
#if defined(HOLLYCAST_JITLESS) && !defined(STRICT_MODE)
#include "hw/sh4/interpr/sh4_integer_groups.h"
#endif
#include "hw/sh4/sh4_interrupts.h"
#include "hw/sh4/sh4_mem.h"
#include "hw/sh4/sh4_mmr.h"
#include "hw/sh4/sh4_sched.h"
#include "imgread/common.h"
#include "reios/gdrom_hle.h"
#include "reios/reios.h"

#include <algorithm>
#include <array>
#include <cfenv>
#include <cstring>
#if defined(__MINGW32__) && HOST_CPU == CPU_X64
#include <xmmintrin.h>
#endif

class Sh4InterpreterTest : public Sh4OpTest {
	ScopedSh4TestFenv hostFenv;
protected:
	void SetUp() override
	{
		if (!addrspace::reserve())
			die("addrspace::reserve failed");
		emu.init();
		mem_map_default();
		emu.dc_reset(true);
		ctx = &p_sh4rcb->cntx;
		sh4 = Get_Sh4Interpreter();
		sh4->Init();
	}
	void PrepareOp(u16 op, u16 op2 = 0, u16 op3 = 0) override
	{
		ctx->pc = START_PC;
		addrspace::write16(ctx->pc, op);
		if (op2 != 0)
			addrspace::write16(ctx->pc + 2, op2);
		if (op3 != 0)
			addrspace::write16(ctx->pc + 4, op3);
	}
	void RunOp(int numOp = 1) override
	{
		ctx->pc = START_PC;
		for (int i = 0; i < numOp; i++)
			sh4->Step();
	}
};

TEST_F(Sh4InterpreterTest, MovRmRnTest)
{
	Sh4OpTest::MovRmRnTest();
}
TEST_F(Sh4InterpreterTest, MovImmRnTest)
{
	Sh4OpTest::MovImmRnTest();
}
#if defined(HOLLYCAST_JITLESS) && !defined(STRICT_MODE)
TEST_F(Sh4InterpreterTest, JitlessUsesStockInstructionCosts)
{
	// A stream of adds using the same execution unit cannot dual issue.
	// Check actual guest work and elapsed cycles independently of the timer.
	constexpr u16 addOneToR0 = 0x7001;
	PrepareOp(addOneToR0, addOneToR0, addOneToR0);
	ctx->r[0] = 0;
	const auto initialCycles = ctx->cycle_counter;
	RunOp(3);
	EXPECT_EQ(ctx->r[0], 3u);
	EXPECT_EQ(initialCycles - ctx->cycle_counter, 3);
}
#endif
TEST_F(Sh4InterpreterTest, MovMiscTest)
{
	Sh4OpTest::MovMiscTest();
}
TEST_F(Sh4InterpreterTest, LoadTest)
{
	Sh4OpTest::LoadTest();
}
TEST_F(Sh4InterpreterTest, LoadTest2)
{
	Sh4OpTest::LoadTest2();
}
TEST_F(Sh4InterpreterTest, StoreTest)
{
	Sh4OpTest::StoreTest();
}
TEST_F(Sh4InterpreterTest, StoreTest2)
{
	Sh4OpTest::StoreTest2();
}
TEST_F(Sh4InterpreterTest, ArithmeticTest)
{
	Sh4OpTest::ArithmeticTest();
}
TEST_F(Sh4InterpreterTest, MulDivTest)
{
	Sh4OpTest::MulDivTest();
}
TEST_F(Sh4InterpreterTest, CmpTest)
{
	Sh4OpTest::CmpTest();
}
TEST_F(Sh4InterpreterTest, StatusRegTest)
{
	Sh4OpTest::StatusRegTest();
}
TEST_F(Sh4InterpreterTest, FloatingPointTest)
{
	Sh4OpTest::FloatingPointTest();
}
TEST_F(Sh4InterpreterTest, FmacRoundsTowardZero)
{
	std::fenv_t savedEnv;
	ASSERT_EQ(std::fegetenv(&savedEnv), 0);
#if defined(__MINGW32__) && HOST_CPU == CPU_X64
	const unsigned savedMxcsr = _mm_getcsr();
#endif
	const Sh4Context savedContext = *ctx;
	const u16 savedOpcode = addrspace::read16(START_PC);

	// The test opcode is in P2, which requires privileged mode on instruction fetch.
	ctx->sr.setFull(0x700000F0);
	UpdateSR();
	ctx->fpscr.PR = 0;
	ctx->fpscr.RM = 1;
	ctx->fr_hex(0) = 0x3f19999a;
	ctx->fr_hex(3) = 0x41880000;
	ctx->fr_hex(2) = 0x43fde65b;
	PrepareOp(0xf23e); // Toy Racer: FMAC FR0, FR3, FR2.
	RunOp();
	const u32 capturedResult = ctx->fr_hex(2);

	// Round-to-nearest would give 0x43a7cccd for these operands.
	ctx->fr_hex(3) = 0x3f800000;
	ctx->fr_hex(2) = 0x43a78000;
	RunOp();
	const u32 roundingResult = ctx->fr_hex(2);

	addrspace::write16(START_PC, savedOpcode);
	*ctx = savedContext;
	ctx->restoreHostRoundingMode();
	const int restoreStatus = std::fesetenv(&savedEnv);
#if defined(__MINGW32__) && HOST_CPU == CPU_X64
	_mm_setcsr(savedMxcsr);
#endif
	ASSERT_EQ(restoreStatus, 0);
	ASSERT_EQ(capturedResult, 0x44017ffau);
	ASSERT_EQ(roundingResult, 0x43a7ccccu);
}
TEST_F(Sh4InterpreterTest, DoubleFloatingPointTest)
{
	Sh4OpTest::DoubleFloatingPointTest();
}

TEST_F(Sh4InterpreterTest, ReiosDirectGdromVectorIgnoresMiscSelector)
{
	constexpr u32 primaryGdromHook = 0x8c001006;
	constexpr u32 directGdromHook = 0x8c0010f0;
	constexpr u32 directSelector = 0x50;
	constexpr u32 miscSelector = 0xffffffff;
	auto call = [&](u32 hook, u32 command, u32 selector) {
		ctx->pc = hook + 2;
		ctx->pr = START_PC;
		ctx->r[4] = GDCC_INIT;
		ctx->r[5] = 0;
		ctx->r[6] = selector;
		ctx->r[7] = command;
		reios_trap(ctx, REIOS_OPCODE);
		EXPECT_EQ(ctx->pc, START_PC);
		EXPECT_EQ(ctx->r[6], selector);
		return ctx->r[0];
	};

	gdrom_hle_reset();
	EXPECT_GT(call(directGdromHook, GDROM_REQ_CMD, directSelector), 0u);
	EXPECT_EQ(call(primaryGdromHook, MISC_INIT, miscSelector), GDC_OK);
	EXPECT_EQ(call(primaryGdromHook, GDROM_REQ_CMD, SYSCALL_GDROM), 0u);

	call(directGdromHook, GDROM_INIT_SYSTEM, directSelector);
	EXPECT_GT(call(primaryGdromHook, GDROM_REQ_CMD, SYSCALL_GDROM), 0u);
	gdrom_hle_reset();
}

TEST_F(Sh4InterpreterTest, ReiosStreamDmaChecksRequestAndReportsCompletion)
{
	struct DriveCleanup {
		~DriveCleanup()
		{
			gdrom_hle_reset();
			gdr::termDrive();
		}
	} cleanup;
	ASSERT_TRUE(gdr::initDrive(FLYCAST_TEST_FILES "/test_chds/milcd.chd"));
	gdrom_hle_reset();

	constexpr u32 directGdromHook = 0x8c0010f0;
	constexpr u32 params = 0x8c002000;
	constexpr u32 remaining = 0x8c002020;
	constexpr u32 destination = 0x8c003000;
	// The GD-ROM syscall's request and result buffers are in privileged P1.
	ctx->sr.MD = 1;
	UpdateSR();
	auto call = [&](u32 command, u32 argument, u32 address) {
		ctx->pc = directGdromHook + 2;
		ctx->pr = START_PC;
		ctx->r[4] = argument;
		ctx->r[5] = address;
		ctx->r[6] = 0x50;
		ctx->r[7] = command;
		reios_trap(ctx, REIOS_OPCODE);
		return ctx->r[0];
	};

	u32 firstSector, lastSector;
	ASSERT_TRUE(libGDR_GetTrack(4, firstSector, lastSector));
	std::array<u8, 2048> expected;
	ASSERT_EQ(libGDR_ReadSector(expected.data(), firstSector, 1, expected.size(), true), 1u);
	addrspace::write32(params, firstSector);
	addrspace::write32(params + 4, 1);
	addrspace::write32(params + 8, 0);
	addrspace::write32(params + 12, 0);

	addrspace::write32(remaining, 0xdeadbeef);
	EXPECT_EQ(call(GDROM_CHECK_DMA_TRANS, 1, remaining), static_cast<u32>(GDC_ERR));
	EXPECT_EQ(addrspace::read32(remaining), 0xdeadbeefu);

	const u32 request = call(GDROM_REQ_CMD, GDCC_DMA_READ_REQ, params);
	ASSERT_GT(request, 0u);
	EXPECT_EQ(call(GDROM_CHECK_DMA_TRANS, request, remaining), GDC_BUSY);
	call(GDROM_EXEC_SERVER, 0, 0);
	EXPECT_EQ(call(GDROM_CHECK_DMA_TRANS, request, remaining), GDC_OK);
	EXPECT_EQ(addrspace::read32(remaining), expected.size());

	addrspace::write32(params, destination);
	addrspace::write32(params + 4, expected.size());
	EXPECT_EQ(call(GDROM_REQ_DMA_TRANS, request + 1, params), static_cast<u32>(GDC_ERR));
	EXPECT_EQ(call(GDROM_REQ_DMA_TRANS, request, params), GDC_OK);
	EXPECT_EQ(std::memcmp(GetMemPtr(destination, expected.size()), expected.data(), expected.size()), 0);
	EXPECT_EQ(call(GDROM_CHECK_DMA_TRANS, request, remaining), GDC_OK);
	EXPECT_EQ(addrspace::read32(remaining), 0u);
	EXPECT_EQ(call(GDROM_GET_CMD_STAT, request, params), GDC_COMPLETE);
	EXPECT_EQ(call(GDROM_CHECK_DMA_TRANS, request, remaining), static_cast<u32>(GDC_ERR));
}

TEST_F(Sh4InterpreterTest, PrefWritesStoreQueueToQacrRamDestination)
{
	constexpr u32 queueAddress = 0xe0004020;
	constexpr u32 destination = 0x0c004020;
	constexpr u32 guard = 0xdeadbeef;
	constexpr std::array<u32, 8> payload = {
		0x01234567, 0x89abcdef, 0x13579bdf, 0x2468ace0,
		0x00112233, 0x44556677, 0x8899aabb, 0xccddeeff,
	};
	ctx->sr.setFull(0x700000f0);
	UpdateSR();
	WriteMem32(0xff000038, 3 << 2); // QACR0, area 3 (RAM)
	WriteMem32(0xff00003c, 3 << 2); // QACR1, area 3 (RAM)

	addrspace::write32(destination - 4, guard);
	addrspace::write32(destination + 32, guard);
	for (u32 i = 0; i < payload.size(); ++i)
	{
		addrspace::write32(destination + 4 * i, guard);
		WriteMem32(queueAddress + 4 * i, payload[i]);
		ASSERT_EQ(addrspace::read32(destination + 4 * i), guard);
	}

	ctx->r[2] = queueAddress;
	PrepareOp(0x0283); // pref @r2
	RunOp();

	EXPECT_EQ(ctx->pc, START_PC + 2);
	for (u32 i = 0; i < payload.size(); ++i)
		EXPECT_EQ(addrspace::read32(destination + 4 * i), payload[i]) << i;
	EXPECT_EQ(addrspace::read32(destination - 4), guard);
	EXPECT_EQ(addrspace::read32(destination + 32), guard);
}

TEST_F(Sh4InterpreterTest, DmacManualTransferCopiesWordsAndCompletesChannel)
{
	constexpr u32 source = 0x0c004100;
	constexpr u32 destination = 0x0c004200;
	constexpr u32 registerBase = 0xffa00000;
	constexpr u32 channelControl = 0x5431; // Increment both addresses, auto request, 32-bit, channel enabled
	constexpr u32 transferEnd = 1 << 1;
	constexpr u32 guard = 0xdeadbeef;
	constexpr std::array<u32, 3> payload = { 0x89abcdef, 0x13579bdf, 0x2468ace0 };
	ctx->sr.setFull(0x700000f0);
	UpdateSR();
	addrspace::write32(destination - 4, guard);
	addrspace::write32(destination + 12, guard);
	for (u32 i = 0; i < payload.size(); ++i)
	{
		addrspace::write32(source + 4 * i, payload[i]);
		addrspace::write32(destination + 4 * i, guard);
	}

	WriteMem32(registerBase, source);             // SAR0
	WriteMem32(registerBase + 4, destination);    // DAR0
	WriteMem32(registerBase + 8, payload.size()); // DMATCR0
	WriteMem32(registerBase + 0x40, 1);          // DMAOR.DME
	WriteMem32(registerBase + 12, channelControl);

	for (u32 i = 0; i < payload.size(); ++i)
	{
		EXPECT_EQ(addrspace::read32(destination + 4 * i), payload[i]) << i;
		EXPECT_EQ(addrspace::read32(source + 4 * i), payload[i]) << i;
	}
	EXPECT_EQ(addrspace::read32(destination - 4), guard);
	EXPECT_EQ(addrspace::read32(destination + 12), guard);
	EXPECT_EQ(ReadMem32(registerBase), source + 12);
	EXPECT_EQ(ReadMem32(registerBase + 4), destination + 12);
	EXPECT_EQ(ReadMem32(registerBase + 8), 0u);
	EXPECT_EQ(ReadMem32(registerBase + 12), channelControl | transferEnd);
}

class Sh4InterpreterRunTest : public ::testing::Test {
	ScopedSh4TestFenv hostFenv;
protected:
	static constexpr u32 StartPc = 0xac000000;
	static constexpr u32 VectorBase = StartPc + 0x1000;

	void SetUp() override
	{
		ASSERT_TRUE(addrspace::reserve());
		config::DynarecEnabled = false;
		emu.init();
		mem_map_default();
		emu.dc_reset(true);
		cpu = emu.getSh4Executor();
		Sh4cntx.pc = StartPc;
		Sh4cntx.vbr = VectorBase;
	}

	void TearDown() override
	{
		if (event != -1)
			sh4_sched_unregister(event);
		config::DynarecEnabled = savedDynarecEnabled;
	}

	void RunUntilScheduledStop(bool raiseInterrupt = false, void (*betweenSlices)() = nullptr)
	{
		ticks = 0;
		interruptOnFirstTick = raiseInterrupt;
		firstTickAction = betweenSlices;
		event = sh4_sched_register(0, [](int, int cycles, int jitter, void *arg) {
			auto& test = *static_cast<Sh4InterpreterRunTest*>(arg);
			EXPECT_EQ(cycles, 1);
			EXPECT_EQ(jitter, SH4_TIMESLICE - 1);
			EXPECT_TRUE(test.cpu->IsCpuRunning());
			if (++test.ticks == 1)
			{
				if (test.interruptOnFirstTick)
					SetInterruptPend(sh4_IRL_9);
				if (test.firstTickAction)
					test.firstTickAction();
				if (test.interruptOnFirstTick || test.firstTickAction)
					return SH4_TIMESLICE;
			}
			test.cyclesAtStop = Sh4cntx.cycle_counter;
			test.cpu->Stop();
			return 0;
		}, this);
		sh4_sched_request(event, 1);
		cpu->Start();
		cpu->Run();
		EXPECT_FALSE(cpu->IsCpuRunning());
		EXPECT_FALSE(sh4_sched_is_scheduled(event));
		sh4_sched_unregister(event);
		event = -1;
	}

	int ticks = 0;
	int cyclesAtStop = 0;
	Sh4Executor *cpu = nullptr;

private:
	const bool savedDynarecEnabled = config::DynarecEnabled;
	int event = -1;
	bool interruptOnFirstTick = false;
	void (*firstTickAction)() = nullptr;
};

TEST_F(Sh4InterpreterRunTest, DelayedBranchCompletesBeforeSchedulerStop)
{
	addrspace::write16(StartPc, 0xa001);     // bra StartPc + 6
	addrspace::write16(StartPc + 2, 0xe82a); // mov #42, r8 (delay slot)
	addrspace::write16(StartPc + 4, 0xe800); // mov #0, r8 (skipped)
	addrspace::write16(StartPc + 6, 0xaffe); // bra StartPc + 6
	addrspace::write16(StartPc + 8, 0x0009); // nop
	Sh4cntx.cycle_counter = 1;
	const u64 before = sh4_sched_now64();

	RunUntilScheduledStop();

	EXPECT_EQ(ticks, 1);
	EXPECT_EQ(sh4_sched_now64() - before, SH4_TIMESLICE);
	EXPECT_EQ(Sh4cntx.pc, StartPc + 6);
	EXPECT_EQ(Sh4cntx.r[8], 42u);
}

TEST_F(Sh4InterpreterRunTest, SchedulerInterruptVectorsBetweenInstructions)
{
	addrspace::write16(StartPc, 0xaffe);     // bra StartPc
	addrspace::write16(StartPc + 2, 0xe82a); // mov #42, r8 (delay slot)
	addrspace::write16(VectorBase + 0x600, 0xe92b); // mov #43, r9
	addrspace::write16(VectorBase + 0x602, 0xaffe); // bra to itself
	addrspace::write16(VectorBase + 0x604, 0x0009); // nop
	constexpr u32 initialSr = 0x40000001; // privileged, unblocked, T set
	Sh4cntx.sr.setFull(initialSr);
	UpdateSR();
	Sh4cntx.r[15] = StartPc + 0x2000;
	Sh4cntx.cycle_counter = 1;
	const u64 before = sh4_sched_now64();

	RunUntilScheduledStop(true);
	ResetInterruptPend(sh4_IRL_9);

	EXPECT_EQ(ticks, 2);
	EXPECT_EQ(sh4_sched_now64() - before, 2 * SH4_TIMESLICE);
	EXPECT_EQ(CCN_INTEVT, 0x320u);
	EXPECT_EQ(Sh4cntx.ssr, initialSr);
	EXPECT_EQ(Sh4cntx.spc, StartPc);
	EXPECT_EQ(Sh4cntx.sgr, StartPc + 0x2000);
	EXPECT_EQ(Sh4cntx.sr.BL, 1u);
	EXPECT_EQ(Sh4cntx.pc, VectorBase + 0x602);
	EXPECT_EQ(Sh4cntx.r[8], 42u);
	EXPECT_EQ(Sh4cntx.r[9], 43u);
}

TEST_F(Sh4InterpreterRunTest, DelaySlotFpuExceptionSavesBranchPc)
{
	addrspace::write16(StartPc, 0xa001);     // bra StartPc + 6
	addrspace::write16(StartPc + 2, 0xf010); // fadd fr1, fr0 (FD set)
	addrspace::write16(StartPc + 6, 0xe82a); // mov #42, r8 (must not run)
	addrspace::write16(VectorBase + 0x100, 0xe92b); // mov #43, r9
	addrspace::write16(VectorBase + 0x102, 0xaffe); // bra to itself
	addrspace::write16(VectorBase + 0x104, 0x0009); // nop
	constexpr u32 initialSr = 0x40008000; // privileged, unblocked, FPU disabled
	Sh4cntx.sr.setFull(initialSr);
	UpdateSR();

	RunUntilScheduledStop();

	EXPECT_EQ(ticks, 1);
	EXPECT_EQ(CCN_EXPEVT, 0x820u);
	EXPECT_EQ(Sh4cntx.ssr, initialSr);
	EXPECT_EQ(Sh4cntx.spc, StartPc);
	EXPECT_EQ(Sh4cntx.sr.BL, 1u);
	EXPECT_EQ(Sh4cntx.pc, VectorBase + 0x102);
	EXPECT_EQ(Sh4cntx.r[8], 0u);
	EXPECT_EQ(Sh4cntx.r[9], 43u);
}

#if defined(HOLLYCAST_JITLESS) && !defined(STRICT_MODE)
class Sh4GroupedInterpreterTest : public Sh4InterpreterRunTest {
protected:
	static constexpr u32 Data = StartPc + 0x8000;

	static u16 DYNACALL ScalarFetch(u32 address)
	{
		return addrspace::read16(address);
	}

	struct Result {
		std::array<u32, 16> registers;
		u32 pc;
		u32 sr;
		u32 pr, fpscr, fpul, spc, ssr, expevt;
		u64 mac;
		std::array<u32, 8> bank;
		std::array<u32, 32> floatingBits;
		int cyclesAtStop;
		int ticks;
		unsigned handlerReads;
		bool operator==(const Result&) const = default;
	};

	Result Execute(bool scalar, void (*prepare)(), int sliceCycles = 64,
			void (*betweenSlices)() = nullptr)
	{
		mem_map_default();
		emu.dc_reset(true);
		Sh4cntx.pc = StartPc;
		Sh4cntx.vbr = VectorBase;
		Sh4cntx.cycle_counter = sliceCycles;
		Sh4cntx.r[1] = Data;
		handlerReads = 0;
		prepare();

		// Recompile neither implementation. An equivalent indirect read
		// selects the scalar path through the production fetch fallback.
		const auto fetch = IReadMem16;
		EXPECT_EQ(fetch, &addrspace::read16);
		if (scalar)
			IReadMem16 = &ScalarFetch;
		RunUntilScheduledStop(false, betweenSlices);
		IReadMem16 = fetch;

		Result result{};
		std::copy_n(Sh4cntx.r, result.registers.size(), result.registers.begin());
		result.pc = Sh4cntx.pc;
		result.sr = Sh4cntx.sr.getFull();
		result.pr = Sh4cntx.pr;
		result.fpscr = Sh4cntx.fpscr.full;
		result.fpul = Sh4cntx.fpul;
		result.spc = Sh4cntx.spc;
		result.ssr = Sh4cntx.ssr;
		result.expevt = CCN_EXPEVT;
		result.mac = Sh4cntx.mac.full;
		std::copy_n(Sh4cntx.r_bank, result.bank.size(), result.bank.begin());
		std::memcpy(result.floatingBits.data(), Sh4cntx.fr, 16 * sizeof(u32));
		std::memcpy(result.floatingBits.data() + 16, Sh4cntx.xf, 16 * sizeof(u32));
		result.cyclesAtStop = cyclesAtStop;
		result.ticks = ticks;
		result.handlerReads = handlerReads;
		return result;
	}

	static void WarmUp(u32 destination)
	{
		addrspace::write32(Data, 0);
		for (unsigned i = 0; i < 3; ++i)
			addrspace::write16(StartPc + i * 2, 0x5210); // mov.l @(0,r1),r2
		const u32 branch = StartPc + 6;
		addrspace::write16(branch, 0xa000 | (((destination - branch - 4) >> 1) & 0xfff));
		addrspace::write16(branch + 2, 0x0009);
	}

	template<size_t N>
	static void WriteCode(u32 address, const std::array<u16, N>& opcodes)
	{
		for (u16 opcode : opcodes)
		{
			addrspace::write16(address, opcode);
			address += 2;
		}
	}

	static u8 DYNACALL HandlerRead8(u32)
	{
		++handlerReads;
		return 0xf2;
	}

	static u32 DYNACALL HandlerRead32(u32)
	{
		++handlerReads;
		return 0x12345678;
	}

	static u16 DYNACALL HandlerRead16(u32 address)
	{
		++handlerReads;
		switch (address & 0x00ffffff)
		{
		case 0: return 0xe8fe; // mov #-2,r8
		case 2: return 0xaffe; // bra here
		default: return 0x0009;
		}
	}

	inline static unsigned handlerReads = 0;
};

TEST_F(Sh4GroupedInterpreterTest, EveryEncodingSelectsAnIntentionalScalarOrGroupedHandler)
{
	constexpr u32 pc = StartPc + 0x3000;
	Sh4Context initial = Sh4cntx;
	initial.pc = pc;
	for (unsigned i = 0; i < 16; ++i)
		initial.r[i] = Data + 64 * i;

	auto primeTiming = [](Sh4Cycles& cycles, Sh4Context& context) {
		cycles.init(&context);
		for (int i = 0; i < 3; ++i)
			cycles.executeCycles(0x6002); // Pay startup memory costs on both paths.
		context.cycle_counter = 6;
	};

	for (unsigned raw = 0; raw <= 0xffff; ++raw)
	{
		const auto op = static_cast<u16>(raw);
		ASSERT_NE(OpDesc[op], nullptr) << raw;
		const auto handler = OpPtr[op];
		ASSERT_NE(handler, nullptr) << raw;
		// Use the scalar backend's named handler classes as the decode oracle.
		const bool delayedBranch = handler == OpPtr[0xa000];
		const bool grouped = delayedBranch || handler == OpPtr[0x5000]
				|| handler == OpPtr[0xd000] || handler == OpPtr[0xe000]
				|| handler == OpPtr[0x2008] || handler == OpPtr[0x3002];
		addrspace::write16(pc, op);
		addrspace::write16(pc + 2, delayedBranch ? 0x0009 : 0x0008); // NOP slot or scalar CLRT sentinel.

		Sh4Context actual = initial;
		Sh4Cycles actualTiming;
		primeTiming(actualTiming, actual);
		ASSERT_EQ(executeIntegerGroups(actual, actualTiming), grouped) << raw;

		Sh4Context expected = initial;
		Sh4Cycles referenceTiming;
		primeTiming(referenceTiming, expected);
		if (delayedBranch)
		{
			const int displacement = (op & 0x800) ? static_cast<int>(op & 0xfff) - 4096 : (op & 0xfff);
			expected.pc = pc + 4 + displacement * 2;
			referenceTiming.executeCycles(0x0009);
			referenceTiming.executeCycles(op);
		}
		else if (grouped)
		{
			expected.pc += 2;
			handler(&expected, op);
			referenceTiming.executeCycles(op);
		}
		ASSERT_EQ(actual.pc, expected.pc) << raw;
		ASSERT_EQ(actual.cycle_counter, expected.cycle_counter) << raw;
		ASSERT_EQ(actual.sr.getFull(), expected.sr.getFull()) << raw;
		ASSERT_TRUE(std::equal(std::begin(actual.r), std::end(actual.r), std::begin(expected.r))) << raw;
	}
}

TEST_F(Sh4GroupedInterpreterTest, LoadsTestsAndBothBranchOutcomesMatchScalar)
{
	constexpr u32 code = StartPc + 0x100;
	auto prepare = +[] {
		WarmUp(code);
		addrspace::write32(Data, Data + 0x20);
		addrspace::write8(Data + 0x20, 0x80);
		addrspace::write8(Data + 0x21, 0xf5);
		Sh4cntx.r[9] = 0x80000000;
		Sh4cntx.r[10] = 0x7fffffff;
		// Code and literal are kept apart so no normal execution reads a
		// literal as an instruction. Branch -2 lands on the halt loop.
		constexpr std::array<u16, 20> words = {
			0xd33f, // mov.l @(0x3f,PC),r3; literal at code + 0x100
			0x6430, // mov.b @r3,r4 (signed)
			0xe001, // mov #1,r0
			0x053c, // mov.b @(r0,r3),r5 (signed)
			0xe6f0, // mov #-16,r6
			0x5710, // mov.l @(0,r1),r7
			0x2778, // tst r7,r7 => false
			0x8901, // bt not taken
			0xe811, // mov #17,r8
			0x39a2, // cmp/hs r10,r9 => true, unsigned
			0x8b01, // bf not taken
			0xeb22, // mov #34,r11
			0x2008, // tst r0,r0 => false
			0x8b00, // bf taken to code + 30, skipping the bad move
			0xeb00,
			0x2cc8, // tst r12,r12 => true
			0x8900, // bt taken, skipping the bad move
			0xeb00,
			0xaffe, 0x0009, // bra here; nop
		};
		WriteCode(code, words);
		addrspace::write32(code + 0x100, Data + 0x20);
	};
	const Result scalar = Execute(true, prepare);
	const Result grouped = Execute(false, prepare);
	EXPECT_EQ(grouped, scalar);
	EXPECT_EQ(grouped.registers[3], Data + 0x20);
	EXPECT_EQ(grouped.registers[4], 0xffffff80u);
	EXPECT_EQ(grouped.registers[5], 0xfffffff5u);
	EXPECT_EQ(grouped.registers[6], 0xfffffff0u);
	EXPECT_EQ(grouped.registers[8], 17u);
	EXPECT_EQ(grouped.registers[11], 34u);
	EXPECT_EQ(grouped.pc, code + 36);
}

TEST_F(Sh4GroupedInterpreterTest, BackwardBranchResumesAtFirstUngroupedInstruction)
{
	constexpr u32 loop = StartPc + 0x60;
	constexpr u32 entry = StartPc + 0xa0;
	constexpr u32 end = StartPc + 0xb0;
	auto prepare = +[] {
		WarmUp(entry);
		Sh4cntx.r[5] = 0;
		WriteCode(entry, std::array<u16, 2>{
			0xa000 | (((loop - entry - 4) >> 1) & 0xfff), 0x0009
		});
		WriteCode(loop, std::array<u16, 4>{
			0xe708, // MOV #8,r7 can run in the integer group.
			0x7503, // ADD #3,r5 must run exactly once on exit.
			0xa000 | (((end - (loop + 4) - 4) >> 1) & 0xfff), 0x0009
		});
		WriteCode(end, std::array<u16, 2>{0xaffe, 0x0009});
	};
	for (int budget : {1, 7, 12, 17, 23, 64})
	{
		SCOPED_TRACE(budget);
		const Result scalar = Execute(true, prepare, budget);
		const Result mapped = Execute(false, prepare, budget);
		EXPECT_EQ(mapped, scalar);
		if (budget == 64)
		{
			EXPECT_EQ(mapped.registers[5], 3u);
			EXPECT_EQ(mapped.registers[7], 8u);
		}
	}
}

TEST_F(Sh4GroupedInterpreterTest, HandlerLoadsAndPageCrossingMatchScalar)
{
	constexpr u32 code = StartPc + 0xffc;
	constexpr u32 handler = 0x07000000;
	auto prepare = +[] {
		WarmUp(code);
		const auto id = addrspace::registerHandler(
				&HandlerRead8, nullptr, &HandlerRead32, nullptr, nullptr, nullptr);
		addrspace::mapHandler(id, handler >> 24, handler >> 24);
		Sh4cntx.r[7] = handler;
		Sh4cntx.r[12] = Data;
		addrspace::write32(Data, handler);
		WriteCode(code, std::array<u16, 7>{
			0x53c0, // mov.l @(0,r12),r3, last instruction pair on the first page
			0x6430, // mov.b @r3,r4, handler fallback
			0x5670, // mov.l @(0,r7),r6, handler fallback on the next page
			0xe000, // mov #0,r0
			0x057c, // mov.b @(r0,r7),r5, handler fallback after MOV
			0xaffe, 0x0009,
		});
	};
	const Result scalar = Execute(true, prepare);
	const Result grouped = Execute(false, prepare);
	EXPECT_EQ(grouped, scalar);
	EXPECT_EQ(grouped.handlerReads, 3u);
	EXPECT_EQ(grouped.registers[4], 0xfffffff2u);
	EXPECT_EQ(grouped.registers[5], 0xfffffff2u);
	EXPECT_EQ(grouped.registers[6], 0x12345678u);
	EXPECT_EQ(grouped.pc, code + 10);
}

TEST_F(Sh4GroupedInterpreterTest, InstructionHandlerHasNoSpeculativeReads)
{
	constexpr u32 handler = 0x07000000;
	auto prepare = +[] {
		const auto id = addrspace::registerHandler(
				nullptr, &HandlerRead16, nullptr, nullptr, nullptr, nullptr);
		addrspace::mapHandler(id, handler >> 24, handler >> 24);
		Sh4cntx.r[7] = handler;
		WriteCode(StartPc, std::array<u16, 5>{0x5210, 0x5210, 0x5210, 0x472b, 0x0009});
	};
	const Result scalar = Execute(true, prepare);
	const Result grouped = Execute(false, prepare);
	EXPECT_EQ(grouped, scalar);
	EXPECT_GT(grouped.handlerReads, 4u);
	EXPECT_EQ(grouped.registers[8], 0xfffffffeu);
	EXPECT_EQ(grouped.pc, handler + 2);
}

TEST_F(Sh4GroupedInterpreterTest, GroupsRespectNearCutoffCycleBudgets)
{
	constexpr u32 code = StartPc + 0x100;
	auto prepare = +[] {
		WarmUp(code);
		addrspace::write32(Data, Data + 0x20);
		addrspace::write8(Data + 0x21, 0x90);
		WriteCode(code, std::array<u16, 9>{
			0x5710, 0x2778, 0x89ff, // load, TST and BT
			0xe001, 0x052c,         // MOV immediate, indexed byte load
			0x3252, 0x8bff,         // CMP/HS and BF
			0xaffe, 0x0009,
		});
	};
	// Sweep budgets before and after the warm-up and the grouped/scalar
	// handoff. Compare the exact PC and residual issue cycles at the tick.
	for (int budget = 7; budget <= 22; ++budget)
	{
		SCOPED_TRACE(budget);
		EXPECT_EQ(Execute(false, prepare, budget), Execute(true, prepare, budget));
	}
}

TEST_F(Sh4GroupedInterpreterTest, WarmedInterpreterHonorsDelaySlotBreakpoint)
{
	constexpr u32 code = StartPc + 0x100;
	WarmUp(code);
	WriteCode(code, std::array<u16, 4>{0xe308, 0xaffe, 0x0009, 0x0009});
	Sh4cntx.r[1] = Data;
	for (int i = 0; i < 3; ++i)
		cpu->Step(); // Pay the three initial load penalties before debugger use.
	ASSERT_EQ(Sh4cntx.pc, StartPc + 6);

	struct ResetDebugger {
		~ResetDebugger() { assembly_debugger::reset(); }
	} resetDebugger;
	// The executor is stopped and initialized without loading a game.
	assembly_debugger::enabled.store(true, std::memory_order_relaxed);
	ASSERT_TRUE(assembly_debugger::setBreakpoint(code + 4, true));
	const int stop = sh4_sched_register(0, [](int, int, int, void *arg) {
		static_cast<Sh4Executor*>(arg)->Stop();
		return 0;
	}, cpu);
	sh4_sched_request(stop, 1);
	cpu->Start();
	cpu->Run();
	sh4_sched_unregister(stop);

	EXPECT_TRUE(assembly_debugger::breakPending());
	EXPECT_FALSE(cpu->IsCpuRunning());
	EXPECT_EQ(Sh4cntx.pc, code + 2);
	EXPECT_EQ(Sh4cntx.r[3], 8u);
}

TEST_F(Sh4GroupedInterpreterTest, FetchesCpuAndDmaWritesThroughAliasesOnNextSlice)
{
	constexpr u32 code = StartPc + 0x100;
	constexpr u32 dmaSource = Data + 4;
	constexpr u32 dmac = 0xffa00000;
	auto prepare = +[] {
		WarmUp(code);
		WriteCode(code, std::array<u16, 4>{0xe401, 0xe502, 0xaffc, 0x0009});
	};
	auto patchCode = +[] {
		EXPECT_EQ(Sh4cntx.r[4], 1u);
		EXPECT_EQ(Sh4cntx.r[6], 0u);
		WriteMem16(code - 0x20000000, 0xe463); // mov #99,r4 through P1 alias
		addrspace::write32(dmaSource, 0xe609affcu); // branch with new delay slot: mov #9,r6
		WriteMem32(dmac, dmaSource & 0x1fffffffu);
		WriteMem32(dmac + 4, (code + 4) & 0x1fffffffu);
		WriteMem32(dmac + 8, 1);
		WriteMem32(dmac + 0x40, 1);
		WriteMem32(dmac + 12, 0x5431);
		EXPECT_EQ(addrspace::read16(code + 6), 0xe609);
	};
	const Result scalar = Execute(true, prepare, 64, patchCode);
	const Result grouped = Execute(false, prepare, 64, patchCode);
	EXPECT_EQ(grouped, scalar);
	EXPECT_EQ(grouped.ticks, 2);
	EXPECT_EQ(grouped.registers[4], 99u);
	EXPECT_EQ(grouped.registers[6], 9u);
}
#if defined(HOLLYCAST_SH4_MAPPED_AVAILABLE) && !defined(STRICT_MODE)
TEST_F(Sh4GroupedInterpreterTest, MappedRegistryMatchesCanonicalOpcodesForEveryEncoding)
{
	using namespace sh4::mapped;
	Binding bindings[] = {
#define MAPPED_FORM(encoding, mask, descriptor, body, category, unit, issue, slot, floating, condition) \
		{encoding, mask, descriptor, nullptr, Slot::slot, unit, issue, floating},
#include "hw/sh4/interpr/sh4_mapped_forms.inc"
#undef MAPPED_FORM
	};
	std::array<u8, std::size(bindings)> testLabels{};
	u8 fallback = 0;
	for (std::size_t i = 0; i < std::size(bindings); ++i)
	{
		ASSERT_EQ(bindings[i].encoding & bindings[i].mask, bindings[i].encoding);
		bindings[i].label = &testLabels[i];
	}
	const auto dispatch = std::make_unique<Dispatch>(&fallback, bindings);
	unsigned selected = 0;
	for (unsigned op = 0; op < 65536; ++op)
	{
		void *expected = &fallback;
		Slot slot = Slot::Unsupported;
		const auto& desc = *OpDesc[op];
		// Independently scan ordered masks. Production populates its table
		// by enumerating each form's wildcard bits and using real labels.
		for (const Binding& form : bindings)
		{
			if ((op & form.mask) != form.encoding || OpPtr[op] != form.scalar)
				continue;
			ASSERT_EQ(expected, &fallback) << "Overlapping mapped forms for " << op;
			ASSERT_EQ(form.scalar, desc.oph) << op;
			ASSERT_EQ(form.unit, desc.unit) << op;
			ASSERT_EQ(form.issue, desc.IssueCycles) << op;
			ASSERT_EQ(form.floating, desc.IsFloatingPoint()) << op;
			ASSERT_TRUE(form.slot == Slot::Unsupported
					|| (form.slot == Slot::Floating) == desc.IsFloatingPoint()) << op;
			expected = form.label;
			slot = form.slot;
		}
		ASSERT_EQ(dispatch->jump[op], expected) << op;
		ASSERT_EQ(dispatch->slots[op], slot) << op;
		selected += expected != &fallback;
	}
	EXPECT_EQ(selected, 52929u);
}
#endif

TEST_F(Sh4GroupedInterpreterTest, FmovMovesRawBitsAndPreservesModes)
{
	constexpr u32 code = StartPc + 0x120;
	static unsigned mode;
	auto prepare = +[] {
		WarmUp(code);
		Sh4cntx.fpscr.PR = (mode & 1) != 0;
		Sh4cntx.fpscr.SZ = (mode & 2) != 0;
		Sh4cntx.fpscr.FR = (mode & 4) != 0;
		Sh4Context::UpdateFPSCR(&Sh4cntx);
		Sh4cntx.r[1] = Data + 0x20;
		Sh4cntx.r[3] = Data + 0x80;
		Sh4cntx.r[0] = 8;
		addrspace::write32(Data + 0x20, 0x7f800013); // raw signaling NaN
		addrspace::write32(Data + 0x24, 0x80000000); // negative zero
		addrspace::write32(Data + 0x28, 0x00000017); // raw subnormal
		addrspace::write32(Data + 0x2c, 0x3f800000);
		WriteCode(code, std::array<u16, 9>{
			0xf216, 0xf218, 0xf419, 0xf64c, 0xf367, 0xf36a, 0xf36b,
			0xaffe, 0x0009,
		});
	};
	auto state = [] {
		std::array<u32, 32> bits;
		std::memcpy(bits.data(), Sh4cntx.fr, 16 * sizeof(u32));
		std::memcpy(bits.data() + 16, Sh4cntx.xf, 16 * sizeof(u32));
		return bits;
	};

	for (mode = 0; mode < 8; ++mode)
	{
		SCOPED_TRACE(mode);
		const Result scalar = Execute(true, prepare);
		const auto registers = state();
		const auto prior = addrspace::read32(Data + 0x78);
		const auto bits = addrspace::read32(Data + 0x7c);
		const auto dest = addrspace::read32(Data + 0x80);
		const auto next = addrspace::read32(Data + 0x84);
		const Result grouped = Execute(false, prepare);
		EXPECT_EQ(grouped, scalar);
		EXPECT_EQ(state(), registers);
		EXPECT_EQ(addrspace::read32(Data + 0x78), prior);
		EXPECT_EQ(addrspace::read32(Data + 0x7c), bits);
		EXPECT_EQ(addrspace::read32(Data + 0x80), dest);
		EXPECT_EQ(addrspace::read32(Data + 0x84), next);
		EXPECT_EQ(grouped.registers[1], Data + ((mode & 2) ? 0x28 : 0x24));
		EXPECT_EQ(grouped.registers[3], Data + ((mode & 2) ? 0x78 : 0x7c));
		EXPECT_EQ(grouped.floatingBits[6], 0x7f800013u);
		if (mode & 2)
			EXPECT_EQ(grouped.floatingBits[7], 0x80000000u);
	}
}

TEST_F(Sh4GroupedInterpreterTest, FmovDisabledVectorsBeforeMemoryWrite)
{
	constexpr u32 code = StartPc + 0x120;
	auto prepare = +[] {
		WarmUp(code);
		Sh4cntx.sr.setFull(0x40008000); // privileged, unblocked, FPU disabled
		UpdateSR();
		Sh4cntx.r[1] = Data;
		Sh4cntx.r[3] = Data + 0x30;
		Sh4cntx.fr_hex(6) = 0x11223344;
		addrspace::write32(Data + 0x2c, 0x89abcdef);
		WriteCode(code, std::array<u16, 3>{0xf36b, 0xaffe, 0x0009});
		WriteCode(VectorBase + 0x100, std::array<u16, 3>{0xe707, 0xaffe, 0x0009});
	};
	const Result scalar = Execute(true, prepare);
	const Result grouped = Execute(false, prepare);
	EXPECT_EQ(grouped, scalar);
	EXPECT_EQ(Sh4cntx.spc, code);
	EXPECT_EQ(CCN_EXPEVT, 0x800u);
	EXPECT_EQ(Sh4cntx.r_bank[3], Data + 0x30);
	EXPECT_EQ(grouped.registers[7], 7u);
	EXPECT_EQ(addrspace::read32(Data + 0x2c), 0x89abcdefu);
}

TEST_F(Sh4GroupedInterpreterTest, DirectStoreFetchesWrittenNextOpcode)
{
	constexpr u32 code = StartPc + 0x120;
	auto prepare = +[] {
		WarmUp(code);
		Sh4cntx.r[7] = code + 2 - 0x20000000; // write the following instruction through P1
		Sh4cntx.r[8] = 0xe963; // mov #99,r9
		WriteCode(code, std::array<u16, 4>{0x2781, 0xe901, 0xaffe, 0x0009});
	};
	const Result scalar = Execute(true, prepare);
	const Result grouped = Execute(false, prepare);
	EXPECT_EQ(grouped, scalar);
	EXPECT_EQ(grouped.registers[9], 99u);
	EXPECT_EQ(addrspace::read16(code + 2), 0xe963);
}

TEST_F(Sh4GroupedInterpreterTest, MappedDelaySlotWritesDoNotChangeSavedBranchInputs)
{
	constexpr u32 code = StartPc + 0x100;
	auto prepare = +[] {
		WarmUp(code);
		Sh4cntx.pr = 0x12345678;
		Sh4cntx.r[3] = 0xdeadbeef;
		Sh4cntx.r[5] = 8;
		WriteCode(code, std::array<u16, 15>{
			0xb004, 0x432a, // BSR code+12; LDS r3,PR (link wins after slot)
			0xe800, 0xaffe, 0x0009, 0x0009,
			0x0523, 0xe500, // BRAF r5 -> code+24; MOV #0,r5 in slot
			0xe800, 0xaffe, 0x0009, 0x0009,
			0xe809, 0xaffe, 0x0009,
		});
	};
	const Result scalar = Execute(true, prepare);
	const Result optimized = Execute(false, prepare);
	EXPECT_EQ(optimized, scalar);
	EXPECT_EQ(optimized.pr, code + 4);
	EXPECT_EQ(optimized.registers[5], 0u);
	EXPECT_EQ(optimized.registers[8], 9u);
	EXPECT_EQ(optimized.pc, code + 26);
}

TEST_F(Sh4GroupedInterpreterTest, MappedConditionalSlotFpuFaultUsesCorrectPc)
{
	constexpr u32 code = StartPc + 0x100;
	static bool taken;
	auto prepare = +[] {
		WarmUp(code);
		Sh4cntx.sr.setFull(0x40008000u | static_cast<unsigned>(taken));
		UpdateSR();
		Sh4cntx.r[1] = Data;
		Sh4cntx.fr_hex(0) = 0x3f800000;
		WriteCode(code, std::array<u16, 5>{0x8d01, 0xf010, 0xe800, 0xe809, 0xaffe});
		addrspace::write16(code + 10, 0x0009);
		WriteCode(VectorBase + 0x100, std::array<u16, 3>{0xe92b, 0xaffe, 0x0009});
	};
	for (bool condition : {false, true})
	{
		taken = condition;
		SCOPED_TRACE(condition);
		const Result scalar = Execute(true, prepare);
		const Result optimized = Execute(false, prepare);
		EXPECT_EQ(optimized, scalar);
		EXPECT_EQ(optimized.spc, taken ? code : code + 2);
		EXPECT_EQ(optimized.ssr, 0x40008000u | static_cast<unsigned>(taken));
		EXPECT_EQ(optimized.expevt, taken ? 0x820u : 0x800u);
		EXPECT_EQ(optimized.floatingBits[0], 0x3f800000u);
		EXPECT_EQ(optimized.registers[8], 0u);
		EXPECT_EQ(optimized.registers[9], 43u);
	}
}

TEST_F(Sh4GroupedInterpreterTest, MappedPageBoundaryAndOddJumpUseScalarExceptions)
{
	constexpr u32 cross = StartPc + 0xffe;
	constexpr u32 odd = StartPc + 0x201;
	static bool slotCrossesPage;
	auto prepare = +[] {
		const u32 branch = slotCrossesPage ? cross : cross - 2;
		WarmUp(branch - 2);
		Sh4cntx.sr.setFull(0x40000000);
		UpdateSR();
		Sh4cntx.r[1] = Data;
		Sh4cntx.r[7] = odd;
		WriteCode(branch - 2, std::array<u16, 3>{0xe811, 0x472b, 0xe92b});
		WriteCode(VectorBase + 0x100, std::array<u16, 3>{0xea0d, 0xaffe, 0x0009});
	};
	for (bool crossing : {false, true})
	{
		slotCrossesPage = crossing;
		SCOPED_TRACE(crossing);
		const Result scalar = Execute(true, prepare);
		const Result optimized = Execute(false, prepare);
		EXPECT_EQ(optimized, scalar);
		EXPECT_EQ(optimized.spc, odd);
		EXPECT_EQ(optimized.expevt, 0xe0u);
		EXPECT_EQ(optimized.registers[8], 17u);
		EXPECT_EQ(optimized.registers[9], 43u);
		EXPECT_EQ(optimized.registers[10], 13u);
		EXPECT_EQ(optimized.pc, VectorBase + 0x102);
	}
}

TEST_F(Sh4GroupedInterpreterTest, MappedIndexedSignedLoadsAndAliasedStores)
{
	constexpr u32 code = StartPc + 0x100;
	auto prepare = +[] {
		WarmUp(code);
		Sh4cntx.r[0] = 2;
		Sh4cntx.r[3] = Data - 0x20000000;
		Sh4cntx.r[4] = 0x123480ff;
		addrspace::write32(Data, 0x89abcdef);
		WriteCode(code, std::array<u16, 6>{
			0x0345, // MOV.W r4,@(r0,r3); aliased P1 address
			0x053d, // MOV.W @(r0,r3),r5; sign extend
			0x003c, // MOV.B @(r0,r3),r0; address uses old r0
			0x0008, // CLRT
			0xaffe, 0x0009,
		});
	};
	const Result scalar = Execute(true, prepare);
	const u32 scalarMemory = addrspace::read32(Data);
	const Result optimized = Execute(false, prepare);
	EXPECT_EQ(optimized, scalar);
	EXPECT_EQ(optimized.registers[0], 0xffffffffu);
	EXPECT_EQ(optimized.registers[5], 0xffff80ffu);
	EXPECT_EQ(optimized.sr & 1u, 0u);
	EXPECT_EQ(addrspace::read32(Data), scalarMemory);
	EXPECT_EQ(addrspace::read32(Data), 0x80ffcdefu);
}

#endif
