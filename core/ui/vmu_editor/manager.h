// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <string>

namespace vmu_editor::ui
{
void open(const std::string& path = {});
void draw();
unsigned generation();
} // namespace vmu_editor::ui
