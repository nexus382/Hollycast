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
#include "cloudflare_tunnel.h"
#include "cfg/option.h"
#include "stdclass.h"
#include "oslib/http_client.h"
#if defined(HOLLYCAST_HAVE_WEBRTC) && defined(USE_GGPO)
#include "cfg/cfg.h"
#include "network/ggpo_invite.h"
#include "network/play_server.h"
#include "util/worker_thread.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string_view>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#include <ctime>
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace remoteplay {
namespace {

std::mutex tunnelMutex;
TunnelStatus status_;
std::thread readerThread;
std::thread startupThread;
std::atomic<bool> startupCancelled { false };
std::atomic<bool> readerStop { false };
#ifdef __ANDROID__
std::string androidCloudflared;
#endif
#ifdef _WIN32
HANDLE processHandle = nullptr;
HANDLE jobHandle = nullptr;
HANDLE readPipe = nullptr;
#else
pid_t childPid = -1;
int readFd = -1;
#endif

bool fileExists(const std::string& path)
{
	if (path.empty())
		return false;
#ifdef _WIN32
	DWORD attributes = GetFileAttributesW(std::filesystem::u8path(path).c_str());
	return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
#else
	struct stat info {};
	return stat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode) && access(path.c_str(), X_OK) == 0;
#endif
}

#ifdef _WIN32
HRSRC embeddedCloudflared()
{
	return FindResourceA(nullptr, "HOLLYCAST_CLOUDFLARED", MAKEINTRESOURCEA(10));
}

std::string extractCloudflared(HRSRC resource)
{
	const size_t size = SizeofResource(nullptr, resource);
	const HGLOBAL loaded = LoadResource(nullptr, resource);
	const auto* bytes = loaded ? static_cast<const char*>(LockResource(loaded)) : nullptr;
	if (!bytes || size == 0)
		return {};

	const std::string path = get_writable_data_path("cloudflared.exe");
	const auto destination = std::filesystem::u8path(path);
	// Reuse the bundled version if it was already extracted, including
	// when another Hollycast instance has the helper open.
	{
		std::ifstream existing(destination, std::ios::binary | std::ios::ate);
		if (existing && existing.tellg() == size)
		{
			existing.seekg(0);
			std::array<char, 16384> buffer;
			size_t offset = 0;
			while (offset < size)
			{
				const size_t count = (std::min)(buffer.size(), size - offset);
				if (!existing.read(buffer.data(), count) || std::memcmp(buffer.data(), bytes + offset, count) != 0)
					break;
				offset += count;
			}
			if (offset == size)
				return path;
		}
	}
	const auto temporary = std::filesystem::u8path(path + "." + std::to_string(GetCurrentProcessId()) + ".tmp");
	std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
	output.write(bytes, size);
	output.close();
	if (!output || !MoveFileExW(temporary.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING))
	{
		DeleteFileW(temporary.c_str());
		return {};
	}
	return path;
}
#endif

#if defined(HOLLYCAST_HAVE_WEBRTC) && defined(USE_GGPO)
struct ShortLink
{
	std::string url;
	std::chrono::steady_clock::time_point expires;
};

std::shared_ptr<bool> shortLinkSession;
std::string shortLinkOrigin;
std::future<ShortLink> shortLinkResult;
ShortLink shortLink;
WorkerThread shortLinkWorker{"RemotePlayShortLink"};

void clearShortLink()
{
	// WorkerThread futures can be discarded without waiting on a network request.
	shortLinkSession.reset();
	shortLinkOrigin.clear();
	shortLinkResult = {};
	shortLink = {};
}

void registerShortLink(const std::string& origin, const std::string& tunnelUrl) try
{
	const std::string label = quickTunnelLabel(tunnelUrl);
	if (label.empty())
		return;

	// Stop and failure discard this session's result and skip any queued request.
	shortLinkSession = std::make_shared<bool>();
	const std::weak_ptr<bool> session = shortLinkSession;
	shortLinkResult = shortLinkWorker.runFuture([origin, label, session]() -> ShortLink {
		for (int attempt = 0; attempt < 2 && !session.expired(); ++attempt)
		{
			const std::string pairingCode = ggpo::invite::createPairingCode();
			if (pairingCode.empty())
				break;
			std::string url = origin + "/r/" + pairingCode;
			// Count the request time against the link lifetime.
			const auto expires = std::chrono::steady_clock::now() + std::chrono::seconds(170);
			const int status = http::postNoReply(url, label, 2000);
			if (status == 201 || status == 204)
				return {std::move(url), expires};
			if (status != 409)
				break;
		}
		return {};
	});
}
catch (...)
{
	clearShortLink();
}
#endif

void setState(TunnelState state, const std::string& error = "")
{
	std::lock_guard<std::mutex> lock(tunnelMutex);
	status_.state = state;
	if (state == TunnelState::Failed)
	{
		status_.publicUrl.clear();
#if defined(HOLLYCAST_HAVE_WEBRTC) && defined(USE_GGPO)
		clearShortLink();
#endif
	}
	if (!error.empty() || state == TunnelState::Failed)
		status_.error = error;
}

void consumeOutput(const std::string& chunk)
{
	std::string url = parseQuickTunnelUrl(chunk);
	if (url.empty())
		return;
	std::lock_guard<std::mutex> lock(tunnelMutex);
	if (status_.state != TunnelState::Starting)
		return;
	status_.publicUrl = url;
	status_.error.clear();
}

void joinReader()
{
	readerStop = true;
	if (readerThread.joinable())
		readerThread.join();
}

} // namespace

std::string parseQuickTunnelUrl(const std::string& text)
{
	size_t start = text.find("https://");
	while (start != std::string::npos)
	{
		size_t end = text.find_first_of(" \t\r\n\"'|", start);
		std::string url = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
		if (url.find(".trycloudflare.com") != std::string::npos)
			return url;
		start = text.find("https://", start + 1);
	}
	return "";
}

std::string quickTunnelLabel(const std::string& url)
{
	constexpr std::string_view prefix = "https://";
	constexpr std::string_view suffix = ".trycloudflare.com";
	const std::string_view origin(url);
	if (origin.size() <= prefix.size() + suffix.size()
			|| origin.substr(0, prefix.size()) != prefix
			|| origin.substr(origin.size() - suffix.size()) != suffix)
		return {};
	const auto label = origin.substr(prefix.size(), origin.size() - prefix.size() - suffix.size());
	if (label.size() > 63 || label.front() == '-' || label.back() == '-')
		return {};
	for (char c : label)
		if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'))
			return {};
	return std::string(label);
}

std::string findCloudflared()
{
#ifdef __ANDROID__
	return fileExists(androidCloudflared) ? androidCloudflared : std::string{};
#else
	std::string configured = (std::string)config::RemotePlayCloudflaredPath;
	if (fileExists(configured))
		return configured;
	const char *pathEnv = std::getenv("PATH");
	if (pathEnv != nullptr)
	{
		std::string path = pathEnv;
		size_t pos = 0;
#ifdef _WIN32
		const char sep = ';';
		const char *names[] = { "cloudflared.exe", "cloudflared" };
#else
		const char sep = ':';
		const char *names[] = { "cloudflared" };
#endif
		while (pos <= path.size())
		{
			size_t next = path.find(sep, pos);
			std::string dir = path.substr(pos, next == std::string::npos ? std::string::npos : next - pos);
			if (std::filesystem::path(dir).is_absolute())
			{
				for (const char *name : names)
				{
					std::string candidate = dir + "/" + name;
					if (fileExists(candidate))
						return candidate;
				}
			}
			if (next == std::string::npos)
				break;
			pos = next + 1;
		}
	}
#ifndef _WIN32
	for (const char *candidate : { "/opt/homebrew/bin/cloudflared", "/usr/local/bin/cloudflared", "/usr/bin/cloudflared" })
		if (fileExists(candidate))
			return candidate;
#endif
	return "";
#endif
}

#ifdef __ANDROID__
void setAndroidCloudflaredDirectory(const std::string& directory)
{
	androidCloudflared = directory + "/libhollycast_cloudflared.so";
}
#endif

bool cloudflaredAvailable()
{
#ifdef _WIN32
	if (embeddedCloudflared())
		return true;
#endif
	return !findCloudflared().empty();
}

static bool launchTunnel(int localPort, std::string& error)
{
	std::string binary;
#ifdef _WIN32
	if (const HRSRC resource = embeddedCloudflared())
	{
		binary = extractCloudflared(resource);
		if (binary.empty())
		{
			error = "Could not extract Cloudflare Tunnel to the Hollycast data folder.";
			setState(TunnelState::Failed, error);
			return false;
		}
	}
	else
#endif
		binary = findCloudflared();
	if (binary.empty())
	{
		error = "cloudflared not found. Install it (e.g. 'brew install cloudflared' or from cloudflare.com) or set its path in Remote Play settings.";
		setState(TunnelState::Failed, error);
		return false;
	}
	{
		std::lock_guard<std::mutex> lock(tunnelMutex);
		status_.binaryPath = binary;
	}
	readerStop = false;
	std::string url = "http://127.0.0.1:" + std::to_string(localPort);
#ifdef _WIN32
	HANDLE job = CreateJobObjectA(nullptr, nullptr);
	JOBOBJECT_EXTENDED_LIMIT_INFORMATION info {};
	info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
	if (job == nullptr || !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof(info)))
	{
		if (job != nullptr)
			CloseHandle(job);
		error = "Could not configure the cloudflared process job.";
		setState(TunnelState::Failed, error);
		return false;
	}
	SECURITY_ATTRIBUTES sa { sizeof(sa), nullptr, TRUE };
	HANDLE writePipe = nullptr;
	if (!CreatePipe(&readPipe, &writePipe, &sa, 0))
	{
		CloseHandle(job);
		error = "Could not create a pipe for cloudflared.";
		setState(TunnelState::Failed, error);
		return false;
	}
	STARTUPINFOEXW si {};
	si.StartupInfo.cb = sizeof(si);
	si.StartupInfo.hStdOutput = writePipe;
	si.StartupInfo.hStdError = writePipe;
	si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
	SIZE_T attributesSize = 0;
	InitializeProcThreadAttributeList(nullptr, 1, 0, &attributesSize);
	std::vector<u8> attributes(attributesSize);
	si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
	if (!InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &attributesSize))
	{
		CloseHandle(readPipe);
		readPipe = nullptr;
		CloseHandle(writePipe);
		CloseHandle(job);
		error = "Could not configure cloudflared handle inheritance.";
		setState(TunnelState::Failed, error);
		return false;
	}
	// Inherit only the log pipe. Inheriting Hollycast's listening socket
	// keeps accept() alive after shutdown and can hang a controller restart.
	const bool attributesReady = UpdateProcThreadAttribute(si.lpAttributeList, 0,
			PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &writePipe, sizeof(writePipe), nullptr, nullptr);
	PROCESS_INFORMATION pi {};
	const auto executable = std::filesystem::u8path(binary).wstring();
	std::wstring cmd = L"\"" + executable + L"\" tunnel --url "
			+ std::wstring(url.begin(), url.end()) + L" --no-autoupdate";
	const bool started = attributesReady && SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0)
			&& CreateProcessW(executable.c_str(), cmd.data(), nullptr, nullptr, TRUE,
					CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT,
					nullptr, nullptr, &si.StartupInfo, &pi);
	DeleteProcThreadAttributeList(si.lpAttributeList);
	if (!started)
	{
		CloseHandle(readPipe);
		readPipe = nullptr;
		CloseHandle(writePipe);
		CloseHandle(job);
		error = "Could not start cloudflared.";
		setState(TunnelState::Failed, error);
		return false;
	}
	CloseHandle(writePipe);
	if (!AssignProcessToJobObject(job, pi.hProcess) || ResumeThread(pi.hThread) == static_cast<DWORD>(-1))
	{
		TerminateProcess(pi.hProcess, 1);
		CloseHandle(pi.hThread);
		CloseHandle(pi.hProcess);
		CloseHandle(readPipe);
		readPipe = nullptr;
		CloseHandle(job);
		error = "Could not start cloudflared under process supervision.";
		setState(TunnelState::Failed, error);
		return false;
	}
	CloseHandle(pi.hThread);
	processHandle = pi.hProcess;
	jobHandle = job;
	readerThread = std::thread([] {
		char buf[1024];
		DWORD read = 0;
		std::string pending;
		while (!readerStop && ReadFile(readPipe, buf, sizeof(buf), &read, nullptr) && read > 0)
		{
			// A URL may straddle pipe reads.
			static constexpr size_t outputLimit = 65536;
			pending.append(buf, read);
			consumeOutput(pending);
			if (pending.size() > outputLimit) pending.clear();
		}
		if (!readerStop)
			setState(TunnelState::Failed, "cloudflared exited. Check that it is installed and up to date.");
	});
#else
	int pipeFds[2];
	if (pipe(pipeFds) != 0)
	{
		error = "Could not create a pipe for cloudflared.";
		setState(TunnelState::Failed, error);
		return false;
	}
	fcntl(pipeFds[0], F_SETFD, FD_CLOEXEC);
	fcntl(pipeFds[1], F_SETFD, FD_CLOEXEC);
	// Keep cancellation pending until the supervisor can terminate its child.
	sigset_t terminationSignals, previousSignals;
	sigemptyset(&terminationSignals);
	sigaddset(&terminationSignals, SIGTERM);
	sigaddset(&terminationSignals, SIGINT);
	const int maskError = pthread_sigmask(SIG_BLOCK, &terminationSignals, &previousSignals);
	if (maskError != 0)
	{
		close(pipeFds[0]);
		close(pipeFds[1]);
		error = "Could not prepare cloudflared process supervision.";
		setState(TunnelState::Failed, error);
		return false;
	}
	pid_t pid = fork();
	if (pid < 0)
	{
		pthread_sigmask(SIG_SETMASK, &previousSignals, nullptr);
		close(pipeFds[0]);
		close(pipeFds[1]);
		error = "Could not start cloudflared.";
		setState(TunnelState::Failed, error);
		return false;
	}
	if (pid == 0)
	{
		// Supervisor process: cloudflared must not outlive Hollycast.
		// It watches its parent and kills cloudflared when Hollycast
		// exits, crashes or is force-quit (no cleanup runs then).
		pid_t hollyPid = getppid();
		pid_t cf = fork();
		if (cf == 0)
		{
			pthread_sigmask(SIG_SETMASK, &previousSignals, nullptr);
			dup2(pipeFds[1], STDOUT_FILENO);
			dup2(pipeFds[1], STDERR_FILENO);
			close(pipeFds[0]);
			close(pipeFds[1]);
			execlp(binary.c_str(), binary.c_str(), "tunnel", "--url", url.c_str(), "--no-autoupdate", (char *)nullptr);
			_exit(127);
		}
		if (cf < 0)
			_exit(127);
		// Drop everything inherited from Hollycast (sockets, files).
		long maxFd = sysconf(_SC_OPEN_MAX);
		if (maxFd < 0 || maxFd > 4096)
			maxFd = 4096;
		for (int fd = 3; fd < maxFd; fd++)
			close(fd);
		static volatile sig_atomic_t stopFlag = 0;
		signal(SIGTERM, [](int) { stopFlag = 1; });
		signal(SIGINT, [](int) { stopFlag = 1; });
		pthread_sigmask(SIG_SETMASK, &previousSignals, nullptr);
		while (true)
		{
			int wstatus = 0;
			if (waitpid(cf, &wstatus, WNOHANG) == cf)
				_exit(0);	// cloudflared ended on its own
			if (stopFlag || getppid() != hollyPid || kill(hollyPid, 0) != 0)
			{
				kill(cf, SIGTERM);
				waitpid(cf, nullptr, 0);
				_exit(0);
			}
			struct timespec ts { 0, 200 * 1000 * 1000 };
			nanosleep(&ts, nullptr);
		}
	}
	pthread_sigmask(SIG_SETMASK, &previousSignals, nullptr);
	close(pipeFds[1]);
	childPid = pid;
	readFd = pipeFds[0];
	readerThread = std::thread([] {
		char buf[1024];
		ssize_t n;
		std::string pending;
		while (!readerStop && (n = read(readFd, buf, sizeof(buf))) > 0)
		{
			pending += std::string(buf, (size_t)n);
			consumeOutput(pending);
			if (pending.size() > 65536)
				pending.clear();
		}
		if (!readerStop)
			setState(TunnelState::Failed, "cloudflared exited. Check that it is installed and up to date.");
	});
#endif
	return true;
}

static void stopTunnelProcess();

bool tunnelStart(int localPort, std::string& error, const std::string& readinessPath)
{
	tunnelStop();
	error.clear();
	{
		std::lock_guard<std::mutex> lock(tunnelMutex);
		status_ = TunnelStatus{};
		status_.state = TunnelState::Starting;
	}
	startupCancelled = false;
	try
	{
#if defined(HOLLYCAST_HAVE_WEBRTC) && defined(USE_GGPO)
		std::string joinOrigin;
		if (readinessPath == "/")
			joinOrigin = config::loadStr("remoteplay", "RemotePlayJoinServer", playserver::defaultOrigin());
		if (!playserver::validOrigin(joinOrigin))
			joinOrigin.clear();
		startupThread = std::thread([localPort, readinessPath, joinOrigin] {
#else
		startupThread = std::thread([localPort, readinessPath] {
#endif
			try
			{
				std::string error;
				if (!launchTunnel(localPort, error))
				{
					stopTunnelProcess();
					return;
				}
				const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(3);
				const http::Headers headers {{ "Cache-Control", "no-cache" }};
				while (!startupCancelled && std::chrono::steady_clock::now() < deadline)
				{
					std::string url;
					bool failed;
					{
						std::lock_guard<std::mutex> lock(tunnelMutex);
						failed = status_.state != TunnelState::Starting;
						url = status_.publicUrl;
					}
					if (failed)
						break;
					if (!url.empty())
					{
						std::vector<u8> body;
						const int code = http::get(url + readinessPath, body, &headers, nullptr,
								3000, &startupCancelled, 256 * 1024);
						// A tunnel URL is announced before its DNS and route are ready.
						// Verify the actual page before allowing the UI to advertise it.
						if (code == 200 && std::string(body.begin(), body.end()).find("Hollycast") != std::string::npos)
						{
							std::lock_guard<std::mutex> lock(tunnelMutex);
							if (!startupCancelled && status_.state == TunnelState::Starting)
							{
								status_.state = TunnelState::Running;
#if defined(HOLLYCAST_HAVE_WEBRTC) && defined(USE_GGPO)
								if (!joinOrigin.empty())
								{
									shortLinkOrigin = joinOrigin;
									registerShortLink(shortLinkOrigin, status_.publicUrl);
								}
#endif
							}
							return;
						}
					}
					for (int i = 0; i < 10 && !startupCancelled; ++i)
						std::this_thread::sleep_for(std::chrono::milliseconds(100));
				}
				if (!startupCancelled)
				{
					std::lock_guard<std::mutex> lock(tunnelMutex);
					if (status_.state == TunnelState::Starting)
					{
						status_.state = TunnelState::Failed;
						status_.publicUrl.clear();
						status_.error = "The phone page is taking too long to become reachable. Please retry.";
					}
				}
			}
			catch (...)
			{
				if (!startupCancelled)
					setState(TunnelState::Failed, "Could not prepare the phone connection. Please retry.");
			}
			stopTunnelProcess();
		});
	}
	catch (...)
	{
		error = "Could not start the phone connection worker.";
		setState(TunnelState::Failed, error);
		return false;
	}
	return true;
}

void tunnelStop()
{
	startupCancelled = true;
#if defined(HOLLYCAST_HAVE_WEBRTC) && defined(USE_GGPO)
	{
		std::lock_guard<std::mutex> lock(tunnelMutex);
		clearShortLink();
	}
#endif
	if (startupThread.joinable())
		startupThread.join();
	stopTunnelProcess();
}

static void stopTunnelProcess()
{
	readerStop = true;
#ifdef _WIN32
	if (processHandle != nullptr)
	{
		TerminateProcess(processHandle, 0);
		CloseHandle(processHandle);
		processHandle = nullptr;
	}
	if (jobHandle != nullptr)
	{
		CloseHandle(jobHandle);
		jobHandle = nullptr;
	}
	joinReader();
	if (readPipe != nullptr)
	{
		CloseHandle(readPipe);
		readPipe = nullptr;
	}
#else
	if (childPid > 0)
	{
		kill(childPid, SIGTERM);
		waitpid(childPid, nullptr, 0);
		childPid = -1;
	}
	if (readFd >= 0)
	{
		close(readFd);
		readFd = -1;
	}
	joinReader();
#endif
	std::lock_guard<std::mutex> lock(tunnelMutex);
	if (status_.state != TunnelState::Failed)
		status_.state = TunnelState::Stopped;
	status_.publicUrl.clear();
}

#if defined(HOLLYCAST_HAVE_WEBRTC) && defined(USE_GGPO)
void createShortLink()
{
	std::lock_guard<std::mutex> lock(tunnelMutex);
	if (status_.state == TunnelState::Running && !shortLinkOrigin.empty() && !shortLinkResult.valid()
			&& std::chrono::steady_clock::now() >= shortLink.expires)
		registerShortLink(shortLinkOrigin, status_.publicUrl);
}
#endif

TunnelStatus tunnelStatus()
{
	std::lock_guard<std::mutex> lock(tunnelMutex);
	TunnelStatus result = status_;
#if defined(HOLLYCAST_HAVE_WEBRTC) && defined(USE_GGPO)
	if (shortLinkResult.valid()
			&& shortLinkResult.wait_for(std::chrono::seconds::zero()) == std::future_status::ready)
	{
		try
		{
			shortLink = shortLinkResult.get();
		}
		catch (...)
		{
			clearShortLink();
		}
	}
	if (std::chrono::steady_clock::now() < shortLink.expires)
		result.shortUrl = shortLink.url;
	else
		result.canCreateShortLink = !shortLinkOrigin.empty() && !shortLinkResult.valid();
#endif
	return result;
}

} // namespace remoteplay
