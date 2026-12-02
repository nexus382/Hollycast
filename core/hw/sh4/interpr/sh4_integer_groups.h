// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include "debug/assembly_debugger.h"
#include "hw/mem/direct_read.h"
#include "hw/sh4/dyna/decoder.h"
#include "hw/sh4/sh4_cycles.h"
#include "hw/sh4/sh4_mem.h"
#include <cstring>

namespace {

bool isConditionalBranch(u16 op)
{
	return (op & 0xfd00) == 0x8900; // BT or BF, both without a delay slot
}

u32 conditionalBranchEnd(u32 pc, u16 op, bool t)
{
	const bool branchOnFalse = (op & 0x0200) != 0;
	return t != branchOnFalse ? pc + 4 + 2 * GetSImm8(op) : pc + 2;
}

// Interpret common integer groups from live memory. Every register and memory
// operation executes on each visit. These groups cannot write memory, change
// mappings, raise a floating-point exception, or access a hardware handler.
// Any unsupported instruction, mapping, or alignment returns to scalar fetch.
bool executeIntegerGroups(Sh4Context& cpu, Sh4Cycles& cycles)
{
	if (!cycles.initialMemoryCostsCharged() || assembly_debugger::active()
			|| IReadMem16 != addrspace::read16 || ReadMem32 != addrspace::read32
			|| ReadMem8 != addrspace::read8 || (cpu.pc & 1))
		return false;

	constexpr u32 pageSize = 4096;
	u32 codePage = 1; // Unaligned sentinel, distinct from every page base.
	const u8 *code = nullptr;
	bool progressed = false;
	// At most three one-cycle instructions per group. Return the end of the
	// slice to scalar execution so every interrupt boundary stays identical.
	while (cpu.cycle_counter > 5)
	{
		const u32 pc = cpu.pc;
		const u32 page = pc & ~(pageSize - 1);
		if (page != codePage)
		{
			code = addrspace::directReadPointer<pageSize>(page);
			if (code == nullptr)
				return progressed;
			codePage = page;
		}
		const unsigned offset = pc & (pageSize - 1);
		if (offset > pageSize - 3 * sizeof(u16))
			return progressed;
		const u8 *instruction = code + offset;
		u16 op, next;
		std::memcpy(&op, instruction, sizeof(op));
		std::memcpy(&next, instruction + 2, sizeof(next));
		const unsigned n = GetN(op);
		const unsigned m = GetM(op);
		switch (op >> 12)
		{
		case 0xa: // BRA with a NOP delay slot
			if (next != 0x0009)
				return progressed;
			cpu.pc = pc + 4 + 2 * GetSImm12(op);
			cycles.issueGroup<MT, BR>(); // The scalar interpreter charges the slot first.
			break;

		case 0xd: // MOV.L @(disp,PC),Rn
		case 0x5: // MOV.L @(disp,Rm),Rn
		{
			const u32 address = (op >> 12) == 0xd
					? ((pc + 4) & ~3u) + GetImm8(op) * 4
					: cpu.r[m] + GetImm4(op) * 4;
			const u8 *value = addrspace::directReadPointer<4>(address);
			if (value == nullptr)
				return progressed;
			std::memcpy(&cpu.r[n], value, sizeof(u32));
			if ((next & 0xf00f) == 0x6000) // MOV.B @Rm,Rn
			{
				const u8 *byte = addrspace::directReadPointer<1>(cpu.r[GetM(next)]);
				if (byte != nullptr)
				{
					cpu.r[GetN(next)] = static_cast<s8>(*byte);
					cpu.pc = pc + 4;
					cycles.issueGroup<LS, LS>();
					break;
				}
			}
			if ((next & 0xf00f) == 0x2008) // TST Rm,Rn followed by BT or BF
			{
				u16 branch;
				std::memcpy(&branch, instruction + 4, sizeof(branch));
				if (isConditionalBranch(branch))
				{
					cpu.sr.T = (cpu.r[GetN(next)] & cpu.r[GetM(next)]) == 0;
					cpu.pc = conditionalBranchEnd(pc + 4, branch, cpu.sr.T);
					cycles.issueGroup<LS, MT, BR>();
					break;
				}
			}
			cpu.pc = pc + 2;
			cycles.issueGroup<LS>();
			break;
		}

		case 0xe: // MOV #imm,Rn
			cpu.r[n] = GetSImm8(op);
			if ((next & 0xf00f) == 0x000c) // MOV.B @(R0,Rm),Rn
			{
				const u8 *byte = addrspace::directReadPointer<1>(cpu.r[0] + cpu.r[GetM(next)]);
				if (byte != nullptr)
				{
					cpu.r[GetN(next)] = static_cast<s8>(*byte);
					cpu.pc = pc + 4;
					cycles.issueGroup<EX, LS>();
					break;
				}
			}
			cpu.pc = pc + 2;
			cycles.issueGroup<EX>();
			break;

		case 0x2:
		case 0x3:
			if ((op & 0xf00f) == 0x2008) // TST Rm,Rn
				cpu.sr.T = (cpu.r[n] & cpu.r[m]) == 0;
			else if ((op & 0xf00f) == 0x3002) // CMP/HS Rm,Rn
				cpu.sr.T = cpu.r[n] >= cpu.r[m];
			else
				return progressed;
			if (isConditionalBranch(next))
			{
				cpu.pc = conditionalBranchEnd(pc + 2, next, cpu.sr.T);
				cycles.issueGroup<MT, BR>();
			}
			else
			{
				cpu.pc = pc + 2;
				cycles.issueGroup<MT>();
			}
			break;

		default:
			return progressed;
		}
		progressed = true;
	}
	return progressed;
}

} // namespace
