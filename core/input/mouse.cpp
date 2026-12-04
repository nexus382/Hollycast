/*
	Copyright 2021 flyinghead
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
#include "mouse.h"
#include "cfg/option.h"
#include "ui/gui.h"
#include "ui/test_harness.h"
#include <algorithm>
#include "rend/vmu_window.h"
#ifdef HOLLYCAST_HAVE_STEREO_SBS
#include "rend/stereo_sbs.h"
#endif

// Mouse buttons
// bit 0: Button C
// bit 1: Right button (B)
// bit 2: Left button (A)
// bit 3: Wheel button
u8 mo_buttons[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
// Relative mouse coordinates [-512:511]
float mo_x_delta[4];
float mo_y_delta[4];
float mo_wheel_delta[4];
std::mutex relPosMutex;
// Absolute mouse coordinates
// Range [0:639] [0:479]
// but may be outside this range if the pointer is offscreen or outside the 4:3 window.
s32 mo_x_abs[4];
s32 mo_y_abs[4];
// previous mouse coordinates for relative motion
s32 mo_x_prev[4] = { -1, -1, -1, -1 };
s32 mo_y_prev[4] = { -1, -1, -1, -1 };
// last known screen/window size
static s32 mo_width;
static s32 mo_height;

#ifdef HOLLYCAST_HAVE_STEREO_SBS
static std::mutex stereoViewportMutex;
static struct {
	int width = 0;
	int height = 0;
	Rect leftEye;
	Rect rightEye;
	float shiftX = 0.f;
	float shiftY = 0.f;
	float scaleX = 1.f;
} stereoViewport;

void SetMouseStereoViewport(int width, int height, const Rect& leftEye, const Rect& rightEye,
		float shiftX, float shiftY, bool scene, float displayAspect)
{
	// The widescreen scene renders more world around the centered Dreamcast aim range.
	const float scaleX = scene && config::Widescreen ? 1.f / getWidescreenHorizontalScale(displayAspect) : 1.f;
	std::lock_guard<std::mutex> lock(stereoViewportMutex);
	stereoViewport = {width, height, leftEye, rightEye, shiftX + (1.f - scaleX) * 0.5f, shiftY, scaleX};
}

bool GetMouseStereoViewport(unsigned eye, int width, int height, Rect& rect, float& shiftX, float& shiftY, float& scaleX)
{
	std::lock_guard<std::mutex> lock(stereoViewportMutex);
	if (eye > 1 || width <= 0 || height <= 0 || width != stereoViewport.width || height != stereoViewport.height)
		return false;
	const Rect& eyeRect = eye == 0 ? stereoViewport.leftEye : stereoViewport.rightEye;
	if (eyeRect.size.x <= 0 || eyeRect.size.y <= 0)
		return false;
	rect = eyeRect;
	shiftX = stereoViewport.shiftX;
	shiftY = stereoViewport.shiftY;
	scaleX = stereoViewport.scaleX;
	return true;
}

void ClearMouseStereoViewport()
{
	std::lock_guard<std::mutex> lock(stereoViewportMutex);
	stereoViewport.width = 0;
}

static void mapStereoMousePosition(int x, int y, int width, int height, s32& guestX, s32& guestY)
{
	if (width <= 0 || height <= 0 || !stereo_sbs::requested(config::RendererType.get()))
		return;

	std::lock_guard<std::mutex> lock(stereoViewportMutex);
	if (stereoViewport.width <= 0 || stereoViewport.height <= 0)
		return;

	// SDL reports logical window coordinates, while the renderer uses drawable pixels.
	const float screenX = (float)x * stereoViewport.width / width;
	const float screenY = (float)y * stereoViewport.height / height;
	const Rect& eye = screenX < stereoViewport.width / 2 ? stereoViewport.leftEye : stereoViewport.rightEye;
	if (eye.size.x <= 0 || eye.size.y <= 0)
		return;

	const float eyeX = (screenX - eye.origin.x) / eye.size.x;
	const float eyeY = (screenY - eye.origin.y) / eye.size.y;
	if (eyeX < 0.f || eyeX >= 1.f || eyeY < 0.f || eyeY >= 1.f)
	{
		guestX = guestY = -1;
		return;
	}
	guestX = (s32)std::floor((eyeX - stereoViewport.shiftX) * 640.f / stereoViewport.scaleX);
	guestY = (s32)std::floor((eyeY - stereoViewport.shiftY) * 480.f);
}
#endif

void Mouse::setAbsPos(int x, int y, int width, int height) {
	SetMousePosition(x, y, width, height, maple_port());
}

void Mouse::setRelPos(float deltax, float deltay) {
	SetRelativeMousePosition(deltax, deltay, maple_port());
}

void Mouse::setWheel(int delta) {
	if (test_harness::controllerInputOwned())
		return;
	std::lock_guard<std::mutex> lock(relPosMutex);
	if (maple_port() >= 0 && maple_port() < (int)std::size(mo_wheel_delta))
		mo_wheel_delta[maple_port()] += delta;
}

void Mouse::setButton(Button button, bool pressed)
{
	if (test_harness::controllerInputOwned())
		return;
	if (maple_port() >= 0 && maple_port() < (int)std::size(mo_buttons))
	{
		if (pressed)
			mo_buttons[maple_port()] &= ~(1 << (int)button);
		else
			mo_buttons[maple_port()] |= 1 << (int)button;
	}
	const u32 buttonBit = 1u << button;
	if (pressed)
	{
		if ((gui_is_open() || gui_mouse_captured()) && !is_detecting_input())
			return;
		mappedButtonPresses |= buttonBit;
	}
	else
	{
		// Release only presses routed to the mapper, even if the UI now owns the mouse.
		if ((mappedButtonPresses & buttonBit) == 0)
			return;
		mappedButtonPresses &= ~buttonBit;
	}
	gamepad_btn_input(button, pressed);
}


void SystemMouse::setAbsPos(int x, int y, int width, int height) {
	gui_set_mouse_position(x, y, touchMouse);
	Mouse::setAbsPos(x, y, width, height);
}

void SystemMouse::setButton(Button button, bool pressed) {
	int uiBtn = (int)button - 1;
	if (uiBtn < 2)
		uiBtn ^= 1;
	gui_set_mouse_button(uiBtn, pressed, touchMouse);
	Mouse::setButton(button, pressed);
}

void SystemMouse::setWheel(int delta) {
	gui_set_mouse_wheel(delta * 35);
	Mouse::setWheel(delta);
}


static void screenToNative(int& x, int& y, int width, int height)
{
	float fx, fy;
	if (config::StretchToFill)
	{
		fx = x * 640.f / width;
		fy = y * 480.f / height;
	}
	else if (!config::Rotate90)
	{
		float scale = 480.f / height;
		fy = y * scale;
		scale /= config::ScreenStretching / 100.f;
		fx = (x - (width - 640.f / scale) / 2.f) * scale;
	}
	else
	{
		float scale = 640.f / width;
		fx = x * scale;
		scale /= config::ScreenStretching / 100.f;
		fy = (y - (height - 480.f / scale) / 2.f) * scale;
	}
	x = (int)std::round(fx);
	y = (int)std::round(fy);
}

void SetMousePosition(int x, int y, int width, int height, u32 mouseId)
{
	if (test_harness::controllerInputOwned())
		return;
	if (mouseId >= std::size(mo_x_abs))
		return;
#ifdef HAVE_MOVABLE_VMUS
	if (vmu_window::consumeMousePositionReset())
	{
		// SDL and absolute raw-input devices share these baselines. A native VMU
		// drag can finish without delivering any intermediate motion to either.
		std::fill(std::begin(mo_x_prev), std::end(mo_x_prev), -1);
		std::fill(std::begin(mo_y_prev), std::end(mo_y_prev), -1);
	}
#endif
	mo_width = width;
	mo_height = height;

#ifdef HOLLYCAST_HAVE_STEREO_SBS
	const int screenX = x;
	const int screenY = y;
#endif
	if (config::Rotate90)
	{
		int t = y;
		y = x;
		x = height - 1 - t;
		std::swap(width, height);
	}
	screenToNative(x, y, width, height);
	mo_x_abs[mouseId] = x;
	mo_y_abs[mouseId] = y;

#ifdef HOLLYCAST_HAVE_STEREO_SBS
	// Keep relative deltas continuous when the pointer crosses the seam between eyes.
	mapStereoMousePosition(screenX, screenY, mo_width, mo_height, mo_x_abs[mouseId], mo_y_abs[mouseId]);
#endif
	if (mo_x_prev[mouseId] != -1)
	{
		std::lock_guard<std::mutex> lock(relPosMutex);
		mo_x_delta[mouseId] += (float)(x - mo_x_prev[mouseId]) * config::MouseSensitivity / 100.f;
		mo_y_delta[mouseId] += (float)(y - mo_y_prev[mouseId]) * config::MouseSensitivity / 100.f;
	}
	mo_x_prev[mouseId] = x;
	mo_y_prev[mouseId] = y;
}

void SetRelativeMousePosition(float xrel, float yrel, u32 mouseId)
{
	if (test_harness::controllerInputOwned())
		return;
	if (mouseId >= std::size(mo_x_delta))
		return;
	mo_x_prev[mouseId] = -1;
	mo_y_prev[mouseId] = -1;
	int width = mo_width;
	int height = mo_height;
	if (config::Rotate90)
	{
		std::swap(xrel, yrel);
		xrel = -xrel;
		std::swap(width, height);
	}
	float dx = xrel * config::MouseSensitivity / 100.f;
	float dy = yrel * config::MouseSensitivity / 100.f;
	{
		std::lock_guard<std::mutex> lock(relPosMutex);
		mo_x_delta[mouseId] += dx;
		mo_y_delta[mouseId] += dy;
	}
	int minX = -width / 32;
	int minY = -height / 32;
	int maxX = width + width / 32;
	int maxY = height + height / 32;
	screenToNative(minX, minY, width, height);
	screenToNative(maxX, maxY, width, height);
	mo_x_abs[mouseId] += (int)std::round(dx);
	mo_y_abs[mouseId] += (int)std::round(dy);
	mo_x_abs[mouseId] = std::min(std::max(mo_x_abs[mouseId], minX), maxX);
	mo_y_abs[mouseId] = std::min(std::max(mo_y_abs[mouseId], minY), maxY);
}

