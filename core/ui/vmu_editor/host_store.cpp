// SPDX-License-Identifier: GPL-2.0-or-later
#include "host_store.h"
#include "hw/maple/maple_cfg.h"
#include "hw/maple/maple_devs.h"
#include "oslib/storage.h"
#include "ui/save_transfer.h"
#include "ui/save_transfer_bundle.h"
#include "ui/settings.h"

#if !defined(_WIN32) && !defined(__SWITCH__) && !defined(NINTENDO_SWITCH)
#include <fcntl.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <filesystem>
#include <system_error>

namespace vmu_editor
{
namespace fs = std::filesystem;
using detail::require;

namespace
{
std::string asciiLower(std::string name)
{
	for (char& c : name)
		if (c >= 'A' && c <= 'Z')
			c += 'a' - 'A';
	return name;
}
} // namespace

bool isCardName(const std::string& name)
{
	// Use the same system-file exclusions as Transfer Saves. The BIOS loader
	// also accepts dc_bios.bin as an alias for dc_boot.bin.
	return save_transfer::isVmuName(name) && asciiLower(name) != "dc_bios.bin";
}

std::string companionPath(const std::string& descriptor, const std::string& resource)
{
	auto& storage = hostfs::storage();
	auto parent = storage.getParentPath(descriptor);
	if (parent.empty())
		parent = ".";
	const auto wanted = asciiLower(resource + ".vms");
	std::string match;
	for (const auto& f : storage.listContent(parent)) {
		if (f.isDirectory || asciiLower(f.name) != wanted)
			continue;
		require(match.empty(), "More than one VMS candidate matches this VMI.");
		match = f.path;
	}
	require(!match.empty(), "Missing companion VMS in the descriptor's folder.");
	return match;
}

bool nativeWritePath(const std::string& p)
{
	return WritesSupported && !p.empty() && p.find("://") == std::string::npos &&
	       p.compare(0, 8, "content:") != 0 && !hostfs::customStorage().isKnownPath(p) &&
	       !hostfs::customStorage().isKnownPathForWrite(p);
}

namespace
{
// A closed, synced file can still lose its new name on power loss. Windows
// uses write-through moves in hostfs for both exclusive and replacing publishes.
void syncParent(const std::string& p)
{
#if !defined(_WIN32) && !defined(__SWITCH__) && !defined(NINTENDO_SWITCH)
	auto dir = fs::u8path(p).parent_path();
	if (dir.empty())
		dir = ".";
	int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd >= 0) {
		const bool synced = ::fsync(fd) == 0;
		if (::close(fd) == 0 && synced)
			return;
	}
	throw Error("File published but directory sync failed. Inspect before retrying: " + p);
#else
	(void)p;
#endif
}

void safeTarget(const std::string& p, bool creating)
{
	require(nativeWritePath(p),
	        "This provider is read-only in the save editor. Choose an ordinary filesystem folder.");
	std::error_code ec;
	const auto path = fs::u8path(p);
	const auto ext = asciiLower(path.extension().u8string());
	if (ext == ".bin" || ext == ".vmu")
		require(isCardName(path.filename().u8string()), "Reserved or invalid VMU filename.");
	if (creating && (ext == ".vms" || ext == ".vmi")) {
		// Match import's case-insensitive resource lookup, even on Linux.
		const auto wanted = asciiLower(path.filename().u8string());
		auto dir = path.parent_path();
		if (dir.empty())
			dir = ".";
		for (const auto& entry : fs::directory_iterator(dir))
			require(asciiLower(entry.path().filename().u8string()) != wanted,
			        "A VMI or VMS with this name already exists (ignoring case).");
	}
	const auto st = fs::symlink_status(path, ec);
	if (st.type() == fs::file_type::not_found && (!ec || ec == std::errc::no_such_file_or_directory))
		return;
	require(!ec && fs::is_regular_file(st), "Destination is not a regular local file (links are not edited).");
	require(hostfs::storage().getFileInfo(p).isWritable, "Destination is read-only.");
	const auto links = fs::hard_link_count(path, ec);
	require(!ec && links == 1, "Destination has multiple links or its link count could not be verified.");
}

Bytes readBounded(const std::string& p, std::size_t limit)
{
	// Never open an ordinary OS device or FIFO as an image/package, even through a link.
	if (!hostfs::customStorage().isKnownPath(p)) {
		std::error_code ec;
		require(fs::is_regular_file(fs::u8path(p), ec) && !ec, "The selected path is not a regular file.");
	}
	std::unique_ptr<hostfs::File> f(hostfs::storage().openFile(p, "rb"));
	require(f != nullptr, "Cannot open the selected file for reading.");
	Bytes out;
	std::array<Byte, 4096> buf;
	while (out.size() <= limit) {
		const std::size_t ask = std::min(buf.size(), limit - out.size() + 1);
		const auto n = f->read(buf.data(), 1, ask);
		require(!f->error() && n <= ask, "Failed to read the full file.");
		if (!n) {
			require(f->eof(), "Unexpected end of storage read.");
			break;
		}
		require(n <= limit - out.size(), "File exceeds the format size limit.");
		out.insert(out.end(), buf.begin(), buf.begin() + n);
	}
	require(f->close(), "Failed to close the input file.");
	return out;
}

class NativeStage final : public Stage
{
	std::string target;
	hostfs::AtomicFile file;

public:
	NativeStage(const std::string& p, const Bytes& bytes) : target(p), file(hostfs::storage(), p)
	{
		std::unique_ptr<hostfs::File> f(file.takeFile());
		require(bool(f), "Cannot create a sibling staging file; nothing has been replaced.");
		require(f->write(bytes.data(), 1, bytes.size()) == bytes.size() && !f->error() && f->syncToDisk() &&
		                f->close(),
		        "Could not write and sync the staging file. The original was kept.");
		require(readBounded(file.temporaryPath(), bytes.size()) == bytes, "Staged bytes failed verification.");
	}

	void publish(bool replace) override
	{
		safeTarget(target, !replace);
		require(replace ? file.publish() : file.publishNew(),
		        "Atomic publish failed. The destination may have changed or the filesystem is unsupported.");
		syncParent(target);
	}
};

class NativeStore final : public Store
{
public:
	bool busy() override
	{
		if (game_started || save_transfer::cardIOPending())
			return true;
		std::array<u8, MAPLE_PORTS * MAPLE_DEVS_PER_PORT> dev{};
		mcfg_GetDeviceTypes(dev.data());
		return std::find(dev.begin(), dev.end(), static_cast<u8>(MDT_SegaVMU)) != dev.end();
	}

	bool exists(const std::string& p) override { return hostfs::storage().exists(p); }

	bool same(const std::string& a, const std::string& b) override
	{
		if (a == b)
			return true;
		if (!nativeWritePath(a) || !nativeWritePath(b))
			return false;
		std::error_code ec;
		return fs::equivalent(fs::u8path(a), fs::u8path(b), ec) && !ec;
	}

	Bytes read(const std::string& p, std::size_t limit) override { return readBounded(p, limit); }

	std::unique_ptr<Stage> stage(const std::string& p, const Bytes& bytes) override
	{
		safeTarget(p, true);
		return std::make_unique<NativeStage>(p, bytes);
	}

	bool remove(const std::string& p) override
	{
		safeTarget(p, false);
		if (!hostfs::storage().removeFile(p))
			return false;
		syncParent(p);
		return true;
	}
};
} // namespace

Store& hostStore()
{
	static NativeStore instance;
	return instance;
}
} // namespace vmu_editor
