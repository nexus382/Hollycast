/*
	Copyright 2020 flyinghead
	Portions Copyright 2026 The Hollycast Authors

	This file is part of Flycast.

    Flycast is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    Flycast is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Flycast.  If not, see <https://www.gnu.org/licenses/>.
*/
#pragma once
#include "types.h"

extern u32 MainFrameCount;

bool mainui_frame_pacing_active();
void mainui_wait_for_frame();
bool mainui_rend_frame();
void mainui_init();
void mainui_term();
void mainui_loop(bool forceStart = true);
bool mainui_is_running();
void mainui_start();
void mainui_stop();
void mainui_reinit();
