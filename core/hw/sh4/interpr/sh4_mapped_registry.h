// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include "hw/sh4/sh4_opcode_list.h"
#include <array>

namespace sh4::mapped {

enum class Slot : u8 { Unsupported, Integer, Floating };

struct Binding
{
	u16 encoding;
	u16 mask;
	OpCallFP *scalar;
	void *label;
	Slot slot;
	sh4_eu unit;
	u8 issue;
	bool floating;
};

struct Dispatch
{
	std::array<void *, 65536> jump;
	std::array<Slot, 65536> slots{};

	template<std::size_t Size>
	Dispatch(void *fallback, const Binding (&forms)[Size])
	{
		jump.fill(fallback);
		for (const Binding& form : forms)
		{
			const u16 free = static_cast<u16>(~form.mask);
			for (u16 extra = free;; extra = (extra - 1) & free)
			{
				const u16 op = form.encoding | extra;
				const auto& desc = *OpDesc[op];
				// The form remains valid even with opcode registry overrides.
				if (OpPtr[op] == form.scalar && desc.unit == form.unit
						&& desc.IssueCycles == form.issue && desc.IsFloatingPoint() == form.floating)
				{
					jump[op] = form.label;
					slots[op] = form.slot;
				}
				if (extra == 0)
					break;
			}
		}
	}
};

}
