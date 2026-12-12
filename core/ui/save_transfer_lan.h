// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#if !defined(LIBRETRO) && !defined(TARGET_UWP) && !defined(TARGET_IPHONE) && !defined(__SWITCH__) \
	&& (defined(_WIN32) || defined(__linux__) || defined(__APPLE__) || defined(__ANDROID__) \
		|| defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__))
#define HAVE_SAVE_TRANSFER_LAN
#endif

namespace hostfs { class File; }

namespace save_transfer::lan
{
#ifdef HAVE_SAVE_TRANSFER_LAN
// Direct transfer over trusted LANs. Pairing codes grant one upload and both
// the code and bundle travel in plaintext. The output must be a new stage file.
class Receiver
{
public:
	explicit Receiver(std::unique_ptr<hostfs::File> output);
	~Receiver();
	const std::vector<std::string>& codes() const;
	bool ready() const;
	void finish();

private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};

void validateCode(const std::string& code);
// Sends the entire bundle and waits for the receiver to close its stage file.
void send(const std::string& code, hostfs::File& input, const std::atomic<bool>& cancelled);
#endif
}
