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
#include "remote_gamepad.h"
#include "hw/maple/maple_cfg.h"
#include "hw/sh4/sh4_sched.h"
#include "ui/test_harness.h"

#include <cmath>

namespace {
struct FishingCast
{
	static constexpr int noRequest = -1;
	static constexpr int cancel = -2;
	// Only the socket thread submits requests. Only the emulation thread
	// advances the stroke, so Wi-Fi and browser timers cannot shorten a phase.
	std::atomic<int> request { noRequest };
	int power = -1;
	u64 start = 0;
};
std::array<FishingCast, 4> fishingCasts;
}

using remoteplay::PhoneController;

RemoteGamepad::RemoteGamepad(int maple_port, PhoneController controller)
	: GamepadDevice(maple_port, "remoteplay", false), controller(controller)
{
	refreshName();
	_unique_id = (controller == PhoneController::FishingRod ? "phone_fishing_rod_uid"
			: controller == PhoneController::SteeringWheel ? "phone_steering_wheel_uid"
			: "remote_gamepad_uid") + std::to_string(maple_port);
	input_mapper = std::make_shared<IdentityInputMapping>();
	input_mapper->addTrigger(DC_AXIS_LT, false);
	input_mapper->addTrigger(DC_AXIS_RT, false);
	// The dedicated phone pages process sensor input before sending axes.
	if (controller != PhoneController::None)
		input_mapper->dead_zone = 0;
	if (controller == PhoneController::FishingRod)
		rumbleEnabled = true;
}

void RemoteGamepad::refreshName()
{
	switch (controller)
	{
	case PhoneController::FishingRod: _name = "Phone Fishing Rod"; break;
	case PhoneController::SteeringWheel: _name = "Phone Steering Wheel"; break;
	default: _name = "Remote Play Phone"; break;
	}
}

void RemoteGamepad::rumble(float power, float, u32 durationMs)
{
	if (controller == PhoneController::FishingRod)
		rumbleDuration = power > 0 ? (int)std::min(durationMs, 500u) : 0;
}

void RemoteGamepad::set_maple_port(int port)
{
	// A dedicated phone controller is authorized only for its paired Maple port.
	if (controller == PhoneController::None)
		GamepadDevice::set_maple_port(port);
}

void RemoteGamepad::buttonInput(u32 key, bool pressed)
{
	if (key == 0)
		return;
	if (key <= DC_BTN_BITMAPPED_LAST)
	{
		if (pressed)
			buttonState |= key;
		else
			buttonState &= ~key;
	}
	gamepad_btn_input(key, pressed);
}

void RemoteGamepad::triggerInput(u32 key, float value)
{
	// Map 0..1 onto the SDL-style axis range used by GamepadDevice (-32768..32767).
	int v = (int)std::round(std::max(0.f, std::min(1.f, value)) * 65535.f) - 32768;
	gamepad_axis_input(key, v);
}

void RemoteGamepad::joystickInput(float x, float y)
{
	// Keep the stick inside the Dreamcast stick's circular gate.
	float r2 = x * x + y * y;
	if (r2 > 1.f)
	{
		float scale = 1.f / std::sqrt(r2);
		x *= scale;
		y *= scale;
	}
	int joyx = (int)std::round(x * 32767.f);
	int joyy = (int)std::round(y * 32767.f);
	if (joyx >= 0)
		gamepad_axis_input(DC_AXIS_RIGHT, joyx);
	else
		gamepad_axis_input(DC_AXIS_LEFT, -joyx);
	if (joyy >= 0)
		gamepad_axis_input(DC_AXIS_DOWN, joyy);
	else
		gamepad_axis_input(DC_AXIS_UP, -joyy);
}

void RemoteGamepad::rodInput(float x, float y, float z, float reel)
{
	// Maple exposes the rod accelerometer through the second and third stick
	// axes, and the reel through the right analog trigger.
	const int motionX = (int)std::round(x * 32767.f);
	const int motionY = (int)std::round(y * 32767.f);
	const int motionZ = (int)std::round(z * 32767.f);
	gamepad_axis_input(motionX < 0 ? DC_AXIS2_LEFT : DC_AXIS2_RIGHT, std::abs(motionX));
	gamepad_axis_input(motionY < 0 ? DC_AXIS2_UP : DC_AXIS2_DOWN, std::abs(motionY));
	gamepad_axis_input(motionZ < 0 ? DC_AXIS3_LEFT : DC_AXIS3_RIGHT, std::abs(motionZ));
	triggerInput(DC_AXIS_RT, reel);
}

void RemoteGamepad::sampleFishingCast(unsigned port, MapleInputState& state)
{
	FishingCast& cast = fishingCasts[port];
	if (cast.request.load(std::memory_order_relaxed) != FishingCast::noRequest)
	{
		cast.power = cast.request.exchange(FishingCast::noRequest, std::memory_order_relaxed);
		cast.start = sh4_sched_now64();
	}
	if (cast.power < 0)
		return;

	// Sega Bass Fishing 2 polls both the backswing and the forward stroke.
	// Start at the first guest input poll and measure each phase in guest time.
	const u64 elapsed = sh4_sched_now64() - cast.start;
	// The game grades the peak-to-peak Y excursion as the forward stroke
	// subsides. Aim inside the three bands with spans of 127, 197 and 254
	// Maple counts. Z describes the same forward release at every strength.
	const s16 back = cast.power < 16384 ? 0 : cast.power < 28672 ? -17920 : -32512;
	s16 swing, forward;
	if (elapsed < sh4CyclesForXfer(120, 1000))
	{
		swing = back / 2;
		forward = -16384;
	}
	else if (elapsed < sh4CyclesForXfer(265, 1000))
	{
		swing = back;
		forward = -32767;
	}
	else if (elapsed < sh4CyclesForXfer(410, 1000))
		swing = forward = 32767;
	else if (elapsed < sh4CyclesForXfer(510, 1000))
	{
		swing = 4096;
		forward = -9830;
	}
	else
	{
		cast.power = -1;
		return;
	}
	state.fullAxes[PJAI_X2] = 512;
	state.fullAxes[PJAI_Y2] = swing;
	state.fullAxes[PJAI_X3] = forward;
}

void RemoteGamepad::releaseAll()
{
	for (int i = 0; i <= 17; i++)
		if (buttonState & (1u << i))
			gamepad_btn_input(1u << i, false);
	buttonState = 0;
	joystickInput(0, 0);
	gamepad_axis_input(DC_AXIS_LT, -32768);
	if (controller == PhoneController::FishingRod)
	{
		fishingCasts[maple_port()].request.store(FishingCast::cancel, std::memory_order_relaxed);
		rodInput(0, 0, 0, 0);
		rumbleDuration = -1;
	}
	else
		gamepad_axis_input(DC_AXIS_RT, -32768);
}

void RemoteGamepad::applyEvent(const remoteplay::RemoteInputEvent& event)
{
	using Type = remoteplay::RemoteInputEvent::Type;
	switch (event.type)
	{
	case Type::Button: buttonInput(event.key, event.pressed); break;
	case Type::Trigger: triggerInput(event.key, event.value); break;
	case Type::Stick: joystickInput(event.x, event.y); break;
	case Type::Rod:
		// A resting rod can report a few counts off center. SBF2 checks an
		// older X/Y sample to distinguish the accelerometer from button input.
		if (controller == PhoneController::FishingRod)
			rodInput(event.x == 0 ? 512.f / 32767.f : event.x, event.y, event.z, event.value);
		break;
	case Type::Cast:
		if (controller == PhoneController::FishingRod && test_harness::acceptsControllerInput(api_name(), unique_id()))
		{
			fishingCasts[maple_port()].request.store((int)std::round(event.value * 32767.f), std::memory_order_relaxed);
		}
		break;
	case Type::ReleaseAll: releaseAll(); break;
	case Type::Ping: break;
	}
}
