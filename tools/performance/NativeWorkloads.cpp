// Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
// Each workload runs in a fresh process. Use the overlay against both builds.
#include "gtest/gtest.h"
#include "types.h"
#include "cfg/option.h"
#include "emulator.h"
#include "hw/mem/addrspace.h"
#include "hw/sh4/sh4_sched.h"
#include "hw/sh4/sh4_mem.h"
#include "hw/pvr/pvr_mem.h"
#include "input/gamepad_device.h"
#include "input/gamepad.h"
#include "hw/pvr/Renderer_if.h"
#include "imgread/common.h"
#include "oslib/oslib.h"
#include "serialize.h"
#include "stdclass.h"
#include "ui/gui.h"
#include "util/rewind_buffer.h"
#include "audio/audiostream.h"
#include "hw/aica/aica_if.h"
#include "hw/aica/sgc_if.h"
#include "ui/imgui_driver.h"
#include "ui/gui_menu.h"
#include "rewind.h"
#include <thread>
#include <algorithm>
#include <array>
#include <unordered_map>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <ctime>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <zlib.h>
#include <sys/resource.h>

extern Renderer* rend_norend();
namespace
{
namespace fs = std::filesystem;
const char* env(const char* key, const char* fallback = "")
{
	const auto value = std::getenv(key);
	return value ? value : fallback;
}
using Clock = std::chrono::steady_clock;
struct Meter
{
	double seconds = 0, cpu = 0;
	Clock::time_point begin;
	std::clock_t start;
	void resume()
	{
		start = std::clock();
		begin = Clock::now();
	}
	void pause()
	{
		seconds += std::chrono::duration<double>(Clock::now() - begin).count();
		cpu += double(std::clock() - start) / CLOCKS_PER_SEC;
	}
	void print(const char* name, long count, long bytes, long check = 0) const
	{
		rusage usage{};
		getrusage(RUSAGE_SELF, &usage);
#if defined(__linux__)
		usage.ru_maxrss *= 1024;
#endif
		printf("MEASURE %s %ld %.9f %.9f %ld %ld %ld\n", name, count, seconds, cpu, bytes, check, usage.ru_maxrss);
		fflush(stdout);
	}
};

class DigestAudio final : public AudioBackend
{
public:
	DigestAudio() : AudioBackend("digest", "PCM checksum") {}
	bool init() override { return true; }
	u32 push(const void* data, u32 frames, bool) override
	{
		checksum = crc32(checksum, static_cast<const Bytef*>(data), 4 * frames);
		samples += frames;
		return 1;
	}
	uLong checksum = 0;
	unsigned samples = 0;
};

uLong digest(RamRegion& region)
{
	return crc32(0, &region[0], region.getSize());
}

void roundTrip(int slot, const char* name)
{
	// All writable storage belongs to this isolated run. Mutate guest RAM
	// between calls to guard against accidentally measuring a no-op.
	const auto memory = digest(mem_b), video = digest(vram), sound = digest(aica::aica_ram);
	const auto ticks = sh4_sched_now64();
	const auto path = hostfs::getSavestatePath(slot, true);
	ASSERT_FALSE(fs::exists(path));
	Meter save, load;
	save.resume();
	const bool saved = dc_savestate(slot);
	save.pause();
	ASSERT_TRUE(saved);
	mem_b[0x1000] ^= 0x80;
	load.resume();
	const auto result = dc_loadstateResult(slot);
	load.pause();
	ASSERT_EQ(result, StateLoadResult::Loaded);
	ASSERT_EQ(ticks, sh4_sched_now64());
	ASSERT_EQ(memory, digest(mem_b));
	ASSERT_EQ(video, digest(vram));
	ASSERT_EQ(sound, digest(aica::aica_ram));
	const long written = fs::exists(path) ? fs::file_size(path) : 0;
	if (slot >= 0) ASSERT_GT(written, 0);
	save.print((std::string(name) + "_save").c_str(), 1, written, memory);
	load.print((std::string(name) + "_load").c_str(), 1, written, memory);
}

TEST(Workload, Guest)
{
	const auto game = env("HC_GAME");
	const fs::path root = env("HC_HOME");
	ASSERT_NE(*game, 0);
	ASSERT_FALSE(root.empty());
	ASSERT_TRUE(fs::create_directories(root / "data"));
	set_user_config_dir(root.string());
	set_user_data_dir((root / "data").string());
	os_InstallFaultHandler();
	ASSERT_TRUE(addrspace::reserve());
	emu.loadGame(game);
	ASSERT_TRUE(settings.platform.isConsole());
	config::ThreadedRendering = false;
	static DigestAudio audio;
	config::AudioBackend = "digest";
	config::VSync = false;
	gui_state = GuiState::Closed;
	renderer = rend_norend();
	ASSERT_TRUE(rend_init_renderer());
	if (*env("HC_STATE"))
		ASSERT_EQ(StateLoadResult::Loaded, dc_loadstateForPathResult(env("HC_STATE")));
	const std::string saving = env("HC_SAVING");
	if (saving == "ram")
		roundTrip(-2, "ram");
	else if (saving == "disk")
		roundTrip(3, "disk");
	const bool live = *env("HC_LIVE_REWIND");
	const bool input = *env("HC_INPUT");
	config::RewindEnable = live;
	config::RewindInterval = 250;
	config::RewindDuration = 30;
	config::RewindCompression = 0;
	rewind_state::poll();
	emu.start();
	ASSERT_TRUE(emu.running());
	const int warmup = std::atoi(env("HC_WARMUP", "300"));
	const int frames = std::atoi(env("HC_FRAMES", "600"));
	const int every = std::atoi(env("HC_CAPTURE", "0"));
	unsigned vblanks = 0;
	EventManager::listen(Event::VBlank, [](Event, void* context) { ++*static_cast<unsigned*>(context); }, &vblanks);
	printf("IDENTITY %s %s dynarec=%d\n", settings.content.gameId.c_str(), settings.content.title.c_str(),
		   int(config::DynarecEnabled.get()));
	fflush(stdout);
	for (int i = 0; i < warmup; ++i)
		emu.run();
	printf("WARMED %u %u\n", vblanks, FrameCount);
	fflush(stdout);
	audio.samples = 0;
	audio.checksum = 0;
	const auto startTime = sh4_sched_now64();
	const unsigned startFrames = FrameCount, startVblanks = vblanks;
	Meter run, capture;
	std::vector<u8> state;
	int count = 0;
	run.resume();
	for (int i = 0; i < frames; ++i)
	{
		if (input)
		{
			// Repeat a deterministic input sequence on the first virtual pad.
			u32 buttons = 0;
			if (i < 5)
				buttons |= DC_BTN_START;
			if (i % 24 < 6)
				buttons |= DC_BTN_A;
			if (i % 90 < 12)
				buttons |= DC_BTN_B;
			if (i % 240 < 120)
				buttons |= DC_DPAD_RIGHT;
			kcode[0] = ~buttons;
		}
		if (live)
		{
			rewind_state::poll();
			ASSERT_TRUE(emu.render());
		}
		else
			emu.run();
		if (every && i % every == 0)
		{
			run.pause();
			if (state.empty())
				state.resize(40 * 1024 * 1024);
			capture.resume();
			Serializer ser(state.data(), state.size());
			dc_serialize(ser);
			capture.pause();
			std::ofstream out(root / ("frame-" + std::to_string(count++) + ".bin"), std::ios::binary);
			out.write(reinterpret_cast<const char*>(state.data()), ser.size());
			out.close();
			ASSERT_TRUE(out.good());
			run.resume();
		}
	}
	run.pause();
	run.print("guest", frames, sh4_sched_now64() - startTime, FrameCount - startFrames);
	if (count)
		capture.print("serialize", count, 0);
	printf("VBLANKS %u PCM %u %lu\n", vblanks - startVblanks, audio.samples, audio.checksum);
	printf("MEMORY %lu %lu %lu\n", digest(mem_b), digest(vram), digest(aica::aica_ram));
	fflush(stdout);
	ASSERT_GT(audio.samples, 0U);
	if (live)
	{
		const auto ticks = sh4_sched_now64();
		printf("HISTORY %zu %zu\n", rewind_state::snapshotCount(), rewind_state::memoryUsed());
		// Keep the timed checkpoint count separate from waiting for a
		// compression job that is still running on a slower machine.
		const auto deadline = Clock::now() + std::chrono::seconds(5);
		while (!rewind_state::canStep() && Clock::now() < deadline)
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
			rewind_state::poll();
		}
		ASSERT_TRUE(rewind_state::canStep());
		rewind_state::requestStep();
		ASSERT_EQ(rewind_state::FrameAction::Restore, rewind_state::beforeFrame());
		ASSERT_LT(sh4_sched_now64(), ticks);
		ASSERT_TRUE(emu.render());
		rewind_state::invalidateStorageWrite();
		rewind_state::poll();
		ASSERT_EQ(rewind_state::snapshotCount(), 0u);
	}
	emu.stop();
	emu.unloadGame(false);
	rend_term_renderer();
	emu.term();
	os_UninstallFaultHandler();
}

struct FileCounts
{
	long reads = 0, seeks = 0;
};
class CountedFile final : public hostfs::StdFile
{
	std::unique_ptr<hostfs::File> source;
	FileCounts& counts;

public:
	CountedFile(hostfs::File* source, FileCounts& counts) : StdFile(nullptr), source(source), counts(counts) {}
	size_t read(void* buffer, size_t size, size_t count) override
	{
		++counts.reads;
		return source->read(buffer, size, count);
	}
	int seek(s64 offset, int whence) override
	{
		++counts.seeks;
		return source->seek(offset, whence);
	}
};

TEST(Workload, Disc)
{
	const unsigned base = std::atoi(env("HC_BASE", "45150"));
	const unsigned sectors = std::atoi(env("HC_SECTORS", "32768"));
	const int loops = std::atoi(env("HC_LOOPS", "4"));
	std::unique_ptr<Disc> disc;
	if (*env("HC_RAW"))
	{
		disc = std::make_unique<Disc>();
		auto *source = hostfs::storage().openFile(env("HC_RAW"), "rb");
		ASSERT_NE(nullptr, source);
		Track track;
		track.StartFAD = base;
		track.EndFAD = base + sectors - 1;
		track.file = new RawTrackFile(source, 0, base, 2352);
		disc->tracks.push_back(track);
		disc->LeadOut.StartFAD = base + sectors;
	}
	else
		disc.reset(OpenDisc(env("HC_GAME")));
	ASSERT_TRUE(disc);
	FileCounts counts;
	if (*env("HC_COUNT_IO"))
		for (auto& track : disc->tracks)
			if (auto raw = dynamic_cast<RawTrackFile*>(track.file))
				raw->file = new CountedFile(raw->file, counts);
	std::vector<u8> data(size_t(sectors) * 2048);
	for (unsigned group : {1u, 32u, 1024u})
	{
		counts = {};
		Meter meter;
		for (int pass = 0; pass < loops; ++pass)
		{
			meter.resume();
			for (unsigned i = 0; i < sectors; i += group)
			{
				bool error;
				const auto n = std::min(group, sectors - i);
				const auto read =
					disc->ReadSectors(base + i, n, data.data() + size_t(i) * 2048, 2048, true, nullptr, &error);
				if (error || read != n)
					FAIL() << "Read error at " << i;
			}
			meter.pause();
		}
		if (*env("HC_COUNT_IO"))
			printf("IO %u %ld %ld\n", group, counts.reads, counts.seeks);
		meter.print(("disc" + std::to_string(group)).c_str(), loops * sectors, data.size() * loops,
					crc32(0, data.data(), data.size()));
	}
}
std::vector<u8> readFrame(const fs::path& path)
{
	std::ifstream in(path, std::ios::binary | std::ios::ate);
	if (!in)
		throw std::runtime_error("No frame");
	std::vector<u8> raw(in.tellg());
	in.seekg(0);
	in.read(reinterpret_cast<char*>(raw.data()), raw.size());
	if (!in)
		throw std::runtime_error("Read frame");
	return raw;
}
TEST(Workload, Rewind)
{
	const fs::path root = env("HC_SNAPSHOTS");
	const int count = std::atoi(env("HC_COUNT", "24"));
	const int level = std::atoi(env("HC_LEVEL", "1"));
	const auto frame = [&](int i) { return readFrame(root / ("frame-" + std::to_string(i) + ".bin")); };
	RewindBuffer buffer;
	buffer.configure(2048u * 1024 * 1024, count, level);
	Meter push, pop;
	uLong checksum = 0;
	for (int i = 0; i < count; ++i)
	{
		const auto data = frame(i);
		checksum = crc32(checksum, data.data(), data.size());
		push.resume();
		bool ok = buffer.push(data.data(), data.size(), i);
		push.pause();
		ASSERT_TRUE(ok);
	}
	ASSERT_EQ(buffer.size(), count);
	push.print("rewind_push", count, buffer.memoryUsed(), checksum);
	std::vector<u8> raw;
	for (int i = count - 1; i >= 0; --i)
	{
		pop.resume();
		bool ok = buffer.pop(raw, i + 1);
		pop.pause();
		ASSERT_TRUE(ok);
		ASSERT_TRUE(raw == frame(i)) << "Bad snapshot #" << i;
	}
	pop.print("rewind_pop", count, buffer.memoryUsed(), checksum);
}

class TransferCounter final : public ImGuiDriver
{
	std::unordered_map<std::string, ImTextureID> textures;

public:
	TransferCounter() : ImGuiDriver(false) {}
	void newFrame() override {}
	void renderDrawData(ImDrawData*, bool) override {}
	void present() override {}
	ImTextureID getTexture(const std::string& name) override
	{
		const auto entry = textures.find(name);
		return entry == textures.end() ? ImTextureID{} : entry->second;
	}
	ImTextureID updateTexture(const std::string& name, const u8*, int width, int height, bool) override
	{
		bytes += width * height * 4;
		return textures[name] = ++uploads;
	}
	void deleteTexture(const std::string& name) override { textures.erase(name); }
	long uploads = 0, bytes = 0;
};

TEST(Workload, Slots)
{
	ASSERT_NE(*env("HC_SAVES"), 0);
	set_user_data_dir(env("HC_SAVES"));
	settings.content.fileName = env("HC_TITLE", "disc.gdi");
	settings.content.path = (fs::path(env("HC_SAVES")) / settings.content.fileName).string();
	settings.display.uiScale = 1.f;
	ImGui::CreateContext();
	auto& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.DisplaySize = ImVec2(800, 600);
	io.DeltaTime = 1.f / 60;
	int w, h;
	unsigned char* pixels;
	io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
	auto* driver = new TransferCounter();
	imguiDriver.reset(driver);
	const auto draw = []
	{
		ImGui::NewFrame();
		ImGui::SetNextWindowSize(ImVec2(650, 550));
		ImGui::Begin("Save State");
		render_save_state_slots(true);
		ImGui::End();
		ImGui::Render();
		return ImGui::GetDrawData()->TotalVtxCount;
	};
	Meter cold, repeat;
	cold.resume();
	draw();
	cold.pause();
	cold.print("slots_cold", 1, driver->bytes, driver->uploads);
	const int frames = std::atoi(env("HC_FRAMES", "600"));
	long vertices = 0;
	repeat.resume();
	for (int i = 0; i < frames; ++i)
		vertices += draw();
	repeat.pause();
	repeat.print("slots_warm", frames, driver->bytes, vertices);
	ASSERT_GT(vertices, 0);
	imguiDriver.reset();
	ImGui::DestroyContext();
}

TEST(Workload, Scheduler)
{
	const fs::path root = env("HC_HOME");
	ASSERT_FALSE(root.empty());
	ASSERT_TRUE(fs::create_directories(root / "data"));
	set_user_config_dir(root.string());
	set_user_data_dir((root / "data").string());
	ASSERT_TRUE(addrspace::reserve());
	emu.init();
	emu.dc_reset(true);
	// Keep the real registration table, replacing active devices with
	// deterministic recurring callbacks at audio and display rates.
	sh4_sched_reset(true);
	struct Trace
	{
		unsigned count = 0, checksum = 0;
	} trace;
	std::vector<int> ids;
	for (int interval : {4535, 12711, 3333333})
	{
		const int id = sh4_sched_register(interval, [](int interval, int cycles, int jitter, void* ptr) {
			auto& trace = *static_cast<Trace*>(ptr);
			++trace.count;
			trace.checksum = trace.checksum * 33u + cycles + jitter * 65537u + interval;
			return interval;
		}, &trace);
		ids.push_back(id);
		sh4_sched_request(id, interval);
	}
	const int slices = 10000000;
	Meter run;
	run.resume();
	for (int i = 0; i < slices; ++i)
	{
		Sh4cntx.sh4_sched_next -= SH4_TIMESLICE;
		if (Sh4cntx.sh4_sched_next < 0)
			sh4_sched_tick(SH4_TIMESLICE);
	}
	run.pause();
	run.print("scheduler", slices, trace.count, trace.checksum);
	ASSERT_EQ(sh4_sched_now64(), u64(slices) * SH4_TIMESLICE);
	for (auto it = ids.rbegin(); it != ids.rend(); ++it)
		sh4_sched_unregister(*it);
	emu.term();
}

TEST(Workload, Mixer)
{
	const fs::path root = env("HC_HOME");
	ASSERT_FALSE(root.empty());
	ASSERT_TRUE(fs::create_directories(root / "data"));
	set_user_config_dir(root.string());
	set_user_data_dir((root / "data").string());
	ASSERT_TRUE(addrspace::reserve());
	emu.init();
	emu.dc_reset(true);
	config::DSPEnabled = false;
	for (int i = 0; i < 256; ++i)
		aica::aica_ram[4096 + i] = static_cast<u8>(i * 7 + 31);
	aica::writeAicaReg<u16>(0x2800, 15);
	int active = 0;
	using Stereo = std::array<s16, 2>;
	std::vector<Stereo> samples(441000);
	for (int n : {0, 1, 8, 32, 64})
	{
		while (active < n)
		{
			const u32 base = active++ * 128;
			for (auto reg : {std::pair{4, 0x1000}, {12, 128}, {16, 31}, {36, 0xf00}, {40, 0x20}, {0, 0xc200}})
				aica::writeAicaReg<u16>(base + reg.first, reg.second);
		}
		Meter meter;
		meter.resume();
		for (auto& sample : samples)
			aica::sgc::boardSample(sample[0], sample[1]);
		meter.pause();
		meter.print(("voices" + std::to_string(n)).c_str(), samples.size(), 0,
					crc32(0, reinterpret_cast<const Bytef*>(samples.data()), samples.size() * sizeof(Stereo)));
		if (n)
			ASSERT_TRUE(std::any_of(samples.begin(), samples.end(), [](auto s) { return s[0] || s[1]; }));
	}
	emu.term();
}
} // namespace
