// Portions Copyright 2026 The Hollycast Authors
#pragma once

// Included only by the scoped unity interpreter. The original opcode bodies
// in this translation unit supply arithmetic, FPU and branch semantics.
#include "hw/mem/direct_read.h"
#include "sh4_mapped_registry.h"
#include <array>
#include <cstring>
#include <type_traits>

namespace sh4::mapped {

enum class Category {
	Register, ObservesPc, Branch, Delayed, FloatingMove,
	IntegerLoadB, IntegerLoadW, IntegerLoadL, IntegerStoreB, IntegerStoreW, IntegerStoreL,
	IndexedLoadB, IndexedLoadW, IndexedLoadL, IndexedStoreB, IndexedStoreW, IndexedStoreL,
	DisplacedLoad, DisplacedStore, PcLoadL, PcLoadW,
};

enum class Condition : u8 { Always, Set, Clear };

constexpr u32 PageSize = 4096;

template<typename Value>
bool load(u32 address, u32& result)
{
	const u8 *data = addrspace::directReadPointer<sizeof(Value)>(address);
	if (data == nullptr)
		return false;
	Value value;
	std::memcpy(&value, data, sizeof(value));
	result = static_cast<u32>(value);
	return true;
}

template<typename Value>
bool store(u32 address, u32 value)
{
	u8 *data = addrspace::directMappedPointer<sizeof(Value)>(address);
	if (data == nullptr)
		return false;
	const Value bits = static_cast<Value>(value);
	// Keep the real mapped backing storage and host write-watch protections.
	std::memcpy(data, &bits, sizeof(bits));
	return true;
}

template<Category Kind, u16 Encoding>
__attribute__((always_inline)) bool transfer(Sh4Context& cpu, u16 op, u32 pc)
{
	const unsigned n = (op >> 8) & 15, m = (op >> 4) & 15;
	const unsigned form = op & 15;
	if constexpr (Kind == Category::IndexedLoadB)
		return load<s8>(cpu.r[0] + cpu.r[m], cpu.r[n]);
	else if constexpr (Kind == Category::IndexedLoadW)
		return load<s16>(cpu.r[0] + cpu.r[m], cpu.r[n]);
	else if constexpr (Kind == Category::IndexedLoadL)
		return load<u32>(cpu.r[0] + cpu.r[m], cpu.r[n]);
	else if constexpr (Kind == Category::IndexedStoreB)
		return store<u8>(cpu.r[0] + cpu.r[n], cpu.r[m]);
	else if constexpr (Kind == Category::IndexedStoreW)
		return store<u16>(cpu.r[0] + cpu.r[n], cpu.r[m]);
	else if constexpr (Kind == Category::IndexedStoreL)
		return store<u32>(cpu.r[0] + cpu.r[n], cpu.r[m]);
	else if constexpr (Kind == Category::DisplacedLoad)
		return load<u32>(cpu.r[m] + 4 * form, cpu.r[n]);
	else if constexpr (Kind == Category::PcLoadL)
		return load<u32>(((pc + 4) & ~3u) + 4 * (op & 255), cpu.r[n]);
	else if constexpr (Kind == Category::PcLoadW)
		return load<s16>(pc + 4 + 2 * (op & 255), cpu.r[n]);
	else if constexpr (Kind == Category::DisplacedStore)
		return store<u32>(cpu.r[n] + 4 * form, cpu.r[m]);
	else if constexpr (Kind == Category::IntegerStoreB || Kind == Category::IntegerStoreW
			|| Kind == Category::IntegerStoreL)
	{
		using Value = std::conditional_t<Kind == Category::IntegerStoreB, u8,
				std::conditional_t<Kind == Category::IntegerStoreW, u16, u32>>;
		constexpr bool Decrement = (Encoding & 4) != 0;
		const u32 address = cpu.r[n] - (Decrement ? sizeof(Value) : 0);
		if (!store<Value>(address, cpu.r[m]))
			return false;
		if constexpr (Decrement)
			cpu.r[n] = address;
		return true;
	}
	else if constexpr (Kind == Category::IntegerLoadB || Kind == Category::IntegerLoadW
			|| Kind == Category::IntegerLoadL)
	{
		using Value = std::conditional_t<Kind == Category::IntegerLoadB, s8,
				std::conditional_t<Kind == Category::IntegerLoadW, s16, u32>>;
		if (!load<Value>(cpu.r[m], cpu.r[n]))
			return false;
		if constexpr ((Encoding & 4) != 0)
			if (n != m)
				cpu.r[m] += sizeof(Value);
		return true;
	}
	else
	{
		static_assert(Kind == Category::FloatingMove);
		if (cpu.fpscr.SZ)
			return false;
		// SZ=0 moves raw words in the live FR bank irrespective of PR.
		switch (Encoding & 15)
		{
		case 6: return load<u32>(cpu.r[0] + cpu.r[m], cpu.fr_hex(n));
		case 7: return store<u32>(cpu.r[0] + cpu.r[n], cpu.fr_hex(m));
		case 8: return load<u32>(cpu.r[m], cpu.fr_hex(n));
		case 9:
			if (!load<u32>(cpu.r[m], cpu.fr_hex(n)))
				return false;
			cpu.r[m] += 4;
			return true;
		case 10: return store<u32>(cpu.r[n], cpu.fr_hex(m));
		case 11:
			if (!store<u32>(cpu.r[n] - 4, cpu.fr_hex(m)))
				return false;
			cpu.r[n] -= 4;
			return true;
		case 12:
			cpu.fr_hex(n) = cpu.fr_hex(m);
			return true;
		default: return false;
		}
	}
}

class Slice
{
public:
	Slice(Sh4Context& context, Sh4Cycles& timing, const u8 *code)
		: cpu(context), cycles(timing), bytes(code), pc(context.pc),
		  codePage(pc & ~(PageSize - 1)) {}

	u16 fetch() const { return fetchAt(pc); }

	bool next()
	{
		pc += 2;
		return cpu.cycle_counter > 0 && (pc & (~(PageSize - 1) | 1)) == codePage;
	}

	void installCurrentPc() { cpu.pc = pc + 2; }
	void installNextPc() { cpu.pc = pc; }

	// Keep each operation at its dispatch label. A call per instruction
	// adds measurable overhead in the continuous interpreter.
	template<Category Kind, u16 Encoding, sh4_eu Unit, int Cost, bool Floating, Condition BranchTest, typename Body>
	__attribute__((always_inline)) bool execute(u16 op, const std::array<Slot, 65536>& eligibleSlots, Body body)
	{
		if constexpr (Floating)
			if (cpu.sr.FD)
				return false;

		if constexpr (Kind == Category::Delayed)
		{
			if (BranchTest == Condition::Always
					|| (BranchTest == Condition::Set && cpu.sr.T != 0)
					|| (BranchTest == Condition::Clear && cpu.sr.T == 0))
			{
				if ((pc & (PageSize - 1)) > PageSize - 4)
					return false;
				const u16 slot = fetchAt(pc + 2);
				const Slot eligibility = eligibleSlots[slot];
				if (eligibility == Slot::Unsupported || (eligibility == Slot::Floating && cpu.sr.FD))
					return false;
				// A backward BRA with a NOP slot can enter the integer group loop.
				// Other code stays in mapped dispatch across individual instructions.
				if constexpr (Encoding == 0xa000)
					if ((op & 0x0800) && slot == 0x0009 && cpu.cycle_counter > 5)
					{
						cpu.pc = pc;
						if (executeIntegerGroups(cpu, cycles))
						{
							pc = cpu.pc - 2;
							return true;
						}
					}

				installCurrentPc();
				body(&cpu, op, [this, slot] { executeSlot(slot); });
				pc = cpu.pc - 2;
			}
		}
		else if constexpr (Kind == Category::Register || Kind == Category::ObservesPc || Kind == Category::Branch)
		{
			if constexpr (Kind != Category::Register)
				installCurrentPc();
			body(&cpu, op);
			if constexpr (Kind == Category::Branch)
				pc = cpu.pc - 2;
		}
		else if (!transfer<Kind, Encoding>(cpu, op, pc))
		{
			return false;
		}

		if constexpr (Cost == 1)
			cycles.issueGroup<Unit>();
		else
			cycles.executeCycles(op);
		return true;
	}

private:
	u16 fetchAt(u32 address) const
	{
		u16 instruction;
		std::memcpy(&instruction, bytes + (address & (PageSize - 1)), sizeof(instruction));
		return instruction;
	}

	void executeSlot(u16 op)
	{
		cpu.pc += 2;
		try {
			OpPtr[op](&cpu, op);
			cycles.executeCycles(op);
		} catch (SH4ThrownException& error) {
			AdjustDelaySlotException(error);
			throw;
		} catch (const debugger::Stop&) {
			cpu.pc -= 2;
			throw;
		}
	}

	Sh4Context& cpu;
	Sh4Cycles& cycles;
	const u8 *bytes;
	u32 pc;
	const u32 codePage;
};

template<typename Scalar>
__attribute__((noinline)) bool executeSlice(Sh4Context *cpu, Sh4Cycles& cycles, Scalar scalar)
{
	if (!cycles.initialMemoryCostsCharged() || assembly_debugger::active()
			|| IReadMem16 != addrspace::read16 || ReadMem32 != addrspace::read32
			|| ReadMem16 != addrspace::read16 || ReadMem8 != addrspace::read8
			|| WriteMem32 != addrspace::write32 || WriteMem16 != addrspace::write16
			|| WriteMem8 != addrspace::write8 || (cpu->pc & 1))
		return false;

	const u8 *bytes = addrspace::directReadPointer<PageSize>(cpu->pc & ~(PageSize - 1));
	if (bytes == nullptr)
		return false;

#define MAPPED_FORM(encoding, mask, descriptor, body, category, unit, issue, slot, floating, condition) \
	{encoding, mask, descriptor, &&opcode_##encoding, Slot::slot, unit, issue, floating},
	static const Binding forms[] = {
#include "sh4_mapped_forms.inc"
	};
#undef MAPPED_FORM
	static const Dispatch dispatch(&&fallback, forms);
	Slice slice(*cpu, cycles, bytes);
	u16 op = slice.fetch();
	goto *dispatch.jump[op];

#define MAPPED_FORM(encoding, mask, descriptor, body, category, unit, issue, slot, floating, condition) \
opcode_##encoding: \
	if (!slice.execute<Category::category, encoding, unit, issue, floating, Condition::condition>(op, dispatch.slots, \
			[](auto *ctx, u32 instruction, auto&&... args) { body(ctx, instruction, args...); })) \
		goto fallback; \
	if (!slice.next()) \
		goto done; \
	op = slice.fetch(); \
	goto *dispatch.jump[op];
#include "sh4_mapped_forms.inc"
#undef MAPPED_FORM

fallback:
	slice.installCurrentPc();
	scalar(op);
	return true;
done:
	slice.installNextPc();
	return true;
}
}
