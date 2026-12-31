// Portions Copyright 2026 The Hollycast Authors
#include "ui/app_update_package.h"
#include "oslib/http_client.h"
#include "json.hpp"
#include <iostream>
#include <stdexcept>
using Json = nlohmann::json;
using namespace app_updates::detail;
namespace {
std::string httpBody;
int httpStatus = 200;
int count = 0;
void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
    ++count;
}
const std::string oldSha(40, 'a'), newSha(40, 'b');
#if defined(__ANDROID__) || defined(HOLLYCAST_TEST_ANDROID_CATALOG)
const std::string assetName = "Hollycast-legacy-updater.apk.zip";
#elif defined(_WIN32) && defined(_MSC_VER) && defined(_WIN64)
const std::string assetName = "Hollycast-x86_64-pc-windows-msvc.zip";
#elif defined(_WIN32) && defined(_MSC_VER)
const std::string assetName = "Hollycast-i686-pc-windows-msvc.zip";
#elif defined(_WIN32)
const std::string assetName = "Hollycast-x86_64-w64-mingw32.zip";
#else
const std::string assetName = "Hollycast-portable.zip";
#endif
const std::string url = "https://github.com/nexus382/Hollycast/releases/download/ci-dev-123/";
Json catalogue, release;
std::string relation;
std::string targetTree;
int total;
bool incomplete;
void reset() {
    relation = "ahead"; total = 1; incomplete = false; targetTree = newSha;
    Json files = Json::array();
    for (const auto* platform : {"Windows", "Android", "Linux", "macOS", "Switch", "UWP"})
        files.push_back({{"platform", platform}, {"url", url + assetName}});
    catalogue = {{"repository", "nexus382/Hollycast"}, {"builds", Json::array({{
        {"channel", "ci"}, {"branch", "dev"}, {"commit", newSha}, {"date", "2026-11-11T00:00:00Z"},
        {"notes", "Track notes"}, {"files", files}}})}};
    release = {{"draft", false}, {"assets", Json::array({{{"name", assetName},
        {"state", "uploaded"}, {"browser_download_url", url + assetName},
        {"digest", "sha256:" + std::string(64, 'c')}, {"size", 42}}})}};
}
std::string fetch(const std::string& address) {
    if (address.find("builds.json") != std::string::npos) return catalogue.dump();
    if (address.find("releases/tags") != std::string::npos) return release.dump();
    const int page = address.find("page=2") == std::string::npos ? 1 : 2;
    Json commits = Json::array();
    if (!incomplete) for (int i = (page - 1) * 100; i < total && i < page * 100; ++i)
        commits.push_back({{"sha", i == total - 1 ? newSha : std::to_string(i)},
            {"commit", {{"message", "change-" + std::to_string(i)}, {"tree", {{"sha", targetTree}}},
            {"committer", {{"date", "2026-11-11"}}}}}});
    return Json{{"status", relation}, {"total_commits", total}, {"commits", commits},
        {"base_commit", {{"commit", {{"tree", {{"sha", oldSha}}}}}}}}.dump();
}
void fails(const std::function<void()>& action, const char* message) {
    try { action(); } catch (const std::exception&) { ++count; return; }
    throw std::runtime_error(message);
}
}
namespace http {
void init() {}
int get(const std::string&, std::vector<u8>& bytes, const Headers*, Headers*, int, const std::atomic<bool>*, size_t limit) {
    bytes.clear();
    if (!appendBody(bytes, httpBody.data(), httpBody.size(), limit))
        return bodyTooLarge;
    return httpStatus;
}
}
int main() {
    try {
        expect(versionLabel("dev", "8e8b15ccfd48f2cd6f9f35e95e7996f0bee52c71") == "Dev \xC2\xB7 8e8b15ccf", "Dev label does not match catalogue format");
        expect(versionLabel("master", "390c7dbf9b0cd8333984cef73720fd7cb266ae57") == "Master \xC2\xB7 390c7dbf9", "Master label does not match catalogue format");
        expect(versionLabel("master", "390c7dbf9", "1.4.6") == "1.4.6 (Master)", "Missing master release number");
        expect(versionLabel("dev", "1234567", "1.4.6") == "Dev \xC2\xB7 1234567", "Dev build claimed a release");
        expect(versionLabel("dev", "1234567") == "Dev \xC2\xB7 1234567", "Short hashes were padded or truncated incorrectly");
        std::atomic<bool> cancelled{false};
        auto run = [&](bool switched = false) { return check("dev", oldSha, switched, cancelled, fetch); };
        Check result;
#if defined(TARGET_IPHONE) || defined(TARGET_UWP) || defined(__SWITCH__)
        reset(); result = run();
        expect(result.available && result.package.commit == newSha, "System-managed host lost release availability");
        expect(result.package.url.empty() && !result.installMessage.empty(), "System-managed host offered an automatic installer");
        expect(!result.changelog.empty(), "System-managed host lost release notes");
#else
        // Other standalone hosts have no published CI asset. They still exercise Play
        // metadata below; positive package selection applies to supported CI platforms.
#if (defined(_WIN32) && !defined(_M_ARM64) && !defined(__aarch64__)) \
    || (defined(__linux__) && defined(__x86_64__)) || defined(__ANDROID__) || defined(__APPLE__) || defined(__SWITCH__)
        reset(); result = run(); expect(result.available && result.package.size == 42, "New matching build missing");
        // Only Android consumes the direct file. Linux still installs from a ZIP.
        for (auto& file : catalogue["builds"][0]["files"])
            file["direct"] = {{"url", url + "Hollycast-android.apk"}};
        auto direct = release["assets"][0];
        direct["name"] = "Hollycast-android.apk";
        direct["browser_download_url"] = url + "Hollycast-android.apk";
        direct["size"] = 84;
        direct["digest"] = "sha256:" + std::string(64, 'd');
        release["assets"].push_back(direct);
#if defined(__ANDROID__) || defined(HOLLYCAST_TEST_ANDROID_CATALOG)
        const auto apk = run().package;
        expect(apk.url == url + "Hollycast-android.apk" && apk.size == 84 && apk.sha256 == std::string(64, 'd'),
            "Direct Android APK and its metadata not selected");
        release["assets"][1]["digest"] = nullptr;
        fails([&] { run(); }, "Direct APK with no checksum selected");
        release["assets"][1] = direct;
        auto& android = catalogue["builds"][0]["files"][1];
        android["direct"]["url"] = url + "other.zip";
        fails([&] { run(); }, "Direct Android ZIP selected");
        android["direct"]["url"] = "https://github.com/nexus382/Hollycast/releases/download/ci-dev-456/Hollycast-android.apk";
        fails([&] { run(); }, "Android APK mixed across releases");
#else
        expect(run().package.size == 42, "Desktop ZIP replaced by direct download");
#endif
        reset();
        expect(!check("dev", newSha, false, cancelled, fetch).available, "Current build offered again");
        total = 101; result = run();
        expect(result.changelog.find("change-100") < result.changelog.find("change-99"), "History pagination order wrong");
        expect(result.changelog.find("change-0\n") != std::string::npos, "Oldest missed change missing");
        reset(); relation = "behind"; total = 0;
        expect(!run().available, "Automatic downgrade offered"); expect(run(true).available, "Explicit track switch blocked");
        reset(); relation = "diverged"; total = 101; targetTree = oldSha;
        expect(!run().available, "Promoted build with the same source offered again");
        targetTree = newSha;
        expect(run().available, "New source after a promoted build was hidden");
        reset(); relation = "diverged"; targetTree = oldSha;
        catalogue["builds"][0]["branch"] = "master";
#if defined(__ANDROID__) || defined(HOLLYCAST_TEST_ANDROID_CATALOG)
        targetTree = newSha;
        fails([&] { check("master", oldSha, true, cancelled, fetch); }, "Dev APK selected on Master");
        const auto masterUrl = "https://github.com/nexus382/Hollycast/releases/download/ci-master-123/" + assetName;
        catalogue["builds"][0]["files"][1]["url"] = masterUrl;
        release["assets"][0]["browser_download_url"] = masterUrl;
        targetTree = oldSha;
#endif
        expect(!check("master", oldSha.substr(0, 9), true, cancelled, fetch).available,
            "Dev-to-Master switch offered the same promoted build again");
        targetTree = newSha;
        expect(check("master", oldSha.substr(0, 9), true, cancelled, fetch).available,
            "Dev-to-Master switch hid a build with different source");
        reset(); catalogue["builds"][0]["files"].erase(5); fails([&] { run(); }, "Incomplete platform set accepted");
        reset(); release["assets"][0]["digest"] = nullptr; fails([&] { run(); }, "Missing checksum accepted");
        reset(); release["assets"][0]["browser_download_url"] = "https://example.com/file.zip"; fails([&] { run(); }, "Foreign asset accepted");
        reset(); release["assets"][0]["size"] = 1024ULL*1024*1024; fails([&] { run(); }, "Oversize package accepted");
        reset(); incomplete = true; fails([&] { run(); }, "Incomplete changelog accepted");
        reset(); cancelled = true; fails([&] { run(); }, "Cancelled check continued"); cancelled = false;
        reset(); catalogue["repository"] = "someone/else"; fails([&] { run(); }, "Foreign catalogue accepted");
#endif
#endif
        httpBody = Json{{"releases", Json::array({
            {{"versionCode", 11}, {"versionName", "stable-11"}, {"date", "2026-11-01"}, {"channel", "master"}, {"notes", "stable change"}},
            {{"versionCode", 12}, {"versionName", "dev-12"}, {"date", "2026-11-02"}, {"channel", "dev"}, {"notes", "testing-only"}},
            {{"versionCode", 13}, {"versionName", "stable-13"}, {"date", "2026-11-03"}, {"channel", "master"}, {"notes", "latest stable"}},
            {{"versionCode", 14}, {"versionName", "dev-14"}, {"date", "2026-11-04"}, {"channel", "dev"}, {"notes", "future-dev"}}
        })}}.dump();
        result = playNotes(10, 13, cancelled);
        expect(result.changelog.find("stable change") != std::string::npos, "Combined Play notes missing");
        expect(result.changelog.find("testing-only") == std::string::npos && result.changelog.find("future-dev") == std::string::npos,
            "Play showed ineligible CI/testing changes");
        result = playNotes(10, 14, cancelled); expect(result.changelog.find("testing-only") != std::string::npos, "Eligible testing notes missing");
        result = playNotes(10, 15, cancelled); expect(result.package.version == "Google Play (15)", "Unpublished Play metadata substituted");
        httpStatus = 503; expect(playNotes(10, 13, cancelled).available, "Offline notes blocked Play installation");
        std::cout << count << " updater catalogue assertions passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
