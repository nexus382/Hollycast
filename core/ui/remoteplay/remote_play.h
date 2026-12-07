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
#include <array>
#include <functional>
#include <string>

namespace remoteplay {

inline constexpr int minStreamWidth = 160;
inline constexpr int maxStreamWidth = 1920;
inline constexpr int minVideoBitrateKbps = 200;
inline constexpr int maxVideoBitrateKbps = 16000;
inline constexpr int minJpegQuality = 30;
inline constexpr int maxJpegQuality = 95;

enum class PhoneController { None, FishingRod, SteeringWheel };
enum class PlayerState { Available, Joining, Connected };

struct ServerStatus
{
	bool running = false;
	int port = 0;
	PhoneController phoneController = PhoneController::None;
	int phonePort = -1;	// Fixed Maple port for a dedicated phone controller
	std::string pin;		// current session PIN (host display only)
	std::string error;
	std::array<PlayerState, 4> players = {};
};

// Generate a fresh PIN and listen on LAN interfaces or only on loopback.
bool serverStart(bool bindLan, std::string& error);
void serverStop();
bool serverIsRunning();
ServerStatus serverStatus();
PhoneController phoneControllerForPort(int maplePort);
bool phoneServerStart(bool bindLan, int maplePort, PhoneController controller, std::string& error);
void phoneServerStop();
ServerStatus phoneServerStatus();
// Publish the saved settings from the host UI to the streaming workers.
void updateStreamSettings();

// Returns true if a request was serviced. Vulkan submits its source frame
// before capture and fences it afterwards to protect the sampled image.
bool capturePresentedFrame(const std::function<void()>& beforeCapture = {});

} // namespace remoteplay
