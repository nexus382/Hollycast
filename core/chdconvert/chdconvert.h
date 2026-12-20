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
#pragma once

#include <functional>
#include <string>
#include <vector>

namespace chdconvert {

enum class SourceKind
{
	Unknown,
	DreamcastGdi,
	CueBin,
	Iso,
	Cdi,
};

enum class CompressionProfile
{
	Fast,
	Balanced,
	HighCompression,
	MaxArchive,
};

#ifdef __ANDROID__
static constexpr CompressionProfile kDefaultCompressionProfile = CompressionProfile::Fast;
#else
static constexpr CompressionProfile kDefaultCompressionProfile = CompressionProfile::Balanced;
#endif

struct SourceProbe
{
	std::string sourcePath;
	std::string primaryFile;
	std::string summary;
	SourceKind kind = SourceKind::Unknown;
};

struct ConversionPlan
{
	SourceProbe probe;
	std::string mode;
	bool canRunNow = false;
};

struct ConversionOptions
{
	std::string outputDirectory;
	std::string outputFileSuffix;
	bool isoAsCd = false;
	bool verify = false;
	CompressionProfile compressionProfile = kDefaultCompressionProfile;
	std::function<bool()> cancelCallback;
	std::function<void(double complete, double ratio, const std::string& phase)> progressCallback;
	unsigned compressionThreads = 0; // Zero uses the normal single-game budget.
};

struct ConversionResult
{
	bool success = false;
	int exitCode = -1;
	std::string sourcePath;
	std::string outputPath;
	std::string message;
};

SourceProbe probeSource(const std::string& path);
ConversionPlan planConversion(const std::string& path);
ConversionResult preflight(const std::string& path, const ConversionOptions& options);
ConversionResult runSingleConversion(const std::string& path, const ConversionOptions& options);
std::vector<std::string> collectConvertibleSources(const std::string& path, bool scanSubdirectories,
	const std::function<bool()>& cancelled = {});
std::vector<std::string> collectSourceSetPaths(const std::string& path, const std::function<bool()>& cancelled = {});
const char *describeSourceKind(SourceKind kind);
const char *describeCompressionProfile(CompressionProfile profile);
const char *describeCompressionStack(SourceKind kind, CompressionProfile profile);

} // namespace chdconvert
