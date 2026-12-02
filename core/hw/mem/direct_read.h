// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include "types.h"

namespace addrspace {

namespace detail {
constexpr uintptr_t handlerMask = 0x1f;
extern void* memInfo_ptr[0x100];
}

// Return a range backed by ordinary memory only. The range must fit both the
// address table entry (16 MiB) and its mirror mask. An aligned power-of-two
// range cannot cross either boundary when the mapping is at least that large.
template<unsigned Size>
inline u8 *directMappedPointer(u32 address)
{
	static_assert(Size != 0 && (Size & (Size - 1)) == 0 && Size <= 0x1000000);
	const uintptr_t entry = reinterpret_cast<uintptr_t>(detail::memInfo_ptr[address >> 24]);
	const uintptr_t base = entry & ~detail::handlerMask;
	const u32 mask = 0xffffffffu >> (entry & detail::handlerMask);
	if (base == 0 || (address & (Size - 1)) != 0 || mask < Size - 1)
		return nullptr;
	return reinterpret_cast<u8 *>(base + (address & mask));
}

template<unsigned Size>
inline const u8 *directReadPointer(u32 address)
{
	return directMappedPointer<Size>(address);
}

} // namespace addrspace
