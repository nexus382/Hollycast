/*
	Copyright 2024 flyinghead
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
#include "resources.h"
#include "archive/ZipArchive.h"
#include <cstring>
#include <functional>
#include <cmrc/cmrc.hpp>
#ifdef HOLLYCAST_APK_ASSETS
#include <android/asset_manager.h>
#endif
CMRC_DECLARE(Hollycast);

namespace resource
{

#ifdef HOLLYCAST_APK_ASSETS
// Initialized once before locale, UI or emulation startup. Threads share the
// manager, but each read owns its own handle until the last byte is consumed.
static AAssetManager *assetManager;

void setAssetManager(AAssetManager *manager)
{
	assetManager = manager;
}
#endif

std::unique_ptr<u8[]> load(const std::string& path, size_t& size)
{
	try {
		cmrc::embedded_filesystem fs = cmrc::Hollycast::get_filesystem();
		const std::string zipName = path + ".zip";
		const bool compressed = fs.exists(zipName);
		const std::string& name = compressed ? zipName : path;
		cmrc::file source = fs.open(name);
#ifdef HOLLYCAST_APK_ASSETS
		std::unique_ptr<AAsset, decltype(&AAsset_close)> asset(nullptr, AAsset_close);
		if (source.begin() == nullptr)
		{
			const std::string assetName = "hollycast/" + cmrc::detail::normalize_path(name);
			if (assetManager != nullptr)
				asset.reset(AAssetManager_open(assetManager, assetName.c_str(), AASSET_MODE_BUFFER));
			const char *bytes = asset ? static_cast<const char *>(AAsset_getBuffer(asset.get())) : nullptr;
			if (bytes == nullptr)
			{
				ERROR_LOG(COMMON, "Cannot open packaged asset: %s", assetName.c_str());
				size = 0;
				return nullptr;
			}
			source = cmrc::file(bytes, bytes + AAsset_getLength(asset.get()));
		}
#endif
		if (compressed)
		{
			ZipArchive zip;
			if (zip.Open(source.cbegin(), source.size()))
			{
				std::unique_ptr<ArchiveFile> file;
				file.reset(zip.OpenFirstFile());
				if (file != nullptr)
				{
					size = file->length();
					std::unique_ptr<u8[]> buffer = std::make_unique<u8[]>(size);
					size = file->Read(buffer.get(), size);

					return buffer;
				}
			}
		}
		else
		{
			size = source.size();
			std::unique_ptr<u8[]> buffer = std::make_unique<u8[]>(size);
			memcpy(buffer.get(), source.begin(), size);

			return buffer;
		}
	} catch (const std::system_error& e) {
	}
	INFO_LOG(COMMON, "Resource not found: %s", path.c_str());
	size = 0;
	return nullptr;
}

std::vector<std::string> listFiles(const std::string& path)
{
	std::vector<std::string> files;
	try {
		const auto fs = cmrc::Hollycast::get_filesystem();
		std::function<void(const std::string&)> visit = [&](const std::string& directory) {
			for (auto entry : fs.iterate_directory(directory))
			{
				const std::string child = directory + "/" + entry.filename();
				if (entry.is_directory()) visit(child);
				else files.push_back(child);
			}
		};
		visit(path);
	} catch (const std::system_error& e) {
		WARN_LOG(COMMON, "Embedded resource listing failed: %s", e.what());
	}
	return files;
}

std::vector<std::string> listDirectory(const std::string& path)
{
	std::vector<std::string> v;
	try {
		cmrc::embedded_filesystem fs = cmrc::Hollycast::get_filesystem();
		for (auto entry : fs.iterate_directory(path))
			v.push_back(entry.filename());
	} catch (const std::system_error& e) {
		WARN_LOG(COMMON, "listDirectory(%s) error: %s", path.c_str(), e.what());
	}
	return v;
}

}
