// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "save_transfer_bundle.h"

#include <unordered_map>
#include <unordered_set>

namespace save_transfer
{
std::string backupVmu(const std::string& source, const std::unordered_set<std::string>& reserved);

class Locations
{
public:
	explicit Locations(const std::vector<std::string>& gamePaths);
	std::vector<Entry> listSaves(bool& incomplete) const;
	std::string localStateName(const std::string& name) const;
	std::string destinationFor(const Entry& entry) const;
	bool destinationExists(const Entry& entry) const;
	std::string freeStateSlotName(const Entry& entry, const std::unordered_set<std::string>& reserved) const;

private:
	std::unordered_map<std::string, std::unordered_set<std::string>> gameFolders;
	std::unordered_map<std::string, std::string> gameStems;
	std::unordered_set<std::string> romNames;
};
}
