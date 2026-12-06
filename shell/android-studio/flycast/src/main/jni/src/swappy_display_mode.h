// Portions Copyright 2026 The Hollycast Authors
#pragma once

struct ANativeWindow;

enum class SwappyDisplayMode { Active, Suspended, Released };

void updateSwappyDisplayMode(ANativeWindow *window, SwappyDisplayMode mode);
