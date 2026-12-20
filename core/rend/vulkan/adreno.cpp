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
#include "build.h"
#if defined(__ANDROID__) && !defined(LIBRETRO) && HOST_CPU == CPU_ARM64
#include "adreno.h"
#include <dlfcn.h>
#include "cfg/option.h"
#include <adrenotools/driver.h>
#include "json.hpp"
using namespace nlohmann;
#include "archive/ZipArchive.h"
#include "oslib/storage.h"
#include "stdclass.h"
#include <sys/stat.h>
#include <cstring>
#include <tuple>
#include <algorithm>
#include <android/api-level.h>
#include <elf.h>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>

std::string getNativeLibraryPath();
std::string getFilesPath();

namespace {
namespace fs = std::filesystem;
config::Option<std::string, false> driverId("rend.CustomGpuDriverId");
void *libvulkanHandle;
std::mutex driverMutex;
GpuDriverInfo activeDriver;

fs::path driverRoot()
{
	return fs::path(getFilesPath()) / "gpu_driver";
}

bool validName(const std::string& name)
{
	return !name.empty() && name.front() != '.' && name.size() <= 255
			&& name.find_first_of("/\\:") == std::string::npos && name.find('\0') == std::string::npos;
}

struct DriverPackage
{
	GpuDriverInfo info;
	std::string library;
};

DriverPackage readPackage(const fs::path& dir, const std::string& id)
{
	std::error_code ec;
	if (fs::file_size(dir / "meta.json", ec) > 64 * 1024 || ec)
		throw FlycastException("Missing or oversized driver meta.json.");
	std::ifstream metadata(dir / "meta.json");
	const auto j = json::parse(metadata, nullptr, false);
	if (!j.is_object())
		throw FlycastException("Invalid driver meta.json.");
	DriverPackage package;
	try
	{
		package.info = {id, j.at("name").get<std::string>(), j.value("description", ""),
				j.value("vendor", ""), j.value("driverVersion", "")};
		package.library = j.at("libraryName").get<std::string>();
		if (j.value("minApi", 0) > android_get_device_api_level())
			throw FlycastException("This driver requires a newer Android version.");
	}
	catch (const json::exception&)
	{
		throw FlycastException("Invalid driver metadata fields.");
	}
	if (package.info.name.empty() || !validName(package.library) || fs::path(package.library).extension() != ".so")
		throw FlycastException("Invalid driver name or library.");
	std::ifstream library(dir / package.library, std::ios::binary);
	Elf64_Ehdr header{};
	if (!library.read(reinterpret_cast<char *>(&header), sizeof(header))
			|| std::memcmp(header.e_ident, ELFMAG, SELFMAG) != 0 || header.e_ident[EI_CLASS] != ELFCLASS64
			|| header.e_ident[EI_DATA] != ELFDATA2LSB || header.e_machine != EM_AARCH64 || header.e_type != ET_DYN)
		throw FlycastException("The ZIP must contain an Android ARM64 driver library.");
	return package;
}

fs::path driverDirectory(const std::string& id)
{
	if (id == "legacy")
		return driverRoot();
	if (id.compare(0, 7, "driver-") != 0 || !validName(id))
		throw FlycastException("Invalid installed driver ID.");
	return driverRoot() / id;
}
} // namespace

std::string selectedGpuDriver()
{
	if (driverId.get().empty())
		return config::CustomGpuDriver ? "legacy" : "";
	return driverId.get() == "system" ? "" : driverId.get();
}

void selectGpuDriver(const std::string& id)
{
	if (!id.empty())
		readPackage(driverDirectory(id), id);
	driverId = id.empty() ? "system" : id;
}

std::string activeGpuDriver()
{
	std::lock_guard<std::mutex> lock(driverMutex);
	return activeDriver.id;
}

std::vector<GpuDriverInfo> listGpuDrivers()
{
	std::vector<GpuDriverInfo> result;
	auto add = [&](const std::string& id) {
		try {
			result.push_back(readPackage(driverDirectory(id), id).info);
		} catch (const std::exception& e) {
			WARN_LOG(RENDERER, "Skipping GPU driver %s: %s", id.c_str(), e.what());
		}
	};
	std::error_code ec;
	const auto root = driverRoot();
	if (fs::is_regular_file(root / "meta.json", ec))
		add("legacy");
	for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
	{
		const auto id = it->path().filename().string();
		if (id.compare(0, 7, "driver-") == 0 && it->is_directory(ec))
			add(id);
	}
	std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
		return std::tie(a.name, a.version) < std::tie(b.name, b.version);
	});
	return result;
}

PFN_vkGetInstanceProcAddr loadVulkanDriver()
{
	const auto id = selectedGpuDriver();
	if (!id.empty())
	{
		try
		{
			const auto dir = driverDirectory(id);
			const auto package = readPackage(dir, id);
			const auto tmp = getFilesPath() + "/tmp/";
			mkdir(tmp.c_str(), 0700);
			libvulkanHandle = adrenotools_open_libvulkan(RTLD_NOW | RTLD_LOCAL, ADRENOTOOLS_DRIVER_CUSTOM,
					tmp.c_str(), getNativeLibraryPath().c_str(), (dir.string() + "/").c_str(),
					package.library.c_str(), nullptr, nullptr);
			if (libvulkanHandle)
			{
				auto proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(libvulkanHandle, "vkGetInstanceProcAddr"));
				if (proc)
				{
					std::lock_guard<std::mutex> lock(driverMutex);
					activeDriver = package.info;
					return proc;
				}
				unloadVulkanDriver();
			}
			WARN_LOG(RENDERER, "Unable to load custom driver %s. Using system Vulkan.", id.c_str());
		}
		catch (const std::exception& e)
		{
			WARN_LOG(RENDERER, "Using system Vulkan: %s", e.what());
		}
	}
	libvulkanHandle = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
	if (!libvulkanHandle)
	{
		ERROR_LOG(RENDERER, "Failed to load system Vulkan driver");
		return nullptr;
	}
	return reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(libvulkanHandle, "vkGetInstanceProcAddr"));
}

void unloadVulkanDriver()
{
	if (libvulkanHandle)
	{
		dlclose(libvulkanHandle);
		libvulkanHandle = nullptr;
	}
	std::lock_guard<std::mutex> lock(driverMutex);
	activeDriver = {};
}

GpuDriverInfo activeGpuDriverInfo()
{
	std::lock_guard<std::mutex> lock(driverMutex);
	return activeDriver;
}

std::string installGpuDriver(const std::string& zipPath)
{
	ZipArchive archive;
	auto *file = hostfs::storage().openFile(zipPath, "rb");
	if (!file || !archive.Open(file))
		throw FlycastException("Cannot open driver ZIP.");
	const auto count = archive.entryCount();
	if (count <= 0 || count > 64)
		throw FlycastException("Expected a driver ZIP with 1 to 64 files.");

	const auto root = driverRoot();
	fs::create_directories(root);
	// Publish only after the complete ZIP and its ARM64 library have passed validation.
	auto staging = (root / ".install-XXXXXX").string();
	if (!mkdtemp(staging.data()))
		throw FlycastException("Cannot create the driver installation folder.");
	try
	{
		std::set<std::string> names;
		size_t remaining = 256 * 1024 * 1024;
		for (zip_int64_t i = 0; i < count; i++)
		{
			std::unique_ptr<ArchiveFile> entry(archive.OpenFileByIndex(i));
			if (!entry || !entry->getName() || !validName(entry->getName())
					|| !names.insert(entry->getName()).second || entry->length() > remaining)
				throw FlycastException("Expected a flat driver ZIP with unique files under 256 MiB.");
			std::ofstream output(fs::path(staging) / entry->getName(), std::ios::binary);
			size_t left = entry->length();
			remaining -= left;
			u8 buffer[64 * 1024];
			while (left)
			{
				const auto bytes = entry->Read(buffer, std::min(left, sizeof(buffer)));
				if (!bytes || bytes > sizeof(buffer) || bytes > left)
					throw FlycastException("Cannot read driver ZIP.");
				if (!output.write(reinterpret_cast<const char *>(buffer), bytes))
					throw FlycastException("Cannot write driver files.");
				left -= bytes;
			}
			output.close();
			if (!output || entry->Read(buffer, 1) != 0)
				throw FlycastException("Incomplete or corrupt driver ZIP.");
		}
		const auto id = "driver-" + staging.substr(staging.size() - 6);
		const auto package = readPackage(staging, id);
		for (const auto& driver : listGpuDrivers())
			if (driver.name == package.info.name && driver.version == package.info.version && driver.vendor == package.info.vendor)
				throw FlycastException("This driver version is already installed.");
		fs::rename(staging, root / id);
		return id;
	}
	catch (...)
	{
		std::error_code ec;
		fs::remove_all(staging, ec);
		throw;
	}
}

#endif // __ANDROID__ && !LIBRETRO && arm64
