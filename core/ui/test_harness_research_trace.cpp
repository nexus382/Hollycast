// Portions Copyright 2026 The Hollycast Authors
#include "test_harness_research_trace.h"
#include "hw/pvr/pvr_regs.h"
#include "hw/sh4/modules/mmu.h"
#include "hw/sh4/sh4_mem.h"
#include "hw/sh4/sh4_sched.h"

#include <cstring>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace test_harness::research {

std::atomic<bool> watchArmed { false };
std::atomic<bool> frameArmed { false };

namespace {
std::mutex traceMutex;
u64 generation;

struct StoreHit
{
	u32 pc = 0, address = 0, width = 0;
	u64 cycle = 0;
	std::array<u8, 8> before {}, after {};
};

struct Watch
{
	u32 address = 0, length = 0;
	bool mmuInterrupted = false;
	StoreHit hit;
} watch;

enum class EventKind { Start, Complete, Selection, VBlankStart, Refresh };

struct FrameEvent
{
	EventKind kind;
	u64 cycle;
	u32 renderId = 0, supersededId = 0;
	u32 first = 0, second = 0;
	u32 field = 0, readSize = 0, readControl = 0;
	int jitter = 0;
	bool hasContext = false, rtt = false;
	bool interlaced = false, enabled = false, blank = false;
};

struct FrameTrace
{
	std::vector<FrameEvent> events;
	unsigned limit = 0;
	u32 nextId = 0, pendingId = 0;
} frame;

// Called with traceMutex held. Reaching the caller's limit closes collection
// immediately, including when a game repeatedly rewrites a scanout register.
void append(const FrameEvent& event)
{
	frame.events.push_back(event);
	if (frame.events.size() == frame.limit)
		frameArmed.store(false, std::memory_order_relaxed);
}

std::string hexBytes(const std::array<u8, 8>& bytes, u32 count)
{
	static constexpr char hex[] = "0123456789ABCDEF";
	std::string result;
	for (u32 i = 0; i < count; ++i)
	{
		result += hex[bytes[i] >> 4];
		result += hex[bytes[i] & 15];
	}
	return result;
}

Json frameResult(const FrameTrace& capture)
{
	Json events = Json::array();
	std::unordered_map<u32, u32> completed;
	const FrameEvent *pending = nullptr;
	for (const FrameEvent& entry : capture.events)
	{
		Json item = {{"seq", events.size() + 1}, {"guest_cycle", entry.cycle}};
		switch (entry.kind)
		{
		case EventKind::Start:
			item.update(Json{{"event", "render_start"}, {"render_id", entry.renderId},
				{"write_sof1", entry.first}, {"write_sof2", entry.second}, {"rtt", entry.rtt},
				{"has_context", entry.hasContext}});
			if (entry.supersededId)
				item["supersedes_render_id"] = entry.supersededId;
			pending = &entry;
			if (entry.hasContext && !entry.rtt)
				completed.erase(entry.first & 0x00fffffc);
			break;
		case EventKind::Complete:
			item.update(Json{{"event", "modeled_render_complete"}, {"scheduler_jitter_cycles", entry.jitter}});
			if (entry.renderId)
				item["render_id"] = entry.renderId;
			if (pending != nullptr && pending->renderId == entry.renderId && pending->hasContext && !pending->rtt)
				completed[pending->first & 0x00fffffc] = entry.renderId;
			pending = nullptr;
			break;
		case EventKind::Selection:
			item.update(Json{{"event", "framebuffer_select"}, {"register", entry.field ? "FB_R_SOF2" : "FB_R_SOF1"},
				{"old_address", entry.first}, {"new_address", entry.second}, {"changed", entry.first != entry.second}});
			break;
		case EventKind::VBlankStart:
		case EventKind::Refresh:
		{
			const u32 address = entry.interlaced && entry.field != 0 ? entry.second : entry.first;
			item.update(Json{{"event", entry.kind == EventKind::Refresh ? "display_refresh" : "vblank_start"},
				{"read_sof1", entry.first}, {"read_sof2", entry.second},
				{"read_control", entry.readControl}, {"read_size", entry.readSize}, {"field", entry.field},
				{"interlace", entry.interlaced}, {"field_address", address}, {"enabled", entry.enabled}, {"blank", entry.blank}});
			// The guest selected this field at refresh. Address reuse, direct
			// framebuffer writes and line-interleaved fields limit attribution.
			const auto match = completed.find(address);
			if (entry.kind == EventKind::Refresh && entry.enabled && !entry.blank && match != completed.end())
				item["address_matched_render_id"] = match->second;
			break;
		}
		}
		events.push_back(std::move(item));
	}
	return {{"clock", "SH-4 guest scheduler cycles"}, {"refresh_boundary", "SPG scanline 0"},
		{"limit", capture.limit}, {"limit_reached", capture.events.size() == capture.limit},
		{"events", std::move(events)}};
}
} // namespace

PendingStore beginStore(u32 address, u32 width)
{
	PendingStore pending;
	std::lock_guard<std::mutex> lock(traceMutex);
	if (!watchArmed.load(std::memory_order_relaxed))
		return pending;
	// Guest virtual addresses and cache contents require different observation
	// points. Never probe a guest address with a potentially side-effecting read.
	if (mmu_enabled())
	{
		watch.mmuInterrupted = true;
		watchArmed.store(false, std::memory_order_relaxed);
		return pending;
	}
	const u32 offset = address & RAM_MASK;
	const u32 start = watch.address & RAM_MASK;
	if (offset >= start + watch.length || offset + width <= start)
		return pending;
	pending.ram = GetMemPtr(address, width);
	if (pending.ram != nullptr)
	{
		pending.generation = generation;
		std::memcpy(pending.before.data(), pending.ram, width);
	}
	return pending;
}

void finishStore(const PendingStore& pending, u32 pc, u32 address, u32 width)
{
	std::lock_guard<std::mutex> lock(traceMutex);
	if (pending.generation != generation || !watchArmed.load(std::memory_order_relaxed))
		return;
	watch.hit = {pc, address, width, sh4_sched_now64(), pending.before, {}};
	std::memcpy(watch.hit.after.data(), pending.ram, width);
	watchArmed.store(false, std::memory_order_relaxed);
}

void renderStart(bool hasContext)
{
	std::lock_guard<std::mutex> lock(traceMutex);
	if (!frameArmed.load(std::memory_order_relaxed))
		return;
	FrameEvent event {EventKind::Start, sh4_sched_now64()};
	event.first = FB_W_SOF1;
	event.second = FB_W_SOF2;
	event.rtt = (event.first & 0x01000000) != 0;
	event.hasContext = hasContext;
	event.renderId = ++frame.nextId;
	// The SPG has a single reschedulable render-done slot.
	event.supersededId = frame.pendingId;
	frame.pendingId = event.renderId;
	append(event);
}

void renderComplete(int jitter)
{
	std::lock_guard<std::mutex> lock(traceMutex);
	if (!frameArmed.load(std::memory_order_relaxed))
		return;
	FrameEvent event {EventKind::Complete, sh4_sched_now64()};
	event.renderId = frame.pendingId;
	event.jitter = jitter;
	frame.pendingId = 0;
	append(event);
}

void selectFramebuffer(bool secondField, u32 oldAddress, u32 newAddress)
{
	std::lock_guard<std::mutex> lock(traceMutex);
	if (!frameArmed.load(std::memory_order_relaxed))
		return;
	FrameEvent event {EventKind::Selection, sh4_sched_now64()};
	event.field = secondField ? 1 : 0;
	event.first = oldAddress;
	event.second = newAddress;
	append(event);
}

void displayBoundary(DisplayBoundary boundary)
{
	std::lock_guard<std::mutex> lock(traceMutex);
	if (!frameArmed.load(std::memory_order_relaxed))
		return;
	FrameEvent event {boundary == DisplayBoundary::Refresh ? EventKind::Refresh : EventKind::VBlankStart, sh4_sched_now64()};
	event.first = FB_R_SOF1;
	event.second = FB_R_SOF2;
	event.readControl = FB_R_CTRL.full;
	event.readSize = FB_R_SIZE.full;
	event.field = SPG_STATUS.fieldnum;
	event.interlaced = SPG_CONTROL.interlace;
	event.enabled = FB_R_CTRL.fb_enable;
	event.blank = VO_CONTROL.blank_video;
	append(event);
}

void cancelTraces()
{
	std::lock_guard<std::mutex> lock(traceMutex);
	watchArmed.store(false, std::memory_order_relaxed);
	frameArmed.store(false, std::memory_order_relaxed);
	watch = {};
	frame = {};
	++generation;
}

Json traceCommand(const Json& args)
{
	const auto action = args.at("action").get<std::string>();
	if (action == "trace_cancel")
	{
		fields(args, {"action"});
		cancelTraces();
		return {{"cancelled", true}};
	}
	std::unique_lock<std::mutex> lock(traceMutex);
	if (action == "watch_start")
	{
		fields(args, {"action", "address", "length"});
		const u32 address = integer(args.at("address"), 0, UINT32_MAX);
		const u32 length = integer(args.at("length"), 1, 256);
#ifdef STRICT_MODE
		throw std::runtime_error("Cached interpreter RAM stores are unsupported");
#endif
		require(!watch.length, "Read or cancel the previous writer watch first");
		require(GetMemPtr(address, length) != nullptr, "Watch must fit in guest main RAM");
		watch = {};
		watch.address = address;
		watch.length = length;
		++generation;
		watchArmed.store(true, std::memory_order_relaxed);
		return {{"armed", true}, {"address", address}, {"length", length}};
	}
	if (action == "watch_result")
	{
		fields(args, {"action"});
		require(watch.length != 0, "No writer watch");
		watchArmed.store(false, std::memory_order_relaxed);
		const auto saved = watch;
		watch = {};
		const StoreHit& hit = saved.hit;
		Json result = {{"address", saved.address}, {"length", saved.length},
			{"coverage", "direct main-RAM scalar SH-4 interpreter stores"},
			{"unsupported", {"DMA", "device writes", "store queues", "cached or translated writes", "dynarec"}},
			{"status", hit.width ? "hit" : (saved.mmuInterrupted ? "mmu_unsupported" : "no_hit")}};
		if (hit.width)
			result["hit"] = {{"pc", hit.pc}, {"address", hit.address}, {"width", hit.width},
				{"guest_cycle", hit.cycle}, {"old_bytes", hexBytes(hit.before, hit.width)},
				{"new_bytes", hexBytes(hit.after, hit.width)}};
		return result;
	}
	if (action == "frame_start")
	{
		fields(args, {"action", "limit"});
		const unsigned limit = args.contains("limit") ? integer(args.at("limit"), 1, 512) : 128;
		require(frame.limit == 0, "Read or cancel the previous frame trace first");
		frame.events.reserve(limit);
		frame.limit = limit;
		frameArmed.store(true, std::memory_order_relaxed);
		return {{"armed", true}, {"limit", limit}};
	}
	if (action == "frame_result")
	{
		fields(args, {"action"});
		require(frame.limit != 0, "No frame trace");
		frameArmed.store(false, std::memory_order_relaxed);
		const FrameTrace saved = std::move(frame);
		frame = {};
		lock.unlock();
		return frameResult(saved);
	}
	throw std::runtime_error("Unknown trace action");
}

} // namespace test_harness::research
