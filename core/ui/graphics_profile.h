// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include "cfg/option.h"
#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace graphics_compare
{
bool profileControls();

// Session-local snapshot. The caller owns pausing, renderer changes and shader reloads.
struct Profile
{
	void capture();
	void apply() const;
	static void deferSave(bool defer);
	bool matchesCurrent() const;
	bool onlyOutputChanges() const;
	static std::string serializeCurrent(const std::string& name);
	static bool loadSaved(const std::string& data);
	std::vector<std::string> differences(const Profile& other) const;
	std::string summary() const { return description; }

private:
	using Value = std::variant<bool, int, int64_t, float, RenderType,
#ifdef USE_HIKARU
			config::HikaruSortingMode,
#endif
			std::string, std::vector<std::string>>;
	std::vector<Value> values;
	std::string description;
};
}
