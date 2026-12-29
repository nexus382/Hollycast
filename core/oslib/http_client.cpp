/*
	Copyright 2022 flyinghead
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
#include "build.h"
#include "http_client.h"
#include "stdclass.h"
#include <chrono>

namespace http
{

#ifdef HOLLYCAST_HAVE_WEBRTC
int postNoReplyPlatform(const std::string& url, const std::string& payload, int timeoutMs);
int getRoomSignalPlatform(const std::string& url, std::vector<u8>& content, const std::atomic<bool>& cancelled,
		int timeoutMs, size_t maxBodyBytes);

int getRoomSignal(const std::string& url, std::vector<u8>& content, const std::atomic<bool>& cancelled)
{
	return getRoomSignalPlatform(url, content, cancelled, 3000, 16384);
}

int postNoReply(const std::string& url, const std::string& payload, int timeoutMs)
{
	if (timeoutMs <= 0 || payload.empty() || payload.size() > 16384)
		return 0;
	for (unsigned char byte : payload)
		if (byte > 127)
			return 0;
	return postNoReplyPlatform(url, payload, timeoutMs);
}
#endif

int get(const std::string& url, std::vector<u8>& content, std::string& contentType, size_t maxBodyBytes)
{
	Headers headers;
	int code = get(url, content, nullptr, &headers, 0, nullptr, maxBodyBytes);
	for (const auto& [ key, value ] : headers)
	{
		if (key == "content-type") {
			contentType = value;
			break;
		}
	}
	return code;
}

}

#ifdef _WIN32
#ifndef TARGET_UWP
#include "stdclass.h"
#include <windows.h>
#include <wininet.h>
#include <condition_variable>
#include <mutex>
#include <memory>

namespace http {

static HINTERNET hInet;

void init()
{
	if (hInet == NULL)
	{
		hInet = InternetOpen(getUserAgent().c_str(), INTERNET_OPEN_TYPE_PRECONFIG, NULL, NULL, 0);
		DWORD timeout = 30 * 1000; // 30 s
		InternetSetOption(hInet, INTERNET_OPTION_CONNECT_TIMEOUT, &timeout, sizeof(timeout));
	}
}

struct CrackedUrl
{
	char scheme[16];
	char host[256];
	char path[2048];
	URL_COMPONENTS components;
};

static bool crackUrl(const std::string& url, CrackedUrl& cracked)
{
	URL_COMPONENTS& components = cracked.components;
	components = {};
	components.dwStructSize = sizeof(components);
	components.lpszScheme = cracked.scheme;
	components.dwSchemeLength = sizeof(cracked.scheme) / sizeof(cracked.scheme[0]);
	components.lpszHostName = cracked.host;
	components.dwHostNameLength = sizeof(cracked.host) / sizeof(cracked.host[0]);
	components.lpszUrlPath = cracked.path;
	components.dwUrlPathLength = sizeof(cracked.path) / sizeof(cracked.path[0]);

	return InternetCrackUrlA(url.c_str(), url.length(), 0, &components);
}

static HINTERNET connect(const URL_COMPONENTS& comp) {
	return InternetConnect(hInet, comp.lpszHostName, comp.nPort, NULL, NULL, INTERNET_SERVICE_HTTP, 0, 0);
}

struct AsyncGetState {
	std::mutex mutex;
	std::condition_variable changed;
	bool complete = false, closed = false;
	DWORD error = 0;
};

static void CALLBACK getCallback(HINTERNET, DWORD_PTR context, DWORD status, void* info, DWORD) {
	if (context == 0) return;
	auto& state = *reinterpret_cast<AsyncGetState*>(context);
	std::lock_guard<std::mutex> lock(state.mutex);
	if (status == INTERNET_STATUS_REQUEST_COMPLETE) {
		state.error = static_cast<INTERNET_ASYNC_RESULT*>(info)->dwError;
		state.complete = true;
	} else if (status == INTERNET_STATUS_HANDLE_CLOSING) state.closed = true;
	state.changed.notify_one();
}

static int cancellableGet(const std::string& url, std::vector<u8>& content, const Headers* reqHeaders,
		Headers* respHeaders, int timeoutMs, size_t maxBytes, const std::atomic_bool& cancelled, bool followRedirects) {
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs > 0 ? timeoutMs : 30000);
	const auto interrupted = [&] {
		if (cancelled.load()) return 499;
		return std::chrono::steady_clock::now() >= deadline ? 408 : 0;
	};
	if (const int status = interrupted()) return status;
	CrackedUrl cracked;
	if (!crackUrl(url, cracked)) return 500;
	using Internet = std::unique_ptr<void, decltype(&InternetCloseHandle)>;
	Internet session(InternetOpenA(getUserAgent().c_str(), INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, INTERNET_FLAG_ASYNC), InternetCloseHandle);
	if (!session || InternetSetStatusCallbackA(session.get(), getCallback) == INTERNET_INVALID_STATUS_CALLBACK) return 500;
	const auto& parts = cracked.components;
	Internet connection(InternetConnectA(session.get(), parts.lpszHostName, parts.nPort, nullptr, nullptr, INTERNET_SERVICE_HTTP, 0, 0), InternetCloseHandle);
	if (!connection) return 500;
	AsyncGetState state;
	const auto close = [&](void* handle) {
		InternetCloseHandle(handle);
		// WinINet can finish cancellation asynchronously. HANDLE_CLOSING is its
		// final callback; wait for it before releasing the context or I/O buffers.
		std::unique_lock<std::mutex> lock(state.mutex);
		state.changed.wait(lock, [&] { return state.closed; });
	};
	DWORD flags = !strcmp(parts.lpszScheme, "https") ? INTERNET_FLAG_SECURE : 0;
	if (!followRedirects)
		flags |= INTERNET_FLAG_NO_AUTO_REDIRECT;
	std::unique_ptr<void, decltype(close)> request(HttpOpenRequestA(connection.get(), "GET", parts.lpszUrlPath,
		nullptr, nullptr, nullptr, flags,
		reinterpret_cast<DWORD_PTR>(&state)), close);
	if (!request) return 500;
	const auto prepare = [&] {
		std::lock_guard<std::mutex> lock(state.mutex);
		state.complete = false;
		state.error = 0;
	};
	const auto wait = [&](BOOL issued) {
		if (issued) return true;
		if (GetLastError() != ERROR_IO_PENDING) return false;
		std::unique_lock<std::mutex> lock(state.mutex);
		while (!state.complete) {
			if (interrupted() != 0) {
				lock.unlock();
				request.reset(); // No WinINet call is active: cancel only pending asynchronous I/O.
				return false;
			}
			state.changed.wait_for(lock, std::chrono::milliseconds(25));
		}
		return state.error == 0;
	};
	std::string headers;
	if (reqHeaders) for (const auto& [name, value] : *reqHeaders) headers += name + ": " + value + "\r\n";
	prepare();
	const auto requestFailure = [&] {
		const int status = interrupted();
		return status != 0 ? status : 500;
	};
	if (!wait(HttpSendRequestA(request.get(), headers.c_str(), static_cast<DWORD>(headers.size()), nullptr, 0)))
		return requestFailure();
	if (const int status = interrupted()) return status;
	DWORD status = 500, size = sizeof(status);
	if (!HttpQueryInfoA(request.get(), HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &status, &size, nullptr)) return 500;
	if (respHeaders) {
		char raw[4096]; size = sizeof(raw);
		if (HttpQueryInfoA(request.get(), HTTP_QUERY_RAW_HEADERS_CRLF, raw, &size, nullptr)) {
			std::istringstream lines(std::string(raw, size));
			std::string line;
			while (std::getline(lines, line)) {
				const auto colon = line.find(':');
				if (colon == std::string::npos) continue;
				auto name = trim_ws(line.substr(0, colon), " \t\r\n");
				string_tolower(name);
				respHeaders->emplace_back(name, trim_ws(line.substr(colon + 1), " \t\r\n"));
			}
		}
	}
	if (maxBytes != unlimitedBody) {
		DWORD length = 0, lengthSize = sizeof(length);
		if (HttpQueryInfoA(request.get(), HTTP_QUERY_CONTENT_LENGTH | HTTP_QUERY_FLAG_NUMBER, &length, &lengthSize, nullptr)
				&& static_cast<u64>(length) > maxBytes) return bodyTooLarge;
	}
	std::vector<u8> received;
	for (;;) {
		if (const int status = interrupted()) return status;
		u8 buffer[4096];
		DWORD read = 0;
		prepare();
		if (!wait(InternetReadFile(request.get(), buffer, sizeof(buffer), &read))) return requestFailure();
		if (const int status = interrupted()) return status;
		if (read == 0) break;
		if (!appendBody(received, buffer, read, maxBytes)) return bodyTooLarge;
	}
	content = std::move(received);
	return static_cast<int>(status);
}

#ifdef HOLLYCAST_HAVE_WEBRTC
int getRoomSignalPlatform(const std::string& url, std::vector<u8>& content, const std::atomic<bool>& cancelled,
		int timeoutMs, size_t maxBodyBytes)
{
	content.clear();
	return cancellableGet(url, content, nullptr, nullptr, timeoutMs, maxBodyBytes, cancelled, false);
}

int postNoReplyPlatform(const std::string& url, const std::string& payload, int timeoutMs)
{
	CrackedUrl cracked;
	if (!crackUrl(url, cracked))
		return 0;
	using Internet = std::unique_ptr<void, decltype(&InternetCloseHandle)>;
	Internet session(InternetOpenA(getUserAgent().c_str(), INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, INTERNET_FLAG_ASYNC), InternetCloseHandle);
	if (!session || InternetSetStatusCallbackA(session.get(), getCallback) == INTERNET_INVALID_STATUS_CALLBACK)
		return 0;
	const auto& parts = cracked.components;
	Internet connection(InternetConnectA(session.get(), parts.lpszHostName, parts.nPort, nullptr, nullptr, INTERNET_SERVICE_HTTP, 0, 0), InternetCloseHandle);
	if (!connection)
		return 0;
	std::string body = payload;
	AsyncGetState state;
	const auto close = [&](void* handle) {
		InternetCloseHandle(handle);
		// The last callback releases WinINet's access to the context and body.
		std::unique_lock<std::mutex> lock(state.mutex);
		state.changed.wait(lock, [&] { return state.closed; });
	};
	DWORD flags = INTERNET_FLAG_NO_AUTO_REDIRECT | INTERNET_FLAG_NO_CACHE_WRITE
		| INTERNET_FLAG_NO_COOKIES | INTERNET_FLAG_NO_AUTH | INTERNET_FLAG_NO_UI;
	if (parts.nScheme == INTERNET_SCHEME_HTTPS)
		flags |= INTERNET_FLAG_SECURE;
	std::unique_ptr<void, decltype(close)> request(HttpOpenRequestA(connection.get(), "POST", parts.lpszUrlPath,
		nullptr, nullptr, nullptr, flags, reinterpret_cast<DWORD_PTR>(&state)), close);
	if (!request)
		return 0;
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
	constexpr char header[] = "Content-Type: text/plain\r\n";
	if (!HttpSendRequestA(request.get(), header, sizeof(header) - 1, body.data(), static_cast<DWORD>(body.size())))
	{
		if (GetLastError() != ERROR_IO_PENDING)
			return 0;
		std::unique_lock<std::mutex> lock(state.mutex);
		if (!state.changed.wait_until(lock, deadline, [&] { return state.complete; }) || state.error != 0)
			return 0;
	}
	DWORD status = 0;
	DWORD size = sizeof(status);
	if (!HttpQueryInfoA(request.get(), HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &status, &size, nullptr))
		return 0;
	return static_cast<int>(status);
}
#endif

int get(const std::string& url, std::vector<u8>& content, const Headers *reqHeaders, Headers *respHeaders, int timeoutMs,
		const std::atomic_bool* cancelled, size_t maxBytes)
{
	content.clear();
	if (cancelled != nullptr) return cancellableGet(url, content, reqHeaders, respHeaders, timeoutMs, maxBytes, *cancelled, true);
	const auto started = std::chrono::steady_clock::now();
	auto interrupted = [&] {
		return timeoutMs > 0 && std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(timeoutMs) ? 408 : 0;
	};
	if (const int status = interrupted()) return status;
	CrackedUrl cracked;
	if (!crackUrl(url, cracked))
		return 500;
	const URL_COMPONENTS& components = cracked.components;

	bool https = !strcmp(components.lpszScheme, "https");

	int rc = 500;
	HINTERNET ic = connect(components);
	if (ic == NULL)
	{
		const int status = interrupted();
		return status != 0 ? status : rc;
	}

	HINTERNET hreq = HttpOpenRequest(ic, "GET", components.lpszUrlPath, NULL, NULL, NULL, https ? INTERNET_FLAG_SECURE : 0, 0);
	if (hreq == NULL) {
		InternetCloseHandle(ic);
		WARN_LOG(NETWORK, "Open URL failed: %lx", GetLastError());
		return 500;
	}
	if (timeoutMs > 0)
	{
		DWORD timeout = static_cast<DWORD>(timeoutMs);
		for (DWORD option : {INTERNET_OPTION_CONNECT_TIMEOUT, INTERNET_OPTION_SEND_TIMEOUT, INTERNET_OPTION_RECEIVE_TIMEOUT})
			InternetSetOption(hreq, option, &timeout, sizeof(timeout));
	}
	std::string headers;
	if (reqHeaders != nullptr)
	{
		for (const auto& [ name, value ] : *reqHeaders)
			headers += name + ": " + value + "\r\n";
		HttpAddRequestHeaders(hreq, headers.c_str(), headers.length(), HTTP_ADDREQ_FLAG_ADD | HTTP_ADDREQ_FLAG_REPLACE);
	}
	if (!HttpSendRequest(hreq, nullptr, -1, nullptr, 0)) {
		WARN_LOG(NETWORK, "HttpSendRequest Error %d", GetLastError());
		const int status = interrupted();
		rc = status != 0 ? status : 500;
	}
	else
	{
		DWORD status;
		DWORD size = sizeof(status);
		DWORD index = 0;
		if (HttpQueryInfo(hreq, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &status, &size, &index))
			rc = status;
		else
			WARN_LOG(NETWORK, "HttpQueryInfo Error %d", GetLastError());

		if (respHeaders != nullptr)
		{
			std::string headers(4096, '\0');
			DWORD size = headers.size();
			DWORD index = 0;
			if (!HttpQueryInfo(hreq, HTTP_QUERY_RAW_HEADERS, headers.data(), &size, &index)) {
				WARN_LOG(NETWORK, "HttpQueryInfo Error %d", GetLastError());
			}
			else
			{
				headers.resize(size);
				size_t pos = 0;
				while (pos < headers.size())
				{
					size_t nulpos = headers.find('\0', pos);
					if (nulpos == headers.npos)
						break;
					std::string line = headers.substr(pos, nulpos - pos);
					if (line.empty())
						break;
					pos = nulpos + 1;
					size_t colon = line.find(':');
					if (colon == line.npos)
						continue;
					std::string name = trim_ws(line.substr(0, colon));
					string_tolower(name);
					std::string value = trim_ws(line.substr(colon + 1));
					respHeaders->emplace_back(name, value);
				}
			}
		}
		if (maxBytes != unlimitedBody) {
			DWORD length = 0, lengthSize = sizeof(length);
			if (HttpQueryInfo(hreq, HTTP_QUERY_CONTENT_LENGTH | HTTP_QUERY_FLAG_NUMBER, &length, &lengthSize, nullptr)
					&& static_cast<u64>(length) > maxBytes) {
				InternetCloseHandle(hreq);
				InternetCloseHandle(ic);
				return bodyTooLarge;
			}
		}
		u8 buffer[4096];
		DWORD bytesRead = sizeof(buffer);

		content.clear();
		while (true)
		{
			if (const int status = interrupted()) { rc = status; content.clear(); break; }
			if (timeoutMs > 0)
			{
				const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
				DWORD remaining = static_cast<DWORD>(std::max<int64_t>(1, timeoutMs - elapsed));
				InternetSetOption(hreq, INTERNET_OPTION_RECEIVE_TIMEOUT, &remaining, sizeof(remaining));
			}
			if (!InternetReadFile(hreq, buffer, sizeof(buffer), &bytesRead))
			{
				WARN_LOG(NETWORK, "InternetReadFile failed: %lx", GetLastError());
				InternetCloseHandle(hreq);
				InternetCloseHandle(ic);
				content.clear();
				const int status = interrupted();
				return status != 0 ? status : 500;
			}
			if (const int status = interrupted()) { rc = status; content.clear(); break; }
			if (bytesRead == 0)
				break;
			if (!appendBody(content, buffer, bytesRead, maxBytes)) { rc = bodyTooLarge; break; }
		}
	}
	InternetCloseHandle(hreq);
	InternetCloseHandle(ic);

	return rc;
}

static int post(const std::string& url, const char *headers, const u8 *payload, u32 payloadSize, std::vector<u8>& reply)
{
	CrackedUrl cracked;
	if (!crackUrl(url, cracked))
		return 500;
	const URL_COMPONENTS& components = cracked.components;

	bool https = !strcmp(components.lpszScheme, "https");

	int rc = 500;
	HINTERNET ic = connect(components);
	if (ic == NULL)
		return rc;

	HINTERNET hreq = HttpOpenRequest(ic, "POST", components.lpszUrlPath, NULL, NULL, NULL, https ? INTERNET_FLAG_SECURE : 0, 0);
	if (hreq == NULL) {
		InternetCloseHandle(ic);
		return rc;
	}
	if (payloadSize > 0)
	{
		char clen[128];
		snprintf(clen, sizeof(clen), "Content-Length: %d\r\n", payloadSize);
		HttpAddRequestHeaders(hreq, clen, -1L, HTTP_ADDREQ_FLAG_ADD_IF_NEW);
	}
	if (!HttpSendRequest(hreq, headers, -1, (void *)payload, payloadSize))
		WARN_LOG(NETWORK, "HttpSendRequest Error %d", GetLastError());
	else
	{
		DWORD status;
		DWORD size = sizeof(status);
		DWORD index = 0;
		if (!HttpQueryInfo(hreq, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &status, &size, &index))
			WARN_LOG(NETWORK, "HttpQueryInfo Error %d", GetLastError());
		else
		{
			rc = status;
			reply.clear();
			u8 buffer[4096];
			DWORD bytesRead = sizeof(buffer);
			while (true)
			{
				if (!InternetReadFile(hreq, buffer, sizeof(buffer), &bytesRead))
				{
					WARN_LOG(NETWORK, "InternetReadFile failed: %lx", GetLastError());
					InternetCloseHandle(hreq);
					rc = 500;
					break;
				}
				if (bytesRead == 0)
					break;
				reply.insert(reply.end(), buffer, buffer + bytesRead);
			}
		}
	}

	InternetCloseHandle(hreq);
	InternetCloseHandle(ic);

	return rc;
}

int post(const std::string& url, const char *payload, const char *contentType, std::vector<u8>& reply)
{
	char buf[512];
	if (contentType != nullptr) {
		snprintf(buf, sizeof(buf), "Content-Type: %s", contentType);
		contentType = buf;
	}
	return post(url, contentType, (const u8 *)payload, strlen(payload), reply);
}

int post(const std::string& url, const std::vector<PostField>& fields)
{
	static const std::string boundary("----flycast-boundary-8304529454");

	std::string content;
	for (const PostField& field : fields)
	{
		content += "--" + boundary + "\r\n";
		content += "Content-Disposition: form-data; name=\"" + field.name + '"';
		if (!field.contentType.empty())
		{
			size_t pos = get_last_slash_pos(field.value);
			std::string filename;
			if (pos == std::string::npos)
				filename = field.value;
			else
				filename = field.value.substr(pos + 1);
			content += "; filename=\"" + filename + '"';
		}
		content += "\r\n";
		if (!field.contentType.empty())
			content += "Content-Type: " + field.contentType + "\r\n";
		content += "\r\n";

		if (field.contentType.empty())
		{
			content += field.value;
		}
		else
		{
			FILE *f = nowide::fopen(field.value.c_str(), "rb");
			if (f == nullptr) {
				WARN_LOG(NETWORK, "Can't open mime file %s", field.value.c_str());
				return 500;
			}
			fseek(f, 0, SEEK_END);
			size_t size = ftell(f);
			fseek(f, 0, SEEK_SET);
			std::vector<char> data;
			data.resize(size);
			size_t read = fread(data.data(), 1, size, f);
			if (read != size)
			{
				fclose(f);
				WARN_LOG(NETWORK, "Truncated read on mime file %s: %d -> %d", field.value.c_str(), (int)size, (int)read);
				return 500;
			}
			fclose(f);
			content += std::string(data.data(), size);
		}
		content += "\r\n";
	}
	content += "--" + boundary + "--\r\n";

	std::vector<u8> reply;
	std::string header("Content-Type: multipart/form-data; boundary=" + boundary);
	return post(url, header.c_str(), (const u8 *)&content[0], content.length(), reply);
}

void term()
{
	if (hInet != NULL)
	{
		InternetCloseHandle(hInet);
		hInet = NULL;
	}
}

}
#endif	// !TARGET_UWP

#elif (!defined(__ANDROID__) || defined(LIBRETRO)) && !defined(__APPLE__)

#include <curl/curl.h>

namespace http {

void init()
{
	curl_global_init(CURL_GLOBAL_ALL);
}

struct ReceiveContext
{
	std::vector<u8> *buffer;
	size_t limit;
	const std::atomic_bool *cancelled = nullptr;
	bool exceeded = false;
};

static size_t receiveData(void *buffer, size_t size, size_t nmemb, ReceiveContext *context)
{
	if (context->cancelled != nullptr && context->cancelled->load()) return 0;
	if (size != 0 && nmemb > std::numeric_limits<size_t>::max() / size) {
		context->exceeded = true;
		return 0;
	}
	const size_t bytes = size * nmemb;
	if (!appendBody(*context->buffer, buffer, bytes, context->limit)) {
		context->exceeded = true;
		return 0;
	}
	return bytes;
}

static size_t receiveHeader(const char *buffer, size_t size, size_t nitems, Headers *headers)
{
	const char *sep = strchr(buffer, ':');
	if (sep != nullptr)
	{
		std::string name = trim_ws(std::string(buffer, sep), " \t\r\n");
		string_tolower(name);
		std::string value = trim_ws(std::string(sep + 1, buffer + nitems), " \t\r\n");
		headers->emplace_back(name, value);
	}
	return nitems;
}

static CURL *makeCurlEasy(const std::string& url)
{
	CURL *curl = curl_easy_init();
	if (curl == nullptr) return nullptr;
	curl_easy_setopt(curl, CURLOPT_USERAGENT, getUserAgent().c_str());
	curl_easy_setopt(curl, CURLOPT_AUTOREFERER, 1);
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1);
	curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 30);	// default is 300 s so 5 min

	curl_easy_setopt(curl, CURLOPT_COOKIEFILE, "");

	curl_easy_setopt(curl, CURLOPT_URL, url.c_str());

	return curl;
}

#ifdef HOLLYCAST_HAVE_WEBRTC
int postNoReplyPlatform(const std::string& url, const std::string& payload, int timeoutMs)
{
	CURL *curl = curl_easy_init();
	if (curl == nullptr)
		return 0;
	curl_slist *headers = curl_slist_append(nullptr, "Content-Type: text/plain");
	if (headers == nullptr) {
		curl_easy_cleanup(curl);
		return 0;
	}
	curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
	curl_easy_setopt(curl, CURLOPT_USERAGENT, getUserAgent().c_str());
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(timeoutMs));
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
	curl_easy_setopt(curl, CURLOPT_POSTFIELDS, payload.data());
	curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(payload.size()));
	// Stop receiving at the first response body chunk, with no buffering.
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION,
		+[](char*, size_t, size_t, void*) -> size_t { return 0; });
	const CURLcode result = curl_easy_perform(curl);
	long status = 0;
	if (result == CURLE_OK || result == CURLE_WRITE_ERROR)
		curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
	curl_easy_cleanup(curl);
	curl_slist_free_all(headers);
	return static_cast<int>(status);
}
#endif

static int getImpl(const std::string& url, std::vector<u8>& content, const Headers *reqHeaders, Headers *respHeaders,
		int timeoutMs, const std::atomic<bool> *cancelled, size_t maxBodyBytes, bool followRedirects)
{
	content.clear();
	if (cancelled && cancelled->load()) return 499;
	CURL *curl = makeCurlEasy(url);
	if (curl == nullptr) return 500;
	if (!followRedirects)
		curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
	if (cancelled != nullptr) {
		curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
		curl_easy_setopt(curl, CURLOPT_XFERINFODATA, cancelled);
		curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION,
			+[](void* token, curl_off_t, curl_off_t, curl_off_t, curl_off_t) -> int {
				return static_cast<const std::atomic<bool>*>(token)->load() ? 1 : 0;
			});
	}

	if (timeoutMs > 0)
	{
		curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(timeoutMs));
		// DCnet GETs run on workers; libcurl must not install process-wide signals.
		curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
	}
	if (maxBodyBytes != unlimitedBody && maxBodyBytes <= static_cast<size_t>(std::numeric_limits<curl_off_t>::max()))
		curl_easy_setopt(curl, CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(maxBodyBytes));
	curl_slist *headers = nullptr;
	if (reqHeaders != nullptr)
	{
		for (const auto& [ key, value ] : *reqHeaders)
			headers = curl_slist_append(headers, (key + ": " + value).c_str());
		curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
	}
	ReceiveContext receive{&content, maxBodyBytes, cancelled};
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receiveData);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, &receive);
	if (respHeaders != nullptr) {
		curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, receiveHeader);
		curl_easy_setopt(curl, CURLOPT_HEADERDATA, respHeaders);
	}
	CURLcode res = curl_easy_perform(curl);
	long httpCode = 500;
	if (res == CURLE_OK)
	{
		curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
	}
	else
	{
		content.clear();
		if (receive.exceeded || res == CURLE_FILESIZE_EXCEEDED)
			httpCode = bodyTooLarge;
		else if (cancelled != nullptr && cancelled->load())
			httpCode = 499;
		else if (res == CURLE_OPERATION_TIMEDOUT)
			httpCode = 408;
	}
	curl_slist_free_all(headers);
	curl_easy_cleanup(curl);

	return (int)httpCode;
}

int get(const std::string& url, std::vector<u8>& content, const Headers *reqHeaders, Headers *respHeaders,
		int timeoutMs, const std::atomic<bool> *cancelled, size_t maxBodyBytes)
{
	return getImpl(url, content, reqHeaders, respHeaders, timeoutMs, cancelled, maxBodyBytes, true);
}

#ifdef HOLLYCAST_HAVE_WEBRTC
int getRoomSignalPlatform(const std::string& url, std::vector<u8>& content, const std::atomic<bool>& cancelled,
		int timeoutMs, size_t maxBodyBytes)
{
	return getImpl(url, content, nullptr, nullptr, timeoutMs, &cancelled, maxBodyBytes, false);
}
#endif

int post(const std::string& url, const char *payload, const char *contentType, std::vector<u8>& reply)
{
	CURL *curl = makeCurlEasy(url);
	if (curl == nullptr) return 500;
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1);

	curl_easy_setopt(curl, CURLOPT_POST, 1);
	curl_easy_setopt(curl, CURLOPT_POSTFIELDS, payload);
	curl_slist *headers = nullptr;
	if (contentType != nullptr)
	{
		headers = curl_slist_append(headers, ("Content-Type: " + std::string(contentType)).c_str());
		curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
	}

	std::vector<u8> recvBuffer;
	ReceiveContext receive{&recvBuffer, unlimitedBody};
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receiveData);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, &receive);
	CURLcode res = curl_easy_perform(curl);

	long httpCode = 500;
	if (res == CURLE_OK)
	{
		curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
		reply = recvBuffer;
	}
	curl_slist_free_all(headers);
	curl_easy_cleanup(curl);

	return (int)httpCode;
}

static size_t nullCallback(char *ptr, size_t size, size_t nmemb, void *userdata) {
	return size * nmemb;
}

int post(const std::string& url, const std::vector<PostField>& fields)
{
	CURL *curl = makeCurlEasy(url);
	if (curl == nullptr) return 500;
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1);

	curl_mime *mime = curl_mime_init(curl);
	for (const auto& field : fields)
	{
		curl_mimepart *part = curl_mime_addpart(mime);
		curl_mime_name(part, field.name.c_str());
		if (field.contentType.empty()) {
			curl_mime_data(part, field.value.c_str(), CURL_ZERO_TERMINATED);
		}
		else {
			curl_mime_filedata(part, field.value.c_str());
			curl_mime_type(part, field.contentType.c_str());
		}
	}

	curl_easy_setopt(curl, CURLOPT_MIMEPOST, mime);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, nullCallback);

	CURLcode res = curl_easy_perform(curl);

	long httpCode = 500;
	if (res == CURLE_OK)
		curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
	curl_mime_free(mime);
	curl_easy_cleanup(curl);

	return (int)httpCode;
}

void term()
{
	curl_global_cleanup();
}

}
#endif	// !_WIN32 && (!__ANDROID__ || LIBRETRO) && !__APPLE__
