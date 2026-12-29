// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "transaction.h"

namespace vmu_editor
{
#if defined(__SWITCH__) || defined(NINTENDO_SWITCH) || defined(TARGET_UWP)
inline constexpr bool WritesSupported = false;
#else
inline constexpr bool WritesSupported = true;
#endif
Store& hostStore();
bool isCardName(const std::string& name);
std::string companionPath(const std::string& descriptor, const std::string& resource);
bool nativeWritePath(const std::string& p);
} // namespace vmu_editor
