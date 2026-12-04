/*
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
#include "gamepad_device.h"
#include "ui/remoteplay/remote_play.h"
#include "ui/remoteplay/remote_play_protocol.h"
#include <atomic>

struct MapleInputState;

// Input from Remote Play or a dedicated phone controller on one Maple port (0-3).
class RemoteGamepad : public GamepadDevice
{
public:
	explicit RemoteGamepad(int maple_port, remoteplay::PhoneController controller = remoteplay::PhoneController::None);

	void refreshName() override;
	bool is_virtual_gamepad() override { return true; }
	void set_maple_port(int port) override;
	void rumble(float power, float inclination, u32 durationMs) override;
	int takeRumbleDuration() { return rumbleDuration.exchange(-1); }

	void applyEvent(const remoteplay::RemoteInputEvent& event);
	static void sampleFishingCast(unsigned port, MapleInputState& state);
	void buttonInput(u32 key, bool pressed);
	void triggerInput(u32 key, float value);	// value 0..1
	void joystickInput(float x, float y);		// -1..1
	void releaseAll();

private:
	void rodInput(float x, float y, float z, float reel);
	const remoteplay::PhoneController controller;
	std::atomic<int> rumbleDuration { -1 };
	u32 buttonState = 0;
};
