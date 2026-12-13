// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include <charconv>
#include <string>

namespace playserver
{
// An invitation never decides which server to contact. Both players explicitly
// select the same HTTPS origin. Plain HTTP is limited to the local test service.
inline bool validOrigin(const std::string& url)
{
	if (url.empty())
		return true;
	const bool secure = url.compare(0, 8, "https://") == 0;
	if (url.size() > 280 || (!secure && url.compare(0, 7, "http://") != 0))
		return false;
	const auto start = secure ? 8u : 7u;
	const auto colon = url.find(':', start);
	const auto host = url.substr(start, colon - start);
	if (host.empty() || host.size() > 253 || (!secure && host != "127.0.0.1")
			|| host.front() == '.' || host.back() == '.' || host.find("..") != std::string::npos
			|| host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != std::string::npos)
		return false;
	if (colon == std::string::npos)
		return true;
	const char *end = url.data() + url.size();
	unsigned port = 0;
	const auto parsed = std::from_chars(url.data() + colon + 1, end, port);
	return parsed.ec == std::errc() && parsed.ptr == end && port > 0 && port <= 65535;
}

inline std::string defaultOrigin()
{
#ifdef HOLLYCAST_PLAY_SERVER
	return HOLLYCAST_PLAY_SERVER;
#else
	return "https://hollycast-netplay-rooms.tnt-studios-607.workers.dev";
#endif
}
}
