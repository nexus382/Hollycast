// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <chrono>

namespace remoteplay {

// The socket thread and the ordered RTC callback share this state under
// the input lock. Transport pongs alone never prove that controls are live.
class PhoneInputRoute
{
	using Clock = std::chrono::steady_clock;
	static constexpr auto staleAfter = std::chrono::milliseconds(350);
	static constexpr auto disconnectAfter = std::chrono::seconds(3);
	Clock::time_point lastInput;
	bool direct = false;
	bool suspended = false;
	bool started = false;

public:
	explicit PhoneInputRoute(Clock::time_point now) : lastInput(now) {}

	Clock::time_point deadline() const {
		return lastInput + (started && !suspended ? staleAfter : disconnectAfter);
	}

	bool expired(Clock::time_point now) const {
		return now >= lastInput + disconnectAfter;
	}

	bool suspendIfStale(Clock::time_point now) {
		if (!started || suspended || now < deadline())
			return false;
		suspended = true;
		return true;
	}

	// An ordered fence switches ownership only after earlier socket input.
	// Once stale, discard the backlog until the browser confirms a neutral
	// reset on the socket. Late data-channel callbacks stay fenced out.
	bool select(bool useDirect) {
		if (suspended)
			return false;
		direct = useDirect;
		return true;
	}

	bool resume(Clock::time_point now) {
		if (!suspended || expired(now))
			return false;
		suspended = direct = false;
		lastInput = now;
		return true;
	}

	bool accept(bool fromDirect, Clock::time_point now) {
		if (suspended || direct != fromDirect || now >= deadline())
			return false;
		started = true;
		lastInput = now;
		return true;
	}
};

} // namespace remoteplay
