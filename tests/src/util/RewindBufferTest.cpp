// SPDX-License-Identifier: GPL-2.0-or-later
// Portions Copyright 2026 The Hollycast Authors
#include "gtest/gtest.h"
#include "util/rewind_buffer.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <random>
#include <utility>
#include <vector>

namespace
{
std::vector<std::uint8_t> MakeNoise(std::size_t size, std::uint32_t seed)
{
	std::vector<std::uint8_t> bytes(size);
	for (std::uint8_t& byte : bytes)
	{
		seed = seed * 1664525U + 1013904223U;
		byte = static_cast<std::uint8_t>(seed >> 24);
	}
	return bytes;
}
}

TEST(RewindBufferTest, RoundTripsVariableStateSizesInLifoOrder)
{
	RewindBuffer buffer;
	buffer.configure(1U * 1024U * 1024U, 8);
	const std::vector<std::uint8_t> small = {0, 1, 2, 3};
	const std::vector<std::uint8_t> medium(513, 0x5a);
	const std::vector<std::uint8_t> large = MakeNoise(4097, 1);

	ASSERT_TRUE(buffer.push(small.data(), small.size()));
	ASSERT_TRUE(buffer.push(medium.data(), medium.size()));
	ASSERT_TRUE(buffer.push(large.data(), large.size()));
	EXPECT_EQ(3U, buffer.size());

	std::vector<std::uint8_t> output;
	ASSERT_TRUE(buffer.pop(output));
	EXPECT_EQ(large, output);
	ASSERT_TRUE(buffer.pop(output));
	EXPECT_EQ(medium, output);
	ASSERT_TRUE(buffer.pop(output));
	EXPECT_EQ(small, output);
	EXPECT_FALSE(buffer.pop(output));
	EXPECT_EQ(0U, buffer.memoryUsed());
}

TEST(RewindBufferTest, PopDiscardsFutureBranch)
{
	RewindBuffer buffer;
	buffer.configure(1024, 8);
	const std::vector<std::uint8_t> first = {1};
	const std::vector<std::uint8_t> second = {2};
	const std::vector<std::uint8_t> oldFuture = {3};
	const std::vector<std::uint8_t> newFuture = {4};

	ASSERT_TRUE(buffer.push(first.data(), first.size()));
	ASSERT_TRUE(buffer.push(second.data(), second.size()));
	ASSERT_TRUE(buffer.push(oldFuture.data(), oldFuture.size()));

	std::vector<std::uint8_t> output;
	ASSERT_TRUE(buffer.pop(output));
	EXPECT_EQ(oldFuture, output);
	ASSERT_TRUE(buffer.push(newFuture.data(), newFuture.size()));
	ASSERT_TRUE(buffer.pop(output));
	EXPECT_EQ(newFuture, output);
	ASSERT_TRUE(buffer.pop(output));
	EXPECT_EQ(second, output);
	ASSERT_TRUE(buffer.pop(output));
	EXPECT_EQ(first, output);
	EXPECT_FALSE(buffer.pop(output));
}

TEST(RewindBufferTest, EvictsOldestStateWhenCountLimitIsReached)
{
	RewindBuffer buffer;
	buffer.configure(1024, 2);
	const std::vector<std::uint8_t> first = {1};
	const std::vector<std::uint8_t> second = {2};
	const std::vector<std::uint8_t> third = {3};

	ASSERT_TRUE(buffer.push(first.data(), first.size()));
	ASSERT_TRUE(buffer.push(second.data(), second.size()));
	ASSERT_TRUE(buffer.push(third.data(), third.size()));
	EXPECT_EQ(2U, buffer.size());

	std::vector<std::uint8_t> output;
	ASSERT_TRUE(buffer.pop(output));
	EXPECT_EQ(third, output);
	ASSERT_TRUE(buffer.pop(output));
	EXPECT_EQ(second, output);
	EXPECT_FALSE(buffer.pop(output));
}

TEST(RewindBufferTest, EvictsOldestStateToStayWithinByteLimit)
{
	RewindBuffer buffer;
	buffer.configure(3000, 8);
	const std::vector<std::uint8_t> first = MakeNoise(2048, 1);
	const std::vector<std::uint8_t> second = MakeNoise(2048, 2);

	ASSERT_TRUE(buffer.push(first.data(), first.size()));
	ASSERT_GT(buffer.memoryUsed(), 1500U);
	ASSERT_LT(buffer.memoryUsed(), 3000U);
	ASSERT_TRUE(buffer.push(second.data(), second.size()));
	EXPECT_EQ(1U, buffer.size());
	EXPECT_LE(buffer.memoryUsed(), 3000U);

	std::vector<std::uint8_t> output;
	ASSERT_TRUE(buffer.pop(output));
	EXPECT_EQ(second, output);
	EXPECT_FALSE(buffer.pop(output));
}

TEST(RewindBufferTest, OverBudgetSnapshotDoesNotDiscardExistingHistory)
{
	RewindBuffer buffer;
	buffer.configure(64, 8);
	const std::vector<std::uint8_t> existing(4096, 0);
	const std::vector<std::uint8_t> tooLarge = MakeNoise(1024, 4);

	ASSERT_TRUE(buffer.push(existing.data(), existing.size()));
	const std::size_t bytesBefore = buffer.memoryUsed();
	EXPECT_FALSE(buffer.push(tooLarge.data(), tooLarge.size()));
	EXPECT_EQ(1U, buffer.size());
	EXPECT_EQ(bytesBefore, buffer.memoryUsed());

	std::vector<std::uint8_t> output;
	ASSERT_TRUE(buffer.pop(output));
	EXPECT_EQ(existing, output);
}

TEST(RewindBufferTest, ZeroLimitsAndInvalidInputsDisableBuffer)
{
	RewindBuffer buffer;
	const std::uint8_t byte = 1;
	EXPECT_FALSE(buffer.push(&byte, 1));

	buffer.configure(128, 0);
	EXPECT_FALSE(buffer.push(&byte, 1));
	buffer.configure(0, 8);
	EXPECT_FALSE(buffer.push(&byte, 1));
	buffer.configure(128, 8);
	EXPECT_FALSE(buffer.push(nullptr, 1));
	EXPECT_FALSE(buffer.push(&byte, 0));
	EXPECT_EQ(0U, buffer.size());
	EXPECT_EQ(0U, buffer.memoryUsed());
}

TEST(RewindBufferTest, RejectsOversizedRawStateWithoutReadingIt)
{
	RewindBuffer buffer;
	buffer.configure(1024, 1);
	const std::uint8_t byte = 0;
	const std::size_t oversized = RewindBuffer::MaxStateSize + 1U;

	EXPECT_FALSE(buffer.push(&byte, oversized));
	EXPECT_EQ(0U, buffer.size());
}

TEST(RewindBufferTest, ChangedConfigurationAndClearReleaseStoredStates)
{
	RewindBuffer buffer;
	buffer.configure(1024, 4);
	const std::vector<std::uint8_t> state(512, 0xaa);

	ASSERT_TRUE(buffer.push(state.data(), state.size()));
	EXPECT_GT(buffer.memoryUsed(), 0U);
	buffer.configure(1024, 5);
	EXPECT_EQ(0U, buffer.size());
	EXPECT_EQ(0U, buffer.memoryUsed());

	ASSERT_TRUE(buffer.push(state.data(), state.size()));
	buffer.clear();
	EXPECT_EQ(0U, buffer.size());
	EXPECT_EQ(0U, buffer.memoryUsed());
}

TEST(RewindBufferTest, RepeatedPushesRemainWithinBothLimits)
{
	RewindBuffer buffer;
	buffer.configure(12000, 3);
	std::vector<std::uint8_t> output;

	for (std::uint32_t seed = 1; seed <= 40; ++seed)
	{
		const std::vector<std::uint8_t> state = MakeNoise(2048, seed);
		ASSERT_TRUE(buffer.push(state.data(), state.size()));
		EXPECT_LE(buffer.size(), 3U);
		EXPECT_LE(buffer.memoryUsed(), 12000U);
	}

	EXPECT_EQ(3U, buffer.size());
	for (std::uint32_t seed = 40; seed > 37; --seed)
	{
		ASSERT_TRUE(buffer.pop(output));
		EXPECT_EQ(MakeNoise(2048, seed), output);
	}
	EXPECT_FALSE(buffer.pop(output));
	EXPECT_EQ(0U, buffer.memoryUsed());
}

TEST(RewindBufferTest, SameConfigurationPreservesHistory)
{
	RewindBuffer buffer;
	buffer.configure(1024, 4);
	const std::vector<std::uint8_t> first = {1};
	const std::vector<std::uint8_t> second = {2};
	ASSERT_TRUE(buffer.push(first.data(), first.size()));
	ASSERT_TRUE(buffer.push(second.data(), second.size()));
	const std::size_t bytesBefore = buffer.memoryUsed();

	// The engine reconfigures with unchanged limits on a regular cadence;
	// that must never wipe the recorded history it just built.
	buffer.configure(1024, 4);
	EXPECT_EQ(2U, buffer.size());
	EXPECT_EQ(bytesBefore, buffer.memoryUsed());
	std::vector<std::uint8_t> output;
	ASSERT_TRUE(buffer.pop(output));
	EXPECT_EQ(second, output);
	ASSERT_TRUE(buffer.pop(output));
	EXPECT_EQ(first, output);
}

TEST(RewindBufferTest, EmptyPopLeavesOutputUnchanged)
{
	RewindBuffer buffer;
	buffer.configure(1024, 4);
	const std::vector<std::uint8_t> sentinel = {9, 8, 7};
	std::vector<std::uint8_t> output = sentinel;
	EXPECT_FALSE(buffer.pop(output));
	EXPECT_EQ(sentinel, output);
}

TEST(RewindBufferTest, NonMonotonicTimestampsCannotStrandOldStates)
{
	RewindBuffer buffer;
	buffer.configure(1024, 20);
	const std::uint8_t newest = 1, stale = 2, middle = 3;
	ASSERT_TRUE(buffer.push(&newest, 1, 300));
	ASSERT_TRUE(buffer.push(&stale, 1, 100));
	ASSERT_TRUE(buffer.push(&middle, 1, 200));
	// Guest time can step back after a restore; pushed timestamps are
	// clamped monotonic so an age cutoff still evicts from the front.
	buffer.discardOlderThan(301);
	EXPECT_EQ(0U, buffer.size());
	EXPECT_EQ(0U, buffer.memoryUsed());

	ASSERT_TRUE(buffer.push(&newest, 1, 300));
	ASSERT_TRUE(buffer.push(&stale, 1, 100));
	buffer.discardOlderThan(300);
	EXPECT_EQ(2U, buffer.size());
	buffer.discardOlderThan(0);
	EXPECT_EQ(2U, buffer.size());
}

TEST(RewindBufferTest, MaximumCompressionRoundTrips)
{
	RewindBuffer buffer;
	buffer.configure(1024 * 1024, 4, 9);
	const std::vector<std::uint8_t> state = MakeNoise(4097, 7);
	ASSERT_TRUE(buffer.push(state.data(), state.size()));
	std::vector<std::uint8_t> output;
	ASSERT_TRUE(buffer.pop(output));
	EXPECT_EQ(state, output);
}

TEST(RewindBufferTest, PrecompressedPayloadRoundTrips)
{
	// The capture worker compresses off-thread, then hands the payload to
	// the history owner; it must land byte-identical without recompressing.
	RewindBuffer buffer;
	buffer.configure(1024 * 1024, 4, 1);
	const std::vector<std::uint8_t> state = MakeNoise(4097, 11);
	std::vector<std::uint8_t> compressed = RewindBuffer::compress(state.data(), state.size(), 9);
	ASSERT_TRUE(buffer.pushCompressed(std::move(compressed), state.size(), 123));
	EXPECT_EQ(1U, buffer.size());
	std::vector<std::uint8_t> output;
	ASSERT_TRUE(buffer.pop(output));
	EXPECT_EQ(state, output);
}

TEST(RewindBufferTest, AgeLimitUsesGuestTimeRatherThanSnapshotCount)
{
	RewindBuffer buffer;
	buffer.configure(1024, 20);
	const std::uint8_t old = 1, boundary = 2, recent = 3;
	ASSERT_TRUE(buffer.push(&old, 1, 100));
	ASSERT_TRUE(buffer.push(&boundary, 1, 200));
	ASSERT_TRUE(buffer.push(&recent, 1, 900));
	buffer.discardOlderThan(200);
	EXPECT_EQ(2U, buffer.size());
	std::vector<std::uint8_t> output;
	ASSERT_TRUE(buffer.pop(output));
	EXPECT_EQ(recent, output[0]);
	ASSERT_TRUE(buffer.pop(output));
	EXPECT_EQ(boundary, output[0]);
	EXPECT_FALSE(buffer.pop(output));
	EXPECT_EQ(0U, buffer.memoryUsed());
}

TEST(RewindBufferTest, PopUsesNewestWhenCurrentFrameSnapshotIsStillCompressing)
{
	RewindBuffer buffer;
	buffer.configure(1024, 8);
	const std::vector<std::uint8_t> older = {1};
	const std::vector<std::uint8_t> newest = {2};

	ASSERT_TRUE(buffer.push(older.data(), older.size(), 100));
	const std::size_t olderBytes = buffer.memoryUsed();
	ASSERT_TRUE(buffer.push(newest.data(), newest.size(), 200));

	std::vector<std::uint8_t> output;
	ASSERT_TRUE(buffer.pop(output, 300));
	EXPECT_EQ(newest, output);
	EXPECT_EQ(1U, buffer.size());
	EXPECT_EQ(olderBytes, buffer.memoryUsed());
}

TEST(RewindBufferTest, PopSkipsSnapshotAtCurrentTimestampAndUpdatesMemoryAccounting)
{
	RewindBuffer buffer;
	buffer.configure(1024, 8);
	const std::vector<std::uint8_t> oldest = {1};
	const std::vector<std::uint8_t> previous = {2};
	const std::vector<std::uint8_t> current = {3};

	ASSERT_TRUE(buffer.push(oldest.data(), oldest.size(), 100));
	const std::size_t oldestBytes = buffer.memoryUsed();
	ASSERT_TRUE(buffer.push(previous.data(), previous.size(), 150));
	ASSERT_TRUE(buffer.push(current.data(), current.size(), 200));

	std::vector<std::uint8_t> output;
	ASSERT_TRUE(buffer.pop(output, 200));
	EXPECT_EQ(previous, output);
	EXPECT_EQ(1U, buffer.size());
	EXPECT_EQ(oldestBytes, buffer.memoryUsed());
}

TEST(RewindBufferTest, PopWaitsForAnEarlierSnapshot)
{
	RewindBuffer buffer;
	buffer.configure(1024, 8);
	const std::vector<std::uint8_t> only = {1};
	ASSERT_TRUE(buffer.push(only.data(), only.size(), 100));

	std::vector<std::uint8_t> output;
	EXPECT_FALSE(buffer.hasSnapshotBefore(100));
	EXPECT_FALSE(buffer.pop(output, 100));
	EXPECT_EQ(1U, buffer.size());
	EXPECT_TRUE(buffer.hasSnapshotBefore(101));
	ASSERT_TRUE(buffer.pop(output, 101));
	EXPECT_EQ(only, output);
	EXPECT_EQ(0U, buffer.size());
	EXPECT_EQ(0U, buffer.memoryUsed());
}

TEST(RewindBufferTest, SparseChangesRetainOneImageAndRoundTripShortFinalBlock)
{
	for (int level : {1, 6, 9})
	{
		SCOPED_TRACE(level);
		RewindBuffer buffer;
		auto frame = MakeNoise(64 * 1024 + 3, 51);
		buffer.configure(frame.size() * 2, 32, level);
		std::vector<std::vector<std::uint8_t>> expected;
		for (unsigned i = 0; i < 32; ++i)
		{
			frame[0] ^= 1;
			frame[128 * i + 127] ^= 2;
			frame[frame.size() - 1] ^= 4;
			ASSERT_TRUE(buffer.push(frame.data(), frame.size(), i));
			expected.push_back(frame);
		}
		ASSERT_EQ(expected.size(), buffer.size());
		// Incompressible frames will evict nearly the whole history if full
		// snapshots are ever retained for these sparse edits again.
		EXPECT_LT(buffer.memoryUsed(), frame.size() + 32 * 512);
		std::vector<std::uint8_t> output;
		while (!expected.empty())
		{
			ASSERT_TRUE(buffer.pop(output));
			ASSERT_EQ(expected.back(), output);
			expected.pop_back();
		}
		EXPECT_EQ(0U, buffer.memoryUsed());
	}
}

TEST(RewindBufferTest, DeltaChainsSupportSkippedFramesEvictionAndBranching)
{
	RewindBuffer buffer;
	auto frame = MakeNoise(16384, 42);
	buffer.configure(65536, 5);
	for (int time = 1; time <= 8; ++time)
	{
		frame[4096] = time;
		ASSERT_TRUE(buffer.push(frame.data(), frame.size(), time));
	}
	ASSERT_EQ(5U, buffer.size());
	buffer.discardOlderThan(5);
	ASSERT_EQ(4U, buffer.size());
	std::vector<std::uint8_t> output;
	ASSERT_TRUE(buffer.pop(output, 7));
	frame[4096] = 6;
	ASSERT_EQ(frame, output);
	ASSERT_EQ(1U, buffer.size());
	frame[4096] = 10;
	ASSERT_TRUE(buffer.push(frame.data(), frame.size(), 10));
	ASSERT_TRUE(buffer.pop(output));
	ASSERT_EQ(frame, output);
	ASSERT_TRUE(buffer.pop(output));
	frame[4096] = 5;
	EXPECT_EQ(frame, output);
}

TEST(RewindBufferTest, PlaybackOrInvalidationWhileEncodingCannotPublishAnOldBranch)
{
	RewindBuffer buffer;
	buffer.configure(65536, 8);
	auto frame = MakeNoise(16384, 37);
	ASSERT_TRUE(buffer.push(frame.data(), frame.size(), 1));
	frame[230] ^= 4;
	ASSERT_TRUE(buffer.push(frame.data(), frame.size(), 2));
	auto outstanding = buffer.prepare(std::vector<std::uint8_t>(frame));
	std::vector<std::uint8_t> output, workspace;
	ASSERT_TRUE(buffer.pop(output));
	ASSERT_EQ(frame, output);
	outstanding.encode(); // pins the old buffer even after playback
	EXPECT_FALSE(buffer.commit(std::move(outstanding), 3, workspace));
	ASSERT_EQ(1U, buffer.size());
	frame[230] ^= 4;
	auto discarded = buffer.prepare(std::vector<std::uint8_t>(frame));
	ASSERT_TRUE(buffer.pop(output));
	ASSERT_EQ(frame, output);
	buffer.clear();
	discarded.encode();
	EXPECT_FALSE(buffer.commit(std::move(discarded), 4, workspace));
	EXPECT_EQ(0U, buffer.size());
	EXPECT_EQ(0U, buffer.memoryUsed());
}

TEST(RewindBufferTest, DenseAndResizedSnapshotsCanSeparateDeltaChains)
{
	RewindBuffer buffer;
	buffer.configure(512 * 1024, 16);
	std::vector<std::vector<std::uint8_t>> expected;
	for (unsigned group = 0; group < 4; ++group)
	{
		auto frame = MakeNoise(32768 + group / 2, group);
		for (int i = 0; i < 4; ++i)
		{
			if (i != 1)
				frame[42] ^= 1;
			expected.push_back(frame);
			ASSERT_TRUE(buffer.push(frame.data(), frame.size(), expected.size()));
		}
	}
	std::vector<std::uint8_t> output;
	ASSERT_TRUE(buffer.pop(output, 11));
	EXPECT_EQ(expected[9], output);
	for (int index = 8; index >= 0; --index)
	{
		ASSERT_TRUE(buffer.pop(output));
		ASSERT_EQ(expected[index], output);
	}
	EXPECT_EQ(0U, buffer.memoryUsed());
}

TEST(RewindBufferTest, DenseSnapshotsRestoreFullChunksAndTheShortTail)
{
	constexpr std::size_t size = 2 * 1024 * 1024 + 37;
	const auto first = MakeNoise(size, 17);
	const auto second = MakeNoise(size, 19);
	RewindBuffer buffer;
	buffer.configure(4 * size, 6);
	ASSERT_TRUE(buffer.push(first.data(), first.size(), 1));
	ASSERT_TRUE(buffer.push(second.data(), second.size(), 2));
	EXPECT_GT(buffer.memoryUsed(), size);
	EXPECT_LE(buffer.memoryUsed(), 4 * size);
	std::vector<std::uint8_t> output;
	ASSERT_TRUE(buffer.pop(output));
	EXPECT_EQ(second, output);
	ASSERT_TRUE(buffer.pop(output));
	EXPECT_EQ(first, output);
	EXPECT_EQ(0u, buffer.memoryUsed());
}

TEST(RewindBufferTest, DenseChangesAndSmallBudgetsStayBoundedDuringPlayback)
{
	for (int level : {1, 6, 9})
	{
		RewindBuffer buffer;
		constexpr std::size_t budget = 65536;
		buffer.configure(budget, 90, level);
		std::vector<std::vector<std::uint8_t>> frames;
		auto frame = MakeNoise(24000, 71);
		for (unsigned i = 0; i < 90; ++i)
		{
			if (i % 12 == 0)
				frame = MakeNoise(i % 24 == 0 ? 24000 : 18000, i);
			for (unsigned j = 0; j < 1300; ++j)
				frame[(j + 127 * i) % frame.size()] ^= 0x37;
			frames.push_back(frame);
			ASSERT_TRUE(buffer.push(frame.data(), frame.size(), i));
			ASSERT_LE(buffer.memoryUsed(), budget);
		}
		EXPECT_GT(buffer.size(), 2U);
		EXPECT_LT(buffer.size(), frames.size());
		std::vector<std::uint8_t> output;
		while (buffer.pop(output))
		{
			ASSERT_EQ(frames.back(), output);
			frames.pop_back();
			ASSERT_LE(buffer.memoryUsed(), budget);
		}
		EXPECT_EQ(0U, buffer.memoryUsed());
	}
}

TEST(RewindBufferTest, CorruptIndependentSnapshotDoesNotConsumeHistory)
{
	RewindBuffer buffer;
	buffer.configure(65536, 10);
	const auto frame = MakeNoise(8192, 1);
	ASSERT_TRUE(buffer.push(frame.data(), frame.size(), 1));
	ASSERT_TRUE(buffer.push(frame.data(), frame.size(), 2));
	ASSERT_TRUE(buffer.pushCompressed({1, 2, 3}, 8192, 3));
	const std::size_t bytes = buffer.memoryUsed();
	std::vector<std::uint8_t> output;
	EXPECT_THROW(buffer.pop(output), std::runtime_error);
	EXPECT_EQ(bytes, buffer.memoryUsed());
	EXPECT_EQ(3U, buffer.size());
	ASSERT_TRUE(buffer.pop(output, 3));
	EXPECT_EQ(frame, output);
	ASSERT_TRUE(buffer.pop(output));
	EXPECT_EQ(frame, output);
}

TEST(RewindBufferTest, ReconfiguredHistoryRejectsFirstCaptureInFlight)
{
	RewindBuffer buffer;
	buffer.configure(1 << 20, 20);
	auto capture = buffer.prepare(MakeNoise(8192, 6));
	buffer.configure(1 << 20, 10, 9);
	capture.encode();
	std::vector<std::uint8_t> scratch;
	EXPECT_FALSE(buffer.commit(std::move(capture), 1, scratch));
	EXPECT_EQ(0u, buffer.size());
	EXPECT_EQ(0u, buffer.memoryUsed());
}

TEST(RewindBufferTest, MixedCaptureAndPlaybackMatchesUncompressedHistory)
{
	using Bytes = std::vector<std::uint8_t>;
	constexpr size_t budget = 160 * 1024;
	for (int level : {1, 6, 9})
	{
		std::mt19937 random(87);
		RewindBuffer buffer;
		buffer.configure(budget, 13, level);
		std::deque<std::pair<unsigned, Bytes>> reference;
		Bytes current = MakeNoise(16389, 2), scratch;
		for (unsigned i = 0; i < 400; ++i)
		{
			SCOPED_TRACE(i);
			const unsigned now = i / 2; // Include repeated timestamps.
			const auto action = random() % 12;
			if (action < 9 || reference.empty())
			{
				if (random() % 7 == 0)
					current = MakeNoise(16000 + (random() % 4) * 3013, random());
				for (int j = random() % 250; j > 0; --j)
					current[random() % current.size()] ^= 0x59;
				if (action % 2)
				{
					scratch = current;
					auto capture = buffer.prepare(std::move(scratch));
					capture.encode();
					ASSERT_TRUE(buffer.commit(std::move(capture), now, scratch));
				}
				else
					ASSERT_TRUE(buffer.push(current.data(), current.size(), now));
				reference.emplace_back(now, current);
				ASSERT_GT(buffer.size(), 0u);
			}
			else if (action == 9)
			{
				const unsigned cutoff = now - std::min(now, 4u);
				buffer.discardOlderThan(cutoff);
				while (!reference.empty() && reference.front().first < cutoff)
					reference.pop_front();
				ASSERT_EQ(reference.size(), buffer.size());
			}
			else
			{
				const unsigned target = action == 10 ? now + 1 : now - std::min(now, 2u);
				const auto found = std::find_if(reference.rbegin(), reference.rend(),
						[target](const auto& entry) { return entry.first < target; });
				const bool success = found != reference.rend();
				ASSERT_EQ(success, buffer.pop(scratch, target));
				if (success)
				{
					current = found->second;
					ASSERT_EQ(current, scratch);
					reference.erase(std::prev(found.base()), reference.end());
				}
			}
			ASSERT_LE(buffer.size(), 13u);
			ASSERT_LE(buffer.memoryUsed(), budget);
			ASSERT_LE(buffer.size(), reference.size());
			while (reference.size() > buffer.size())
				reference.pop_front();
		}
		while (buffer.pop(scratch))
		{
			ASSERT_FALSE(reference.empty());
			ASSERT_EQ(reference.back().second, scratch);
			reference.pop_back();
		}
		EXPECT_TRUE(reference.empty());
		EXPECT_EQ(0u, buffer.memoryUsed());
	}
}
