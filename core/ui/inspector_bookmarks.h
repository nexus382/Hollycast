// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include "types.h"

#include <optional>
#include <string>

bool inspectorMemoryAllowed();
bool addInspectorBookmark(u32 offset, u32 width, const std::string& name);
std::optional<u32> drawInspectorBookmarks();
void drawInspectorWatchOverlay(float right, float top);
void initInspectorBookmarks();
void termInspectorBookmarks();
