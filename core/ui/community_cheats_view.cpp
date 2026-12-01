// Portions Copyright 2026 The Hollycast Authors
#include "community_cheats.h"
#include "gui_menu.h"
#include "gui_util.h"
#include "emulator.h"
#include "hw/naomi/naomi_cart.h"
#include "hw/naomi/naomi_roms.h"
#include "oslib/http_client.h"
#include "oslib/i18n.h"
#include "oslib/resources.h"
#include "reios/reios.h"

#include <algorithm>
#include <future>

using namespace i18n;

namespace
{
constexpr char catalogPath[] = "cheats/catalog.json";
constexpr char catalogUrl[] = "https://raw.githubusercontent.com/nexus382/Hollycast/dev/resources/cheats/catalog.json";
constexpr char submissionUrl[] = "https://github.com/nexus382/Hollycast/issues/new";

std::string hexDigest(MD5Sum& hash)
{
	static constexpr char hex[] = "0123456789abcdef";
	std::string result;
	for (u8 byte : hash.getDigest())
	{
		result += hex[byte >> 4];
		result += hex[byte & 15];
	}
	return result;
}

template<size_t N>
std::string discField(const char (&field)[N])
{
	const std::string value(field, std::find(field, field + N, '\0'));
	// IP.BIN text can use a legacy encoding. Prefer the UTF-8 display name in that case.
	if (!std::all_of(value.begin(), value.end(), [](unsigned char c) { return c >= 32 && c < 127; }))
		return {};
	return trim_ws(value);
}

GameIdentity currentRelease()
{
	GameIdentity game;
	// fileName can contain the original path when the storage provider has no display name.
	std::string fileName = settings.content.fileName;
	if (fileName.compare(0, 10, "content://") == 0)
	{
		fileName = fileName.substr(0, fileName.find_first_of("?#"));
		fileName = http::urlDecode(fileName.substr(fileName.rfind('/') + 1));
		// A Storage Access Framework document ID can encode both a volume and its folder path.
		fileName = fileName.substr(fileName.find_last_of(':') + 1);
	}
	game.romName = fileName.substr(fileName.find_last_of("/\\") + 1);
	game.title = settings.content.title.empty() || settings.content.title.find_first_of("/\\") != std::string::npos
			? get_file_basename(game.romName) : settings.content.title;
	game.gameId = settings.content.gameId;
	game.ramSize = RAM_SIZE;
	if (settings.platform.isConsole())
	{
		game.system = "dreamcast";
		if (std::memcmp(ip_meta.hardware_id, "SEGA SEGAKATANA", 15) == 0)
		{
			const auto title = discField(ip_meta.software_name);
			if (!title.empty())
				game.title = title;
			const auto area = discField(ip_meta.area_symbols);
			for (const auto& territory : { std::make_pair('J', "JPN"), std::make_pair('U', "USA"), std::make_pair('E', "EUR") })
				if (area.find(territory.first) != std::string::npos)
				{
					if (!game.region.empty())
						game.region += "/";
					game.region += territory.second;
				}
			game.version = discField(ip_meta.product_version);
			game.discNumber = discField(ip_meta.disk_num);
			game.releaseDate = discField(ip_meta.release_date);
			// Disc number and mastering date distinguish releases sharing a product ID.
			MD5Sum header;
			game.fingerprint = hexDigest(header.add(ip_meta));
			game.fingerprintAlgo = "ip-header-md5";
		}
	}
	else
	{
		game.system = settings.platform.isNaomi2() ? "naomi2" : settings.platform.isAtomiswave()
				? "atomiswave" : settings.platform.isSystemSP() ? "systemsp" : "naomi";
		game.releaseDate = settings.content.arcadeReleaseDate;
		const unsigned mask = settings.content.arcadeRegionMask;
		if (mask && mask != 0xff)
		{
			if (settings.platform.isSystemSP() && (mask & ~14u) == 0)
			{
				if (mask & 2) game.region = "JPN";
				if (mask & 4) game.region += game.region.empty() ? "USA" : "/USA";
				if (mask & 8) game.region += game.region.empty() ? "Export" : "/Export";
			}
			else
				game.region = strprintf("ROM mask 0x%02X", mask);
		}
		if (CurrentCartridge != nullptr && CurrentCartridge->game != nullptr)
		{
			const Game& set = *CurrentCartridge->game;
			game.title = set.description;
			game.gameId = set.parent_name && *set.parent_name ? set.parent_name : set.name;
			game.fingerprint = set.name;
			game.fingerprintAlgo = "arcade-set";
		}
	}
	return game;
}

void showRelease(const GameIdentity& game)
{
	ImGui::TextWrapped("%s", game.title.c_str());
	ImGui::TextWrapped("%s: %s", T("ROM"), game.romName.c_str());
	ImGui::TextWrapped("%s: %s   %s: %s", T("Region"), game.region.empty() ? T("Unknown") : game.region.c_str(),
			T("Version"), game.version.empty() ? T("Unknown") : game.version.c_str());
	if (!game.gameId.empty())
		ImGui::TextWrapped("%s: %s", T("Game ID"), game.gameId.c_str());
	if (!game.discNumber.empty())
		ImGui::TextWrapped("%s: %s", T("Disc"), game.discNumber.c_str());
	if (!game.releaseDate.empty())
		ImGui::TextWrapped("%s: %s", T("Release date"), game.releaseDate.c_str());
	if (game.fingerprintAlgo == "arcade-set")
		ImGui::TextWrapped("%s: %s", T("ROM set"), game.fingerprint.c_str());
}

struct Catalog
{
	std::vector<CommunityCheatEntry> entries;
	std::string error;
};

Catalog bundledCatalog()
{
	Catalog catalog;
	size_t size = 0;
	auto data = resource::load(catalogPath, size);
	if (data)
		parseCommunityCatalog(std::string(reinterpret_cast<const char*>(data.get()), size), catalog.entries, catalog.error);
	else
		catalog.error = T("Cannot read bundled cheat catalog");
	return catalog;
}

Catalog downloadCatalog()
{
	Catalog catalog;
	std::vector<u8> bytes;
	http::init();
	if (!http::success(http::get(catalogUrl, bytes)))
		catalog.error = "Could not refresh the community cheat catalog.";
	else
		parseCommunityCatalog(std::string(bytes.begin(), bytes.end()), catalog.entries, catalog.error);
	return catalog;
}

void browseCatalog(const GameIdentity& release)
{
	static Catalog catalog = bundledCatalog();
	static std::future<Catalog> refresh;
	static bool allGames = false;
	if (refresh.valid() && refresh.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
	{
		try {
			auto updated = refresh.get();
			if (updated.error.empty())
				catalog = std::move(updated);
			else
				catalog.error = std::move(updated.error);
		} catch (const std::exception& e) {
			catalog.error = e.what();
		}
	}
	{
		DisabledScope disabled(refresh.valid());
		if (ImGui::Button(refresh.valid() ? T("Refreshing...") : T("Refresh catalog")))
		{
			try {
				refresh = std::async(std::launch::async, downloadCatalog);
			} catch (const std::exception& e) {
				catalog.error = e.what();
			}
		}
	}
	ImGui::SameLine();
	ImGui::Checkbox(T("Show all games"), &allGames);
	if (!catalog.error.empty())
		ImGui::TextWrapped("%s", catalog.error.c_str());
	bool any = false;
	for (const auto& entry : catalog.entries)
	{
		const bool related = cheatIsForGame(entry, release);
		if (!related && !allGames)
			continue;
		any = true;
		ImGui::PushID(entry.id.c_str());
		ImGui::Separator();
		ImGui::TextWrapped("%s", entry.title.c_str());
		showRelease(entry.identity);
		ImGui::TextWrapped("%s: %s", T("Submitted release"), entry.testedWorking ? T("Working") : T("Untested"));
		if (!entry.testedReleases.empty() && ImGui::TreeNode(T("Other confirmed releases")))
		{
			for (const GameIdentity& tested : entry.testedReleases)
				showRelease(tested);
			ImGui::TreePop();
		}
		if (related)
		{
			ImGui::TextWrapped("%s: %s", T("Your release"), cheatWorksOnRelease(entry, release) ? T("Working") : T("Untested"));
			if (communityCheatUsesGlobalControls(entry.operations))
				ImGui::TextWrapped("%s", T("This entry includes a gate or delay that affects all enabled local cheats. Enable every row added for this entry before resuming."));
			const bool fits = communityCheatFits(entry.operations, release.ramSize);
			DisabledScope disabled(!fits);
			if (ImGui::Button(T("Add disabled to local cheats")))
			{
				try {
					cheatManager.addLocalCheats(entry.title, entry.operations);
					catalog.error = T("Added to local cheats");
				} catch (const FlycastException& e) {
					catalog.error = e.what();
				}
			}
		}
		ImGui::PopID();
	}
	if (!any)
		ImGui::TextWrapped("%s", T("No community cheats listed yet for this selection."));
}

bool copyText(const std::string& text)
{
#if defined(TARGET_IPHONE) || (defined(__ANDROID__) && !defined(USE_SDL))
	if (!os_CopyText(text))
	{
		gui_error(T("Could not copy to the system clipboard."));
		return false;
	}
#else
	ImGui::SetClipboardText(text.c_str());
#endif
	return true;
}

void shareCheat(const CommunityCheatEntry& entry, bool userTested)
{
	auto json = serializeCheatSubmission(entry, userTested);
	if (json.empty())
	{
		gui_error(T("This cheat cannot be shared in the community format."));
		return;
	}
	const std::string subject = "Cheat submission - " + entry.identity.title + " - " + entry.title;
	std::string url = std::string(submissionUrl) + "?title=" + http::urlEncode(subject);
	const std::string body = "\n```json\n" + json + "\n```\n";
	auto query = "&body=" + http::urlEncode(body);
	// Long multi-write codes can exceed the platform's URL limit. Keep the whole entry on the clipboard.
	if (url.size() + query.size() <= 2000)
		url += query;
	else
	{
		if (!copyText(body))
			return;
		const auto& game = entry.identity;
		const std::string summary = game.title + "\nROM: " + game.romName + "\nGame ID: " + game.gameId
				+ "\nRegion: " + game.region + "\nVersion: " + game.version + "\nDisc: " + game.discNumber
				+ "\nRelease date: " + game.releaseDate + "\n\nPaste the copied cheat data below.\n";
		query = "&body=" + http::urlEncode(summary);
		url = url.size() + query.size() <= 2000 ? url + query : std::string(submissionUrl)
				+ "?body=Paste%20the%20copied%20cheat%20submission%20here.";
	}
	if (!GuiMenu::openUrlInShell(url.c_str()))
	{
		if (copyText(body))
			gui_error(T("Cheat copied. Paste it into a new issue at github.com/nexus382/Hollycast."));
	}
}
}

void drawCommunityCheats()
{
	static GameIdentity release;
	static CommunityCheatEntry submission;
	static std::vector<CommunityCheatSelection> localCheats;
	static bool userTested = false;
	if (ImGui::Button(T("Community cheats")))
	{
		release = currentRelease();
		ImGui::OpenPopup("communityCatalog");
	}
	centerNextWindow();
	ImGui::SetNextWindowSize(min(ImGui::GetIO().DisplaySize, ScaledVec2(620, 510)), ImGuiCond_Appearing);
	if (ImGui::BeginPopupModal("communityCatalog", nullptr, ImGuiWindowFlags_NoTitleBar))
	{
		if (ImGui::Button(T("Close")))
			ImGui::CloseCurrentPopup();
		showRelease(release);
		if (ImGui::Button(T("Copy release details")))
			copyText(serializeReleaseDetails(release));
		browseCatalog(release);
		ImGui::EndPopup();
	}

	ImGui::SameLine();
	if (ImGui::Button(T("Submit a cheat")))
	{
		submission = {};
		userTested = false;
		submission.identity = currentRelease();
		std::vector<Cheat> operations;
		operations.reserve(cheatManager.cheatCount());
		for (size_t i = 0; i < cheatManager.cheatCount(); ++i)
			operations.push_back(cheatManager.cheatAt(i));
		localCheats = communityCheatSelections(operations, RAM_SIZE);
		ImGui::OpenPopup("communitySubmit");
	}
	centerNextWindow();
	ImGui::SetNextWindowSize(min(ImGui::GetIO().DisplaySize, ScaledVec2(620, 510)), ImGuiCond_Appearing);
	if (!ImGui::BeginPopupModal("communitySubmit", nullptr, ImGuiWindowFlags_NoTitleBar))
		return;
	if (ImGui::Button(T("Close")))
		ImGui::CloseCurrentPopup();
	showRelease(submission.identity);
	ImGui::Separator();
	if (localCheats.empty())
		ImGui::TextWrapped("%s", T("There are no local cheats to share."));
	else
		ImGui::TextWrapped("%s", T("Choose a local cheat to share."));
	if (std::any_of(localCheats.begin(), localCheats.end(), [](const auto& cheat) { return cheat.operations.empty(); }))
		ImGui::TextWrapped("%s", T("Only complete, supported sequences can be shared. Partial imports, conditional writes, split groups, and gates or delays that affect other local cheats can prevent sharing."));
	for (size_t i = 0; i < localCheats.size(); ++i)
	{
		const auto& cheat = localCheats[i];
		ImGui::PushID(static_cast<int>(i));
		{
			DisabledScope disabled(cheat.operations.empty());
			if (ImGui::Selectable(cheat.title.empty() ? T("(Unnamed cheat)") : cheat.title.c_str(),
					false, ImGuiSelectableFlags_NoAutoClosePopups))
			{
				submission.title = cheat.title;
				submission.operations = cheat.operations;
				userTested = false;
				submission.id = "submission";
				const std::string seed = serializeCommunityCheat(submission);
				if (seed.empty())
				{
					submission.operations.clear();
					gui_error(T("This cheat cannot be shared in the community format."));
				}
				else
				{
					MD5Sum hash;
					submission.id = hexDigest(hash.add(seed.data(), static_cast<unsigned long>(seed.size())));
				}
			}
		}
		ImGui::PopID();
	}
	if (!submission.operations.empty())
	{
		ImGui::Separator();
		ImGui::TextWrapped("%s", submission.title.c_str());
		if (communityCheatUsesGlobalControls(submission.operations))
			ImGui::TextWrapped("%s", T("This sequence contains a gate or delay that affects all enabled local cheats."));
		ImGui::Checkbox(T("I tested this cheat and it works on this release"), &userTested);
		ImGui::TextWrapped("%s", T("The maintainer reviews each submission and verifies compatibility before publication."));
		if (ImGui::Button(T("Review submission on GitHub")))
			shareCheat(submission, userTested);
	}
	ImGui::EndPopup();
}
