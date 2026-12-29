// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "card.h"

namespace vmu_editor
{
struct Descriptor
{
	std::string resource;
	DirectoryEntry entry{};
	unsigned size = 0;
};

bool safeLeaf(const std::string& value, std::size_t maxLength);
File readDci(const Bytes& dci);
Bytes writeDci(const File& f);
File readVms(const Bytes& bytes, const std::string& cardName, bool game);
Descriptor readVmi(const Bytes& descriptor);
File readPair(const Descriptor& descriptor, const Bytes& data);

struct Pair
{
	Bytes vmi, vms;
};

Pair writePair(const File& source, const std::string& resource);
} // namespace vmu_editor
