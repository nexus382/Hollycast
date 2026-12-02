// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include <cfenv>
#include <gtest/gtest.h>
#if defined(__MINGW32__) && HOST_CPU == CPU_X64
#include <xmmintrin.h>
#endif

// Run and Step install the guest's rounding and denormal modes on this
// thread. The next test may parse decimal values using host rounding.
class ScopedSh4TestFenv {
public:
	ScopedSh4TestFenv()
	{
		saved = std::fegetenv(&environment) == 0;
		EXPECT_TRUE(saved);
#if defined(__MINGW32__) && HOST_CPU == CPU_X64
		mxcsr = _mm_getcsr();
#endif
	}

	~ScopedSh4TestFenv()
	{
		if (saved)
			EXPECT_EQ(std::fesetenv(&environment), 0);
#if defined(__MINGW32__) && HOST_CPU == CPU_X64
		_mm_setcsr(mxcsr);
#endif
	}

private:
	std::fenv_t environment{};
	bool saved = false;
#if defined(__MINGW32__) && HOST_CPU == CPU_X64
	unsigned mxcsr = 0;
#endif
};
