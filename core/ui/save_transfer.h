// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

namespace save_transfer
{
// Switch lacks the exclusive file publication needed to guarantee no overwrite.
#if defined(__SWITCH__) || defined(NINTENDO_SWITCH)
inline constexpr bool available = false;
#else
inline constexpr bool available = true;
#endif
void open();
void draw();
void stop();
unsigned generation();
// Frontend-thread query: the native VMU editor must not race a transfer worker.
bool cardIOPending();
}
