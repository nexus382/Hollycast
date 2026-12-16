// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include <memory>
#include <string>
#include <vector>

namespace ggpo
{
bool validQuickPeer(const std::string& peer, bool host);

class LanDiscovery
{
public:
	enum class Role { Host, Guest };

	explicit LanDiscovery(Role role);
	~LanDiscovery();
	LanDiscovery(const LanDiscovery&) = delete;
	LanDiscovery& operator=(const LanDiscovery&) = delete;

	bool available() const;
	void poll(const std::string& approvedGuest = {}, int gameplayPort = 0);
	const std::vector<std::string>& peers() const;

private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};
}
