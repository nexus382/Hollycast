// SPDX-License-Identifier: GPL-2.0-or-later
// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

// Bounded LIFO history. An older snapshot can depend only on its immediate
// successor, so evicting from the front never invalidates retained history.
// Only Capture::encode() is safe to run off the history owner's thread.
class RewindBuffer
{
	using Bytes = std::vector<std::uint8_t>;
	struct State
	{
		std::shared_ptr<Bytes> raw;
		Bytes payload;
		std::vector<Bytes> chunks;
		std::size_t uncompressedSize = 0;
		std::uint64_t timestamp = 0;
		bool delta = false;
		std::size_t inflatedDeltaSize = 0;

		std::size_t bytes() const;
		void compressFull(const std::uint8_t *data, std::size_t size, int level);
		void decode(Bytes& output) const;
	};

public:
	static constexpr std::size_t MaxStateSize = 128U * 1024U * 1024U;

	// A job owns the new serialization and pins a read-only view of the last
	// capture. Playback and invalidation never wait for the worker.
	class Capture
	{
		friend class RewindBuffer;
		std::shared_ptr<Bytes> previous;
		State encoded;
		State newest;
		Bytes workspace;
		std::uint64_t generation = 0;
		int level = 1;
		bool storeRaw = false;

		Capture() = default;
		void encode(const std::uint8_t* data, std::size_t size);
	public:
		Capture(Capture&&) = default;
		void encode() { encode(workspace.data(), workspace.size()); }
		Bytes takeWorkspace() { return std::move(workspace); }
	};

	// Levels range from 1 (fastest) to 9 (maximum). The level is part of
	// the configuration identity: changing capture settings clears history.
	void configure(std::size_t maxBytes, std::size_t maxStates, int compressionLevel = 1);
	Capture prepare(Bytes&& workspace) const;
	// Return the released workspace for reuse by the next serialization.
	bool commit(Capture&& capture, std::uint64_t timestamp, Bytes& workspace);
	// Timestamps must be monotonic; an older timestamp is clamped up to the
	// newest stored one so discardOlderThan() can evict from the front.
	bool push(const std::uint8_t* data, std::size_t size, std::uint64_t timestamp = 0);
	// Accepts the opaque, in-memory representation returned by compress().
	bool pushCompressed(Bytes&& compressed, std::size_t uncompressedSize, std::uint64_t timestamp = 0);
	bool hasSnapshotBefore(std::uint64_t timestamp) const;
	// With a timestamp, pop selects the newest state strictly before it.
	// The selected state and any newer state are removed only after
	// a successful decode; on failure history is retained and output is unspecified.
	bool pop(Bytes& output, std::optional<std::uint64_t> currentTimestamp = std::nullopt);
	void discardOlderThan(std::uint64_t timestamp);
	void clear();

	static Bytes compress(const std::uint8_t* data, std::size_t size, int compressionLevel);
	std::size_t size() const;
	// Retained raw and encoded payloads, excluding bookkeeping and workspace.
	std::size_t memoryUsed() const;

private:
	Capture beginCapture(std::size_t size) const;
	void evictOldest();
	bool append(State&& state, std::uint64_t timestamp, State *replacement = nullptr);

	std::deque<State> states_;
	std::uint64_t generation_ = 0;
	std::size_t maxBytes_ = 0;
	std::size_t maxStates_ = 0;
	std::size_t memoryUsed_ = 0;
	int compressionLevel_ = 1;
};
