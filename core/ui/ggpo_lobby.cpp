// Portions Copyright 2026 The Hollycast Authors
#include "ggpo_lobby.h"

#ifdef USE_GGPO
#include "gui_util.h"
#include "game_scanner.h"
#include "settings_new.h"
#ifdef HOLLYCAST_HAVE_WEBRTC
#include "settings_new_internal.h"
#include "network/ggpo_room.h"
#include "network/play_server.h"
#include "cfg/cfg.h"
#include "util/worker_thread.h"
#endif

using i18n::T;

void GgpoLobby::open(const GameMedia& game)
{
	path = game.path;
	title = game.name.empty() ? game.fileName : game.name;
#ifdef HOLLYCAST_HAVE_WEBRTC
	session = { {}, false, false };
	roomServer = config::loadStr("network", "NetplayRoomServer", playserver::defaultOrigin());
#else
	session = { {}, false, true };
#endif
	rematch = false;
	page = Page::SelectRole;
}

bool GgpoLobby::drawConnection()
{
	ImGui::TextUnformatted(session.host ? T("Host Game (Player 1)") : T("Join Game (Player 2)"));
	if (session.lan)
	{
		using Discovery = ggpo::LanDiscovery;
		if (!discovery)
			discovery = std::make_unique<Discovery>(session.host ? Discovery::Role::Host : Discovery::Role::Guest);
		discovery->poll();
		if (!discovery->available())
			ImGui::TextWrapped("%s", T("Nearby search is unavailable. Enter the other player's address below."));
		else
		{
			ImGui::TextWrapped("%s", session.host
					? T("Ask Player 2 to open Join Game on this network. Confirm their address before selecting it.")
					: T("Keep this open while Player 1 selects your address. Then select their host below."));
			if (discovery->peers().empty())
				ImGui::TextDisabled("%s", T("Looking for players..."));
			for (const auto& peer : discovery->peers())
			{
				const std::string action = std::string(session.host ? T("Host for") : T("Join")) + " " + peer;
				if (ImGui::Button(action.c_str(), ImVec2(-1, 0)))
				{
					session.peer = peer;
					return true;
				}
			}
		}
		SettingsNew::renderGgpoLocalAddresses();
		if (!ImGui::CollapsingHeader(T("Enter address manually")))
			return false;
	}

	ImGui::TextWrapped("%s", session.host ? T("Player 2's IPv4 address") : T("Player 1's IPv4 address and optional port"));
	ImGui::SetNextItemWidth(-1);
	InputText("##peer", &session.peer, ImGuiInputTextFlags_CharsNoBlank);
	const bool valid = ggpo::validQuickPeer(session.peer, session.host);
	if (!valid && !session.peer.empty())
		ImGui::TextWrapped("%s", session.host
				? T("Use an IPv4 address without a port, for example 192.168.1.20.")
				: T("Use an IPv4 address, optionally followed by a port from 1 to 65534, for example 192.168.1.20:19713."));
	{
		DisabledScope disabled(!valid);
		if (ImGui::Button(session.host ? T("Start Hosting") : T("Join Game"), ImVec2(-1, 0)) && valid)
			return true;
	}
	if (!session.lan)
		SettingsNew::renderGgpoInternetAddress(session.host);
	return false;
}

#ifdef HOLLYCAST_HAVE_WEBRTC
static WorkerThread roomCleanup("RoomCleanup");

static void drawInviteInput(const char *label, std::string& input)
{
	ImGui::TextWrapped("%s", label);
	ImGui::SetNextItemWidth(-1);
	InputText("##invite", &input, ImGuiInputTextFlags_CharsNoBlank);
	if (ImGui::Button(T("Paste")))
	{
#ifdef __ANDROID__
		input = os_PasteNetplayCode();
#else
		if (const char *text = ImGui::GetClipboardText())
			input = text;
#endif
	}
	if (input.size() > 16416)
		ImGui::TextWrapped("%s", T("This code is too long. Copy just the invite or reply."));
}

bool GgpoLobby::drawRoom()
{
	using Room = ggpo::PrivateRoom;
	using Stage = Room::Stage;
	ImGui::TextUnformatted(session.host ? T("Host a private room") : T("Join a private room"));
	if (!session.room)
	{

		const bool manual = roomServer.empty();
		const bool valid = playserver::validOrigin(roomServer);
		if (!valid)
			ImGui::TextWrapped("%s", T("Invalid room server. Check NetplayRoomServer in the network configuration."));
		if (!session.host)
			drawInviteInput(manual ? T("Paste the full invite from Player 1.") : T("Enter the eight-digit room code from Player 1."), invite);
		else
			ImGui::TextWrapped("%s", manual ? T("Send the invite to Player 2, then paste their reply.")
					: T("Create a code and share it with Player 2. Both players confirm before starting."));
		ImGui::TextWrapped("%s", T("Private rooms use WebRTC, Google's STUN server and your configured TURN relay if needed. Share codes only with your other player."));
		DisabledScope disabled(!valid || (!session.host && (invite.empty() || invite.size() > 16416)));
		if (ImGui::Button(!session.host ? T("Connect") : manual ? T("Create Invite") : T("Create Room Code"), ImVec2(-1, 0)))
		{
			Room::Options options{ roomServer, "stun:stun.l.google.com:19302", config::RemotePlayTurnUrl.get(),
					config::RemotePlayTurnUsername.get(), config::RemotePlayTurnPassword.get() };
			// Full invites are self-contained even on a preconfigured build.
			if (!session.host && invite.compare(0, 4, "HC3-") == 0 && invite.find('.') != std::string::npos)
				options.server.clear();
			session.room = std::make_shared<Room>(session.host, std::move(options), std::move(invite));
			invite.clear();
		}
		return false;
	}

	const auto progress = session.room->progress();
	ImGui::TextWrapped("%s", progress.status.c_str());
	if (!progress.share.empty())
	{
		const bool roomCode = progress.share.size() == 8;
		if (roomCode)
			ImGui::Text("%.4s %.4s", progress.share.c_str(), progress.share.c_str() + 4);
		if (ImGui::Button(roomCode ? T("Copy Room Code") : session.host ? T("Copy Invite") : T("Copy Reply")))
		{
#ifdef __ANDROID__
			os_CopySensitiveTextToClipboard(progress.share.c_str());
#else
			ImGui::SetClipboardText(progress.share.c_str());
#endif
		}
		if (progress.share.size() <= 2000 && ImGui::CollapsingHeader(T("Show QR Code")))
			SettingsNew::RenderPairingQrCode(progress.share);
	}
	if (progress.stage == Stage::EnterReply)
	{
		drawInviteInput(T("Player 2's reply"), invite);
		DisabledScope disabled(invite.empty() || invite.size() > 16416);
		if (ImGui::Button(T("Check Reply"), ImVec2(-1, 0)))
		{
			session.room->submitReply(std::move(invite));
			invite.clear();
		}
	}
	else if (progress.stage == Stage::Verify)
	{
		ImGui::TextUnformatted(progress.relay ? T("Encrypted via relay") : T("Encrypted direct connection"));
		ImGui::TextUnformatted(progress.check.c_str());
		ImGui::TextWrapped("%s", T("If the codes differ, go back. Starting shares Player 1's console flash and A1 card with Player 2."));
		if (ImGui::Button(T("Codes Match — Start Game"), ImVec2(-1, 0)))
			session.room->approve();
	}
	else if (progress.stage == Stage::Failed && ImGui::Button(T("Try Again")))
		session.room.reset();
	else if (progress.stage == Stage::Ready)
	{
		// GGPO identifies the single datagram peer by a synthetic local endpoint.
		session.peer = "127.0.0.1";
		return true;
	}
	return false;
}
#endif

bool GgpoLobby::draw()
{
	if (page == Page::Closed)
	{
		// A cancelled load can go straight back to the library.
		discovery.reset();
		return false;
	}
	const char *id = "###PlayOnline";
	if (!ImGui::IsPopupOpen(id))
		ImGui::OpenPopup(id);
	centerNextWindow();
	const ImVec2 viewport = ImGui::GetMainViewport()->WorkSize;
	const float width = std::min(viewport.x * 0.94f, uiScaled(460.f));
	ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0), ImVec2(width, viewport.y * 0.93f));
	const std::string label = std::string(T("Play Online")) + id;
	if (!ImGui::BeginPopupModal(label.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize
			| ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_DragScrolling))
		return false;

	ImguiStyleVar padding(ImGuiStyleVar_FramePadding, ScaledVec2(12, 9));
	ImGui::TextWrapped("%s", title.c_str());
	ImGui::Separator();
#ifdef HOLLYCAST_HAVE_WEBRTC
	ImGui::TextUnformatted(T("Private Room"));
#else
	// Let internet players opt out before Join Game sends its first LAN probe.
	if (ImGui::RadioButton(T("Nearby"), session.lan) && !session.lan)
	{
		session.lan = true;
		session.peer.clear();
	}
	ImGui::SameLine();
	if (ImGui::RadioButton(T("Internet"), !session.lan) && session.lan)
	{
		session.lan = false;
		session.peer.clear();
		discovery.reset();
	}
#endif
	const bool choosing = page == Page::SelectRole;
	bool launch = false;
	if (choosing)
	{
		ImGui::TextWrapped("%s", T("Use the same game and version on both devices. HollyCast sets up two controllers and tests the connection automatically."));
		ImGui::TextWrapped("%s", T("Play only with someone you trust. Player 1 shares console flash and the entire A1 memory card. Player 2 uses temporary copies."));
#ifdef HOLLYCAST_HAVE_WEBRTC
		if (!roomServer.empty())
			ImGui::TextWrapped("%s", T("Player 1 creates an eight-digit code. Player 2 enters it to join."));
#else
		ImGui::TextWrapped("%s", session.lan ? T("Join Game searches the local network.")
				: T("Exchange public IPv4 addresses privately with the other player."));
#endif
		const bool host = ImGui::Button(T("Host Game (Player 1)"), ImVec2(-1, 0));
		const bool join = ImGui::Button(T("Join Game (Player 2)"), ImVec2(-1, 0));
		if (host || join)
		{
			session.host = host;
			page = Page::Connect;
		}
	}
	else
#ifdef HOLLYCAST_HAVE_WEBRTC
		launch = drawRoom();
#else
		launch = drawConnection();
#endif

	ImGui::Separator();
	const bool back = ImGui::Button(choosing ? T("Cancel") : T("Back"), ImVec2(-1, 0))
			|| ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false);
	if (launch || back)
	{
#ifdef HOLLYCAST_HAVE_WEBRTC
		invite.clear();
		if (!launch && session.room)
		{
			// A platform HTTP call may still be returning. Keep Back responsive
			// and let the cleanup thread join the cancelled worker.
			session.room->cancel();
			roomCleanup.run([room = std::move(session.room)]() mutable { room.reset(); });
		}
#endif
		if (!launch || !session.host)
			discovery.reset();
		if (launch || choosing)
		{
			ImGui::CloseCurrentPopup();
			page = Page::Closed;
		}
		else
		{
			session.peer.clear();
			page = Page::SelectRole;
		}
	}
	ImGui::EndPopup();
	return launch;
}

void GgpoLobby::advertise(int port)
{
	if (discovery && port > 0)
		discovery->poll(session.peer, port);
}

void GgpoLobby::finishStartup(bool connected)
{
	discovery.reset();
	rematch = connected;
	session.peer.clear();
}

void GgpoLobby::drawRematch()
{
	if (!rematch)
		return;
	ImGui::TextWrapped("%s", title.c_str());
	if (ImGui::Button(T("Play Again")))
	{
		// Start a new handshake. Never reset one peer inside a live GGPO session.
		page = Page::SelectRole;
		rematch = false;
	}
	ImGui::SameLine();
	if (ImGui::Button(T("Dismiss")))
		rematch = false;
	ImGui::Separator();
}
#endif
