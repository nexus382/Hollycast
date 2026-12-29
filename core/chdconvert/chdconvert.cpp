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
#include "chdconvert.h"

#include "chdwriter_mame/chdwriter_bridge.h"
#include "util/cdrom.h"
#include "log/Log.h"
#include "oslib/storage.h"
#include "stdclass.h"

#include <algorithm>
#include <exception>
#include <set>

namespace chdconvert {
namespace {

static std::string extensionFromNameOrPath(const std::string& name, const std::string& path)
{
	std::string ext = get_file_extension(name);
	if (ext.empty())
		ext = get_file_extension(path);
	return ext;
}

static std::string normalizeInputPath(const std::string& raw)
{
	std::string path = trim_ws(raw);
	if (path.size() >= 2)
	{
		const bool quoted = (path.front() == '"' && path.back() == '"') || (path.front() == '\'' && path.back() == '\'');
		if (quoted)
			path = path.substr(1, path.size() - 2);
	}
	return trim_ws(path);
}

static SourceKind kindForExtension(const std::string& ext)
{
	if (ext == "gdi")
		return SourceKind::DreamcastGdi;
	if (ext == "cue")
		return SourceKind::CueBin;
	if (ext == "iso")
		return SourceKind::Iso;
	if (ext == "cdi")
		return SourceKind::Cdi;
	return SourceKind::Unknown;
}

static std::string pathKey(std::string path)
{
#ifdef _WIN32
	std::replace(path.begin(), path.end(), '/', '\\');
	string_tolower(path);
#endif
	return path;
}

static std::string findCueForBin(const std::string& binPath)
{
	auto& storage = hostfs::storage();
	const auto parent = storage.getParentPath(binPath);
	const auto key = pathKey(binPath);
	std::string match;
	// A matching basename alone does not establish that the CUE uses this track.
	for (const auto& entry : storage.listContent(parent))
	{
		if (entry.isDirectory || extensionFromNameOrPath(entry.name, entry.path) != "cue")
			continue;
		cdrom_file::toc toc{};
		cdrom_file::track_input_info tracks;
		if (cdrom_file::parse_cue(entry.path, toc, tracks))
			continue;
		for (uint32_t i = 0; i < toc.numtrks; ++i)
		{
			if (pathKey(tracks.track[i].fname) != key)
				continue;
			if (!match.empty())
				return {}; // More than one layout refers to the selected track.
			match = entry.path;
			break;
		}
	}
	return match;
}

static chdwriter_mame::Mode writerModeForKind(SourceKind kind)
{
	return kind == SourceKind::Iso ? chdwriter_mame::Mode::CreateDvd : chdwriter_mame::Mode::CreateCd;
}

static chdwriter_mame::CompressionProfile writerCompressionProfile(CompressionProfile profile)
{
	switch (profile)
	{
	case CompressionProfile::Fast:
		return chdwriter_mame::CompressionProfile::Fast;
	case CompressionProfile::Balanced:
		return chdwriter_mame::CompressionProfile::Balanced;
	case CompressionProfile::HighCompression:
		return chdwriter_mame::CompressionProfile::HighCompression;
	case CompressionProfile::MaxArchive:
		return chdwriter_mame::CompressionProfile::MaxArchive;
	}
	return writerCompressionProfile(kDefaultCompressionProfile);
}

static std::string normalizeDirectoryPath(const std::string& path)
{
	std::string normalized = normalizeInputPath(path);
	while (normalized.size() > 3 && (normalized.back() == '/' || normalized.back() == '\\'))
		normalized.pop_back();
	return normalized;
}

static bool resolveOutputPathForSource(const std::string& sourcePath, const std::string& outputDirectory, const std::string& outputFileSuffix,
	std::string& resolvedPath, std::string& errorMessage)
{
	const std::string baseName = get_file_basename(hostfs::storage().getFileInfo(sourcePath).name) + outputFileSuffix + ".chd";
	const std::string normalizedOutputDirectory = normalizeDirectoryPath(outputDirectory);
	if (normalizedOutputDirectory.empty())
	{
		errorMessage = "Select an output folder before converting.";
		return false;
	}

	try
	{
		const hostfs::FileInfo outputInfo = hostfs::storage().getFileInfo(normalizedOutputDirectory);
		if (!outputInfo.isDirectory)
		{
			errorMessage = "Selected output path is not a folder.";
			return false;
		}
		if (!outputInfo.isWritable)
		{
			errorMessage = "Selected output folder is not writable.";
			return false;
		}
	}
	catch (const std::exception& e)
	{
		errorMessage = strprintf("Unable to use the selected output folder: %s", e.what());
		return false;
	}
	catch (...)
	{
		errorMessage = "Unable to use the selected output folder.";
		return false;
	}

	resolvedPath = hostfs::storage().getSubPath(normalizedOutputDirectory, baseName);
	return true;
}

} // namespace

const char *describeSourceKind(SourceKind kind)
{
	switch (kind)
	{
	case SourceKind::DreamcastGdi:
		return "GDI";
	case SourceKind::CueBin:
		return "CUE/BIN";
	case SourceKind::Cdi:
		return "CDI";
	case SourceKind::Iso:
		return "ISO";
	case SourceKind::Unknown:
	default:
		return "Unknown";
	}
}

const char *describeCompressionProfile(CompressionProfile profile)
{
	return chdwriter_mame::describeCompressionProfile(writerCompressionProfile(profile));
}

const char *describeCompressionStack(SourceKind kind, CompressionProfile profile)
{
	return chdwriter_mame::describeCompressionStack(writerModeForKind(kind), writerCompressionProfile(profile));
}

SourceProbe probeSource(const std::string& path)
{
	SourceProbe probe;
	probe.sourcePath = normalizeInputPath(path);
	try
	{
		const auto info = hostfs::storage().getFileInfo(probe.sourcePath);
		if (info.isDirectory)
		{
			probe.summary = "Choose a file or use folder conversion.";
			return probe;
		}
		const auto ext = extensionFromNameOrPath(info.name, info.path);
		probe.kind = kindForExtension(ext);
		probe.primaryFile = probe.sourcePath;
		if (ext == "bin")
		{
			probe.primaryFile = findCueForBin(probe.sourcePath);
			if (probe.primaryFile.empty())
			{
				probe.summary = "Select the CUE sheet. No unique CUE references this BIN.";
				return probe;
			}
			probe.kind = SourceKind::CueBin;
		}
		if (probe.kind == SourceKind::Unknown)
		{
			probe.summary = "Select an ISO, CDI, CUE or GDI file.";
			return probe;
		}
		probe.summary = strprintf("Detected %s source: %s", describeSourceKind(probe.kind), info.name.c_str());
	}
	catch (const std::exception& e)
	{
		probe.kind = SourceKind::Unknown;
		probe.summary = strprintf("Unable to read the source: %s", e.what());
	}
	return probe;
}

ConversionPlan planConversion(const std::string& path)
{
	ConversionPlan plan;
	plan.probe = probeSource(path);
	plan.canRunNow = plan.probe.kind != SourceKind::Unknown && !plan.probe.primaryFile.empty();
	plan.mode = describeSourceKind(plan.probe.kind);
	return plan;
}

static ConversionResult processSource(const std::string& path, const ConversionOptions& options, bool preview)
{
	ConversionResult result;
	try
	{
		if (options.cancelCallback && options.cancelCallback())
		{
			result.exitCode = -4;
			result.message = "Conversion cancelled.";
			return result;
		}

		result.sourcePath = normalizeInputPath(path);

		ConversionPlan plan = planConversion(result.sourcePath);
		if (!plan.canRunNow)
		{
			result.message = plan.probe.summary;
			WARN_LOG(COMMON, "CHD convert rejected: requested='%s' summary='%s'",
				result.sourcePath.c_str(), plan.probe.summary.c_str());
			return result;
		}

		if (!resolveOutputPathForSource(plan.probe.primaryFile,
			options.outputDirectory, options.outputFileSuffix, result.outputPath, result.message))
		{
			result.exitCode = -2;
			WARN_LOG(COMMON, "CHD convert rejected: requested='%s' message='%s'",
				result.sourcePath.c_str(), result.message.c_str());
			return result;
		}

		const auto mode = options.isoAsCd && plan.probe.kind == SourceKind::Iso
			? chdwriter_mame::Mode::CreateCd : writerModeForKind(plan.probe.kind);
		const chdwriter_mame::CompressionProfile compressionProfile = writerCompressionProfile(options.compressionProfile);

		std::string error;
		result.success = chdwriter_mame::runConversion(mode, plan.probe.primaryFile, result.outputPath, error,
			options.progressCallback, compressionProfile, options.cancelCallback, preview, options.verify,
			options.compressionThreads);
		result.exitCode = result.success ? 0 : (options.cancelCallback && options.cancelCallback() ? -4 : -2);
		result.message = result.success
			? (preview ? "Ready" : strprintf("Conversion complete: %s", result.outputPath.c_str()))
			: (error.empty() ? "Internal CHD conversion failed." : error);
		if (!result.success && result.exitCode != -4)
			ERROR_LOG(COMMON, "CHD convert failed: input='%s' output='%s' message='%s'",
				plan.probe.primaryFile.c_str(), result.outputPath.c_str(), result.message.c_str());
	}
	catch (const std::exception& e)
	{
		result.exitCode = -3;
		result.message = strprintf("Conversion setup failed: %s", e.what());
		ERROR_LOG(COMMON, "CHD convert setup exception: requested='%s' message='%s'",
			result.sourcePath.c_str(), result.message.c_str());
	}
	catch (...)
	{
		result.exitCode = -3;
		result.message = "Conversion setup failed with an unknown error.";
		ERROR_LOG(COMMON, "CHD convert setup exception: requested='%s' message='%s'",
			result.sourcePath.c_str(), result.message.c_str());
	}
	return result;
}

ConversionResult preflight(const std::string& path, const ConversionOptions& options)
{
	return processSource(path, options, true);
}

ConversionResult runSingleConversion(const std::string& path, const ConversionOptions& options)
{
	return processSource(path, options, false);
}

std::vector<std::string> collectConvertibleSources(const std::string& path, bool scanSubdirectories,
	const std::function<bool()>& cancelled)
{
	const auto root = normalizeInputPath(path);
	if (root.empty())
		return {};
	auto& storage = hostfs::storage();
	if (!storage.getFileInfo(root).isDirectory)
	{
		const auto plan = planConversion(root);
		if (plan.canRunNow)
			return {plan.probe.primaryFile};
		return {};
	}

	std::set<std::string> sources;
	std::vector<std::string> descriptors;
	bool hasIso = false;
	auto collect = [&](auto&& entries) {
		for (const auto& entry : entries)
		{
			if (cancelled && cancelled())
				return false;
			if (entry.isDirectory)
				continue;
			const auto ext = extensionFromNameOrPath(entry.name, entry.path);
			if (kindForExtension(ext) == SourceKind::Unknown)
				continue;
			if (ext == "iso")
				hasIso = true;
			else if (ext != "cdi")
				descriptors.push_back(entry.path);
			sources.insert(entry.path);
		}
		return true;
	};
	if (!(scanSubdirectories ? collect(hostfs::DirectoryTree(root)) : collect(storage.listContent(root))))
		return {};

	// Only ISO files can be both standalone sources and descriptor tracks.
	// Skip expensive descriptor reads on folders containing only GDI/CUE sets.
	std::set<std::string> tracks;
	if (hasIso)
	{
		for (const auto& source : descriptors)
		{
			if (cancelled && cancelled())
				return {};
			for (const auto& track : collectSourceSetPaths(source, cancelled))
				if (track != source)
					tracks.insert(pathKey(track));
		}
	}
	std::vector<std::string> result;
	for (const auto& source : sources)
		if (!tracks.count(pathKey(source)))
			result.push_back(source);
	return result;
}

std::vector<std::string> collectSourceSetPaths(const std::string& path, const std::function<bool()>& cancelled)
{
	std::vector<std::string> result;
	std::set<std::string> uniquePaths;
	auto addUniquePath = [&result, &uniquePaths](const std::string& candidatePath) {
		const std::string normalizedPath = normalizeInputPath(candidatePath);
		if (!normalizedPath.empty() && uniquePaths.insert(normalizedPath).second)
			result.push_back(normalizedPath);
	};

	try
	{
		const ConversionPlan plan = planConversion(path);
		if (!plan.canRunNow || plan.probe.primaryFile.empty())
			return result;
		if (plan.probe.kind == SourceKind::Iso || plan.probe.kind == SourceKind::Cdi)
		{
			addUniquePath(plan.probe.primaryFile);
			return result;
		}

		cdrom_file::toc toc{};
		cdrom_file::track_input_info trackInfo;
		const auto err = plan.probe.kind == SourceKind::DreamcastGdi
				? cdrom_file::parse_gdi(plan.probe.primaryFile, toc, trackInfo, cancelled)
				: cdrom_file::parse_cue(plan.probe.primaryFile, toc, trackInfo, cancelled);
		if (err == std::errc::operation_canceled)
			return {};
		if (err)
		{
			WARN_LOG(COMMON, "CHD source-set path parse failed: source='%s' message='%s'",
				plan.probe.primaryFile.c_str(), err.message().c_str());
			return result;
		}

		for (uint32_t tracknum = 0; tracknum < toc.numtrks; tracknum++)
			addUniquePath(trackInfo.track[tracknum].fname);
		addUniquePath(plan.probe.primaryFile);
	}
	catch (const std::exception& e)
	{
		WARN_LOG(COMMON, "CHD source-set path collection failed: source='%s' message='%s'",
			path.c_str(), e.what());
	}
	catch (...)
	{
		WARN_LOG(COMMON, "CHD source-set path collection failed: source='%s' message=unknown", path.c_str());
	}

	return result;
}

} // namespace chdconvert
