// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "transaction.h"
namespace vmu_editor {
Store& hostStore();
bool nativeWritePath(const std::string& p);
}
