// SPDX-License-Identifier: GPL-2.0-or-later
#include "host_store.h"
#include "hw/maple/maple_cfg.h"
#include "hw/maple/maple_devs.h"
#include "oslib/storage.h"
#include "ui/save_transfer.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <system_error>

// This is the frontend's actual live-state flag, not the configured slot names.
extern bool game_started;
namespace vmu_editor
{
namespace fs=std::filesystem;
using detail::require;
bool nativeWritePath(const std::string& p)
{
#if defined(__SWITCH__) || defined(NINTENDO_SWITCH)
	(void)p; return false; // The host backend lacks a reliable no-replace publish here.
#else
	return !p.empty() && p.find("://")==std::string::npos && p.compare(0,8,"content:")!=0
		&& !hostfs::customStorage().isKnownPath(p) && !hostfs::customStorage().isKnownPathForWrite(p);
#endif
}
namespace {
void safeTarget(const std::string& p)
{
	require(nativeWritePath(p),"This provider is read-only in the save editor. Choose an ordinary filesystem folder.");
	std::error_code ec;
	const auto path=fs::u8path(p);
	const auto st=fs::symlink_status(path,ec);
	if(st.type()==fs::file_type::not_found && (!ec || ec==std::errc::no_such_file_or_directory)) return;
	require(!ec && fs::is_regular_file(st),"Destination is not a regular local file (links are not edited).");
	const auto links=fs::hard_link_count(path,ec);
	require(!ec && links==1,"Destination has multiple links or its link count could not be verified.");
}
Bytes readBounded(const std::string& p,std::size_t limit)
{
	// Never open an ordinary OS device or FIFO as an image/package, even through a link.
	if(!hostfs::customStorage().isKnownPath(p)) {
		std::error_code ec;
		require(fs::is_regular_file(fs::u8path(p),ec) && !ec,"The selected path is not a regular file.");
	}
	std::unique_ptr<hostfs::File> f(hostfs::storage().openFile(p,"rb"));
	require(f!=nullptr,"Cannot open the selected file for reading.");
	Bytes out;
	std::array<Byte,4096> buf;
	while(out.size()<=limit) {
		const std::size_t ask=std::min(buf.size(),limit-out.size()+1);
		const auto n=f->read(buf.data(),1,ask);
		require(!f->error() && n<=ask,"Failed to read the full file.");
		if(!n) { require(f->eof(),"Unexpected end of storage read."); break; }
		require(n<=limit-out.size(),"File exceeds the format size limit.");
		out.insert(out.end(),buf.begin(),buf.begin()+n);
	}
	require(f->close(),"Failed to close the input file."); return out;
}
class NativeStage final:public Stage {
	std::string target;
	hostfs::AtomicFile file;
public:
	NativeStage(const std::string& p,const Bytes& bytes):target(p),file(hostfs::storage(),p) {
		std::unique_ptr<hostfs::File> f(file.takeFile());
		require(bool(f),"Cannot create a sibling staging file; nothing has been replaced.");
		require(f->write(bytes.data(),1,bytes.size())==bytes.size() && !f->error() && f->flush() && f->close(),
			"Could not finish writing the staging file.");
		require(readBounded(file.temporaryPath(),bytes.size())==bytes,"Staged bytes failed verification.");
	}
	void publish(bool replace) override {
		safeTarget(target);
		require(replace?file.publish():file.publishNew(),"Atomic publish failed. The destination may have changed or the filesystem is unsupported.");
	}
};
class NativeStore final:public Store {
public:
	bool busy() override {
		if(game_started || save_transfer::cardIOPending()) return true;
		std::array<u8,MAPLE_PORTS*MAPLE_DEVS_PER_PORT> dev{};
		mcfg_GetDeviceTypes(dev.data());
		return std::find(dev.begin(),dev.end(),static_cast<u8>(MDT_SegaVMU))!=dev.end();
	}
	bool exists(const std::string& p) override { return hostfs::storage().exists(p); }
	bool same(const std::string& a,const std::string& b) override {
		if(a==b) return true;
		if(!nativeWritePath(a)||!nativeWritePath(b)) return false;
		std::error_code ec;
		return fs::equivalent(fs::u8path(a),fs::u8path(b),ec) && !ec;
	}
	Bytes read(const std::string& p,std::size_t limit) override {return readBounded(p,limit);}
	std::unique_ptr<Stage> stage(const std::string& p,const Bytes& bytes) override {
		safeTarget(p); return std::make_unique<NativeStage>(p,bytes);
	}
	bool remove(const std::string& p) override {safeTarget(p);return hostfs::storage().removeFile(p);}
};
}
Store& hostStore() {static NativeStore instance;return instance;}
} // namespace vmu_editor
