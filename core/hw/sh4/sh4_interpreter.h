#pragma once
#include "types.h"
#include "sh4_cycles.h"

class Sh4Interpreter : public Sh4Executor
{
public:
	void Run() override;
	void ResetCache() override  {}
	void Start() override;
	void Stop() override;
	void Step() override;
	void Reset(bool hard) override;
	void Init() override;
	void Term() override;
	bool IsCpuRunning() override;
	void ExecuteDelayslot();
	void ExecuteDelayslot_RTE();
	Sh4Context *getContext() { return ctx; }
	static constexpr int instructionCostScale() { return CPU_RATIO; }

	static Sh4Interpreter *Instance;

protected:
	Sh4Context *ctx = nullptr;

private:
	void ExecuteOpcode(u16 op);
	u16 ReadNexOp();

	// Dedicated interpreter builds run the guest with stock SH-4 instruction
	// costs. Keep the historical underclock for the optional desktop fallback.
#if defined(STRICT_MODE) || defined(HOLLYCAST_JITLESS)
	static constexpr int CPU_RATIO = 1;
#else
	static constexpr int CPU_RATIO = 8;
#endif
	Sh4Cycles sh4cycles{CPU_RATIO};
};
