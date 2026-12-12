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
// Derived from duckstation: https://github.com/stenzek/duckstation/blob/master/src/core/achievements.cpp
// SPDX-FileCopyrightText: 2019-2023 Connor McLaughlin <stenzek@gmail.com>
// SPDX-License-Identifier: (GPL-3.0 OR CC-BY-NC-ND-4.0)
#include "achievements.h"
#include "serialize.h"
#ifdef USE_RACHIEVEMENTS
#include "cfg/cfg.h"
#include "audio/ui_sound.h"
#include "oslib/directory.h"
#include "oslib/http_client.h"
#include "hw/sh4/sh4_mem.h"
#include "ui/gui_achievements.h"
#include "imgread/common.h"
#include "cfg/option.h"
#include "oslib/oslib.h"
#include "emulator.h"
#include "stdclass.h"
#include "oslib/i18n.h"
#include "version.h"
#if defined(_WIN32) && !defined(TARGET_UWP)
#include "ui/gui.h"
#include <rc_client_raintegration.h>
#include <windows.h>
HWND getNativeHwnd();
#endif
#include <cassert>
#include <chrono>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <rc_api_editor.h>
#include <rc_api_runtime.h>
#include <rc_client.h>
#include <rc_hash.h>
#include <unordered_map>
#include <sstream>
#include <atomic>
#include <cstring>
#include <utility>
#include <xxhash.h>
#include <functional>
#include "util/worker_thread.h"
#include "util/periodic_thread.h"

namespace achievements
{

// The DLL may request a reset from inside a menu command or a frame callback.
// Never tear down the live client on either stack.
static std::atomic_bool hardcoreRestart {};

class Achievements
{
public:
	Achievements();
	~Achievements();
	bool init();
	void term();
	std::future<void> login(const char *username, const char *password);
	void logout();
	bool isLoggedOn() const { return loggedOn; }
	bool isActive() const { return active; }
	Game getCurrentGame();
	std::vector<Achievement> getAchievementList();
	bool canPause();
	std::string getRichPresence() const
	{
		std::lock_guard<std::mutex> lock(richPresenceMutex);
		return lastRichPresence;
	}
	void serialize(Serializer& ser);
	void deserialize(Deserializer& deser);
	bool isDevToolsLoaded() const { return raintegrationInitialized; }
	bool confirmUnload() const;
	void updateWindow();
	void cancelHardcoreRestart();
	std::vector<DevToolsMenuItem> getDevToolsMenu();
	bool activateDevToolsMenuItem(u32 id);

	static Achievements& Instance();
	void setHostOverride(const std::string& host);

private:
	bool createClient();
	bool shouldUseRAIntegration() const;
	std::string getGameHash();
	void loadGame();
	void gameLoaded(int result, const char *errorMessage);
	void unloadGame();
	void pauseGame();
	void resumeGame();
	void beginLoginWithStoredToken();
	void beginLoginWithPassword();
	void loadCache();
	std::string getOrDownloadImage(const char *url);
	std::pair<std::string, bool> getCachedImage(const char *url);
	void diskChange();
	bool mediaReady();
	void asyncTask(std::function<void()>&& f);
	void stopThreads();
#if defined(_WIN32) && !defined(TARGET_UWP)
	void ensureRAIntegrationLoaded();
	static void raintegrationLoadCallback(int result, const char *error_message, rc_client_t *client, void *userdata);
	static void raintegrationWriteMemory(u32 address, u8 *buffer, u32 num_bytes, rc_client_t *client);
	static void raintegrationGetGameName(char *buffer, u32 buffer_size, rc_client_t *client);
	static void raintegrationEventHandler(const rc_client_raintegration_event_t *event, rc_client_t *client);
#endif

	static void clientLoginWithTokenCallback(int result, const char *error_message, rc_client_t *client, void *userdata);
	static void clientLoginWithPasswordCallback(int result, const char *error_message, rc_client_t *client, void *userdata);
	void authenticationSuccess(const rc_client_user_t *user);
	static void clientMessageCallback(const char *message, const rc_client_t *client);
	static u32 clientReadMemory(u32 address, u8 *buffer, u32 num_bytes, rc_client_t *client);
	static void clientServerCall(const rc_api_request_t *request, rc_client_server_callback_t callback,
			void *callback_data, rc_client_t *client);
	static void clientEventHandler(const rc_client_event_t *event, rc_client_t *client);
	void handleResetEvent(const rc_client_event_t *event);
	void handleUnlockEvent(const rc_client_event_t *event);
	void handleAchievementChallengeIndicatorShowEvent(const rc_client_event_t *event);
	void handleAchievementChallengeIndicatorHideEvent(const rc_client_event_t *event);
	void handleGameCompleted(const rc_client_event_t *event);
	void handleShowAchievementProgress(const rc_client_event_t *event);
	void handleHideAchievementProgress(const rc_client_event_t *event);
	void handleUpdateAchievementProgress(const rc_client_event_t *event);
	void handleLeaderboardStarted(const rc_client_event_t *event);
	void handleLeaderboardFailed(const rc_client_event_t *event);
	void handleLeaderboardSubmitted(const rc_client_event_t *event);
	void handleShowLeaderboardTracker(const rc_client_event_t *event);
	void handleHideLeaderboardTracker(const rc_client_event_t *event);
	void handleUpdateLeaderboardTracker(const rc_client_event_t *event);
	static void emuEventCallback(Event event, void *arg);

	rc_client_t *rc_client = nullptr;
	std::atomic_bool loggedOn {};
	// A filename is available before per-game settings (including Hardcore) are final.
	std::atomic_bool gameReady {};
	std::atomic_bool loadingGame {};
	std::atomic_bool active {};
	enum class MediaState { Ready, Checking, Invalid };
	std::atomic<MediaState> mediaState { MediaState::Ready };
	std::optional<std::string> nextMediaHash;
	bool paused = false;
	std::string lastError;
	mutable std::mutex richPresenceMutex;
	std::string lastRichPresence;
	std::chrono::steady_clock::time_point nextRichPresenceUpdate{};
	std::string cachePath;
	std::unordered_map<u64, std::string> cacheMap;
	std::mutex cacheMutex;
	WorkerThread taskThread {"RA-background"};

	PeriodicThread idleThread { "RA-idle", [this]() {
		if (active)
			rc_client_idle(rc_client);
	}};
	// SDK calls can complete inline or on the HTTP worker. Keep credentials alive
	// for the entire async request and serialize only the login state transitions.
	struct PasswordLogin
	{
		std::string username;
		std::string password;
		std::promise<void> result;
	};
	std::recursive_mutex loginMutex;
	std::optional<PasswordLogin> passwordLogin;
	bool tokenLogin = false;
	bool raintegrationLoading = false;
	std::atomic_bool raintegrationInitialized {};
};

bool init() {
	return Achievements::Instance().init();
}

void term() {
	Achievements::Instance().term();
}

std::future<void> login(const char *username, const char *password) {
	return Achievements::Instance().login(username, password);
}

void logout() {
	Achievements::Instance().logout();
}

bool isLoggedOn() {
	return Achievements::Instance().isLoggedOn();
}

bool isActive() {
	return Achievements::Instance().isActive();
}

Game getCurrentGame() {
	return Achievements::Instance().getCurrentGame();
}

std::vector<Achievement> getAchievementList() {
	return Achievements::Instance().getAchievementList();
}

bool hardcoreRestartPending() {
	return hardcoreRestart;
}

void cancelHardcoreRestart() {
	Achievements::Instance().cancelHardcoreRestart();
}

bool confirmUnload() {
	return Achievements::Instance().confirmUnload();
}

void updateWindow() {
	Achievements::Instance().updateWindow();
}

bool areDevToolsLoaded() {
	return Achievements::Instance().isDevToolsLoaded();
}

std::vector<DevToolsMenuItem> getDevToolsMenu() {
	return Achievements::Instance().getDevToolsMenu();
}

bool activateDevToolsMenuItem(u32 id) {
	return Achievements::Instance().activateDevToolsMenuItem(id);
}

bool canPause() {
	return Achievements::Instance().canPause();
}

void setHostOverride(const std::string& host) {
	Achievements::Instance().setHostOverride(host);
}

void serialize(Serializer& ser) {
	Achievements::Instance().serialize(ser);
}
void deserialize(Deserializer& deser) {
	Achievements::Instance().deserialize(deser);
}

Achievements& Achievements::Instance() {
	static Achievements instance;
	return instance;
}
// create the instance at start up
OnLoad _([]() { Achievements::Instance(); });

Achievements::Achievements()
{
	EventManager::listen(Event::Start, emuEventCallback, this);
	EventManager::listen(Event::Terminate, emuEventCallback, this);
	EventManager::listen(Event::Pause, emuEventCallback, this);
	EventManager::listen(Event::Resume, emuEventCallback, this);
	EventManager::listen(Event::DiskChange, emuEventCallback, this);
	EventManager::listen(Event::Reset, emuEventCallback, this);
	EventManager::listen(Event::VBlank, emuEventCallback, this);
	idleThread.setPeriod(1000);
}

Achievements::~Achievements()
{
	term();
	EventManager::unlisten(Event::Start, emuEventCallback, this);
	EventManager::unlisten(Event::Terminate, emuEventCallback, this);
	EventManager::unlisten(Event::Pause, emuEventCallback, this);
	EventManager::unlisten(Event::Resume, emuEventCallback, this);
	EventManager::unlisten(Event::DiskChange, emuEventCallback, this);
	EventManager::unlisten(Event::Reset, emuEventCallback, this);
	EventManager::unlisten(Event::VBlank, emuEventCallback, this);
}

void Achievements::asyncTask(std::function<void()>&& f) {
	taskThread.run(std::move(f));
}

void Achievements::stopThreads() {
	idleThread.stop();
	taskThread.stop();
}

bool Achievements::shouldUseRAIntegration() const
{
#if defined(_WIN32) && !defined(TARGET_UWP)
	return config::AchievementsUseRAIntegration.get();
#else
	return false;
#endif
}

bool Achievements::init()
{
	std::lock_guard<std::recursive_mutex> lock(loginMutex);
	if (rc_client != nullptr)
		return true;

	if (!createClient())
		return false;

	rc_client_set_event_handler(rc_client, clientEventHandler);
	rc_client_set_hardcore_enabled(rc_client, 0);
	loadCache();
#if defined(_WIN32) && !defined(TARGET_UWP)
	if (shouldUseRAIntegration())
	{
		ensureRAIntegrationLoaded();
		return true;
	}
#endif
	beginLoginWithStoredToken();
	return true;
}

bool Achievements::createClient()
{
	http::init();
	rc_client = rc_client_create(clientReadMemory, clientServerCall);
	if (rc_client == nullptr)
	{
		WARN_LOG(COMMON, "Can't create RetroAchievements client");
		return false;
	}

#if !defined(NDEBUG) || defined(DEBUGFAST)
	rc_client_enable_logging(rc_client, RC_CLIENT_LOG_LEVEL_VERBOSE, clientMessageCallback);
#else
	rc_client_enable_logging(rc_client, RC_CLIENT_LOG_LEVEL_WARN, clientMessageCallback);
#endif

	rc_client_set_userdata(rc_client, this);

	if (!config::AchievementsHostUrl.get().empty()) {
		rc_client_set_host(rc_client, config::AchievementsHostUrl.get().c_str());
	}

	return true;
}

void Achievements::beginLoginWithStoredToken()
{
	if (loggedOn || tokenLogin || passwordLogin || raintegrationLoading
			|| config::AchievementsUserName.get().empty() || config::AchievementsToken.get().empty())
		return;
	tokenLogin = true;
	rc_client_begin_login_with_token(rc_client, config::AchievementsUserName.get().c_str(),
			config::AchievementsToken.get().c_str(), clientLoginWithTokenCallback, this);
}

void Achievements::beginLoginWithPassword()
{
	rc_client_begin_login_with_password(rc_client, passwordLogin->username.c_str(),
			passwordLogin->password.c_str(), clientLoginWithPasswordCallback, this);
}

void Achievements::setHostOverride(const std::string& host)
{
	std::lock_guard<std::recursive_mutex> lock(loginMutex);
	config::AchievementsHostUrl.set(host);
	if (rc_client == nullptr)
		return;
	rc_client_set_host(rc_client, host.c_str());
	// A host change must never promote a running Casual session to Hardcore.
	if (!host.empty())
	{
		rc_client_set_hardcore_enabled(rc_client, 0);
		settings.raHardcoreMode = false;
		beginLoginWithStoredToken();
	}
}

void Achievements::loadCache()
{
	cachePath = get_writable_data_path("achievements/");
	flycast::mkdir(cachePath.c_str(), 0755);
	DIR *dir = flycast::opendir(cachePath.c_str());
	if (dir != nullptr)
	{
		while (true)
		{
			dirent *direntry = flycast::readdir(dir);
			if (direntry == nullptr)
				break;
			std::string name = direntry->d_name;
			if (name == "." || name == "..")
				continue;
			std::string s = get_file_basename(name);
			u64 v = strtoull(s.c_str(), nullptr, 16);
			std::lock_guard<std::mutex> _(cacheMutex);
			cacheMap[v] = name;
		}
		flycast::closedir(dir);
	}
}

static u64 hashUrl(const char *url) {
	return XXH3_64bits(url, strlen(url));
}

std::pair<std::string, bool> Achievements::getCachedImage(const char *url)
{
	u64 hash = hashUrl(url);
	std::lock_guard<std::mutex> _(cacheMutex);
	auto it = cacheMap.find(hash);
	if (it != cacheMap.end()) {
		return std::make_pair(cachePath + it->second, true);
	}
	else
	{
		std::ostringstream stream;
		stream.imbue(std::locale::classic());
		stream << std::hex << hash << ".png";
		return std::make_pair(cachePath + stream.str(), false);
	}
}

std::string Achievements::getOrDownloadImage(const char *url)
{
	u64 hash = hashUrl(url);
	{
		std::lock_guard<std::mutex> _(cacheMutex);
		auto it = cacheMap.find(hash);
		if (it != cacheMap.end())
			return cachePath + it->second;
	}
	std::vector<u8> content;
	std::string content_type;
	int rc = http::get(url, content, content_type);
	if (!http::success(rc))
		return {};
	std::ostringstream stream;
	stream.imbue(std::locale::classic());
	stream << std::hex << hash << ".png";
	std::string localPath = cachePath + stream.str();
	FILE *f = nowide::fopen(localPath.c_str(), "wb");
	if (f == nullptr) {
		WARN_LOG(COMMON, "Can't save image to %s", localPath.c_str());
		return {};
	}
	fwrite(content.data(), 1, content.size(), f);
	fclose(f);
	{
		std::lock_guard<std::mutex> _(cacheMutex);
		cacheMap[hash] = stream.str();
	}
	DEBUG_LOG(COMMON, "RA: downloaded %s to %s", url, localPath.c_str());
	return localPath;
}

void Achievements::term()
{
	gameReady = false;
	if (rc_client == nullptr)
		return;
	unloadGame();
	std::lock_guard<std::recursive_mutex> lock(loginMutex);
	if (passwordLogin)
	{
		passwordLogin->result.set_exception(std::make_exception_ptr(FlycastException(i18n::Ts("Login cancelled"))));
		passwordLogin.reset();
	}
	tokenLogin = false;
	raintegrationLoading = false;
	raintegrationInitialized = false;
	// The SDK owns the external client and unloads RAIntegration on destruction.
	rc_client_destroy(rc_client);
	rc_client = nullptr;
	loggedOn = false;
}

void Achievements::authenticationSuccess(const rc_client_user_t *user)
{
	NOTICE_LOG(COMMON, "RA Login successful");
	std::string url(512, '\0');
	int rc = rc_client_user_get_image_url(user, url.data(), url.size());
	if (rc == RC_OK)
	{
		asyncTask([this, url]()
		{
			std::string image = getOrDownloadImage(url.c_str());
			std::string text = strprintf(i18n::T("User %s authenticated"), config::AchievementsUserName.get().c_str());
			notifier.notify(Notification::Login, image, text, {}, {}, AchievementSound::Login);
		});
	}
	if (gameReady)
		loadGame();
}

void Achievements::clientLoginWithTokenCallback(int result, const char *error_message, rc_client_t *client,
                                                void *userdata)
{
	auto& self = *static_cast<Achievements *>(userdata);
	{
		std::lock_guard<std::recursive_mutex> lock(self.loginMutex);
		self.tokenLogin = false;
		if (result == RC_OK)
			self.loggedOn = true;
	}
	if (result != RC_OK)
	{
		const char *error = error_message ? error_message : rc_error_str(result);
		WARN_LOG(COMMON, "RA Login failed: %s", error);
		notifier.notify(Notification::Login, "", i18n::Ts("RetroAchievements authentication failed"), error);
		return;
	}
	self.authenticationSuccess(rc_client_get_user_info(client));
}

std::future<void> Achievements::login(const char *username, const char *password)
{
	std::lock_guard<std::recursive_mutex> lock(loginMutex);
	if (!init() || loggedOn || tokenLogin || passwordLogin)
	{
		std::promise<void> rejected;
		rejected.set_exception(std::make_exception_ptr(FlycastException(i18n::Ts("RetroAchievements login is unavailable or already in progress."))));
		return rejected.get_future();
	}
	auto& login = passwordLogin.emplace();
	login.username = username;
	login.password = password;
	auto future = login.result.get_future();
	if (!raintegrationLoading)
		beginLoginWithPassword();
	return future;
}

void Achievements::clientLoginWithPasswordCallback(int result, const char *error_message, rc_client_t *client,
                                                   void *userdata)
{
	auto& self = *static_cast<Achievements *>(userdata);
	const auto *user = result == RC_OK ? rc_client_get_user_info(client) : nullptr;
	{
		std::lock_guard<std::recursive_mutex> lock(self.loginMutex);
		if (!self.passwordLogin)
			return;
		auto& promise = self.passwordLogin->result;
		if (!user || !user->token)
		{
			const char *message = result == RC_OK ? i18n::T("No user token returned")
					: (error_message ? error_message : rc_error_str(result));
			promise.set_exception(std::make_exception_ptr(FlycastException(message)));
			self.passwordLogin.reset();
			return;
		}
		config::AchievementsUserName = self.passwordLogin->username;
		config::AchievementsToken = user->token;
		SaveSettings();
		self.loggedOn = true;
		promise.set_value();
		self.passwordLogin.reset();
	}
	self.authenticationSuccess(user);
}

void Achievements::logout()
{
	unloadGame();
	rc_client_logout(rc_client);
	// Reset token in config
	config::AchievementsToken = "";
	SaveSettings();
	loggedOn = false;
}

void Achievements::clientMessageCallback(const char* message, const rc_client_t* client)
{
#if !defined(NDEBUG) || defined(DEBUGFAST)
	DEBUG_LOG(COMMON, "RA: %s", message);
#else
	WARN_LOG(COMMON, "RA error: %s", message);
#endif
}

u32 Achievements::clientReadMemory(u32 address, u8* buffer, u32 num_bytes, rc_client_t* client)
{
	if (buffer == nullptr || num_bytes > RAM_SIZE || address > RAM_SIZE - num_bytes)
		return 0;
#if defined(_WIN32) && !defined(TARGET_UWP)
	// The native inspector can outlive a game and continue polling addresses.
	if (!static_cast<Achievements *>(rc_client_get_userdata(client))->gameReady)
		return 0;
#endif
	address += 0x0C000000;
	switch (num_bytes)
	{
	case 1:
    	*buffer = ReadMem8_nommu(address);
    	break;
	case 2:
		{
			const u16 value = ReadMem16_nommu(address);
			memcpy(buffer, &value, sizeof(value));
		}
		break;
	case 4:
		{
			const u32 value = ReadMem32_nommu(address);
			memcpy(buffer, &value, sizeof(value));
		}
		break;
	default:
		for (u32 i = 0; i < num_bytes; i++)
			buffer[i] = ReadMem8_nommu(address + i);
		break;
	}
	return num_bytes;
}

void Achievements::clientServerCall(const rc_api_request_t *request, rc_client_server_callback_t callback,
                                    void *callback_data, rc_client_t *client)
{
	Achievements *achievements = (Achievements *)rc_client_get_userdata(client);
	std::string url {request->url};
	std::string payload;
	if (request->post_data != nullptr)
		payload = request->post_data;
	std::string contentType;
	if (request->content_type != nullptr)
		contentType = request->content_type;
	achievements->asyncTask([url, contentType, payload, callback, callback_data]() {
		int rc;
		std::vector<u8> reply;
		if (!payload.empty())
		{
			// RAIntegration can issue normal form POSTs without explicitly tagging the content type.
			// The RA server may ignore the body without this and report missing request parameters.
			const char *effectiveContentType = contentType.empty() ? "application/x-www-form-urlencoded" : contentType.c_str();
			rc = http::post(url, payload.c_str(), effectiveContentType, reply);
		}
		else
			rc = http::get(url, reply);
		rc_api_server_response_t rr;
		// No response means a transport failure. Let the SDK queue and retry the award.
		rr.http_status_code = reply.empty() && (rc <= 0 || rc == 408 || rc >= 500)
				? RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR : rc;
		rr.body_length = reply.size();
		rr.body = (const char *)reply.data();
		callback(&rr, callback_data);
	});
}

static void handleServerError(const rc_client_server_error_t* error)
{
	WARN_LOG(COMMON, "RA server error: %s - %s", error->api, error->error_message);
	notifier.notify(Notification::Error, "", error->api, error->error_message);
}

static void notifyError(const std::string& msg)
{
	WARN_LOG(COMMON, "RA error: %s", msg.c_str());
	notifier.notify(Notification::Error, "", msg);
}

void Achievements::clientEventHandler(const rc_client_event_t* event, rc_client_t* client)
{
	Achievements *achievements = (Achievements *)rc_client_get_userdata(client);
	switch (event->type)
	{
	case RC_CLIENT_EVENT_RESET:
		achievements->handleResetEvent(event);
		break;

	case RC_CLIENT_EVENT_ACHIEVEMENT_TRIGGERED:
		achievements->handleUnlockEvent(event);
		break;

	case RC_CLIENT_EVENT_ACHIEVEMENT_CHALLENGE_INDICATOR_SHOW:
		achievements->handleAchievementChallengeIndicatorShowEvent(event);
		break;

	case RC_CLIENT_EVENT_ACHIEVEMENT_CHALLENGE_INDICATOR_HIDE:
		achievements->handleAchievementChallengeIndicatorHideEvent(event);
		break;

	case RC_CLIENT_EVENT_GAME_COMPLETED:
		achievements->handleGameCompleted(event);
		break;

	case RC_CLIENT_EVENT_SERVER_ERROR:
		handleServerError(event->server_error);
		break;

	case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_SHOW:
		achievements->handleShowAchievementProgress(event);
		break;
	case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_HIDE:
		achievements->handleHideAchievementProgress(event);
		break;
	case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_UPDATE:
		achievements->handleUpdateAchievementProgress(event);
		break;

	case RC_CLIENT_EVENT_LEADERBOARD_STARTED:
		achievements->handleLeaderboardStarted(event);
		break;
	case RC_CLIENT_EVENT_LEADERBOARD_FAILED:
		achievements->handleLeaderboardFailed(event);
		break;
	case RC_CLIENT_EVENT_LEADERBOARD_TRACKER_SHOW:
		achievements->handleShowLeaderboardTracker(event);
		break;
	case RC_CLIENT_EVENT_LEADERBOARD_TRACKER_HIDE:
		achievements->handleHideLeaderboardTracker(event);
		break;
	case RC_CLIENT_EVENT_LEADERBOARD_TRACKER_UPDATE:
		achievements->handleUpdateLeaderboardTracker(event);
		break;
	case RC_CLIENT_EVENT_LEADERBOARD_SCOREBOARD:
		// SUBMITTED only means the attempt was sent. The scoreboard confirms acceptance.
		achievements->handleLeaderboardSubmitted(event);
		break;

	case RC_CLIENT_EVENT_DISCONNECTED:
		notifyError(i18n::Ts("RetroAchievements disconnected"));
		break;

	case RC_CLIENT_EVENT_RECONNECTED:
		notifyError(i18n::Ts("RetroAchievements reconnected"));
		break;

	default:
		WARN_LOG(COMMON, "RA: Unhandled event: %u", event->type);
		break;
	}
}

void Achievements::handleResetEvent(const rc_client_event_t *event)
{
	// rc_client_reset only acknowledges a reset. Keep evaluation suspended
	// until the UI has unloaded this game and started a fresh session.
	hardcoreRestart = true;
}

void Achievements::cancelHardcoreRestart()
{
	config::AchievementsHardcoreMode = false;
	settings.raHardcoreMode = false;
	rc_client_set_hardcore_enabled(rc_client, 0);
	// Resume the existing session only after switching back to Casual.
	rc_client_reset(rc_client);
	hardcoreRestart = false;
	SaveSettings();
}

void Achievements::handleUnlockEvent(const rc_client_event_t *event)
{
	const rc_client_achievement_t* cheevo = event->achievement;
	assert(cheevo != nullptr);

	NOTICE_LOG(COMMON, "RA: Achievement %s (%u) for game %s unlocked", cheevo->title, cheevo->id, settings.content.title.c_str());
	const char *format = i18n::T("Achievement %s unlocked!");
	if (cheevo->category == RC_CLIENT_ACHIEVEMENT_CATEGORY_UNOFFICIAL)
		format = i18n::T("Unofficial achievement %s unlocked!");
#if defined(_WIN32) && !defined(TARGET_UWP)
	if (isDevToolsLoaded())
	{
		switch (rc_client_raintegration_get_achievement_state(rc_client, cheevo->id))
		{
		case RC_CLIENT_RAINTEGRATION_ACHIEVEMENT_STATE_LOCAL:
			format = i18n::T("Local achievement %s unlocked!");
			break;
		case RC_CLIENT_RAINTEGRATION_ACHIEVEMENT_STATE_MODIFIED:
			format = i18n::T("Modified achievement %s unlocked locally");
			break;
		case RC_CLIENT_RAINTEGRATION_ACHIEVEMENT_STATE_INSECURE:
			format = i18n::T("Achievement %s unlocked locally");
			break;
		}
	}
#endif
	std::string text = strprintf(format, cheevo->title);
	std::string description(cheevo->description);
	std::string url(512, '\0');
	if (rc_client_achievement_get_image_url(cheevo, cheevo->state, url.data(), url.size()) != RC_OK)
		url.clear();
	asyncTask([this, url, text, description]() {
		std::string image = url.empty() ? std::string{} : getOrDownloadImage(url.c_str());
		notifier.notify(Notification::Unlocked, image, text, description, {}, AchievementSound::Unlock);
	});
}

void Achievements::handleAchievementChallengeIndicatorShowEvent(const rc_client_event_t *event)
{
	const rc_client_achievement_t* cheevo = event->achievement;
	INFO_LOG(COMMON, "RA: Challenge: %s", cheevo->title);
	std::string url(512, '\0');
	int rc = rc_client_achievement_get_image_url(cheevo, RC_CLIENT_ACHIEVEMENT_STATE_UNLOCKED, url.data(), url.size());
	if (rc == RC_OK)
	{
		asyncTask([this, url]() {
			std::string image = getOrDownloadImage(url.c_str());
			notifier.showChallenge(image);
		});
	}
}

void Achievements::handleAchievementChallengeIndicatorHideEvent(const rc_client_event_t *event)
{
	const rc_client_achievement_t* cheevo = event->achievement;
	INFO_LOG(COMMON, "RA: Challenge hidden: %s", cheevo->title);
	std::string url(512, '\0');
	int rc = rc_client_achievement_get_image_url(cheevo, RC_CLIENT_ACHIEVEMENT_STATE_UNLOCKED, url.data(), url.size());
	if (rc == RC_OK)
	{
		asyncTask([this, url]() {
			std::string image = getOrDownloadImage(url.c_str());
			notifier.hideChallenge(image);
		});
	}
}

void Achievements::handleLeaderboardStarted(const rc_client_event_t *event)
{
	const rc_client_leaderboard_t *leaderboard = event->leaderboard;
	INFO_LOG(COMMON, "RA: Leaderboard started: %s", leaderboard->title);
	std::string text = strprintf(i18n::T("Leaderboard %s started"), leaderboard->title);
	notifier.notify(Notification::LeaderboardToast, "", text, leaderboard->description);
}
void Achievements::handleLeaderboardFailed(const rc_client_event_t *event)
{
	const rc_client_leaderboard_t *leaderboard = event->leaderboard;
	INFO_LOG(COMMON, "RA: Leaderboard failed: %s", leaderboard->title);
	std::string text = strprintf(i18n::T("Leaderboard %s failed"), leaderboard->title);
	notifier.notify(Notification::LeaderboardToast, "", text, leaderboard->description, {}, AchievementSound::LeaderboardCancel);
}
void Achievements::handleLeaderboardSubmitted(const rc_client_event_t *event)
{
	const rc_client_leaderboard_t *leaderboard = event->leaderboard;
	INFO_LOG(COMMON, "RA: Leaderboard submitted: %s", leaderboard->title);
	std::string text = strprintf(i18n::T("Leaderboard %s submitted"), leaderboard->title);
	notifier.notify(Notification::LeaderboardToast, "", text, leaderboard->description, {}, AchievementSound::Leaderboard);
}
void Achievements::handleShowLeaderboardTracker(const rc_client_event_t *event)
{
	const rc_client_leaderboard_tracker_t *leaderboard = event->leaderboard_tracker;
	DEBUG_LOG(COMMON, "RA: Show leaderboard[%d]: %s", leaderboard->id, leaderboard->display);
	notifier.showLeaderboard(leaderboard->id, leaderboard->display);
}
void Achievements::handleHideLeaderboardTracker(const rc_client_event_t *event)
{
	const rc_client_leaderboard_tracker_t *leaderboard = event->leaderboard_tracker;
	DEBUG_LOG(COMMON, "RA: Hide leaderboard[%d]: %s", leaderboard->id, leaderboard->display);
	notifier.hideLeaderboard(leaderboard->id);
}
void Achievements::handleUpdateLeaderboardTracker(const rc_client_event_t *event)
{
	const rc_client_leaderboard_tracker_t *leaderboard = event->leaderboard_tracker;
	DEBUG_LOG(COMMON, "RA: Update leaderboard[%d]: %s", leaderboard->id, leaderboard->display);
	notifier.showLeaderboard(leaderboard->id, leaderboard->display);
}

void Achievements::handleGameCompleted(const rc_client_event_t *event)
{
	const rc_client_game_t* game = rc_client_get_game_info(rc_client);
	NOTICE_LOG(COMMON, "RA: Game %s (%u) %s", game->title, game->id,
			rc_client_get_hardcore_enabled(rc_client) ? "mastered" : "completed");
	std::string text1 = strprintf(rc_client_get_hardcore_enabled(rc_client) ? i18n::T("Mastered %s") : i18n::T("Completed %s"), game->title);
	rc_client_user_game_summary_t summary;
	rc_client_get_user_game_summary(rc_client, &summary);
	std::string text2 = strprintf(i18n::T("%d achievements, %d points"), summary.num_unlocked_achievements, summary.points_unlocked);
	std::string text3 = rc_client_get_user_info(rc_client)->display_name;
	std::string url(512, '\0');
	if (rc_client_game_get_image_url(game, url.data(), url.size()) != RC_OK)
		url.clear();
	asyncTask([this, url, text1, text2, text3]() {
		std::string image;
		if (!url.empty())
			image = getOrDownloadImage(url.c_str());
		notifier.notify(Notification::Mastery, image, text1, text2, text3, AchievementSound::GameComplete);
	});
}

void Achievements::handleShowAchievementProgress(const rc_client_event_t *event)
{
	handleUpdateAchievementProgress(event);
}
void Achievements::handleHideAchievementProgress(const rc_client_event_t *event)
{
	notifier.notify(Notification::Progress, "", "");
}
void Achievements::handleUpdateAchievementProgress(const rc_client_event_t *event)
{
	const rc_client_achievement_t* cheevo = event->achievement;
	std::string url(512, '\0');
	if (rc_client_achievement_get_image_url(cheevo, RC_CLIENT_ACHIEVEMENT_STATE_ACTIVE, url.data(), url.size()) != RC_OK)
		url.clear();
	std::string progress(cheevo->measured_progress);
	asyncTask([this, url, progress]() {
		std::string image;
		if (!url.empty())
			image = getOrDownloadImage(url.c_str());
		notifier.notify(Notification::Progress, image, progress);
	});
}

struct DreamcastHashReader
{
	std::unique_ptr<Disc> disc;
	u32 firstTrackSector = 0;
	bool readFromLba = false;
	bool readError = false;
};

static void *cdreader_open_track(const char *path, u32 track, const rc_hash_iterator_t *iterator)
{
	DEBUG_LOG(COMMON, "RA: cdreader_open_track %s track %d", path, track);
	auto& reader = *static_cast<DreamcastHashReader *>(iterator->userdata);
	const auto& tracks = reader.disc->tracks;
	const Track *selected = nullptr;
	if (track == RC_HASH_CDTRACK_FIRST_DATA)
	{
		for (const Track& candidate : tracks)
			if (candidate.isDataTrack())
			{
				selected = &candidate;
				break;
			}
	}
	else if (track == RC_HASH_CDTRACK_LAST && !tracks.empty())
		selected = &tracks.back();
	else if (track != 0 && track <= tracks.size())
		selected = &tracks[track - 1];

	if (selected == nullptr)
		return nullptr;

	// rcheevos opens one Dreamcast track at a time.
	reader.firstTrackSector = selected->StartFAD;
	return &reader;
}

static size_t cdreader_read_sector(void *track_handle, u32 sector, void *buffer, size_t requested_bytes)
{
	if (track_handle == nullptr)
		return 0;
	auto& reader = *static_cast<DreamcastHashReader *>(track_handle);
	// rcheevos uses FAD for the track header and volume descriptor, then
	// passes ISO logical block addresses starting with the full directory sector.
	if (requested_bytes == 2048)
		reader.readFromLba = true;
	if (reader.readFromLba)
	{
		if (sector > std::numeric_limits<u32>::max() - 150)
		{
			reader.readError = true;
			return 0;
		}
		sector += 150;
	}
	u8 locbuf[2048] {};
	bool readError;
	reader.disc->ReadSectors(sector, 1, locbuf, 2048, false, nullptr, &readError, false);
	reader.readError |= readError && reader.readFromLba;
	requested_bytes = std::min<size_t>(requested_bytes, 2048);
	memcpy(buffer, locbuf, requested_bytes);

	return requested_bytes;
}

static u32 cdreader_first_track_sector(void *track_handle)
{
	const auto& reader = *static_cast<DreamcastHashReader *>(track_handle);
	DEBUG_LOG(COMMON, "RA: cdreader_first_track_sector -> %u", reader.firstTrackSector);
	return reader.firstTrackSector;
}

static std::string hashGameMedia(const std::string& path, const char *hashPath, bool dreamcast, bool verifyReads = false)
{
	DreamcastHashReader reader;
	if (dreamcast)
	{
		// Keep the CHD handle and track file positions independent of the drive.
		try {
			reader.disc.reset(OpenDisc(path));
		} catch (const FlycastException&) {
			return {};
		}
		if (reader.disc == nullptr)
			return {};
	}

	rc_hash_iterator_t iterator;
	rc_hash_initialize_iterator(&iterator, hashPath, nullptr, 0);
	if (dreamcast)
	{
		iterator.userdata = &reader;
		iterator.callbacks.cdreader.open_track_iterator = cdreader_open_track;
		iterator.callbacks.cdreader.read_sector = cdreader_read_sector;
		iterator.callbacks.cdreader.close_track = [](void *) {};
		iterator.callbacks.cdreader.first_track_sector = cdreader_first_track_sector;
		iterator.callbacks.error_message = [](const char *msg, const rc_hash_iterator_t *) {
			WARN_LOG(COMMON, "cdreader: %s", msg);
		};
#if !defined(NDEBUG) || defined(DEBUGFAST)
		iterator.callbacks.verbose_message = [](const char *msg, const rc_hash_iterator_t *) {
			DEBUG_LOG(COMMON, "cdreader: %s", msg);
		};
#endif
	}
	char hash[33] {};
	const bool hashed = rc_hash_generate(hash, dreamcast ? RC_CONSOLE_DREAMCAST : RC_CONSOLE_ARCADE, &iterator);
	rc_hash_destroy_iterator(&iterator);

	if (verifyReads && (!hashed || reader.readError))
		return {};
	return hash;
}

std::string Achievements::getGameHash()
{
	const bool dreamcast = settings.platform.isConsole();
	if (dreamcast && !gdr::isLoaded())
		return {};
	return hashGameMedia(settings.content.path, settings.content.fileName.c_str(), dreamcast);
}

CodeNoteResult fetchCodeNotes(const std::string& mediaPath, bool dreamcast)
{
	// rcheevos has no standard main-RAM mapping for Arcade.
	if (!dreamcast)
		return { {}, "RetroAchievements Code Notes are available for Dreamcast disc images." };

	const std::string extension = get_file_extension(mediaPath);
	if (extension != "chd" && extension != "gdi" && extension != "cdi" && extension != "cue")
		return { {}, "Select a Dreamcast disc image to load RetroAchievements Code Notes." };
	const std::string hash = hashGameMedia(mediaPath, mediaPath.c_str(), true, true);
	if (hash.empty())
		return { {}, "Could not identify this Dreamcast disc for RetroAchievements." };

	// Guest notes use the public endpoint and only the hash or returned game ID.
	constexpr char endpoint[] = "https://retroachievements.org/dorequest.php";
	constexpr char contentType[] = "application/x-www-form-urlencoded";
	constexpr int timeoutMs = 10000;
	constexpr size_t maxResponseBytes = 8 * 1024 * 1024;
	std::vector<u8> reply;
	const std::string resolveRequest = "r=gameid&m=" + hash;
	int status = http::postAnonymous(endpoint, resolveRequest.c_str(), contentType, reply, timeoutMs, 16 * 1024);
	if (!http::success(status) || reply.empty())
		return { {}, "Could not look up this game on RetroAchievements." };

	rc_api_server_response_t serverResponse { reinterpret_cast<const char *>(reply.data()), reply.size(), status };
	rc_api_resolve_hash_response_t resolved {};
	const int resolveStatus = rc_api_process_resolve_hash_server_response(&resolved, &serverResponse);
	const bool resolvedGame = resolveStatus == RC_OK && resolved.response.succeeded;
	const u32 gameId = resolved.game_id;
	rc_api_destroy_resolve_hash_response(&resolved);
	if (!resolvedGame)
		return { {}, "Could not look up this game on RetroAchievements." };
	if (gameId == 0)
		return { {}, "RetroAchievements does not recognize this Dreamcast disc." };

	reply.clear();
	const std::string notesRequest = "r=codenotes2&g=" + std::to_string(gameId);
	status = http::postAnonymous(endpoint, notesRequest.c_str(), contentType, reply, timeoutMs, maxResponseBytes);
	if (!http::success(status) || reply.empty())
		return { {}, "Could not load RetroAchievements Code Notes.", gameId };

	serverResponse = { reinterpret_cast<const char *>(reply.data()), reply.size(), status };
	rc_api_fetch_code_notes_response_t notes {};
	const int notesStatus = rc_api_process_fetch_code_notes_server_response(&notes, &serverResponse);
	const std::unique_ptr<rc_api_fetch_code_notes_response_t, decltype(&rc_api_destroy_fetch_code_notes_response)>
			notesStorage(&notes, rc_api_destroy_fetch_code_notes_response);
	if (notesStatus != RC_OK || !notes.response.succeeded)
		return { {}, "Could not read the RetroAchievements Code Notes response.", gameId };

	// Dreamcast notes are offsets in the 16 MiB system RAM at 0x0C000000.
	const rc_memory_region_t& ram = rc_console_memory_regions(RC_CONSOLE_DREAMCAST)->region[0];
	CodeNoteResult result { {}, {}, gameId };
	result.notes.reserve(notes.num_notes);
	for (u32 i = 0; i < notes.num_notes; ++i)
	{
		const rc_api_code_note_t& note = notes.notes[i];
		if (note.address >= ram.start_address && note.address <= ram.end_address)
			result.notes.push_back({ note.address - ram.start_address, note.author, note.note });
	}
	return result;
}

void Achievements::pauseGame()
{
	paused = true;
	if (active)
		idleThread.start();
}

void Achievements::resumeGame()
{
	paused = false;
	if (config::EnableAchievements && !settings.naomi.slave)
	{
		idleThread.stop();
		if (init())
		{
			gameReady = true;
			if (isLoggedOn())
				loadGame();
		}
		if (settings.raHardcoreMode && !config::AchievementsHardcoreMode)
		{
			settings.raHardcoreMode = false;
			rc_client_set_hardcore_enabled(rc_client, 0);
		}
	}
	else
		term();
}

void Achievements::emuEventCallback(Event event, void *arg)
{
	Achievements *instance = ((Achievements *)arg);
	switch (event)
	{
	case Event::Start:
	case Event::Resume:
		instance->resumeGame();
		break;
	case Event::Terminate:
		instance->gameReady = false;
		instance->unloadGame();
		break;
	case Event::Reset:
		if (instance->active && !hardcoreRestart)
			rc_client_reset(instance->rc_client);
		break;
	case Event::VBlank:
	{
		if (!instance->active || hardcoreRestart || !instance->mediaReady())
			break;
		rc_client_do_frame(instance->rc_client);
		// Adapted from https://github.com/flyinghead/flycast/pull/2625.
		// Keep live status responsive without formatting it on every emulated frame.
		const auto now = std::chrono::steady_clock::now();
		if (now < instance->nextRichPresenceUpdate)
			break;
		instance->nextRichPresenceUpdate = now + std::chrono::seconds(1);
		char message[512]{};
		if (rc_client_has_rich_presence(instance->rc_client))
			rc_client_get_rich_presence_message(instance->rc_client, message, sizeof(message));
		{
			std::lock_guard<std::mutex> lock(instance->richPresenceMutex);
			if (instance->lastRichPresence == message)
				break;
			instance->lastRichPresence = message;
		}
		NOTICE_LOG(COMMON, "RA: Rich presence updated: %s", message);
		EventManager::event(Event::RichPresence);
		break;
	}
	case Event::Pause:
		instance->pauseGame();
		break;
	case Event::DiskChange:
		instance->diskChange();
		break;
	default:
		break;
	}
}

void Achievements::loadGame()
{
	if (!gameReady || loadingGame.exchange(true))
		// already loading
		return;
	if (active)
	{
		// already loaded
		loadingGame = false;
		return;
	}
	std::string gameHash = getGameHash();
	if (!gameHash.empty())
	{
#if defined(_WIN32) && !defined(TARGET_UWP)
		if (raintegrationInitialized)
			rc_client_raintegration_set_console_id(rc_client, settings.platform.isConsole() ? RC_CONSOLE_DREAMCAST : RC_CONSOLE_ARCADE);
#endif
		// settings.raHardcoreMode is set before enabling cheats and loading the initial savestate
		// Hardcore is disabled when routing through a custom host (e.g. RAOfflineProxy).
		bool effectiveHardcore = settings.raHardcoreMode && config::AchievementsHostUrl.get().empty();
		rc_client_set_hardcore_enabled(rc_client, effectiveHardcore);
		rc_client_begin_load_game(rc_client, gameHash.c_str(), [](int result, const char *error_message, rc_client_t *client, void *userdata) {
				((Achievements *)userdata)->gameLoaded(result, error_message);
			}, this);
	}
	else {
		INFO_LOG(COMMON, "RA: empty hash. Aborting load");
		loadingGame = false;
		settings.raHardcoreMode = false;
	}
}

bool Achievements::confirmUnload() const
{
#if defined(_WIN32) && !defined(TARGET_UWP)
	if (isDevToolsLoaded() && rc_client_raintegration_has_modifications(rc_client))
		return MessageBoxW(getNativeHwnd(),
				L"Unsaved RetroAchievements changes will be lost. Continue?",
				L"HollyCast", MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) == IDYES;
#endif
	return true;
}

void Achievements::updateWindow()
{
#if defined(_WIN32) && !defined(TARGET_UWP)
	if (isDevToolsLoaded())
		rc_client_raintegration_update_main_window_handle(rc_client, getNativeHwnd());
#endif
}

#if defined(_WIN32) && !defined(TARGET_UWP)
static std::string sanitizeRAIntegrationLabel(const char *label)
{
	if (label == nullptr)
		return {};
	std::string sanitized;
	for (const char *p = label; *p != '\0'; ++p)
	{
		if (*p == '&')
		{
			if (*(p + 1) == '&')
			{
				sanitized += '&';
				++p;
			}
			continue;
		}
		sanitized += *p;
	}
	return sanitized;
}
#endif

std::vector<DevToolsMenuItem> Achievements::getDevToolsMenu()
{
	std::vector<DevToolsMenuItem> items;
#if defined(_WIN32) && !defined(TARGET_UWP)
	if (!config::EnableAchievements.get() || !shouldUseRAIntegration())
		return items;
	init();
	if (!raintegrationInitialized)
		return items;
	const rc_client_raintegration_menu_t *menu = rc_client_raintegration_get_menu(rc_client);
	if (menu == nullptr)
		return items;
	items.reserve(menu->num_items);
	for (u32 i = 0; i < menu->num_items; ++i)
	{
		const rc_client_raintegration_menu_item_t& item = menu->items[i];
		items.push_back(DevToolsMenuItem{
			sanitizeRAIntegrationLabel(item.label),
			item.id,
			item.checked != 0,
			item.enabled != 0
		});
	}
#endif
	return items;
}

bool Achievements::activateDevToolsMenuItem(u32 id)
{
#if defined(_WIN32) && !defined(TARGET_UWP)
	if (!config::EnableAchievements.get() || !shouldUseRAIntegration())
		return false;
	init();
	if (!raintegrationInitialized)
		return false;
	return rc_client_raintegration_activate_menu_item(rc_client, id) != 0;
#else
	(void)id;
	return false;
#endif
}

#if defined(_WIN32) && !defined(TARGET_UWP)
void Achievements::ensureRAIntegrationLoaded()
{
	// Never resolve executable code through the game or user data search paths.
	wchar_t executable[MAX_PATH];
	const DWORD length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
	const wchar_t *slash = length && length < MAX_PATH ? wcsrchr(executable, L'\\') : nullptr;
	if (slash == nullptr || slash - executable > MAX_PATH - 23)
	{
		notifier.notify(Notification::Error, "", i18n::Ts("Cannot locate the RAIntegration installation directory"));
		beginLoginWithStoredToken();
		return;
	}
	std::wstring directory(executable, slash - executable);
#ifdef _WIN64
	const std::wstring toolkit = directory + L"\\RAIntegration";
	if (toolkit.size() <= MAX_PATH - 23
			&& GetFileAttributesW((toolkit + L"\\RA_Integration-x64.dll").c_str()) != INVALID_FILE_ATTRIBUTES)
		directory = toolkit;
#endif
	raintegrationLoading = true;
	rc_client_begin_load_raintegration(rc_client, directory.c_str(), getNativeHwnd(),
			"Hollycast", HOLLYCAST_RA_VERSION, raintegrationLoadCallback, this);
}

void Achievements::raintegrationLoadCallback(int result, const char *error_message, rc_client_t *client, void *userdata)
{
	auto& self = *static_cast<Achievements *>(userdata);
	std::lock_guard<std::recursive_mutex> lock(self.loginMutex);
	self.raintegrationLoading = false;
	if (result == RC_OK)
	{
		// Attaching an external client doesn't copy the parent host. Clear
		// the cached value so the SDK forwards the override before login.
		if (!config::AchievementsHostUrl.get().empty())
		{
			rc_client_set_host(client, "");
			rc_client_set_host(client, config::AchievementsHostUrl.get().c_str());
		}
		rc_client_raintegration_set_write_memory_function(client, raintegrationWriteMemory);
		rc_client_raintegration_set_get_game_name_function(client, raintegrationGetGameName);
		rc_client_raintegration_set_event_handler(client, raintegrationEventHandler);
		rc_client_raintegration_set_console_id(client, settings.platform.isConsole() ? RC_CONSOLE_DREAMCAST : RC_CONSOLE_ARCADE);
		self.raintegrationInitialized = true;
		gui_runOnUiThread([]() { Achievements::Instance().updateWindow(); });
	}
	else
	{
		const char *error = error_message ? error_message : rc_error_str(result);
		WARN_LOG(COMMON, "RAIntegration load failed: %s", error);
		notifier.notify(Notification::Error, "", i18n::Ts("RetroAchievements dev tools unavailable"), error);
	}
	// The standard client remains available without the optional toolkit.
	if (self.passwordLogin)
		self.beginLoginWithPassword();
	else
		self.beginLoginWithStoredToken();
}

void Achievements::raintegrationWriteMemory(u32 address, u8 *buffer, u32 num_bytes, rc_client_t *client)
{
	auto& self = *static_cast<Achievements *>(rc_client_get_userdata(client));
	if (!self.gameReady || settings.raHardcoreMode || settings.network.online
			|| config::GGPOEnable || config::BattleCableEnable || settings.naomi.multiboard
			|| buffer == nullptr || num_bytes > RAM_SIZE || address > RAM_SIZE - num_bytes)
		return;
	address += 0x0C000000;
	switch (num_bytes)
	{
	case 1:
		WriteMem8_nommu(address, *buffer);
		break;
	case 2:
		{
			u16 value;
			memcpy(&value, buffer, sizeof(value));
			WriteMem16_nommu(address, value);
		}
		break;
	case 4:
		{
			u32 value;
			memcpy(&value, buffer, sizeof(value));
			WriteMem32_nommu(address, value);
		}
		break;
	default:
		for (u32 i = 0; i < num_bytes; i++)
			WriteMem8_nommu(address + i, buffer[i]);
		break;
	}
}

void Achievements::raintegrationGetGameName(char *buffer, u32 buffer_size, rc_client_t *client)
{
	(void)client;
	if (buffer == nullptr || buffer_size == 0)
		return;
	const std::string& title = settings.content.title.empty() ? settings.content.fileName : settings.content.title;
	snprintf(buffer, buffer_size, "%s", title.c_str());
}

void Achievements::raintegrationEventHandler(const rc_client_raintegration_event_t *event, rc_client_t *client)
{
	if (event == nullptr)
		return;
	switch (event->type)
	{
	case RC_CLIENT_RAINTEGRATION_EVENT_HARDCORE_CHANGED:
	{
		const bool enabled = rc_client_get_hardcore_enabled(client) != 0;
		if (enabled && EventManager::isGameRunning() && !settings.raHardcoreMode)
		{
			hardcoreRestart = true;
			break;
		}
		config::AchievementsHardcoreMode = enabled;
		if (!enabled)
			settings.raHardcoreMode = false;
		SaveSettings();
		break;
	}
	case RC_CLIENT_RAINTEGRATION_EVENT_PAUSE:
		gui_runOnUiThread([]() {
			if (gui_state == GuiState::Closed)
				gui_togglePause();
		});
		break;
	case RC_CLIENT_RAINTEGRATION_EVENT_MENUITEM_CHECKED_CHANGED:
	case RC_CLIENT_RAINTEGRATION_EVENT_MENU_CHANGED:
	case RC_CLIENT_RAINTEGRATION_EVENT_TYPE_NONE:
	default:
		break;
	}
}
#endif

void Achievements::gameLoaded(int result, const char *errorMessage)
{
	if (result != RC_OK)
	{
		if (result == RC_NO_GAME_LOADED)
			// Unknown game.
			INFO_LOG(COMMON, "RA: Unknown game, disabling achievements.");
		else if (result == RC_LOGIN_REQUIRED) {
			// We would've asked to re-authenticate, so leave HC on for now.
			// Once we've done so, we'll reload the game.
		}
		else
			WARN_LOG(COMMON, "RA Loading game failed: %s", errorMessage);
		settings.raHardcoreMode = false;
		loadingGame = false;
		return;
	}
	const rc_client_game_t* info = rc_client_get_game_info(rc_client);
	if (info == nullptr)
	{
		WARN_LOG(COMMON, "RA: rc_client_get_game_info() returned NULL");
		settings.raHardcoreMode = false;
		loadingGame = false;
		return;
	}
	NOTICE_LOG(COMMON, "RA: game %d loaded: %s, achievements %d leaderboards %d rich presence %d", info->id, info->title,
			rc_client_has_achievements(rc_client), rc_client_has_leaderboards(rc_client), rc_client_has_rich_presence(rc_client));
	// Only a clean boot can grant Hardcore. A late login cannot upgrade
	// a session that started with cheats, a debugger or a restored state.
	if (!settings.raHardcoreMode || !rc_client_is_processing_required(rc_client))
		rc_client_set_hardcore_enabled(rc_client, 0);
	settings.raHardcoreMode = rc_client_get_hardcore_enabled(rc_client) != 0;
	std::string url(512, '\0');
	if (rc_client_game_get_image_url(info, url.data(), url.size()) != RC_OK)
		url.clear();
	std::string text1(info->title);
	rc_client_user_game_summary_t summary;
	rc_client_get_user_game_summary(rc_client, &summary);
	std::string text2;
	if (summary.num_core_achievements > 0)
		text2 = strprintf(i18n::T("You have %d of %d achievements unlocked."), summary.num_unlocked_achievements, summary.num_core_achievements);
	else
		text2 = i18n::Ts("This game has no achievements.");
	const auto sound = summary.num_core_achievements > 0 ? AchievementSound::GameSet : AchievementSound::Count;
	asyncTask([this, url, text1, text2, sound]() {
		std::string image;
		if (!url.empty())
			image = getOrDownloadImage(url.c_str());
		std::string text3 = settings.raHardcoreMode ? i18n::T("Hardcore Mode") : "";
		notifier.notify(Notification::GameLoaded, image, text1, text2, text3, sound);
	});
	active = true;
	loadingGame = false;
}

void Achievements::unloadGame()
{
	// A stored login or game lookup may still be completing when the user exits.
	gameReady = false;
	stopThreads();
	nextMediaHash.reset();
	mediaState = MediaState::Ready;
	hardcoreRestart = false;
	if (!active.exchange(false) && !loadingGame)
		return;
	loadingGame = false;
	paused = false;
	rc_client_unload_game(rc_client);
	settings.raHardcoreMode = false;
	NOTICE_LOG(COMMON, "RA: game unloaded");
	nextRichPresenceUpdate = {};
	bool hadRichPresence;
	{
		std::lock_guard<std::mutex> lock(richPresenceMutex);
		hadRichPresence = !lastRichPresence.empty();
		lastRichPresence.clear();
	}
	if (hadRichPresence && EventManager::isGameRunning())
		EventManager::event(Event::RichPresence);
}

void Achievements::diskChange()
{
	// The drive changes while emulation is stopped or on the emulation thread.
	// Ignore an open lid and retain the most recent disc, even during game load.
	if ((loadingGame || active) && !settings.content.path.empty())
		nextMediaHash = getGameHash();
}

bool Achievements::mediaReady()
{
	// Serialize lookups at frame boundaries. An old response must never
	// authorize a frame on a newer disc while its hash is still unverified.
	const auto state = mediaState.load();
	if (state == MediaState::Checking)
		return false;
	if (!nextMediaHash)
		return state == MediaState::Ready;

	auto hash = std::move(*nextMediaHash);
	nextMediaHash.reset();
	if (hash.empty())
	{
		// Keep unsaved toolkit edits alive even if the disc cannot be hashed.
		mediaState = MediaState::Invalid;
		rc_client_set_hardcore_enabled(rc_client, 0);
		settings.raHardcoreMode = false;
		notifier.notify(Notification::Error, "", i18n::Ts("Media change failed"), i18n::Ts("Unrecognized media inserted"));
		return false;
	}
	mediaState = MediaState::Checking;
	rc_client_begin_change_media(rc_client, hash.c_str(), [](int result, const char *errorMessage, rc_client_t *client, void *userdata) {
		auto& self = *static_cast<Achievements *>(userdata);
		if (result == RC_HARDCORE_DISABLED)
		{
			settings.raHardcoreMode = false;
			notifier.notify(Notification::Login, "", i18n::Ts("Hardcore mode disabled"), i18n::Ts("Unrecognized media inserted"));
		}
		else if (result != RC_OK)
		{
			rc_client_set_hardcore_enabled(client, 0);
			settings.raHardcoreMode = false;
			notifier.notify(Notification::Login, "", i18n::Ts("Media change failed"), errorMessage ? errorMessage : rc_error_str(result));
			self.mediaState = MediaState::Invalid;
			return;
		}
		self.mediaState = MediaState::Ready;
	}, this);
	return mediaState == MediaState::Ready;
}

Game Achievements::getCurrentGame()
{
	if (!active)
		return Game{};
	const rc_client_game_t *info = rc_client_get_game_info(rc_client);
	if (info == nullptr)
		return Game{};
	char url[128];
	std::string image;
	if (rc_client_game_get_image_url(info, url, sizeof(url)) == RC_OK)
	{
		bool cached;
		std::tie(image, cached) = getCachedImage(url);
		if (!cached) {
			std::string surl = url;
			asyncTask([this, surl]() { getOrDownloadImage(surl.c_str()); });
		}
	}
	rc_client_user_game_summary_t summary;
	rc_client_get_user_game_summary(rc_client, &summary);

	return Game{ image, info->title, summary.num_unlocked_achievements, summary.num_core_achievements, summary.points_unlocked, summary.points_core };
}

std::vector<Achievement> Achievements::getAchievementList()
{
	std::vector<Achievement> achievements;
	rc_client_achievement_list_t *list = rc_client_create_achievement_list(rc_client,
		RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE_AND_UNOFFICIAL,
		RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_PROGRESS);
	if (list == nullptr)
		return achievements;
	std::vector<std::string> uncachedImages;
	for (u32 i = 0; i < list->num_buckets; i++)
	{
		const char *label = list->buckets[i].label;
		for (u32 j = 0; j < list->buckets[i].num_achievements; j++)
		{
			const rc_client_achievement_t *achievement = list->buckets[i].achievements[j];
			char url[128];
			std::string image;
			if (rc_client_achievement_get_image_url(achievement, achievement->state, url, sizeof(url)) == RC_OK)
			{
				bool cached;
				std::tie(image, cached) = getCachedImage(url);
				if (!cached)
					uncachedImages.push_back(url);
			}
			achievements.emplace_back(image, achievement->title, achievement->description, label, achievement->measured_progress);
		}
	}
	rc_client_destroy_achievement_list(list);
	if (!uncachedImages.empty())
		asyncTask([this, uncachedImages]() {
			for (const std::string& url : uncachedImages)
				getOrDownloadImage(url.c_str());
		});

	return achievements;
}

bool Achievements::canPause()
{
	if (!active)
		return true;
	u32 frames;
	int rc = rc_client_can_pause(rc_client, &frames);
	if (rc == 0)
		DEBUG_LOG(COMMON, "Pause allowed in %d frames", frames);
	return (bool)rc;
}

void Achievements::serialize(Serializer& ser)
{
	u32 size = (u32)rc_client_progress_size(rc_client);
	if (size > 0)
	{
		std::vector<u8> buffer(size);
		if (rc_client_serialize_progress_sized(rc_client, buffer.data(), buffer.size()) != RC_OK)
			size = 0;
		ser << size;
		ser.serialize(buffer.data(), size);
	}
	else {
		ser << size;
	}
}
void Achievements::deserialize(Deserializer& deser)
{
	if (deser.version() < Deserializer::V50) {
		 rc_client_deserialize_progress_sized(rc_client, nullptr, 0);
	}
	else {
		u32 size;
		deser >> size;
		if (size > 0)
		{
			if (size > deser.remaining())
				throw Deserializer::Exception("Truncated achievement state");
			std::vector<u8> buffer(size);
			deser.deserialize(buffer.data(), size);
			rc_client_deserialize_progress_sized(rc_client, buffer.data(), buffer.size());
		}
		else {
			rc_client_deserialize_progress_sized(rc_client, nullptr, 0);
		}
	}
}

std::string getRichPresence()
{
	return Achievements::Instance().getRichPresence();
}

}	// namespace achievements

#else	// !USE_RACHIEVEMENTS

namespace achievements
{

CodeNoteResult fetchCodeNotes(const std::string&, bool)
{
	return { {}, "This build does not include RetroAchievements Code Notes." };
}

// Maintain savestate compatiblity with RA-enabled builds
void serialize(Serializer& ser)
{
	u32 size = 0;
	ser << size;
}

void deserialize(Deserializer& deser)
{
	if (deser.version() >= Deserializer::V50)
	{
		u32 size;
		deser >> size;
		deser.skip(size);
	}
}

}
#endif
