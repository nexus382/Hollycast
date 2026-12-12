// SPDX-License-Identifier: GPL-2.0-or-later
// Portions Copyright 2026 The Hollycast Authors
#include "util/rewind_buffer.h"
#include "util/state_compression.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <utility>
#include <vector>

void RewindBuffer::configure(std::size_t maxBytes, std::size_t maxStates, int compressionLevel)
{
	if (maxBytes_ == maxBytes && maxStates_ == maxStates && compressionLevel_ == compressionLevel)
		return;

	clear();
	maxBytes_ = maxBytes;
	maxStates_ = maxStates;
	compressionLevel_ = compressionLevel;
}

std::vector<std::uint8_t> RewindBuffer::compress(const std::uint8_t* data, std::size_t size, int compressionLevel)
{
	if (data == nullptr || size == 0 || size > MaxStateSize)
		throw std::invalid_argument("Invalid rewind state size");

	return state_compression::compress(data, size, compressionLevel);
}

namespace
{
// Compare large unchanged spans first. Within a changed page, keep the old
// bytes of each changed block, including a possible short final block.
constexpr std::size_t ChunkSize = 1024 * 1024;
constexpr std::size_t PageSize = 4096;
constexpr std::size_t BlockSize = 128;
using Bytes = std::vector<std::uint8_t>;

bool makeDelta(const Bytes& older, const std::uint8_t *newer, Bytes& delta)
{
	for (std::size_t page = 0; page < older.size(); page += PageSize)
	{
		const std::size_t end = std::min(page + PageSize, older.size());
		if (std::memcmp(&older[page], &newer[page], end - page) == 0)
			continue;
		for (std::size_t pos = page; pos < end; pos += BlockSize)
		{
			const auto length = std::min(BlockSize, end - pos);
			if (std::memcmp(&older[pos], &newer[pos], length) == 0)
				continue;
			const std::uint32_t offset = static_cast<std::uint32_t>(pos);
			const auto start = delta.size();
			// Large scene changes are better stored as independent full states.
			if (start + sizeof(offset) + length > older.size() / 8)
				return false;
			delta.resize(start + sizeof(offset) + length);
			std::memcpy(&delta[start], &offset, sizeof(offset));
			std::memcpy(&delta[start + sizeof(offset)], &older[pos], length);
		}
	}
	return true;
}

void inflatePayload(const Bytes& payload, Bytes& output, std::size_t size)
{
	if (size > RewindBuffer::MaxStateSize)
		throw std::runtime_error("Invalid rewind state size");
	output.resize(size);
	state_compression::decompress(payload, output.data(), size);
}
}

RewindBuffer::Capture RewindBuffer::beginCapture(std::size_t size) const
{
	if (size == 0 || size > MaxStateSize)
		throw std::invalid_argument("Invalid rewind state size");
	Capture capture;
	capture.generation = generation_;
	capture.level = compressionLevel_;
	// For small inputs or tight budgets, keep independent compressed snapshots.
	capture.storeRaw = size >= PageSize && size <= maxBytes_ / 2 && maxStates_ > 1;
	if (capture.storeRaw && !states_.empty())
		capture.previous = states_.back().raw;
	return capture;
}

RewindBuffer::Capture RewindBuffer::prepare(Bytes&& workspace) const
{
	auto capture = beginCapture(workspace.size());
	capture.workspace = std::move(workspace);
	return capture;
}

std::size_t RewindBuffer::State::bytes() const
{
	if (raw)
		return raw->size();
	std::size_t total = payload.size();
	for (const auto& chunk : chunks)
		total += chunk.size();
	return total;
}

void RewindBuffer::State::compressFull(const std::uint8_t *data, std::size_t size, int level)
{
	// Limit scratch space for abrupt scene changes and large full snapshots.
	if (size <= ChunkSize)
		payload = compress(data, size, level);
	else
		for (std::size_t i = 0; i < size; i += ChunkSize)
			chunks.push_back(compress(data + i, std::min(ChunkSize, size - i), level));
}

void RewindBuffer::Capture::encode(const std::uint8_t* data, std::size_t size)
{
	if (size == 0 || newest.uncompressedSize != 0)
		throw std::logic_error("Invalid rewind capture");
	if (previous)
	{
		encoded.uncompressedSize = previous->size();
		Bytes delta;
		if (size == previous->size() && makeDelta(*previous, data, delta))
		{
			encoded.delta = true;
			if (!delta.empty() && (level > 1 || delta.size() >= PageSize))
			{
				encoded.payload = compress(delta.data(), delta.size(), level);
				if (encoded.payload.size() < delta.size())
					encoded.inflatedDeltaSize = delta.size();
			}
			if (!encoded.inflatedDeltaSize)
				encoded.payload.assign(delta.begin(), delta.end());
		}
		else
		{
			// Release the partial delta before allocating compression buffers.
			Bytes().swap(delta);
			// A scene change ends the chain. Compress both independent ends
			// so a sequence of unrelated states cannot accumulate raw bases.
			encoded.compressFull(previous->data(), previous->size(), level);
			storeRaw = false;
		}
	}
	if (!storeRaw)
		newest.compressFull(data, size, level);
	else if (workspace.empty())
		workspace.assign(data, data + size);
	newest.uncompressedSize = size;
}

bool RewindBuffer::commit(Capture&& capture, std::uint64_t timestamp, Bytes& workspace)
{
	// A clear, restore or another commit abandons this job, including a
	// first capture that had no previous raw snapshot to pin.
	if (capture.newest.uncompressedSize == 0 || maxStates_ == 0 || capture.generation != generation_
			|| (capture.previous && (states_.empty() || states_.back().raw != capture.previous)))
		return false;

	if (capture.storeRaw)
	{
		if (capture.workspace.size() != capture.newest.uncompressedSize)
			return false;
		capture.newest.raw = std::make_shared<Bytes>(std::move(capture.workspace));
	}
	if (!append(std::move(capture.newest), timestamp, capture.previous ? &capture.encoded : nullptr))
		return false;
	if (!capture.storeRaw)
		workspace = std::move(capture.workspace);
	else if (capture.previous.use_count() == 1)
		workspace = std::move(*capture.previous);
	return true;
}

bool RewindBuffer::push(const std::uint8_t* data, std::size_t size, std::uint64_t timestamp)
{
	if (data == nullptr || size == 0 || size > MaxStateSize || maxBytes_ == 0 || maxStates_ == 0)
		return false;
	// A synchronous push can compress borrowed input directly.
	auto capture = beginCapture(size);
	capture.encode(data, size);
	Bytes workspace;
	return commit(std::move(capture), timestamp, workspace);
}

bool RewindBuffer::pushCompressed(Bytes&& compressed, std::size_t uncompressedSize, std::uint64_t timestamp)
{
	if (compressed.empty() || uncompressedSize == 0 || uncompressedSize > MaxStateSize)
		return false;
	State state;
	state.payload = std::move(compressed);
	state.uncompressedSize = uncompressedSize;
	return append(std::move(state), timestamp);
}

bool RewindBuffer::append(State&& state, std::uint64_t timestamp, State *replacement)
{
	const std::size_t payloadSize = state.bytes();
	if (maxStates_ == 0 || payloadSize > maxBytes_)
		return false;
	state.timestamp = states_.empty() ? timestamp : std::max(timestamp, states_.back().timestamp);
	// Allocate the new slot before making the old one depend on it.
	states_.push_back(std::move(state));
	if (replacement != nullptr)
	{
		State& older = states_[states_.size() - 2];
		memoryUsed_ -= older.bytes();
		replacement->timestamp = older.timestamp;
		older = std::move(*replacement);
		memoryUsed_ += older.bytes();
	}
	while (states_.size() > maxStates_ || memoryUsed_ > maxBytes_ - payloadSize)
		evictOldest();
	memoryUsed_ += payloadSize;
	++generation_;
	return true;
}

bool RewindBuffer::hasSnapshotBefore(std::uint64_t timestamp) const
{
	return !states_.empty() && states_.front().timestamp < timestamp;
}

void RewindBuffer::State::decode(Bytes& output) const
{
	if (raw)
		output = *raw;
	else if (!chunks.empty())
	{
		output.resize(uncompressedSize);
		state_compression::decompress(chunks, output.data(), uncompressedSize, ChunkSize);
	}
	else if (!delta)
		inflatePayload(payload, output, uncompressedSize);
	else
	{
		if (output.size() != uncompressedSize)
			throw std::runtime_error("Invalid rewind delta base");
		Bytes inflated;
		if (inflatedDeltaSize)
			inflatePayload(payload, inflated, inflatedDeltaSize);
		const Bytes& changes = inflatedDeltaSize ? inflated : payload;
		for (std::size_t pos = 0; pos < changes.size();)
		{
			std::uint32_t offset;
			if (changes.size() - pos < sizeof(offset))
				throw std::runtime_error("Truncated rewind delta");
			std::memcpy(&offset, &changes[pos], sizeof(offset));
			pos += sizeof(offset);
			if (offset >= output.size())
				throw std::runtime_error("Invalid rewind delta offset");
			const auto length = std::min(BlockSize, output.size() - offset);
			if (changes.size() - pos < length)
				throw std::runtime_error("Truncated rewind delta");
			std::memcpy(&output[offset], &changes[pos], length);
			pos += length;
		}
	}
}

bool RewindBuffer::pop(Bytes& output, std::optional<std::uint64_t> currentTimestamp)
{
	auto end = states_.end();
	if (currentTimestamp)
		end = std::lower_bound(states_.begin(), end, *currentTimestamp,
				[](const State& state, std::uint64_t timestamp) { return state.timestamp < timestamp; });
	if (end == states_.begin())
		return false;

	const std::size_t target = (end - states_.begin()) - 1;
	std::size_t anchor = target;
	while (states_[anchor].delta)
		++anchor;
	states_[anchor].decode(output);
	while (anchor > target)
		states_[--anchor].decode(output);

	// Keep the next older state independently decodable when the user
	// releases rewind and starts a different timeline from the selected state.
	if (target != 0 && states_[target - 1].delta)
	{
		State& older = states_[target - 1];
		State restored;
		auto& current = states_[target].raw;
		if (current.use_count() == 1)
		{
			// Recycle the two full buffers without mutating a worker's view.
			older.decode(output);
			output.swap(*current);
			restored.raw = current;
		}
		else
		{
			restored.raw = std::make_shared<Bytes>(output);
			older.decode(*restored.raw);
		}
		restored.timestamp = older.timestamp;
		restored.uncompressedSize = older.uncompressedSize;
		memoryUsed_ -= older.bytes();
		older = std::move(restored);
		memoryUsed_ += older.bytes();
	}
	while (states_.size() > target)
	{
		memoryUsed_ -= states_.back().bytes();
		states_.pop_back();
	}
	while (memoryUsed_ > maxBytes_)
		evictOldest();
	++generation_;
	return true;
}

void RewindBuffer::clear()
{
	states_.clear();
	memoryUsed_ = 0;
	++generation_;
}

void RewindBuffer::discardOlderThan(std::uint64_t timestamp)
{
	while (!states_.empty() && states_.front().timestamp < timestamp)
		evictOldest();
}

std::size_t RewindBuffer::size() const
{
	return states_.size();
}

std::size_t RewindBuffer::memoryUsed() const
{
	return memoryUsed_;
}

void RewindBuffer::evictOldest()
{
	memoryUsed_ -= states_.front().bytes();
	states_.pop_front();
}
