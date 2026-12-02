#include "gtest/gtest.h"
#include "types.h"
#include "sh4_test_fenv.h"
#include "hw/mem/addrspace.h"
#include "hw/sh4/sh4_mem.h"
#include "cfg/option.h"
#include "emulator.h"

#if FEAT_SHREC != DYNAREC_NONE
#include "hw/sh4/sh4_core.h"
#include "hw/sh4/dyna/shil.h"
#define SHIL_MODE 2
#include "hw/sh4/dyna/shil_canonical.h"

static void div1(u32& r1, u32 r2)
{
	sr_t& sr = Sh4cntx.sr;
	const u8 old_q = sr.Q;
	sr.Q = (u8)((0x80000000 & r1) != 0);

	r1 <<= 1;
	r1 |= sr.T;

	const u32 old_rn = r1;

	if (old_q == 0)
	{
		if (sr.M == 0)
		{
			r1 -= r2;
			bool tmp1 = r1 > old_rn;
			sr.Q = sr.Q ^ tmp1;
		}
		else
		{
			r1 += r2;
			bool tmp1 = r1 < old_rn;
			sr.Q = !sr.Q ^ tmp1;
		}
	}
	else
	{
		if (sr.M == 0)
		{
			r1 += r2;
			bool tmp1 = r1 < old_rn;
			sr.Q = sr.Q ^ tmp1;
		}
		else
		{
			r1 -= r2;
			bool tmp1 = r1 > old_rn;
			sr.Q = !sr.Q ^ tmp1;
		}
	}
	sr.T = (sr.Q == sr.M);
}

static void div32s_slow(u32& r1, u32 r2, u32& r3)
{
	sr_t& sr = Sh4cntx.sr;
	sr.Q = r3 >> 31;
	sr.M = r2 >> 31;
	sr.T = sr.Q ^ sr.M;
	for (int i = 0; i < 32; i++)
	{
		u64 rv = shil_opcl_rocl::f1::impl(r1, sr.T);
		r1 = (u32)rv;
		sr.T = rv >> 32;

		div1(r3, r2);
	}
}

static void div32s_fast(u32& r1, u32 r2, u32& r3)
{
	sr_t& sr = Sh4cntx.sr;
	sr.T = (r3 ^ r2) & 0x80000000;
	u64 rv = shil_opcl_div32s::f1::impl(r1, r2, r3);
	r1 = (u32)rv;
	r3 = rv >> 32;
	sr.T |= r1 & 1;
	r1 = (s32)r1 >> 1;
	r3 = shil_opcl_div32p2::f1::impl(r3, r2, sr.T);
	sr.T &= 1;
}

static void div32u_fast(u32& r1, u32 r2, u32& r3)
{
	sr_t& sr = Sh4cntx.sr;
	u64 rv = shil_opcl_div32u::f1::impl(r1, r2, r3);
	r1 = (u32)rv;
	r3 = rv >> 32;
	sr.T = r1 & 1;
	r1 = r1 >> 1;
	r3 = shil_opcl_div32p2::f1::impl(r3, r2, sr.T);
}

static void div32u_slow(u32& r1, u32 r2, u32& r3)
{
	sr_t& sr = Sh4cntx.sr;
	sr.Q = 0;
	sr.M = 0;
	sr.T = 0;

	for (int i = 0; i < 32; i++)
	{
		u64 rv = shil_opcl_rocl::f1::impl(r1, sr.T);
		r1 = (u32)rv;
		sr.T = rv >> 32;

		div1(r3, r2);
	}
}

class Div32Test : public ::testing::Test {
protected:
	void SetUp() override
	{
		if (!addrspace::reserve())
			die("addrspace::reserve failed");
		emu.init();
		emu.dc_reset(true);
	}

	void div32s(u32 n1, u32 n2, u32 n3)
	{
		SCOPED_TRACE(::testing::Message() << "R1=" << n1 << " R2=" << n2 << " R3=" << n3);
		u32 slowR1 = n1, slowR3 = n3;
		u32 fastR1 = n1, fastR3 = n3;
		div32s_slow(slowR1, n2, slowR3);
		const u32 slowT = Sh4cntx.sr.T;
		div32s_fast(fastR1, n2, fastR3);
		EXPECT_EQ(slowR1, fastR1);
		EXPECT_EQ(slowT, Sh4cntx.sr.T);
		EXPECT_EQ(slowR3, fastR3);
	}

	void div32u(u32 n1, u32 n2, u32 n3)
	{
		SCOPED_TRACE(::testing::Message() << "R1=" << n1 << " R2=" << n2 << " R3=" << n3);
		u32 slowR1 = n1, slowR3 = n3;
		u32 fastR1 = n1, fastR3 = n3;
		div32u_slow(slowR1, n2, slowR3);
		const u32 slowT = Sh4cntx.sr.T;
		div32u_fast(fastR1, n2, fastR3);
		EXPECT_EQ(slowR1, fastR1);
		EXPECT_EQ(slowT, Sh4cntx.sr.T);
		EXPECT_EQ(slowR3, fastR3);
	}
};

TEST_F(Div32Test, Div32sTest)
{
	div32s(0, 1, 0);
	div32s(1, 1, 0);
	div32s(2, 1, 0);
	div32s(4, 2, 0);
	div32s(5, 2, 0);

	div32s(1000, 100, 0);
	div32s(1001, 100, 0);
	div32s(1099, 100, 0);
	div32s(1100, 100, 0);

	div32s(37, 5, 0);
	div32s(-37, 5, -1);
	div32s(-37, -5, -1);
	div32s(37, -5, 0);

	div32s(42, 5, 0);
	div32s(42, -5, 0);
	div32s(-42, 5, -1);
	div32s(-42, -5, -1);

	div32s(5, 7, 0);
	div32s(5, -7, 0);
	div32s(-5, 7, -1);
	div32s(-5, -7, -1);

	div32s(-1846, -1643, -1);
	div32s(-496138, -1042, -1);
	div32s(-416263, -1037, -1);
	div32s(-270831, -13276, -1);
	div32s(-3338802, -7266, -1);
	div32s(-3106, -354865, -1);
	div32s(-4446, -4095, -1);

	div32s(-64, -8, -1);
	div32s(-72, -8, -1);

	div32s(217781009, -45, 0);
	div32s(1858552, -8, 0);
	div32s(64, -8, 0);
	div32s(-64, 8, -1);
	div32s(-9415081, 130765, -1);
	div32s(-3639715, 78, -1);
	div32s(-11361399, 107183, -1);
}

TEST_F(Div32Test, Div32uTest)
{
	div32u(0, 1, 0);
	div32u(1, 1, 0);
	div32u(2, 1, 0);
	div32u(4, 2, 0);
	div32u(5, 2, 0);

	div32u(1000, 100, 0);
	div32u(1001, 100, 0);
	div32u(1099, 100, 0);
	div32u(1100, 100, 0);

	div32u(1964671145, 123383161, 0);
	div32u(1867228769, 653467280, 0);
	div32u(1523687288, 32181601, 0);

	div32u(3499805483u, 1401792939, 29611);

	div32u(0x80000000u, 0x80000000u, 0);
}
#endif

class Div32InterpreterTest : public ::testing::Test
{
	ScopedSh4TestFenv hostFenv;
protected:
	static constexpr u32 StartPc = 0xac000000;
	static constexpr u16 RotclR1 = 0x4124;
	static constexpr u16 Div1R2R3 = 0x3324;

	void SetUp() override
	{
		ASSERT_TRUE(addrspace::reserve());
		config::DynarecEnabled = false;
		emu.init();
		mem_map_default();
		emu.dc_reset(true);
		cpu = emu.getSh4Executor();
	}

	void TearDown() override
	{
		config::DynarecEnabled = previousDynarecEnabled;
	}

	Sh4Executor *cpu = nullptr;

private:
	const bool previousDynarecEnabled = config::DynarecEnabled;
};

TEST_F(Div32InterpreterTest, UnsignedDivisionMatchesQuotientAndRemainder)
{
	addrspace::write16(StartPc, 0x0019); // div0u
	for (u32 i = 0; i < 32; i++)
	{
		addrspace::write16(StartPc + 2 + 4 * i, RotclR1);
		addrspace::write16(StartPc + 4 + 4 * i, Div1R2R3);
	}
	addrspace::write16(StartPc + 130, RotclR1); // shift in the final quotient bit

	const struct {
		u64 dividend;
		u32 divisor;
	} cases[] = {
		{0, 1},
		{37, 5},
		{42, 5},
		{0x80000000, 0x80000000},
		{0x123456789abcdefULL, 0x23456789},
	};
	for (const auto& [dividend, divisor] : cases)
	{
		SCOPED_TRACE(::testing::Message() << dividend << " / " << divisor);
		Sh4cntx.pc = StartPc;
		Sh4cntx.r[1] = static_cast<u32>(dividend);
		Sh4cntx.r[2] = divisor;
		Sh4cntx.r[3] = static_cast<u32>(dividend >> 32);
		for (int i = 0; i < 65; i++)
			cpu->Step();

		const u32 quotient = static_cast<u32>(dividend / divisor);
		const u32 remainder = static_cast<u32>(dividend % divisor);
		// Non-restoring division leaves the remainder one divisor below its
		// final value when the last quotient bit is clear.
		EXPECT_EQ(Sh4cntx.sr.T, quotient & 1u);
		EXPECT_EQ(Sh4cntx.r[3], remainder - ((quotient & 1u) ? 0 : divisor));
		EXPECT_EQ(Sh4cntx.r[2], divisor);
		cpu->Step();
		EXPECT_EQ(Sh4cntx.r[1], quotient);
	}
}

TEST_F(Div32InterpreterTest, SignedDivisionSeedsAndConsumesSignBits)
{
	addrspace::write16(StartPc, 0x2327); // div0s r2, r3
	addrspace::write16(StartPc + 2, RotclR1);
	addrspace::write16(StartPc + 4, Div1R2R3);

	Sh4cntx.pc = StartPc;
	Sh4cntx.r[1] = 16;
	Sh4cntx.r[2] = static_cast<u32>(-5);
	Sh4cntx.r[3] = 0;
	cpu->Step();
	EXPECT_EQ(Sh4cntx.sr.M, 1u);
	EXPECT_EQ(Sh4cntx.sr.Q, 0u);
	EXPECT_EQ(Sh4cntx.sr.T, 1u);

	cpu->Step();
	EXPECT_EQ(Sh4cntx.r[1], 33u);
	EXPECT_EQ(Sh4cntx.sr.T, 0u);

	cpu->Step();
	EXPECT_EQ(Sh4cntx.r[3], static_cast<u32>(-5));
	EXPECT_EQ(Sh4cntx.sr.M, 1u);
	EXPECT_EQ(Sh4cntx.sr.Q, 1u);
	EXPECT_EQ(Sh4cntx.sr.T, 1u);
}

