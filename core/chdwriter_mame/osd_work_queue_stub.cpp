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
#include "upstream/src/osd/osdcore.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <new>
#include <system_error>
#include <thread>
#include <vector>

namespace chdwriter_mame {
thread_local unsigned compressionThreads = 0;
}

struct osd_work_queue
{
	std::atomic<int> pending = 0;
	std::mutex mutex;
	std::condition_variable cond;
	std::condition_variable idleCond;
	std::deque<osd_work_item *> items;
	std::vector<std::thread> workers;
	bool stopping = false;
};

struct osd_work_item
{
	osd_work_queue *queue = nullptr;
	osd_work_callback callback = nullptr;
	void *param = nullptr;
	void *result = nullptr;
	bool done = false;
	bool autoRelease = false;
	std::mutex mutex;
	std::condition_variable cond;
};

static std::chrono::milliseconds timeoutToMilliseconds(osd_ticks_t timeout)
{
	if (timeout == 0)
		return std::chrono::milliseconds(0);
	const osd_ticks_t ticksPerSecond = osd_ticks_per_second();
	if (ticksPerSecond == 0)
		return std::chrono::milliseconds(0);
	return std::chrono::milliseconds((timeout * 1000 + ticksPerSecond - 1) / ticksPerSecond);
}

static unsigned workerCountForFlags(int flags)
{
	if (flags & WORK_QUEUE_FLAG_MULTI)
	{
		unsigned count = chdwriter_mame::compressionThreads;
		if (!count)
			count = std::thread::hardware_concurrency();
		if (count == 0)
			count = 1;
#ifdef __ANDROID__
		// Leave one core for Android/UI work while letting large CHD jobs use
		// the rest of the device. The IO queue has its own single worker below,
		// so keeping the compressor pool at cores - 1 avoids undersubscribing.
		if (count > 1)
			count -= 1;
#endif
		return std::min<unsigned>(count, WORK_MAX_THREADS);
	}
	// The reader owns a shared offset and must run in submission order.
	return 1;
}

static void runItem(osd_work_item *item, int threadid)
{
	osd_work_queue *queue = item->queue;
	item->result = item->callback ? item->callback(item->param, threadid) : nullptr;
	if (item->autoRelease)
		delete item;
	else
	{
		// The waiter can destroy the item as soon as we unlock it.
		std::lock_guard<std::mutex> lock(item->mutex);
		item->done = true;
		item->cond.notify_all();
	}
	if (queue)
	{
		std::lock_guard<std::mutex> lock(queue->mutex);
		if (--queue->pending == 0)
			queue->idleCond.notify_all();
	}
}

static void workerThread(osd_work_queue *queue, int threadid)
{
	for (;;)
	{
		osd_work_item *item = nullptr;
		{
			std::unique_lock<std::mutex> lock(queue->mutex);
			queue->cond.wait(lock, [&]() { return queue->stopping || !queue->items.empty(); });
			if (queue->stopping && queue->items.empty())
				return;
			item = queue->items.front();
			queue->items.pop_front();
		}
		runItem(item, threadid);
	}
}

osd_work_queue *osd_work_queue_alloc(int flags)
{
	osd_work_queue *queue = nullptr;
	const unsigned workerCount = workerCountForFlags(flags);
	try
	{
		queue = new osd_work_queue();
		for (unsigned i = 0; i < workerCount; ++i)
			queue->workers.emplace_back(workerThread, queue, (int)i);
	}
	catch (...)
	{
		osd_work_queue_free(queue);
		return nullptr;
	}
	return queue;
}

int osd_work_queue_items(osd_work_queue *queue)
{
	return queue ? queue->pending.load() : 0;
}

bool osd_work_queue_wait(osd_work_queue *queue, osd_ticks_t timeout)
{
	if (!queue)
		return true;
	std::unique_lock<std::mutex> lock(queue->mutex);
	if (timeout == 0)
		return queue->pending.load() == 0;
	return queue->idleCond.wait_for(lock, timeoutToMilliseconds(timeout), [&]() { return queue->pending.load() == 0; });
}

void osd_work_queue_free(osd_work_queue *queue)
{
	if (!queue)
		return;
	{
		std::unique_lock<std::mutex> lock(queue->mutex);
		queue->idleCond.wait(lock, [&]() { return queue->pending.load() == 0; });
		queue->stopping = true;
	}
	queue->cond.notify_all();
	for (std::thread& worker : queue->workers)
	{
		if (worker.joinable())
			worker.join();
	}
	delete queue;
}

osd_work_item *osd_work_item_queue_multiple(osd_work_queue *queue, osd_work_callback callback, int32_t numitems, void *parambase, int32_t paramstep, uint32_t flags)
{
	osd_work_item *last = nullptr;
	for (int32_t i = 0; i < numitems; ++i)
	{
		const bool autoRelease = i != numitems - 1 || (flags & WORK_ITEM_FLAG_AUTO_RELEASE);
		std::unique_ptr<osd_work_item> item;
		try
		{
			item = std::make_unique<osd_work_item>();
			item->queue = queue;
			item->callback = callback;
			item->param = paramstep ? static_cast<std::uint8_t *>(parambase) + (paramstep * i) : parambase;
			item->autoRelease = autoRelease;
			if (queue)
			{
				std::lock_guard<std::mutex> lock(queue->mutex);
				queue->items.push_back(item.get());
				++queue->pending;
				// Transfer ownership before a worker can pop and delete the item.
				auto *queued = item.release();
				if (!autoRelease)
					last = queued;
			}
		}
		catch (const std::bad_alloc &)
		{
			// Auto-release submissions already return null on success. Dropping
			// one silently would leave the compressor waiting for a missing hunk.
			throw std::make_error_condition(std::errc::not_enough_memory);
		}
		if (queue)
			queue->cond.notify_one();
		else
		{
			item->result = callback ? callback(item->param, 0) : nullptr;
			item->done = true;
			if (!autoRelease)
				last = item.release();
		}
	}
	return last;
}

bool osd_work_item_wait(osd_work_item *item, osd_ticks_t timeout)
{
	if (!item)
		return true;
	std::unique_lock<std::mutex> lock(item->mutex);
	if (timeout == 0)
		return item->done;
	return item->cond.wait_for(lock, timeoutToMilliseconds(timeout), [&]() { return item->done; });
}

void *osd_work_item_result(osd_work_item *item)
{
	return item ? item->result : nullptr;
}

void osd_work_item_release(osd_work_item *item)
{
	if (item)
	{
		std::unique_lock<std::mutex> lock(item->mutex);
		item->cond.wait(lock, [&]() { return item->done; });
	}
	delete item;
}
