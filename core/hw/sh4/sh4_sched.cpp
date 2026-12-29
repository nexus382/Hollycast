// Portions Copyright 2026 The Hollycast Authors
#include "types.h"
#include "sh4_if.h"
#include "sh4_sched.h"
#include "serialize.h"
#include "hw/aica/aica_if.h"

#include <algorithm>
#include <vector>

//sh4 scheduler

/*

	register handler
	request callback at time

	single fire events only

	sh4_sched_register(id)
	sh4_sched_request(id, in_cycles)

	sh4_sched_now()

*/
struct sched_list
{
	sh4_sched_callback* cb;
	void *arg;
	int tag;
	int start;
	int end;
};

static u64 sh4_sched_ffb;
static std::vector<sched_list> sch_list;
static int sh4_sched_next_id = -1;

static u32 sh4_sched_now();

static u32 sh4_sched_remaining(const sched_list& sched, u32 reference)
{
	if (sched.end != -1)
		return sched.end - reference;
	else
		return -1;
}

int sh4_sched_register(int tag, sh4_sched_callback* ssc, void *arg)
{
	sched_list t{ ssc, arg, tag, -1, -1};
	for (sched_list& sched : sch_list)
		if (sched.cb == nullptr)
		{
			sched = t;
			return &sched - &sch_list[0];
		}

	sch_list.push_back(t);

	return sch_list.size() - 1;
}

void sh4_sched_unregister(int id)
{
	if (id == -1)
		return;
	verify(id < (int)sch_list.size());
	if (id == (int)sch_list.size() - 1)
		sch_list.resize(sch_list.size() - 1);
	else
	{
		sch_list[id].cb = nullptr;
		sch_list[id].end = -1;
	}
	sh4_sched_ffts();
}

/*
	Return current cycle count, in 32 bits (wraps after 21 dreamcast seconds)
*/
static u32 sh4_sched_now()
{
	return sh4_sched_ffb - Sh4cntx.sh4_sched_next;
}

/*
	Return current cycle count, in 64 bits (effectively never wraps)
*/
u64 sh4_sched_now64()
{
	return sh4_sched_ffb - Sh4cntx.sh4_sched_next;
}

static void setDeadline(sched_list& sched, int cycles)
{
	verify(cycles == -1 || (cycles >= 0 && cycles <= SH4_MAIN_CLOCK));
	const u32 now = sh4_sched_now();
	sched.start = now;
	// Deadlines wrap at 32 bits. Reserve all ones for a disabled event.
	sched.end = cycles == -1 ? -1 : static_cast<int>(now + cycles);
	if (cycles != -1 && sched.end == -1)
		sched.end = 0;
}

void sh4_sched_request(int id, int cycles)
{
	setDeadline(sch_list[id], cycles);
	sh4_sched_ffts();
}

bool sh4_sched_is_scheduled(int id)
{
	return sch_list[id].end != -1;
}

static void handle_cb(size_t slot)
{
	sched_list& sched = sch_list[slot];
	const u32 now = sh4_sched_now();
	const int remain = static_cast<u32>(sched.end) - sched.start;
	const int jitter = now - sched.end;
	sched.start = now;
	sched.end = -1;
	const int interval = sched.cb(sched.tag, remain, jitter, sched.arg);

	// The callback may have registered another device and moved the table.
	// Repeating events need no separate scan to select the next deadline.
	if (interval > 0 && slot < sch_list.size() && sch_list[slot].cb)
		setDeadline(sch_list[slot], std::max(0, interval - jitter));
}

static u32 scheduleRevision;

template<bool dispatch>
static void selectNext(u32 cycles)
{
	const u32 revision = scheduleRevision;
	const u32 now = sh4_sched_now();
	u32 diff = -1;
	int slot = -1;
	for (size_t i = 0; i < sch_list.size(); ++i)
	{
		if constexpr (dispatch)
		{
			if (sh4_sched_remaining(sch_list[i], now - cycles) <= cycles)
			{
				handle_cb(i);
				if (i >= sch_list.size())
					break;
			}
		}
		const u32 remaining = sh4_sched_remaining(sch_list[i], now);
		if (remaining < diff)
		{
			slot = static_cast<int>(i);
			diff = remaining;
		}
	}

	// A callback can explicitly change a deadline we have already visited.
	// Only that case needs a second pass over the table.
	if (dispatch && revision != scheduleRevision)
	{
		sh4_sched_ffts();
		return;
	}
	sh4_sched_ffb -= Sh4cntx.sh4_sched_next;
	sh4_sched_next_id = slot;
	Sh4cntx.sh4_sched_next = slot == -1 ? SH4_MAIN_CLOCK : diff;
	sh4_sched_ffb += Sh4cntx.sh4_sched_next;
}

void sh4_sched_ffts()
{
	++scheduleRevision;
	selectNext<false>(0);
}

void sh4_sched_tick(int cycles)
{
	if (Sh4cntx.sh4_sched_next >= 0)
		return;
	if (sh4_sched_next_id == -1)
		sh4_sched_ffts();
	else
		selectNext<true>(cycles);
}

void sh4_sched_reset(bool hard)
{
	if (hard)
	{
		sh4_sched_ffb = 0;
		sh4_sched_next_id = -1;
		for (sched_list& sched : sch_list)
			sched.start = sched.end = -1;
		Sh4cntx.sh4_sched_next = 0;
	}
}

void sh4_sched_serialize(Serializer& ser, int id)
{
	ser << sch_list[id].tag;
	ser << sch_list[id].start;
	ser << sch_list[id].end;
}

void sh4_sched_deserialize(Deserializer& deser, int id)
{
	deser >> sch_list[id].tag;
	deser >> sch_list[id].start;
	deser >> sch_list[id].end;
}

// FIXME modules should save their scheduling data so that it doesn't depend on their scheduler id
// hw/gdrom/gdromv3.cpp
extern int gdrom_schid;
// hw/maple/maple_if.cpp
extern int maple_schid;
// hw/pvr/spg.cpp
extern int render_end_schid;
extern int vblank_schid;
// hw/sh4/modules/tmu.cpp
extern int tmu_sched[3];

void sh4_sched_serialize(Serializer& ser) {
	ser << sh4_sched_ffb;
}

void sh4_sched_deserialize(Deserializer& deser)
{
	deser >> sh4_sched_ffb;

	if (deser.version() < Deserializer::V62)
	{
		sh4_sched_deserialize(deser, aica::aica_schid);
		sh4_sched_deserialize(deser, aica::rtc_schid);
		sh4_sched_deserialize(deser, gdrom_schid);
		sh4_sched_deserialize(deser, maple_schid);
		sh4_sched_deserialize(deser, aica::dma_sched_id);
	}
	if (deser.version() < Deserializer::V58) {
		for (int id : tmu_sched)
			sh4_sched_deserialize(deser, id);
	}
	if (deser.version() < Deserializer::V62)
	{
		sh4_sched_deserialize(deser, render_end_schid);
		sh4_sched_deserialize(deser, vblank_schid);
	}
}
