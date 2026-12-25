// Portions Copyright 2026 The Hollycast Authors

#ifndef LIBRETRO
#include "types.h"
#include "emulator.h"
#include "hw/mem/addrspace.h"
#include "cfg/cfg.h"
#include "cfg/option.h"
#include "achievements/achievements.h"
#include "log/LogManager.h"
#include "ui/gui.h"
#include "oslib/oslib.h"
#include "oslib/directory.h"
#include "oslib/storage.h"
#include "debug/gdb_server.h"
#include "archive/rzip.h"
#include "util/state_compression.h"
#include "ui/mainui.h"
#include "ui/test_harness.h"
#include "input/gamepad_device.h"
#include "lua/lua.h"
#include "stdclass.h"
#include "serialize.h"
#include "oslib/i18n.h"
#include "input/dreamlink/maplelinkregistry.h"
#include "input/dreamlink/maplelink.h"
#include "rend/postprocess/shader_chain.h"
#ifdef USE_HIKARU
#include "hw/hikaru/frontend.h"
#endif
#ifdef TARGET_UWP
#include <winrt/Windows.System.h>
#include <winrt/Windows.Foundation.h>
#endif

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>
#include <vector>

static std::atomic<u64> savestateGeneration{0};
static std::mutex savestateWriteMutex;

struct RamSave
{
	std::string path;
	int platform = 0;
	u32 size = 0;
	state_compression::Chunks chunks;
};

static RamSave& ramSlot()
{
#ifdef USE_HIKARU
	static RamSave hikaruSlot;
	if (settings.platform.isHikaru())
		return hikaruSlot;
#endif
	static RamSave slot;
	return slot;
}

struct SavestateHeader
{
	void init()
	{
		memcpy(magic, MAGIC, sizeof(magic));
		creationDate = time(nullptr);
		version = Deserializer::Current;
		pngSize = 0;
	}

	bool isValid() const {
		return !memcmp(magic, MAGIC, sizeof(magic));
	}

	char magic[8];
	u64 creationDate;
	u32 version;
	u32 pngSize;
	// png data

	static constexpr const char *MAGIC = "FLYSAVE1";
};

int flycast_init(int argc, char* argv[])
{
#if defined(TEST_AUTOMATION)
	setbuf(stdout, 0);
	setbuf(stderr, 0);
	settings.aica.muteAudio = true;
#endif
	try {
		test_harness::prepareStorage();
		if (!addrspace::reserve())
		{
			ERROR_LOG(VMEM, "Failed to alloc mem");
			return -1;
		}
		config::parseCommandLine(argc, argv);
		if (config::loadInt("naomi", "BoardId") != 0)
		{
			settings.naomi.multiboard = true;
			settings.naomi.slave = true;
		}
		settings.naomi.drivingSimSlave = config::loadInt("naomi", "DrivingSimSlave");

		config::Settings::instance().reset();
		LogManager::Shutdown();
		if (!config::open())
		{
			LogManager::Init();
			NOTICE_LOG(BOOT, "Config directory is not set. Starting onboarding");
			gui_open_onboarding();
		}
		else
		{
			LogManager::Init();
			config::Settings::instance().load(false);
		}
		i18n::reloadLanguage();
		std::string shaderInstallError;
		if (!postprocess::installBundledShaders(get_writable_data_path("shaders"), shaderInstallError))
			WARN_LOG(BOOT, "Bundled shader installation failed: %s", shaderInstallError.c_str());
		gui_init();
		os_CreateWindow();
		os_SetupInput();

#ifdef USE_RACHIEVEMENTS
		if (config::EnableAchievements && !settings.naomi.slave
				&& !config::AchievementsUserName.get().empty() && !config::AchievementsToken.get().empty())
			achievements::init();
#endif

		if(config::GDB)
			debugger::init(config::GDBPort + config::loadInt("naomi", "BoardId"));
		lua::init();

		if(config::ProfilerEnabled)
			LogManager::GetInstance()->SetEnable(LogTypes::PROFILER, true);

		return 0;
	} catch (const std::exception& e) {
		ERROR_LOG(BOOT, "flycast_init failed: %s", e.what());
		return 1;
	} catch (...) {
		ERROR_LOG(BOOT, "flycast_init: unknown exception");
		return 1;
	}
}

#ifndef __ANDROID__
void dc_exit()
{
	try {
		emu.unloadGame();
	} catch (...) { }
	mainui_stop();

#ifdef TARGET_UWP
	extern std::string launchOnExitUri;
	if (!launchOnExitUri.empty())
	{
		INFO_LOG(BOOT, "Launching exit URI: %s", launchOnExitUri.c_str());
		try {
			using namespace winrt::Windows::System;
			using namespace winrt::Windows::Foundation;

			auto wUri = winrt::to_hstring(launchOnExitUri);
			Uri uri(wUri);
			auto asyncOp = Launcher::LaunchUriAsync(uri);
			asyncOp.get();
		} catch (...) {
			ERROR_LOG(BOOT, "Failed to launch exit URI");
		}
	}
#endif
}
#endif

void SaveSettings()
{
	config::Settings::instance().save();
	GamepadDevice::SaveMaplePorts();

#ifdef __ANDROID__
	void SaveAndroidSettings();
	SaveAndroidSettings();
#endif
	LogManager::GetInstance()->UpdateConfig();
}

void flycast_term()
{
	gui_cancel_load();
	// Closing the window can bypass the settings exit callback, so persist the
	// current VMU/DreamLink slot choices before controllers are torn down.
	SaveSettings();
	lua::term();
	emu.term();
#ifdef USE_RACHIEVEMENTS
	achievements::term();
#endif
	os_DestroyWindow();
	gui_term();
	os_TermInput();
}

bool dc_savestateAllowed() {
	#ifndef USE_HIKARU
	if (settings.platform.isHikaru()) return false;
#endif
	return !settings.content.path.empty() && !settings.network.online
			&& !settings.naomi.multiboard;
}

enum class StateCopyResult { Copied, Empty, Failed };

static StateCopyResult stageStateCopy(const std::string& source, hostfs::AtomicFile& destination)
{
	std::unique_ptr<hostfs::File> input(hostfs::storage().openFile(source, "rb"));
	std::unique_ptr<hostfs::File> output(destination.takeFile());
	if (!input || !output)
		return StateCopyResult::Failed;

	u8 buffer[64 * 1024];
	size_t count = input->read(buffer, 1, sizeof(buffer));
	if (count == 0)
		return input->eof() && !input->error() ? StateCopyResult::Empty : StateCopyResult::Failed;
	do {
		if (output->write(buffer, 1, count) != count)
			return StateCopyResult::Failed;
		count = input->read(buffer, 1, sizeof(buffer));
	} while (count != 0);
	return input->eof() && !input->error() && output->flush() && output->close()
		? StateCopyResult::Copied : StateCopyResult::Failed;
}

// Normal saves and imports must rotate the same single backup and roll back
// a failed publication in the same order. The caller holds savestateWriteMutex.
static bool publishSavestate(hostfs::AtomicFile& staged, const std::string& filename,
		const std::string& previous, const std::string& backupPath)
{
	auto& storage = hostfs::storage();
	std::unique_ptr<hostfs::AtomicFile> backup;
	try {
		if (!previous.empty() && storage.exists(previous))
		{
			backup = std::make_unique<hostfs::AtomicFile>(storage, backupPath);
			const auto copyResult = stageStateCopy(previous, *backup);
			if (copyResult == StateCopyResult::Failed)
				return false;
			if (copyResult == StateCopyResult::Empty)
				backup.reset();
		}
		// Stage both files first. A failed main replacement must leave the old backup alone.
		if (!staged.publish())
			return false;
	} catch (const std::exception& error) {
		WARN_LOG(SAVESTATE, "Failed to publish state %s: %s", filename.c_str(), error.what());
		return false;
	}
	if (backup != nullptr)
	{
		try {
			if (backup->publish())
				backup.reset();
		} catch (const std::exception& error) {
			WARN_LOG(SAVESTATE, "Failed to publish backup for %s: %s", filename.c_str(), error.what());
		}
	}
	if (backup != nullptr)
	{
		try {
			hostfs::AtomicFile rollback(storage, filename);
			if (stageStateCopy(backup->temporaryPath(), rollback) == StateCopyResult::Copied && rollback.publish())
				return false;
		} catch (const std::exception& error) {
			WARN_LOG(SAVESTATE, "Failed to restore state %s: %s", filename.c_str(), error.what());
		}
		// Keep the previous state available for recovery if the provider also refused rollback.
		WARN_LOG(SAVESTATE, "Previous state retained at %s", backup->releaseTemporaryPath().c_str());
		++savestateGeneration;
		return false;
	}
	++savestateGeneration;
	return true;
}

bool dc_replaceImportedState(hostfs::AtomicFile& staged, const std::string& destination, const std::string& name,
		const std::string& freeSlotPath)
{
	std::lock_guard<std::mutex> lock(savestateWriteMutex);
	// Publish the old state without clobbering a slot created after preview.
	// The active file stays in place until its replacement is ready.
	if (!freeSlotPath.empty())
	{
		hostfs::AtomicFile backup(hostfs::storage(), freeSlotPath);
		if (stageStateCopy(destination, backup) != StateCopyResult::Copied || !backup.publishNew())
			return false;
		const bool published = staged.publish();
		++savestateGeneration; // The backup slot changed even if publication failed.
		return published;
	}
	// Imports run in the library, where there is no active game or slot.
	return publishSavestate(staged, destination, destination, hostfs::getSavestatePathForName(name + ".bkp", true));
}

u64 dc_getSavestateGeneration()
{
	return savestateGeneration.load();
}

// Preserve RZIP chunk boundaries regardless of how the devices split their
// writes. Large RAM regions can go straight to the compressor.
class StateWriter final : public Serializer::Sink
{
public:
	explicit StateWriter(RZipFile& file) : file(&file) {}
	explicit StateWriter(RamSave& ram) : ram(&ram) {}

	u32 save()
	{
		const auto limit = settings.platform.isHikaru() ? 256 * 1024 * 1024 + 64 : RZipFile::MaxStateSize;
		Serializer serializer(*this, limit);
		dc_serialize(serializer);
		if (used != 0)
			emit(buffer.get(), used);
		return static_cast<u32>(serializer.size());
	}

private:
	void write(const u8 *bytes, size_t size) override
	{
		while (size != 0)
		{
			if (used == 0 && size >= ChunkSize && bytes != nullptr)
			{
				emit(bytes, ChunkSize);
				bytes += ChunkSize;
				size -= ChunkSize;
				continue;
			}
			const size_t n = std::min(ChunkSize - used, size);
			if (bytes != nullptr)
			{
				std::memcpy(buffer.get() + used, bytes, n);
				bytes += n;
			}
			else
				std::memset(buffer.get() + used, 0, n);
			used += n;
			size -= n;
			if (used == ChunkSize)
			{
				emit(buffer.get(), used);
				used = 0;
			}
		}
	}

	void emit(const u8 *bytes, size_t size)
	{
		if (ram != nullptr)
			ram->chunks.push_back(state_compression::compress(bytes, size, 3));
		else if (file->Write(bytes, size) != size)
			throw Serializer::Exception("Failed to write save state");
	}

	static constexpr size_t ChunkSize = RZipFile::WriterChunkSize;
	std::unique_ptr<u8[]> buffer{new u8[ChunkSize]};
	size_t used = 0;
	RZipFile *file = nullptr;
	RamSave *ram = nullptr;
};

bool dc_savestate(int index, const u8 *pngData, u32 pngSize)
{
	if (!dc_savestateAllowed() || emu.isGgpoGuestGame())
		return false;

	std::lock_guard<std::mutex> lock(savestateWriteMutex);
#ifdef USE_HIKARU
	if (settings.platform.isHikaru() && !hikaru::frontend::stateReady()) {
		os_notify("Hikaru save state is not ready", 5000);
		return false;
	}
#endif
	try {
		if (index == -2)
		{
			// Publish only after all chunks have been compressed successfully.
			RamSave next;
			next.path = settings.content.path;
			next.platform = settings.platform.system;
			next.size = StateWriter(next).save();
			ramSlot() = std::move(next);
			NOTICE_LOG(SAVESTATE, "Saved state to RAM size %u", ramSlot().size);
		}
		else
		{
			const std::string filename = hostfs::getSavestatePath(index, true);
			hostfs::AtomicFile atomicFile(hostfs::storage(), filename);
			hostfs::File *f = atomicFile.file();
			if (f == nullptr)
			{
				WARN_LOG(SAVESTATE, "Failed to save state - could not open %s for writing", filename.c_str());
				os_notify(i18n::T("Cannot open save file"), 5000);
				return false;
			}

			RZipFile zipFile;
			SavestateHeader header;
			header.init();
			header.pngSize = pngSize;
			if (f->write(&header, sizeof(header), 1) != 1
					|| (pngSize > 0 && f->write(pngData, 1, pngSize) != pngSize)
					|| !zipFile.Open(f, true))
				throw Serializer::Exception("Failed to write save state header");
			atomicFile.takeFile();
			const u32 size = StateWriter(zipFile).save();
			const bool manual = index >= 0 && index < NUM_SAVE_SLOTS;
			if (!zipFile.Finish() || !publishSavestate(atomicFile, filename,
					manual ? hostfs::getSavestatePath(index, false) : "",
					manual ? hostfs::getSavestatePath(index, true, true) : ""))
				throw Serializer::Exception("Failed to commit save state");
			NOTICE_LOG(SAVESTATE, "Saved state to %s size %u", filename.c_str(), size);
		}
		os_notify(i18n::T("State saved"), 2000);
		return true;
	} catch (const std::exception& error) {
		WARN_LOG(SAVESTATE, "Failed to save state: %s", error.what());
		os_notify(i18n::T("Failed to save state"), 5000, error.what());
		return false;
	}
}

static StateLoadResult applyState(const void *data, u32 total_size, const std::string& filename)
{
	bool applying = false;
	try {
		Deserializer deser(data, total_size);
		applying = true;
		emu.loadstate(deser);
		NOTICE_LOG(SAVESTATE, "Loaded state ver %d from %s size %d", deser.version(), filename.c_str(), total_size);
		if (deser.size() != total_size)
			// Note: this isn't true for RA savestates
			WARN_LOG(SAVESTATE, "Savestate size %d but only %d bytes used", total_size, (int)deser.size());
		return StateLoadResult::Loaded;
	} catch (const std::exception& e) {
		ERROR_LOG(SAVESTATE, "%s", e.what());
		os_notify(i18n::T("Failed to load state"), 5000, e.what());
		if (applying)
		{
			// A late failure can leave devices partially restored. Prevent the
			// next unload from saving that state over the last known-good one.
			dc_skipAutoSaveOnNextUnload();
			return StateLoadResult::PartialApplyFailure;
		}
	} catch (...) {
		ERROR_LOG(SAVESTATE, "Unknown error while loading state");
		os_notify(i18n::T("Failed to load state"), 5000);
		if (applying)
		{
			dc_skipAutoSaveOnNextUnload();
			return StateLoadResult::PartialApplyFailure;
		}
	}

	return StateLoadResult::Rejected;
}

static StateLoadResult loadState(int index, const std::string& statePath)
{
	if (!dc_savestateAllowed() || settings.raHardcoreMode)
		return StateLoadResult::Rejected;
	u32 total_size = 0;

	std::unique_lock<std::mutex> lock(savestateWriteMutex, std::defer_lock);
	if (index == -2)
		lock.lock();
	if (index == -2 && !ramSlot().chunks.empty())
	{
		const RamSave& slot = ramSlot();
		if (slot.path != settings.content.path || slot.platform != settings.platform.system)
		{
			os_notify(i18n::T("Save state not found"), 2000);
			return StateLoadResult::Rejected;
		}
		try {
			const u32 size = slot.size;
			std::unique_ptr<u8[]> data(new u8[size]);
			state_compression::decompress(slot.chunks, data.get(), size, RZipFile::WriterChunkSize);
			lock.unlock();
			return applyState(data.get(), size, "RAM");
		} catch (const std::exception& e) {
			os_notify(i18n::T("Failed to load state"), 5000, e.what());
			return StateLoadResult::Rejected;
		}
	}

	if (lock.owns_lock())
		lock.unlock();

	// A prior build without fmemopen may have left a .state.tmp quicksave.
	const std::string filename = statePath.empty() ? hostfs::getSavestatePath(index, false) : statePath;
	hostfs::File *f = nullptr;
	try {
		f = hostfs::storage().openFile(filename, "rb");
	} catch (const std::exception& e) {
		WARN_LOG(SAVESTATE, "Failed to open state %s: %s", filename.c_str(), e.what());
		os_notify(i18n::T("Failed to load state"), 5000, e.what());
		return StateLoadResult::Rejected;
	}

	if (f == nullptr)
	{
		WARN_LOG(SAVESTATE, "Failed to load state - could not open %s for reading", filename.c_str());
		os_notify(i18n::T("Save state not found"), 2000);
		return StateLoadResult::Rejected;
	}
	SavestateHeader header;
	try {
		if (f->read(&header, sizeof(header), 1) == 1)
		{
			if (!header.isValid())
				// seek to beginning of file if this isn't a valid header (legacy savestate)
				f->seek(0, SEEK_SET);
			else
				// skip png data
				f->seek(header.pngSize, SEEK_CUR);
		}
		else {
			// probably not a valid savestate but we'll fail later
			f->seek(0, SEEK_SET);
		}
	} catch (const std::exception& e) {
		delete f;
		WARN_LOG(SAVESTATE, "Failed to read state header %s: %s", filename.c_str(), e.what());
		os_notify(i18n::T("Failed to load state"), 5000, e.what());
		return StateLoadResult::Rejected;
	}

	if (index == -1 && config::GGPOEnable)
	{
		try {
			long pos = f->tell();
			MD5Sum().add(f)
					.getDigest(settings.network.md5.savestate);
			f->seek(pos, SEEK_SET);
		} catch (const std::exception& e) {
			delete f;
			WARN_LOG(SAVESTATE, "Failed to hash network state %s: %s", filename.c_str(), e.what());
			os_notify(i18n::T("Failed to load state"), 5000, e.what());
			return StateLoadResult::Rejected;
		}
	}
	RZipFile zipFile;
	try {
		if (zipFile.Open(f, false)) {
			total_size = (u32)zipFile.Size();
		}
		else
		{
			const s64 pos = f->tell();
			const s64 end = f->size();
			if (pos < 0 || end < pos || static_cast<u64>(end - pos) > RZipFile::MaxStateSize)
				throw FlycastException("Invalid uncompressed state size");
			total_size = static_cast<u32>(end - pos);
		}
	} catch (const std::exception& e) {
		if (zipFile.rawFile() != nullptr)
			zipFile.Close();
		else
			delete f;
		WARN_LOG(SAVESTATE, "Failed to inspect state %s: %s", filename.c_str(), e.what());
		os_notify(i18n::T("Failed to load state"), 5000, e.what());
		return StateLoadResult::Rejected;
	}
#ifdef USE_HIKARU
	if (settings.platform.isHikaru() && total_size > 256 * 1024 * 1024 + 64) {
		os_notify("Hikaru save state is too large", 5000);
		if (zipFile.rawFile() != nullptr) zipFile.Close();
		else delete f;
		return StateLoadResult::Rejected;
	}
#endif
	std::unique_ptr<void, decltype(&free)> data(malloc(total_size), &free);
	if (!data)
	{
		WARN_LOG(SAVESTATE, "Failed to load state - could not malloc %d bytes", total_size);
		os_notify(i18n::T("Failed to load state"), 5000, i18n::T("Not enough memory"));
		if (zipFile.rawFile() == nullptr)
			delete f;
		else
			zipFile.Close();
		return StateLoadResult::Rejected;
	}

	size_t read_size;
	if (zipFile.rawFile() != nullptr)
	{
		try {
			read_size = zipFile.Read(data.get(), total_size);
			zipFile.Close();
		} catch (const std::exception& e) {
			zipFile.Close();
			WARN_LOG(SAVESTATE, "Failed to decompress state %s: %s", filename.c_str(), e.what());
			os_notify(i18n::T("Failed to load state"), 5000, e.what());
			return StateLoadResult::Rejected;
		}
	}
	else
	{
		try {
			read_size = f->read(data.get(), 1, total_size);
		} catch (const std::exception& e) {
			delete f;
			WARN_LOG(SAVESTATE, "Failed to read state %s: %s", filename.c_str(), e.what());
			os_notify(i18n::T("Failed to load state"), 5000, e.what());
			return StateLoadResult::Rejected;
		}
		delete f;
	}
	if (read_size != total_size)
	{
		WARN_LOG(SAVESTATE, "Failed to load state - I/O error");
		os_notify(i18n::T("Failed to load state"), 5000, i18n::T("I/O error"));
		return StateLoadResult::Rejected;
	}

	return applyState(data.get(), total_size, filename);
}

void dc_loadstate(int index)
{
	(void)dc_loadstateResult(index);
}

StateLoadResult dc_loadstateResult(int index)
{
	return loadState(index, "");
}

bool dc_loadstateForPath(const std::string& statePath)
{
	return dc_loadstateForPathResult(statePath) == StateLoadResult::Loaded;
}

StateLoadResult dc_loadstateForPathResult(const std::string& statePath)
{
	return statePath.empty() ? StateLoadResult::Rejected : loadState(0, statePath);
}

time_t dc_getStateCreationDate(int index)
{
	thread_local std::string lastStateFile;
	thread_local time_t lastStateTime = 0;
	thread_local u64 lastGeneration = 0;
	const u64 generation = dc_getSavestateGeneration();
	std::string filename = hostfs::getSavestatePath(index, false);
	if (filename != lastStateFile || generation != lastGeneration)
	{
		lastStateTime = dc_getStateCreationDateForPath(filename);
		lastStateFile = std::move(filename);
		lastGeneration = generation;
	}
	return lastStateTime;
}

time_t dc_getStateCreationDateForPath(const std::string& filename)
{
	// Background library scans must not share the active slot's mutable cache.
	hostfs::File *f = hostfs::storage().openFile(filename, "rb");
	if (f == nullptr)
		return 0;
	SavestateHeader header;
	const bool validHeader = f->read(&header, sizeof(header), 1) == 1 && header.isValid();
	delete f;
	if (validHeader)
		return (time_t)header.creationDate;
	try {
		return hostfs::storage().getFileInfo(filename).updateTime;
	} catch (...) {
		return 0;
	}
}

SavestateInfo dc_getLatestStateForGame(const std::string& contentPath)
{
	if (contentPath.empty())
		return {};
	std::string fileName = contentPath;
	try {
		const hostfs::FileInfo info = hostfs::storage().getFileInfo(contentPath);
		if (!info.name.empty())
			fileName = info.name;
	} catch (const hostfs::StorageException&) {
		// Match the live loader's fallback for Naomi slave content.
	}
	return dc_getLatestStateForGame(contentPath, fileName, hostfs::getSavestateFolders());
}

SavestateInfo dc_getLatestStateForGame(const std::string& contentPath, const std::string& fileName,
		const hostfs::SavestateFolders& folders)
{
	SavestateInfo latest;
	if (contentPath.empty())
		return latest;
	const int autoSaveSlot = dc_getAutoSaveSlot();
	// Include every manual slot and the hidden autosave; never offer netplay or RAM states.
	for (int slot = 0; slot <= autoSaveSlot; ++slot)
	{
		const std::string path = hostfs::getSavestatePathForGame(contentPath, fileName, slot, folders);
		const time_t creationDate = path.empty() ? 0 : dc_getStateCreationDateForPath(path);
		// Autosave wins equal timestamps; otherwise keep the lowest numbered slot.
		if (creationDate > latest.creationDate
				|| (creationDate != 0 && creationDate == latest.creationDate && slot == autoSaveSlot))
			latest = { path, creationDate };
	}
	return latest;
}

void dc_getStateScreenshot(int index, std::vector<u8>& pngData)
{
	std::string filename = hostfs::getSavestatePath(index, false);
	dc_getStateScreenshotForPath(filename, pngData);
}

void dc_getStateScreenshotForPath(const std::string& filename, std::vector<u8>& pngData)
{
	static constexpr u32 MAX_SAVESTATE_SCREENSHOT_SIZE = 64 * 1024 * 1024;
	pngData.clear();
	hostfs::File *f = hostfs::storage().openFile(filename, "rb");
	if (f == nullptr)
		return;
	SavestateHeader header;
	const s64 fileSize = f->size();
	if (f->read(&header, sizeof(header), 1) == 1 && header.isValid()
			&& header.pngSize >= 8 && header.pngSize <= MAX_SAVESTATE_SCREENSHOT_SIZE
			&& fileSize >= (s64)sizeof(header) + header.pngSize)
	{
		pngData.resize(header.pngSize);
		if (f->read(pngData.data(), 1, pngData.size()) != pngData.size())
			pngData.clear();
		else if (memcmp(pngData.data(), "\x89PNG\r\n\x1a\n", 8) != 0)
			pngData.clear();
	}
	delete f;
}

int dc_getAutoSaveSlot()
{
	return NUM_SAVE_SLOTS;
}

#endif
