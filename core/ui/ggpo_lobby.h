// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include "build.h"

#ifdef USE_GGPO
#include "network/ggpo.h"
#include "network/ggpo_lan.h"

struct GameMedia;

class GgpoLobby
{
public:
	void open(const GameMedia& game);
	bool draw();
	void advertise(int port);
	void finishStartup(bool connected);
	void drawRematch();

	std::string path;
	std::string title;
	ggpo::QuickSession session;

private:
	enum class Page { Closed, SelectRole, Connect };
	Page page = Page::Closed;
	bool rematch = false;
#ifdef HOLLYCAST_HAVE_WEBRTC
	std::string roomServer;
	std::string invite;
	bool drawRoom();
#endif
	std::unique_ptr<ggpo::LanDiscovery> discovery;
	bool drawConnection();
};
#endif
