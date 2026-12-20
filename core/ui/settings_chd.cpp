/*
	Portions Copyright 2026 The Hollycast Authors

	This file is part of Hollycast.

    Hollycast is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    Hollycast is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Hollycast.  If not, see <https://www.gnu.org/licenses/>.
 */
#include "settings_new.h"
#include "settings.h"
#include "gui.h"
#include "gui_util.h"
#include "chdconvert/chdconvert.h"
#include "log/Log.h"
#include "oslib/storage.h"
#include "imgui_stdlib.h"

#include <array>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <future>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <cctype>
#include <utility>
#include <vector>

extern ImFont *largeFont;
extern ImFont *settingsTitleFont;
extern ImFont *settingsRightValueFont;

namespace SettingsNew {
namespace {

enum class ChdPage
{
	Overview,
	Converter,
};

static constexpr const char *kScopes[] = {
#ifdef __ANDROID__
	"Single ROM (ISO or CDI)",
#else
	"Single ROM",
#endif
	"Folder of mixed roms",
#ifdef __ANDROID__
	"One CUE/BIN or GDI game folder",
#endif
};

#ifdef __ANDROID__
static constexpr std::array<const char*, 3> kCompressionProfiles = {{
	"Fast",
	"High Compression",
	"Max / Archive",
}};
static constexpr std::array<chdconvert::CompressionProfile, 3> kCompressionProfileValues = {{
	chdconvert::CompressionProfile::Fast,
	chdconvert::CompressionProfile::HighCompression,
	chdconvert::CompressionProfile::MaxArchive,
}};
static constexpr std::array<const char*, 3> kCompressionProfileSuffixes = {{
	"fast",
	"high",
	"max",
}};
static constexpr std::array<const char*, 3> kBenchmarkProfileColumns = {{
	"Fast",
	"High",
	"Max",
}};
static constexpr const char *kCompressionProfileSummary = "Fast, High Compression, and Max / Archive profiles.";
static int s_compressionProfile = 0;
#else
static constexpr std::array<const char*, 4> kCompressionProfiles = {{
	"Fast",
	"Balanced / Recommended",
	"High Compression",
	"Max / Archive",
}};
static constexpr std::array<chdconvert::CompressionProfile, 4> kCompressionProfileValues = {{
	chdconvert::CompressionProfile::Fast,
	chdconvert::CompressionProfile::Balanced,
	chdconvert::CompressionProfile::HighCompression,
	chdconvert::CompressionProfile::MaxArchive,
}};
static constexpr std::array<const char*, 4> kCompressionProfileSuffixes = {{
	"fast",
	"balanced",
	"high",
	"max",
}};
static constexpr std::array<const char*, 4> kBenchmarkProfileColumns = {{
	"Fast",
	"Balanced",
	"High",
	"Max",
}};
static constexpr const char *kCompressionProfileSummary = "Fast, Balanced, High Compression, and Max / Archive profiles.";
static int s_compressionProfile = (int)chdconvert::CompressionProfile::Balanced;
#endif

static int s_scope = 0;
static bool s_isoAsCd = false;
static bool s_verify = true;
#ifdef __ANDROID__
static constexpr bool s_parallelGames = false;
#else
static bool s_parallelGames = true;
#endif
static bool s_allowLowSpace = false;
struct QueueEntry
{
	std::string source;
	std::string name;
	std::string status;
	uint64_t bytes = 0;
	bool ready = false;
	bool skip = false;
	bool failed = false;
};

static std::vector<QueueEntry> s_queue;
static std::string s_sourcePath;
static std::string s_outputPath;
static std::string s_sourcePathText;
static std::string s_outputPathText;
static std::string s_statusText = "Ready to stage CHD jobs.";
static chdconvert::ConversionPlan s_lastPlan;
static bool s_hasPlan = false;
static std::atomic<bool> s_conversionRunning(false);
static std::atomic<int> s_conversionTotal(0);
static std::atomic<int> s_conversionDone(0);
static std::atomic<bool> s_cancelRequested(false);
static std::mutex s_conversionMutex;
static std::string s_conversionPhase;
static std::string s_pendingStatusUpdate;
static std::vector<std::string> s_traceLines;
static bool s_openSourcePicker = false;
static bool s_openOutputPicker = false;
static bool s_sourcePickerSelectFile = false;
#ifdef __ANDROID__
static constexpr const char* kSourceExtensions = "iso";
#else
static constexpr const char* kSourceExtensions = ";iso;gdi;cue;bin;";
#endif
static std::string s_sourcePickerMimeType;
struct ConversionRunStats
{
	uint64_t inputBytes = 0;
	uint64_t outputBytes = 0;
	uint64_t elapsedMs = 0;
	uint64_t etaMs = 0;
	double progress = 0.0;
	double ratio = 0.0;
	int total = 0;
	int measured = 0;
	int ok = 0;
	int skipped = 0;
	bool active = false;
	bool complete = false;
};

struct BenchmarkProfileStats
{
	chdconvert::CompressionProfile profile = chdconvert::CompressionProfile::Fast;
	std::string stack;
	uint64_t inputBytes = 0;
	uint64_t outputBytes = 0;
	uint64_t elapsedMs = 0;
	int measured = 0;
	int ok = 0;
};

struct BenchmarkItemStats
{
	std::string source;
	std::string output;
	std::string message;
	uint64_t inputBytes = 0;
	uint64_t outputBytes = 0;
	uint64_t elapsedMs = 0;
	bool success = false;
};

struct BenchmarkGameRow
{
	std::string title;
	std::vector<BenchmarkItemStats> profiles;
};

static ConversionRunStats s_lastRunStats;
static std::vector<BenchmarkProfileStats> s_lastBenchmarkStats;
static std::vector<BenchmarkGameRow> s_lastBenchmarkItems;
static bool s_lastRunWasBenchmark = false;
static chdconvert::ConversionPlan s_pendingPlan;
static bool s_planReady = false;
// Destroy the future before any state the worker uses.
static std::future<void> s_conversionFuture;

static const char* pageName(ChdPage page)
{
	switch (page)
	{
	case ChdPage::Overview:
		return "Overview";
	case ChdPage::Converter:
		return "Converter";
	}
	return "Overview";
}

static void setStatus(const std::string& text)
{
	s_statusText = text;
}

static void flushAsyncStatus()
{
	std::lock_guard<std::mutex> lock(s_conversionMutex);
	if (s_planReady)
	{
		s_lastPlan = std::move(s_pendingPlan);
		s_hasPlan = true;
		s_planReady = false;
	}
	if (!s_pendingStatusUpdate.empty())
	{
		s_statusText = s_pendingStatusUpdate;
		s_pendingStatusUpdate.clear();
	}
}

static void pollConversionWorker()
{
	if (!s_conversionFuture.valid())
		return;
	if (s_conversionFuture.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
		return;
	try
	{
		s_conversionFuture.get();
		s_conversionRunning.store(false);
	}
	catch (const std::exception& e)
	{
		const std::string message = strprintf("Conversion worker ended with an error: %s", e.what());
		std::lock_guard<std::mutex> lock(s_conversionMutex);
		s_conversionPhase = "Conversion stopped.";
		s_lastRunStats.active = false;
		s_pendingStatusUpdate = message;
		s_conversionRunning.store(false);
	}
	catch (...)
	{
		std::lock_guard<std::mutex> lock(s_conversionMutex);
		s_conversionPhase = "Conversion stopped.";
		s_lastRunStats.active = false;
		s_pendingStatusUpdate = "Conversion worker ended with an unknown error.";
		s_conversionRunning.store(false);
	}
}

static bool conversionCancelled()
{
	return s_cancelRequested.load();
}

static void addTrace(const std::string& stage, const std::string& message);

static void markConversionCancelled(const char *kind)
{
	const std::string message = strprintf("%s cancelled.", kind);
	{
		std::lock_guard<std::mutex> lock(s_conversionMutex);
		s_conversionPhase = message;
		s_pendingStatusUpdate = message;
		s_lastRunStats.active = false;
		s_lastRunStats.complete = false;
	}
	addTrace("CANCEL", message);
}

static std::string traceTimestamp()
{
	using namespace std::chrono;
	const auto now = system_clock::now();
	const auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;
	const std::time_t t = system_clock::to_time_t(now);
	std::tm tmBuf {};
#if defined(_WIN32)
	localtime_s(&tmBuf, &t);
#else
	localtime_r(&t, &tmBuf);
#endif
	return strprintf("%02d:%02d:%02d.%03d", tmBuf.tm_hour, tmBuf.tm_min, tmBuf.tm_sec, (int)ms.count());
}

static std::string formatBytes(uint64_t bytes)
{
	static const char* units[] = { "B", "KB", "MB", "GB", "TB" };
	double value = (double)bytes;
	int unit = 0;
	while (value >= 1024.0 && unit < 4)
	{
		value /= 1024.0;
		unit++;
	}
	if (unit == 0)
		return strprintf("%llu %s", (unsigned long long)bytes, units[unit]);
	return strprintf("%.2f %s", value, units[unit]);
}

static std::string savings(uint64_t input, uint64_t output)
{
	if (!input)
		return "--";
	const bool larger = output > input;
	const auto difference = larger ? output - input : input - output;
	return strprintf("%s%s (%.2f%%)", larger ? "-" : "", formatBytes(difference).c_str(),
		100.0 * ((double)input - (double)output) / input);
}

static std::string formatDuration(uint64_t ms)
{
	const uint64_t minutes = ms / 60000;
	const uint64_t seconds = (ms / 1000) % 60;
	const uint64_t millis = ms % 1000;
	if (minutes > 0)
		return strprintf("%llum %02llus", (unsigned long long)minutes, (unsigned long long)seconds);
	return strprintf("%llus %03llums", (unsigned long long)seconds, (unsigned long long)millis);
}

static std::string formatSavedRate(uint64_t input, uint64_t output, uint64_t elapsedMs)
{
	if (!input || !output || !elapsedMs)
		return "--";
	const auto difference = input > output ? input - output : output - input;
	const auto perMinute = (uint64_t)((double)difference * 60000.0 / elapsedMs);
	return strprintf("%s%s/min", output > input ? "-" : "", formatBytes(perMinute).c_str());
}

static void addTrace(const std::string& stage, const std::string& message)
{
	std::lock_guard<std::mutex> lock(s_conversionMutex);
	s_traceLines.push_back(strprintf("[%s] [%s] %s", traceTimestamp().c_str(), stage.c_str(), message.c_str()));
	if (s_traceLines.size() > 200)
		s_traceLines.erase(s_traceLines.begin(), s_traceLines.begin() + (s_traceLines.size() - 200));
}

static std::string pathTextForUi(const std::string& path)
{
	if (path.rfind("content://", 0) != 0)
		return path;
	try
	{
		const hostfs::FileInfo info = hostfs::storage().getFileInfo(path);
		if (!info.name.empty())
			return strprintf("[SAF] %s", info.name.c_str());
	}
	catch (...)
	{
	}
	return path;
}

static std::string fileNameForUi(const std::string& path)
{
	try
	{
		const hostfs::FileInfo info = hostfs::storage().getFileInfo(path);
		if (!info.name.empty())
			return info.name;
	}
	catch (...)
	{
	}
	const size_t separator = path.find_last_of("/\\");
	return separator == std::string::npos ? path : path.substr(separator + 1);
}

static uint64_t measureSourceBytes(const std::string& sourcePath)
{
	uint64_t bytes = 0;
	for (const std::string& path : chdconvert::collectSourceSetPaths(sourcePath, conversionCancelled))
	{
		const auto info = hostfs::storage().getFileInfo(path);
		if (conversionCancelled() || info.isDirectory || info.size == 0)
			return 0;
		bytes += info.size;
	}
	return bytes;
}

static void assignSourcePath(const std::string& path)
{
	if (s_conversionRunning.load())
		return;
	s_queue.clear();
	s_allowLowSpace = false;
	s_sourcePath = path;
	s_sourcePathText = pathTextForUi(path);
	s_hasPlan = false;
}

static void assignOutputPath(const std::string& path)
{
	if (s_conversionRunning.load())
		return;
	s_hasPlan = false;
	s_allowLowSpace = false;
	s_queue.clear();
	s_outputPath = path;
	s_outputPathText = pathTextForUi(path);
}

static void requestSourcePicker()
{
	s_sourcePickerSelectFile = s_scope == 0;
	s_sourcePickerMimeType = s_sourcePickerSelectFile ? "*/*" : "";
	s_openSourcePicker = true;
}

static void requestOutputPicker()
{
	s_openOutputPicker = true;
}

static void renderStoragePickers()
{
	static const char *sourcePopupTitle = "Select source ROM or library folder";
	static const char *outputPopupTitle = "Select CHD output folder";

	select_file_popup(sourcePopupTitle, [](bool cancelled, const std::string& selection) {
		if (!cancelled)
		{
			assignSourcePath(selection);
			setStatus("Source selected.");
		}
		else
		{
			setStatus("Source picker cancelled.");
		}
		return true;
	}, s_sourcePickerSelectFile, kSourceExtensions);

	select_file_popup(outputPopupTitle, [](bool cancelled, const std::string& selection) {
		if (!cancelled)
		{
			assignOutputPath(selection);
			setStatus("Output folder selected.");
		}
		else
		{
			setStatus("Output picker cancelled.");
		}
		return true;
	}, false, "");

	if (s_openSourcePicker)
	{
#ifdef __ANDROID__
		const StoragePopupResult result = select_storage_popup(!s_sourcePickerSelectFile, false, sourcePopupTitle,
			[](bool cancelled, const std::string& selection) {
				if (!cancelled)
				{
					assignSourcePath(selection);
					setStatus("Source selected.");
				}
				else
				{
					setStatus("Source picker cancelled.");
				}
				return true;
			}, s_sourcePickerMimeType);
		if (result == StoragePopupResult::Unsupported)
			ImGui::OpenPopup(sourcePopupTitle);
		else if (result == StoragePopupResult::CallbackAlreadySet)
			setStatus("Another storage picker is already open.");
#else
		ImGui::OpenPopup(sourcePopupTitle);
#endif
		s_openSourcePicker = false;
	}

	if (s_openOutputPicker)
	{
#ifdef __ANDROID__
		const StoragePopupResult result = select_storage_popup(true, true, outputPopupTitle,
			[](bool cancelled, const std::string& selection) {
				if (!cancelled)
				{
					assignOutputPath(selection);
					setStatus("Output folder selected.");
				}
				else
				{
					setStatus("Output picker cancelled.");
				}
				return true;
			});
		if (result == StoragePopupResult::Unsupported)
			ImGui::OpenPopup(outputPopupTitle);
		else if (result == StoragePopupResult::CallbackAlreadySet)
			setStatus("Another storage picker is already open.");
#else
		ImGui::OpenPopup(outputPopupTitle);
#endif
		s_openOutputPicker = false;
	}
}

static int normalizedScope()
{
	return std::clamp(s_scope, 0, (int)std::size(kScopes) - 1);
}

static const char* scopeLabel(int scope)
{
	return kScopes[std::clamp(scope, 0, (int)std::size(kScopes) - 1)];
}

static const char* scopeDescription(int scope)
{
	if (scope == 1)
		return "Convert all ISO, CDI, CUE and GDI images in this folder and its subfolders. Companion tracks stay with their game.";
#ifdef __ANDROID__
	if (scope == 2)
		return "Select the folder containing one CUE or GDI and its tracks. For multiple games, use Folder of mixed roms.";
	return "Select one ISO or CDI file. For games with separate tracks, choose the CUE/BIN or GDI folder option.";
#else
	return "Select an ISO, CDI, CUE or GDI file. For games with separate tracks, select the CUE or GDI and Hollycast will find the tracks.";
#endif
}

static std::vector<std::string> collectSourcesForScope(const std::string& path, int scope)
{
	if (hostfs::storage().getFileInfo(path).isDirectory != (scope != 0))
		return {};
	auto sources = chdconvert::collectConvertibleSources(path, scope == 1, conversionCancelled);
#ifdef __ANDROID__
	if (scope != 1)
	{
		// A document grant covers one file. Companion tracks require a tree grant.
		sources.erase(std::remove_if(sources.begin(), sources.end(), [scope](const std::string& source) {
			const auto kind = chdconvert::probeSource(source).kind;
			const bool standalone = kind == chdconvert::SourceKind::Iso || kind == chdconvert::SourceKind::Cdi;
			return standalone != (scope == 0);
		}), sources.end());
		if (sources.size() > 1)
			throw std::runtime_error("Multiple disc images found. Choose Folder of mixed roms.");
	}
#endif
	return sources;
}

static size_t compressionProfileCountForScope(int scope)
{
#ifdef __ANDROID__
	if (scope == 0)
		return 2;
#endif
	return kCompressionProfileValues.size();
}

static size_t activeCompressionProfileCount()
{
	return compressionProfileCountForScope(normalizedScope());
}

static chdconvert::CompressionProfile compressionProfileAt(size_t index)
{
	return kCompressionProfileValues[std::min(index, kCompressionProfileValues.size() - 1)];
}

static const char *compressionProfileLabelAt(size_t index)
{
	return kCompressionProfiles[std::min(index, kCompressionProfiles.size() - 1)];
}

static const char *compressionProfileSuffixAt(size_t index)
{
	return kCompressionProfileSuffixes[std::min(index, kCompressionProfileSuffixes.size() - 1)];
}

static const char *benchmarkProfileColumnAt(size_t index)
{
	return kBenchmarkProfileColumns[std::min(index, kBenchmarkProfileColumns.size() - 1)];
}

static const char* currentScopeLabel()
{
	return scopeLabel(normalizedScope());
}

static chdconvert::CompressionProfile currentCompressionProfile()
{
	const int maxIndex = (int)activeCompressionProfileCount() - 1;
	s_compressionProfile = std::clamp(s_compressionProfile, 0, maxIndex);
	return compressionProfileAt((size_t)s_compressionProfile);
}

static const char* currentCompressionStack()
{
	const auto kind = s_hasPlan ? s_lastPlan.probe.kind : chdconvert::SourceKind::Unknown;
	if (kind == chdconvert::SourceKind::Unknown || normalizedScope() == 1)
		return "Selected automatically for each disc";
	return chdconvert::describeCompressionStack(s_isoAsCd && kind == chdconvert::SourceKind::Iso
			? chdconvert::SourceKind::CueBin : kind, currentCompressionProfile());
}

enum class Job { Preview, Convert, Benchmark, Retry };

static void runJob(Job job, const std::string& path, int scope, const std::string& outputDirectory,
		chdconvert::CompressionProfile selectedProfile, bool isoAsCd, bool verify, bool allowLowSpace, bool parallelGames,
		std::vector<std::string> retry)
{
	using namespace std::chrono;
	const auto start = steady_clock::now();
	const auto elapsed = [](steady_clock::time_point since) {
		return duration_cast<milliseconds>(steady_clock::now() - since).count();
	};
	const bool benchmark = job == Job::Benchmark;
	const auto sources = job == Job::Retry ? std::move(retry) : collectSourcesForScope(path, scope);
	if (conversionCancelled())
		return markConversionCancelled("Scan");

	const size_t profileCount = benchmark ? compressionProfileCountForScope(scope) : 1;
	const auto runId = duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count();
	auto suffix = [&](size_t index) -> std::string {
		if (!benchmark)
			return {};
		return std::string("-bench-") + compressionProfileSuffixAt(index) + "-" + std::to_string(runId);
	};

	// Resolve collisions before creating any output, including the first file in a pair.
	std::unordered_map<std::string, int> counts;
	std::vector<std::string> stems;
	std::vector<QueueEntry> entries;
	for (const auto& source : sources)
	{
		if (conversionCancelled())
			return markConversionCancelled("Scan");
		const auto name = fileNameForUi(source);
		auto stem = get_file_basename(name);
		for (char& c : stem)
			c = (char)std::tolower((unsigned char)c);
		++counts[stem];
		stems.push_back(std::move(stem));
		entries.push_back({source, name, "Checking..."});
	}

	uint64_t totalInput = 0;
	unsigned ready = 0, existing = 0;
	for (size_t i = 0; i < sources.size(); ++i)
	{
		if (conversionCancelled())
			return markConversionCancelled("Scan");
		auto& entry = entries[i];
		try
		{
			if (counts.at(stems[i]) > 1)
			{
				entry.status = "Duplicate output name. Convert to separate folders.";
				continue;
			}
			const auto output = hostfs::storage().getSubPath(outputDirectory,
					get_file_basename(entry.name) + suffix(0) + ".chd");
			if (!benchmark && hostfs::storage().exists(output))
			{
				entry.status = "Skipped (already exists)";
				entry.skip = true;
				++existing;
				continue;
			}
			chdconvert::ConversionOptions options;
			options.outputDirectory = outputDirectory;
			options.outputFileSuffix = suffix(0);
			options.isoAsCd = isoAsCd;
			options.cancelCallback = conversionCancelled;
			const auto check = chdconvert::preflight(entry.source, options);
			entry.status = check.message;
			if (!check.success)
				continue;
			entry.bytes = measureSourceBytes(entry.source);
			totalInput += entry.bytes;
			entry.ready = true;
			++ready;
		}
		catch (const std::exception& e)
		{
			entry.status = e.what();
		}
	}
	if (conversionCancelled())
		return markConversionCancelled("Scan");

	chdconvert::ConversionPlan plan;
	if (sources.empty())
		plan.probe.summary = "No supported disc images found. Check the ROM input and source path.";
	else
	{
		plan = chdconvert::planConversion(sources.front());
		plan.canRunNow = ready != 0;
		plan.probe.summary = strprintf("%zu selected, %u ready, %u existing, %zu invalid. Ready input %s.",
			sources.size(), ready, existing, sources.size() - ready - existing, formatBytes(totalInput).c_str());
	}
	bool lowSpace = false;
	if (outputDirectory.rfind("content://", 0) != 0)
	{
		std::error_code error;
		const auto space = std::filesystem::space(std::filesystem::u8path(outputDirectory), error);
		if (!error && space.available != uintmax_t(-1))
		{
			plan.probe.summary += " Available " + formatBytes(space.available) + ".";
			// Compressed sizes are unknown. Warn using input size per profile, never
			// reject a conversion solely because compression may be needed to fit.
			lowSpace = ready && space.available / profileCount < totalInput;
			if (lowSpace && !allowLowSpace)
			{
				plan.canRunNow = false;
				// A blocked retry must remain selectable after the user enables the override.
				if (job == Job::Retry)
					for (auto& entry : entries)
						entry.failed = !entry.skip;
				plan.probe.summary += " Space may be insufficient. Enable the low-space override to proceed.";
			}
		}
	}
	else
		plan.probe.summary += " Check available space in your storage provider.";
	// Keep benchmark timings comparable and avoid competing staging files
	// when the user has overridden a low-space warning.
	const unsigned cpuCount = std::thread::hardware_concurrency();
	const bool parallel = parallelGames && !benchmark && !lowSpace && ready > 1 && cpuCount >= 4;
	if (benchmark)
		plan.probe.summary += " Benchmark writes one copy per profile.";
	else if (parallel)
		plan.probe.summary += " Two games at a time.";
	// A name alone cannot distinguish a crashed job from another active process.
	// Report candidates but never delete or promote another writer's staging file.
	if (job == Job::Preview && outputDirectory.rfind("content://", 0) != 0)
	{
		std::error_code ec;
		std::filesystem::directory_iterator it(std::filesystem::u8path(outputDirectory), ec), end;
		unsigned partials = 0;
		for (; !ec && it != end; it.increment(ec))
		{
			if (conversionCancelled())
				return markConversionCancelled("Scan");
			const auto utf8 = it->path().filename().u8string();
			const std::string name(reinterpret_cast<const char*>(utf8.data()), utf8.size());
			const auto marker = name.rfind(".chd.tmp-");
			if (marker != std::string::npos && marker + 9 < name.size()
					&& name.find_first_not_of("0123456789-", marker + 9) == std::string::npos)
			{
				++partials;
				addTrace("TEMP", name);
			}
		}
		if (partials)
			plan.probe.summary += strprintf(" %u possible unfinished files left untouched. See trace.", partials);
	}
	addTrace("SCAN", plan.probe.summary);
	{
		std::lock_guard<std::mutex> lock(s_conversionMutex);
		s_queue = entries;
		s_pendingStatusUpdate = plan.probe.summary;
		s_pendingPlan = std::move(plan);
		s_planReady = true;
	}
	if (job == Job::Preview || sources.empty() || (lowSpace && !allowLowSpace))
		return;

	ConversionRunStats stats;
	stats.total = (int)(sources.size() * profileCount);
	s_conversionTotal.store(stats.total);
	std::vector<BenchmarkProfileStats> profiles(profileCount);
	std::vector<BenchmarkGameRow> games;
	if (benchmark)
		games.reserve(sources.size());

	for (size_t index = 0; index < profileCount; ++index)
		profiles[index].profile = benchmark ? compressionProfileAt(index) : selectedProfile;

	int done = 0;
	std::array<double, 2> fractions{};
	auto convertGame = [&](size_t i, unsigned lane) {
		const auto& source = sources[i];
		const auto& entry = entries[i];
		const auto& sourceName = entry.name;
		const auto input = entry.bytes;
		if (benchmark)
		{
			games.emplace_back();
			games.back().title = sourceName;
			if (input)
				games.back().title += "\n" + formatBytes(input);
		}
		for (size_t index = 0; index < profileCount && !conversionCancelled(); ++index)
		{
			auto& row = profiles[index];
			chdconvert::ConversionOptions options;
			if (parallel)
				options.compressionThreads = cpuCount / 2;
			options.outputDirectory = outputDirectory;
			options.compressionProfile = row.profile;
			options.isoAsCd = isoAsCd;
			options.cancelCallback = conversionCancelled;
			options.verify = verify;
			options.outputFileSuffix = suffix(index);
			options.progressCallback = [&](double fraction, double ratio, const std::string& phase) {
				std::lock_guard<std::mutex> lock(s_conversionMutex);
				fractions[lane] = std::clamp(fraction, 0.0, 1.0);
				const double progress = (done + fractions[0] + fractions[1]) / stats.total;
				s_queue[i].status = strprintf("%s  %.0f%%  %s", chdconvert::describeCompressionProfile(row.profile),
					fraction * 100, phase.c_str());
				s_lastRunStats.active = true;
				s_lastRunStats.progress = progress;
				s_lastRunStats.etaMs = progress > 0 ? (uint64_t)(elapsed(start) * (1 - progress) / progress) : 0;
				s_lastRunStats.ratio = ratio;
				s_conversionPhase = parallel ? strprintf("%s  %s", sourceName.c_str(), phase.c_str())
					: strprintf("%d / %d  %s  %s", done + 1, stats.total,
					chdconvert::describeCompressionProfile(row.profile), phase.c_str());
			};
			options.progressCallback(0, 0, sourceName);
			BenchmarkItemStats item;
			item.source = source;
			const auto itemStart = steady_clock::now();
			bool skipped = false;
			try
			{
				if (!entry.ready)
				{
					skipped = entry.skip;
					item.message = entry.status;
				}
				else
				{
					const auto name = get_file_basename(sourceName) + options.outputFileSuffix + ".chd";
					item.output = hostfs::storage().getSubPath(outputDirectory, name);
					if (hostfs::storage().exists(item.output))
					{
						skipped = !benchmark;
						item.message = "Output already exists: " + name;
					}
					else
					{
						if (benchmark)
						{
							const auto kind = chdconvert::probeSource(source).kind;
							const char *stack = chdconvert::describeCompressionStack(isoAsCd && kind == chdconvert::SourceKind::Iso
									? chdconvert::SourceKind::CueBin : kind, row.profile);
							if (row.stack.empty())
								row.stack = stack;
							else if (row.stack != stack)
								row.stack = "mixed CD/DVD stacks";
						}
						const auto result = chdconvert::runSingleConversion(source, options);
						item.success = result.success;
						item.output = result.outputPath;
						item.message = result.message;
						if (item.success && input && !item.output.empty())
						{
							const auto out = hostfs::storage().getFileInfo(item.output);
							if (!out.isDirectory && out.size > 0)
							{
								item.inputBytes = input;
								item.outputBytes = out.size;
							}
						}
					}
				}
			}
			catch (const std::exception& e)
			{
				item.message = e.what();
			}
			catch (...)
			{
				item.message = "Unexpected file or conversion error.";
			}
			item.elapsedMs = elapsed(itemStart);
			std::unique_lock<std::mutex> lock(s_conversionMutex);
			auto& current = s_queue[i];
			const bool cancelled = !item.success && !skipped && conversionCancelled();
			current.failed |= !item.success && !skipped && !cancelled;
			current.status = item.success ? (current.failed ? "Some profiles failed" : "Completed")
				: cancelled ? "Cancelled" : item.message;
			if (cancelled)
				break;
			if (skipped)
				++stats.skipped;
			if (item.success)
			{
				++stats.ok;
				++row.ok;
				if (item.outputBytes)
				{
					++stats.measured;
					++row.measured;
					row.inputBytes += item.inputBytes;
					row.outputBytes += item.outputBytes;
					row.elapsedMs += item.elapsedMs;
					stats.inputBytes += item.inputBytes;
					stats.outputBytes += item.outputBytes;
				}
				else
					item.message += " Output published, size comparison unavailable.";
			}
			fractions[lane] = 0;
			s_conversionDone.store(++done);
			lock.unlock();
			addTrace(item.success ? "OK" : skipped ? "SKIP" : "FAIL", source + ": " + item.message);
			if (benchmark)
				games.back().profiles.push_back(std::move(item));
		}
	};

	std::atomic<size_t> next{0};
	auto consume = [&](unsigned lane) {
		while (!conversionCancelled())
		{
			const size_t i = next.fetch_add(1);
			if (i >= sources.size())
				break;
			convertGame(i, lane);
		}
	};
	std::future<void> second;
	if (parallel)
	{
		try {
			second = std::async(std::launch::async, consume, 1);
		} catch (const std::system_error&) {
			addTrace("QUEUE", "Could not start a second worker. Continuing one game at a time.");
		}
	}
	consume(0);
	if (second.valid())
		second.get();

	if (done < stats.total)
	{
		const auto message = strprintf("%s cancelled. %d of %d finished, %d succeeded, %d skipped.",
			benchmark ? "Benchmark" : "Conversion", done, stats.total, stats.ok, stats.skipped);
		addTrace("CANCEL", message);
		std::lock_guard<std::mutex> lock(s_conversionMutex);
		s_lastRunStats.active = false;
		for (auto& entry : s_queue)
			if (entry.ready && entry.status == "Ready")
				entry.status = "Not started (cancelled)";
		s_conversionPhase = message;
		s_pendingStatusUpdate = message;
		return;
	}

	stats.elapsedMs = elapsed(start);
	stats.complete = true;
	const auto summary = strprintf("%s complete. %d succeeded, %d skipped, %d failed.",
		benchmark ? "Benchmark" : "Conversion", stats.ok, stats.skipped, stats.total - stats.ok - stats.skipped);
	addTrace("DONE", summary);
	std::lock_guard<std::mutex> lock(s_conversionMutex);
	s_lastRunStats = stats;
	s_lastBenchmarkStats = std::move(profiles);
	s_lastBenchmarkItems = std::move(games);
	s_conversionPhase = summary;
	s_pendingStatusUpdate = summary;
}

static void startJob(Job job)
{
	pollConversionWorker();
	if (s_conversionFuture.valid())
		return setStatus("A job is already running.");
	flushAsyncStatus();
	if (s_sourcePath.empty())
		return setStatus("Select a source first.");
	if (s_outputPath.empty())
		return setStatus("Select an output folder before converting.");
	std::vector<std::string> retry;
	if (job == Job::Retry)
	{
		for (const auto& item : s_queue)
			if (item.failed)
				retry.push_back(item.source);
		if (retry.empty())
			return setStatus("No failed conversions to retry.");
	}
	s_queue.clear();
	s_cancelRequested.store(false);
	s_conversionRunning.store(true);
	s_conversionTotal.store(0);
	s_conversionDone.store(0);
	s_lastRunStats = {};
	s_lastBenchmarkStats.clear();
	s_lastBenchmarkItems.clear();
	s_lastRunWasBenchmark = job == Job::Benchmark;
	s_hasPlan = false;
	s_conversionPhase = "Scanning source...";
	setStatus(s_conversionPhase);
	try
	{
		s_conversionFuture = std::async(std::launch::async, runJob, job, s_sourcePath, normalizedScope(),
			s_outputPath, currentCompressionProfile(), s_isoAsCd, s_verify, s_allowLowSpace, s_parallelGames, std::move(retry));
	}
	catch (const std::exception& e)
	{
		s_conversionRunning.store(false);
		setStatus(e.what());
	}
}

static void renderHeroCard()
{
	ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, uiScaled(14.0f));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(uiScaled(16.0f), uiScaled(14.0f)));
	ImGui::BeginChild("CHDHero", ImVec2(0, uiScaled(176.0f)), true,
		ImGuiWindowFlags_DragScrolling);

	ImDrawList* drawList = ImGui::GetWindowDrawList();
	const ImVec2 min = ImGui::GetWindowPos();
	const ImVec2 max(min.x + ImGui::GetWindowSize().x, min.y + ImGui::GetWindowSize().y);
	const ImVec4 bg = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
	const ImVec4 accent = ImGui::GetStyleColorVec4(ImGuiCol_HeaderActive);
	ImVec4 tint = ImVec4(accent.x, accent.y, accent.z, 0.12f);
	ImVec4 base = ImVec4(bg.x, bg.y, bg.z, 1.0f);
	drawList->AddRectFilled(min, max, ImGui::ColorConvertFloat4ToU32(base), uiScaled(14.0f));
	drawList->AddRectFilled(min, ImVec2(max.x, min.y + uiScaled(4.0f)), ImGui::ColorConvertFloat4ToU32(tint),
		uiScaled(14.0f), ImDrawFlags_RoundCornersTop);

	ImGui::PushFont(settingsRightValueFont != nullptr ? settingsRightValueFont : largeFont);
	ImGui::TextUnformatted("CHD System");
	ImGui::PopFont();

	ImGui::PushFont(settingsTitleFont != nullptr ? settingsTitleFont : ImGui::GetFont());
	ImGui::TextWrapped("Convert CDI, GDI and CUE disc images to CHD. For standalone ISOs, choose DVD or data CD. Use a CUE sheet for mixed-mode CDs.");
	ImGui::PopFont();
	ImGui::Spacing();
	ImGui::TextDisabled("%s", s_statusText.c_str());

	ImGui::Spacing();
	if (ImGui::BeginTable("CHDHeroCards", 3, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoSavedSettings))
	{
		ImGui::TableNextColumn();
		ImGui::BeginGroup();
		header("Input Support");
		ImGui::TextWrapped(".iso, .cdi, .cue/.bin and .gdi.");
		ImGui::EndGroup();

		ImGui::TableNextColumn();
		ImGui::BeginGroup();
		header("Compression");
		ImGui::TextWrapped("%s", kCompressionProfileSummary);
		ImGui::EndGroup();

		ImGui::TableNextColumn();
		ImGui::BeginGroup();
		header("Workflows");
		ImGui::TextWrapped("Convert a selection or benchmark each compression profile.");
		ImGui::EndGroup();
		ImGui::EndTable();
	}

	ImGui::EndChild();
	ImGui::PopStyleVar(2);
}

static void renderOverviewTab()
{
	renderHeroCard();
	ImGui::Spacing();

	if (ImGui::BeginTable("CHDOverviewDetails", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoSavedSettings))
	{
		ImGui::TableNextColumn();
		header("Conversion");
		ImGui::BulletText("Select extracted disc images and a writable output folder.");
		ImGui::BulletText("Original files and existing outputs are preserved.");
		ImGui::BulletText("Use Preconvert check to verify CDI layouts. Extract archives first.");

		ImGui::TableNextColumn();
		header("Benchmarks");
		ImGui::BulletText("Each run creates new files for all available profiles.");
		ImGui::BulletText("Allow enough space for several copies of each game.");
		ImGui::BulletText("Size comparisons include only successful, measured conversions.");
		ImGui::EndTable();
	}
}

static void requestChdConversionCancel()
{
	if (!s_conversionRunning.load())
		return;
	s_cancelRequested.store(true);
	{
		std::lock_guard<std::mutex> lock(s_conversionMutex);
		if (s_lastRunStats.complete)
			return;
		s_conversionPhase = "Cancelling conversion...";
		s_pendingStatusUpdate = "Cancelling conversion...";
	}
	addTrace("CANCEL", "Cancellation requested.");
}

static void conversionHelp(const char *text)
{
	if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)
			&& ImGui::BeginTooltip())
	{
		ImGui::PushTextWrapPos(ImGui::GetFontSize() * 24);
		ImGui::TextUnformatted(text);
		ImGui::PopTextWrapPos();
		ImGui::EndTooltip();
	}
}

static bool conversionButton(const char *label, const char *help, float height = 0)
{
	const bool pressed = ImGui::Button(label, ImVec2(-1, height));
	conversionHelp(help);
	return pressed;
}

static void renderConverterTab()
{
	renderStoragePickers();

	const bool narrow = ImGui::GetContentRegionAvail().x < uiScaled(740.0f);
	if (ImGui::BeginTable("CHDConverterLayout", narrow ? 1 : 2, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoSavedSettings))
	{
		ImGui::TableSetupColumn("CHDConverterLeft", ImGuiTableColumnFlags_WidthStretch, 0.58f);
		if (!narrow)
			ImGui::TableSetupColumn("CHDConverterRight", ImGuiTableColumnFlags_WidthStretch, 0.42f);
		ImGui::TableNextColumn();
		ImGui::BeginDisabled(s_conversionRunning.load());
		header("Source and Output");

		ImGui::TextUnformatted("ROM input");
		ImGui::SetNextItemWidth(-1.0f);
		const bool scopeOpen = ImGui::BeginCombo("##chd_scope", currentScopeLabel());
		if (scopeOpen)
		{
			for (int i = 0; i < (int)std::size(kScopes); ++i)
			{
				const bool selected = i == s_scope;
				if (ImGui::Selectable(kScopes[i], selected) && !selected)
				{
					s_scope = i;
					assignSourcePath("");
					setStatus("Select a source.");
				}
				conversionHelp(scopeDescription(i));
				if (selected)
					ImGui::SetItemDefaultFocus();
			}
			ImGui::EndCombo();
		}
		else
			conversionHelp(scopeDescription(s_scope));
		ImGui::TextWrapped("%s", scopeDescription(s_scope));
#ifndef __ANDROID__
		if (s_scope == 1 && std::thread::hardware_concurrency() >= 4)
		{
			if (ImGui::Checkbox("Convert two games at once", &s_parallelGames))
				s_hasPlan = false;
			conversionHelp("Share CPU workers between two games to speed up batches. Turn off to convert one at a time.");
			ImGui::TextWrapped("Benchmarks and low-space conversions run one at a time.");
		}
#endif
		if (ImGui::Checkbox("Treat standalone ISO files as data CDs", &s_isoAsCd))
		{
			s_hasPlan = false;
			s_queue.clear();
		}
		conversionHelp("Enable only for standalone data CD images. Leave off for DVD ISOs. CUE, GDI and CDI use their own layouts.");
		ImGui::TextWrapped("Leave unchecked for DVDs intended for other systems. Use a CUE sheet for mixed-mode CDs.");

		ImGui::Spacing();
		ImGui::TextUnformatted("Source path");
		ImGui::SetNextItemWidth(-1.0f);
		if (ImGui::InputText("##chd_source", &s_sourcePathText))
			assignSourcePath(s_sourcePathText);
		conversionHelp("Enter the path to the selected file or folder, or use Browse source.");
		if (conversionButton("Browse source", "Choose the game or folder to convert using the selected ROM input."))
		{
			setStatus("Opening source picker...");
			requestSourcePicker();
		}
		if (conversionButton("Preconvert check", "Scan for missing tracks, duplicate names, existing outputs and available space before converting."))
			startJob(Job::Preview);

		ImGui::Spacing();
		ImGui::TextUnformatted("Output folder");
		ImGui::SetNextItemWidth(-1.0f);
		if (ImGui::InputText("##chd_output", &s_outputPathText))
			assignOutputPath(s_outputPathText);
		conversionHelp("Enter a writable folder for the converted games.");
		if (conversionButton("Browse output", "Choose where to save the CHD files. Existing files are preserved."))
		{
			setStatus("Opening output picker...");
			requestOutputPicker();
		}

		ImGui::Spacing();
		header("Compression");
		ImGui::SetNextItemWidth(-1.0f);
		const size_t activeProfileCount = activeCompressionProfileCount();
		const int maxProfileIndex = (int)activeProfileCount - 1;
		s_compressionProfile = std::clamp(s_compressionProfile, 0, maxProfileIndex);
		static constexpr const char *profileHelp[] = {
			"Fast uses fewer codecs to minimize conversion time.",
			"Balanced tries additional codecs for everyday use.",
			"High adds slower compression to reduce output size.",
			"Archive tries the most codecs. Expect higher CPU use and longer conversions."
		};
		if (ImGui::BeginCombo("##chd_compression_profile", compressionProfileLabelAt((size_t)s_compressionProfile)))
		{
			for (size_t profileIndex = 0; profileIndex < activeProfileCount; profileIndex++)
			{
				const bool selected = s_compressionProfile == (int)profileIndex;
				if (ImGui::Selectable(compressionProfileLabelAt(profileIndex), selected))
				{
					s_compressionProfile = (int)profileIndex;
					setStatus("Compression profile updated.");
				}
				conversionHelp(profileHelp[static_cast<size_t>(compressionProfileAt(profileIndex))]);
				if (selected)
					ImGui::SetItemDefaultFocus();
			}
			ImGui::EndCombo();
		}
		else
			conversionHelp(profileHelp[static_cast<size_t>(currentCompressionProfile())]);
		ImGui::TextWrapped("%s", profileHelp[static_cast<size_t>(currentCompressionProfile())]);
		ImGui::TextWrapped("Stack for detected media: %s", currentCompressionStack());

		ImGui::Spacing();
		header("File Handling");
		ImGui::Checkbox("Verify CHD before saving", &s_verify);
		conversionHelp("Read back the complete CHD and check its contents before keeping it. This adds time.");
		ImGui::TextWrapped("Reads the entire result and checks data and metadata before publishing.");
		ImGui::Checkbox("Allow conversion with a low-space warning", &s_allowLowSpace);
		conversionHelp("Proceed even if estimated space is low. Conversion can fail if the drive fills up.");
		ImGui::TextWrapped("Original files are preserved. Existing outputs are skipped.");
		ImGui::TextWrapped("Extract .zip or .7z archives before converting.");

		ImGui::TableNextColumn();
		header("Live Summary");

		ImGui::BeginChild("CHDLiveSummary", ImVec2(0, uiScaled(214.0f)), true,
			ImGuiWindowFlags_DragScrolling);
		ImGui::TextUnformatted("Quick guide");
		ImGui::Separator();
		ImGui::TextWrapped("%s", scopeDescription(s_scope));
		ImGui::TextWrapped("Select data CD for single-track CD ISOs and use CUE for mixed-mode CDs.");
		ImGui::BulletText("Preconvert check: preview what will run before you start the job.");
		ImGui::BulletText("Browse output: required before conversion starts.");
		ImGui::Spacing();
		ImGui::TextUnformatted("Current configuration");
		ImGui::Separator();
		ImGui::Text("ROM input: %s", currentScopeLabel());
		ImGui::Text("Compression: %s", chdconvert::describeCompressionProfile(currentCompressionProfile()));
		ImGui::Text("Compression stack: %s", currentCompressionStack());
		ImGui::TextUnformatted("Original files: preserved");
		ImGui::TextWrapped("Source: %s", s_sourcePathText.empty() ? "not selected" : s_sourcePathText.c_str());
		ImGui::TextWrapped("Output: %s", s_outputPathText.empty() ? "not selected" : s_outputPathText.c_str());
		ImGui::Spacing();
		ImGui::TextUnformatted(s_hasPlan ? "Probe result" : "Use Preconvert check to preview this selection.");
		if (s_hasPlan)
		{
			ImGui::Text("Plan mode: %s", s_lastPlan.mode.c_str());
			ImGui::Text("Ready to convert: %s", s_lastPlan.canRunNow ? "Yes" : "No");
			ImGui::TextWrapped("%s", s_lastPlan.probe.summary.c_str());
		}
		ImGui::EndChild();

		ImGui::Spacing();
		if (conversionButton("Run conversion now", "Convert ready games with the selected compression profile. Original files are kept.", uiScaled(34.0f)))
			startJob(Job::Convert);
		if (conversionButton("Benchmark all profiles", "Write a separate CHD for every profile to compare size and time. This needs extra disk space.", uiScaled(34.0f)))
			startJob(Job::Benchmark);
		ImGui::EndDisabled();

		bool canRetry = false;
		{
			std::lock_guard<std::mutex> lock(s_conversionMutex);
			if (!s_queue.empty())
			{
				ImGui::Text("Queue (%zu)", s_queue.size());
				ImGui::BeginChild("CHDQueue", ImVec2(0, uiScaled(150.0f)), true,
					ImGuiWindowFlags_DragScrolling | ImGuiWindowFlags_HorizontalScrollbar);
				// Keep work under the progress lock proportional to visible rows.
				ImGuiListClipper clipper;
				clipper.Begin((int)s_queue.size());
				while (clipper.Step())
				{
					for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
					{
						const auto& entry = s_queue[i];
						ImGui::Text("%s  %s", entry.name.c_str(), entry.status.c_str());
						if (ImGui::IsItemHovered())
							ImGui::SetTooltip("%s\n%s", entry.name.c_str(), entry.status.c_str());
					}
				}
				if (!s_conversionRunning.load())
					canRetry = std::any_of(s_queue.begin(), s_queue.end(), [](const QueueEntry& entry) { return entry.failed; });
				ImGui::EndChild();
			}
		}
		if (!s_conversionRunning.load() && !s_lastRunWasBenchmark && canRetry
				&& conversionButton("Retry failed conversions", "Run only the failed games again after fixing their files or freeing disk space."))
			startJob(Job::Retry);
#if !defined(__ANDROID__) && !defined(TARGET_IPHONE)
		auto& platform = ImGui::GetPlatformIO();
		if (!s_conversionRunning.load() && !s_outputPath.empty() && platform.Platform_OpenInShellFn
				&& conversionButton("Open output folder", "Show the selected destination in your file manager."))
		{
			std::error_code error;
			const auto folder = std::filesystem::absolute(std::filesystem::u8path(s_outputPath), error);
			if (error || !std::filesystem::is_directory(folder, error)
					|| !platform.Platform_OpenInShellFn(ImGui::GetCurrentContext(), reinterpret_cast<const char*>(folder.u8string().c_str())))
				setStatus("Could not open the selected output folder.");
		}
#endif

		if (s_conversionRunning.load())
		{
			if (conversionButton("Cancel conversion", "Stop active and queued conversions. Finished files are kept and unfinished outputs are discarded.", uiScaled(34.0f)))
				requestChdConversionCancel();
		}

		ImGui::TextWrapped("Each benchmark writes fresh CHDs for every profile. Existing files are preserved.");
		if (s_conversionRunning.load() || s_conversionTotal.load() > 0)
		{
			const int total = std::max(1, s_conversionTotal.load());
			const int done = std::min(total, s_conversionDone.load());
			float progress = (float)done / (float)total;
			std::string phase;
			ConversionRunStats stats;
			std::vector<BenchmarkProfileStats> benchmarkStats;
			bool wasBenchmark = false;
			{
				std::lock_guard<std::mutex> lock(s_conversionMutex);
				phase = s_conversionPhase;
				stats = s_lastRunStats;
				benchmarkStats = s_lastBenchmarkStats;
				wasBenchmark = s_lastRunWasBenchmark;
			}
			if (stats.active)
				progress = (float)std::clamp(stats.progress, 0.0, 1.0);
			ImGui::Spacing();
			ImGui::TextUnformatted("Conversion Progress");
			if (stats.active)
			{
				const float progressPct = progress * 100.0f;
				const std::string etaText = stats.etaMs > 0 ? formatDuration(stats.etaMs) : "--";
				ImGui::ProgressBar(progress, ImVec2(-1, uiScaled(18.0f)),
					strprintf("%.1f%%  ETA %s  ratio %.3f", progressPct, etaText.c_str(), stats.ratio).c_str());
				ImGui::Text("Batch: %d / %d finished", done, total);
				ImGui::Text("Compression ratio: %.3f", stats.ratio);
			}
			else
			{
				const float progressPct = progress * 100.0f;
				ImGui::ProgressBar(progress, ImVec2(-1, uiScaled(18.0f)), strprintf("%.1f%%  (%d / %d)", progressPct, done, total).c_str());
			}
			if (!phase.empty())
				ImGui::TextWrapped("%s", phase.c_str());
			if (stats.complete)
			{
				ImGui::Spacing();
				if (wasBenchmark)
				{
					ImGui::TextUnformatted("Benchmark Results");
					ImGui::Text("Total elapsed: %s", formatDuration(stats.elapsedMs).c_str());
					if (ImGui::BeginTable("CHDBenchmarkStats", 6, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_RowBg | ImGuiTableFlags_NoSavedSettings))
					{
						ImGui::TableSetupColumn("Profile");
						ImGui::TableSetupColumn("Stack");
						ImGui::TableSetupColumn("Measured time");
						ImGui::TableSetupColumn("Output");
						ImGui::TableSetupColumn("Saved");
						ImGui::TableSetupColumn("Efficiency");
						ImGui::TableHeadersRow();
						for (const BenchmarkProfileStats& row : benchmarkStats)
						{
							const double ratio = row.inputBytes > 0 ? (double)row.outputBytes / (double)row.inputBytes : 0.0;
							ImGui::TableNextColumn(); ImGui::TextUnformatted(chdconvert::describeCompressionProfile(row.profile));
							ImGui::TableNextColumn(); ImGui::TextWrapped("%s (%d/%d successes measured)", row.stack.c_str(), row.measured, row.ok);
							if (!row.measured)
							{
								for (int col = 0; col < 4; ++col)
								{
									ImGui::TableNextColumn();
									ImGui::TextDisabled("--");
								}
								continue;
							}
							ImGui::TableNextColumn(); ImGui::TextUnformatted(formatDuration(row.elapsedMs).c_str());
							ImGui::TableNextColumn(); ImGui::Text("%s  %.3f", formatBytes(row.outputBytes).c_str(), ratio);
							ImGui::TableNextColumn(); ImGui::TextUnformatted(savings(row.inputBytes, row.outputBytes).c_str());
							ImGui::TableNextColumn(); ImGui::TextUnformatted(formatSavedRate(row.inputBytes, row.outputBytes, row.elapsedMs).c_str());
						}
						ImGui::EndTable();
					}
					ImGui::Spacing();
					ImGui::TextUnformatted("Game Results");
					ImGui::BeginChild("CHDBenchmarkDetailScroll", ImVec2(0, uiScaled(220.0f)), true, ImGuiWindowFlags_HorizontalScrollbar);
					const size_t benchmarkProfileCount = benchmarkStats.size();
					const auto& benchmarkItems = s_lastBenchmarkItems;
					if (benchmarkItems.empty())
					{
						ImGui::TextUnformatted("No per-game benchmark rows were recorded.");
					}
					else if (ImGui::BeginTable("CHDBenchmarkItems", (int)benchmarkProfileCount + 1,
						ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_RowBg | ImGuiTableFlags_NoSavedSettings))
					{
						ImGui::TableSetupColumn("Game", ImGuiTableColumnFlags_WidthFixed, uiScaled(170.0f));
						for (size_t profileIndex = 0; profileIndex < benchmarkProfileCount; profileIndex++)
							ImGui::TableSetupColumn(benchmarkProfileColumnAt(profileIndex), ImGuiTableColumnFlags_WidthFixed, uiScaled(142.0f));
						ImGui::TableHeadersRow();
						for (const BenchmarkGameRow& gameRow : benchmarkItems)
						{
							ImGui::TableNextColumn();
							ImGui::TextWrapped("%s", gameRow.title.c_str());
							for (const auto& item : gameRow.profiles)
							{
								ImGui::TableNextColumn();
								const double ratio = item.inputBytes > 0
									? (double)item.outputBytes / (double)item.inputBytes
									: 0.0;
								if (item.success && !item.outputBytes)
									ImGui::TextWrapped("Complete. Sizes unavailable.");
								else if (!item.success)
								{
									std::string failureText = item.message.empty() ? "No output" : item.message;
									if (failureText.size() > 36)
										failureText = failureText.substr(0, 33) + "...";
									ImGui::TextWrapped("Failed\n%s", failureText.c_str());
								}
								else
								{
									const std::string statusText = formatDuration(item.elapsedMs);
									const std::string outputText = item.outputBytes > 0 ? formatBytes(item.outputBytes) : "--";
									const auto savedText = savings(item.inputBytes, item.outputBytes);
									const std::string rateText = formatSavedRate(item.inputBytes, item.outputBytes, item.elapsedMs);
									ImGui::TextWrapped("Time: %s\nOut: %s\nSaved: %s\nRate: %s\nRatio: %.3f",
										statusText.c_str(),
										outputText.c_str(),
										savedText.c_str(),
										rateText.c_str(),
										ratio);
								}
								if (ImGui::IsItemHovered())
								{
									ImGui::BeginTooltip();
									ImGui::Text("Source: %s", item.source.c_str());
									ImGui::Text("Output: %s", item.output.c_str());
									if (!item.message.empty())
										ImGui::TextWrapped("%s", item.message.c_str());
									ImGui::EndTooltip();
								}
							}
						}
						ImGui::EndTable();
					}
					ImGui::EndChild();
				}
				else
				{
					ImGui::Text("Run Results (%d/%d successes measured)", stats.measured, stats.ok);
					if (ImGui::BeginTable("CHDRunStats", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoSavedSettings))
					{
						ImGui::TableNextColumn(); ImGui::TextUnformatted("Elapsed");
						ImGui::TableNextColumn(); ImGui::TextUnformatted(formatDuration(stats.elapsedMs).c_str());
						ImGui::TableNextColumn(); ImGui::TextUnformatted("Input Size");
						ImGui::TableNextColumn(); ImGui::TextUnformatted(stats.measured ? formatBytes(stats.inputBytes).c_str() : "--");
						ImGui::TableNextColumn(); ImGui::TextUnformatted("Output Size");
						ImGui::TableNextColumn(); ImGui::TextUnformatted(stats.measured ? formatBytes(stats.outputBytes).c_str() : "--");
						ImGui::TableNextColumn(); ImGui::TextUnformatted("Space Saved");
						ImGui::TableNextColumn(); ImGui::TextUnformatted(savings(stats.inputBytes, stats.outputBytes).c_str());
						ImGui::TableNextColumn(); ImGui::TextUnformatted("Succeeded");
						ImGui::TableNextColumn(); ImGui::TextUnformatted(strprintf("%d", stats.ok).c_str());
						ImGui::TableNextColumn(); ImGui::TextUnformatted("Skipped");
						ImGui::TableNextColumn(); ImGui::TextUnformatted(strprintf("%d", stats.skipped).c_str());
						ImGui::TableNextColumn(); ImGui::TextUnformatted("Failed");
						ImGui::TableNextColumn(); ImGui::TextUnformatted(strprintf("%d", std::max(0, stats.total - stats.ok - stats.skipped)).c_str());
						ImGui::EndTable();
					}
				}
			}
		}
		ImGui::Spacing();
		ImGui::TextUnformatted("Trace");
		if (conversionButton("Clear trace", "Clear the messages below. Files and conversion progress are unaffected."))
		{
			std::lock_guard<std::mutex> lock(s_conversionMutex);
			s_traceLines.clear();
		}
		ImGui::BeginChild("CHDTrace", ImVec2(0, uiScaled(140.0f)), true, ImGuiWindowFlags_DragScrolling);
		{
			std::lock_guard<std::mutex> lock(s_conversionMutex);
			for (const std::string& line : s_traceLines)
				ImGui::TextWrapped("%s", line.c_str());
		}
		ImGui::EndChild();
		ImGui::Spacing();
		ImGui::TextDisabled("Status: %s", s_statusText.c_str());
		ImGui::EndTable();
	}
}

} // namespace

void renderChdSystemTab()
{
	pollConversionWorker();
	flushAsyncStatus();
	if (ImGui::BeginTabBar("CHDSystemTabs", ImGuiTabBarFlags_NoTooltip | ImGuiTabBarFlags_FittingPolicyScroll))
	{
		const bool showOverview = ImGui::BeginTabItem(pageName(ChdPage::Overview));
		conversionHelp("Learn about supported disc images and compression options.");
		if (showOverview)
		{
			renderOverviewTab();
			ImGui::EndTabItem();
		}
		const bool showConverter = ImGui::BeginTabItem(pageName(ChdPage::Converter));
		conversionHelp("Choose games, convert them to CHD and compare compression profiles.");
		if (showConverter)
		{
			renderConverterTab();
			ImGui::EndTabItem();
		}
		ImGui::EndTabBar();
	}

}

void shutdownChdConversionWorker()
{
	if (!s_conversionFuture.valid())
		return;

	requestChdConversionCancel();
	try
	{
		s_conversionFuture.get();
	}
	catch (const std::exception& e)
	{
		ERROR_LOG(COMMON, "CHD conversion shutdown caught worker exception: %s", e.what());
	}
	catch (...)
	{
		ERROR_LOG(COMMON, "CHD conversion shutdown caught unknown worker exception");
	}
	s_conversionRunning.store(false);
}

} // namespace SettingsNew
