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
#include "build.h"
#include <string>

namespace remoteplay {

enum class TunnelState { NotStarted, Starting, Running, Failed, Stopped };

struct TunnelStatus
{
	TunnelState state = TunnelState::NotStarted;
	std::string publicUrl;	// https://*.trycloudflare.com once Running
	std::string shortUrl;
	bool canCreateShortLink = false;
	std::string error;
	std::string binaryPath;	// resolved cloudflared, empty if not found
};

// Locate cloudflared using the configured path, PATH, or a standard installation directory.
std::string findCloudflared();
bool cloudflaredAvailable();
#ifdef __ANDROID__
void setAndroidCloudflaredDirectory(const std::string& directory);
#endif
// Extract an https://*.trycloudflare.com URL from cloudflared output, or "".
std::string parseQuickTunnelUrl(const std::string& text);
// Extract a single lowercase DNS label from an exact Quick Tunnel origin.
std::string quickTunnelLabel(const std::string& url);

// Startup and HTTPS readiness checks run in the background. Starting is shown
// until readinessPath responds with the controller page.
bool tunnelStart(int localPort, std::string& error, const std::string& readinessPath = "/");
void tunnelStop();
TunnelStatus tunnelStatus();
#if defined(HOLLYCAST_HAVE_WEBRTC) && defined(USE_GGPO)
void createShortLink();
#endif

} // namespace remoteplay
