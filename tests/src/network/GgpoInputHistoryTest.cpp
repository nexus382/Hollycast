// Portions Copyright 2026 The Hollycast Authors
#include <array>
#include <cstring>
#include <vector>
#include <gtest/gtest.h>
#include "deps/ggpo/lib/ggpo/sync.h"
#include "network/ggpo_input.h"

namespace
{
template<std::size_t PlayerBytes>
class GgpoInputHistory : public ::testing::Test
{
protected:
	UdpMsg::connect_status players[2]{};
	Sync sync{players};
	using Inputs = std::array<char, 2 * PlayerBytes>;
	std::vector<Inputs> replayed;
	bool failSave = false;
	bool failReplay = false;
	inline static GgpoInputHistory *active;

	void SetUp() override
	{
		active = this; // GGPO's replay callback has no user-data argument.
		Sync::Config config{};
		config.num_players = 2;
		config.input_size = PlayerBytes;
		config.num_prediction_frames = GGPO_MAX_PREDICTION_FRAMES;
		config.callbacks.save_game_state = [](unsigned char **buffer, int *len, int*, int) {
			if (active->failSave)
				return false;
			static unsigned char state;
			*buffer = &state;
			*len = 1;
			return true;
		};
		config.callbacks.load_game_state = [](unsigned char*, int) { return true; };
		config.callbacks.free_buffer = [](void*) {};
		config.callbacks.advance_frame = [](int) {
			if (active->failReplay)
				return false;
			Inputs inputs{};
			active->sync.SynchronizeInputs(inputs.data(), inputs.size());
			active->replayed.push_back(inputs);
			active->sync.IncrementFrame();
			return true;
		};
		sync.Init(config);
		sync.SetFrameDelay(0, 6);
	}

	void TearDown() override { active = nullptr; }

	void addDelayedInputs()
	{
		const int frame = sync.GetFrameCount();
		char local = 1 + frame % 32;
		char remote = 64 + frame % 32;
		GameInput input;
		input.init(frame, &local, 1);
		ASSERT_TRUE(sync.AddLocalInput(0, input));
		ASSERT_EQ(frame + 6, input.frame);
		// The peer sends its delayed frame number on the wire.
		input.init(frame + 7, &remote, 1);
		sync.AddRemoteInput(1, input);
	}
};

using GgpoInputHistoryTest = GgpoInputHistory<1>;
using GgpoDreamcastInputTest = GgpoInputHistory<ggpo::DreamcastInputSize>;

TEST(GgpoMouseInputTest, AccumulatedMovementFitsEachAcceptedSample)
{
	ggpo::Inputs input{};
	input.setMouseDeltas(40000.f, -40000.f, 1.6f);
	EXPECT_EQ(input.u.relPos.x, 32767);
	EXPECT_EQ(input.u.relPos.y, -32768);
	EXPECT_EQ(input.u.relPos.wheel, 2);
	input.setMouseDeltas(40000.f - input.u.relPos.x, -40000.f - input.u.relPos.y, 1.6f - input.u.relPos.wheel);
	EXPECT_EQ(input.u.relPos.x, 7233);
	EXPECT_EQ(input.u.relPos.y, -7232);
	EXPECT_EQ(input.u.relPos.wheel, 0);
}

TEST_F(GgpoInputHistoryTest, FailedSnapshotStopsFrameAdvance)
{
	sync.IncrementFrame();
	failSave = true;
	EXPECT_THROW(sync.IncrementFrame(), GGPOException);
}

TEST_F(GgpoInputHistoryTest, FailedReplayStopsAtTheRestoredFrame)
{
	sync.IncrementFrame();
	sync.IncrementFrame();
	failReplay = true;
	EXPECT_THROW(sync.AdjustSimulation(1), GGPOException);
	EXPECT_FALSE(sync.InRollback());
	EXPECT_EQ(sync.GetFrameCount(), 1);
}

TEST_F(GgpoInputHistoryTest, FirstControllerReadCanFollowSeveralConfirmedFrames)
{
	for (int frame = 0; frame < 8; ++frame)
	{
		addDelayedInputs();
		sync.SetLastConfirmedFrame(frame + 6);
		sync.IncrementFrame();
	}
	addDelayedInputs();
	sync.SetLastConfirmedFrame(14);
	ASSERT_EQ(14, sync.GetLastConfirmedFrame());
	char inputs[2]{};
	for (int read = 0; read < 2; ++read)
	{
		ASSERT_EQ(0, sync.SynchronizeInputs(inputs, sizeof(inputs)));
		EXPECT_EQ(3, inputs[0]);   // Local input submitted on frame 2.
		EXPECT_EQ(65, inputs[1]);  // Remote input submitted on frame 1.
		sync.SetLastConfirmedFrame(14);
	}
}

TEST_F(GgpoInputHistoryTest, HistoryAdvancesAcrossLongGapsBetweenControllerReads)
{
	char inputs[2]{};
	addDelayedInputs();
	ASSERT_EQ(0, sync.SynchronizeInputs(inputs, sizeof(inputs)));
	EXPECT_EQ(0, inputs[0]);
	EXPECT_EQ(0, inputs[1]);
	for (int frame = 1; frame <= 2 * INPUT_QUEUE_LENGTH + 7; ++frame)
	{
		sync.IncrementFrame();
		addDelayedInputs();
		sync.SetLastConfirmedFrame(frame + 6);
	}
	ASSERT_EQ(0, sync.SynchronizeInputs(inputs, sizeof(inputs)));
	EXPECT_EQ(2, inputs[0]);
	EXPECT_EQ(64, inputs[1]);
}

TEST_F(GgpoInputHistoryTest, LateRemoteInputReplaysWithOriginalLocalInputs)
{
	sync.SetFrameDelay(0, 0);
	char remote = 'A';
	GameInput input;
	for (int frame = 0; frame < 5; ++frame)
	{
		char local = static_cast<char>(frame);
		input.init(frame, &local, 1);
		ASSERT_TRUE(sync.AddLocalInput(0, input));
		if (frame < 2)
		{
			input.init(frame, &remote, 1);
			sync.AddRemoteInput(1, input);
		}
		Inputs inputs{};
		sync.SynchronizeInputs(inputs.data(), inputs.size());
		EXPECT_EQ(remote, inputs[1]);
		sync.IncrementFrame();
		sync.SetLastConfirmedFrame(frame == 0 ? 0 : 1);
	}

	remote = 'B';
	input.init(2, &remote, 1);
	sync.AddRemoteInput(1, input);
	sync.CheckSimulation(0);
	const std::vector<Inputs> expected{{2, 'B'}, {3, 'B'}, {4, 'B'}};
	EXPECT_EQ(expected, replayed);
	EXPECT_EQ(5, sync.GetFrameCount());
}

TEST_F(GgpoDreamcastInputTest, LateTriggerRampReplaysBothPlayersAtMaplePrecision)
{
	sync.SetFrameDelay(0, 0);
	const std::array<std::uint16_t, 5> pressure{0, 0x3fff, 0x4000, 0x80ab, 0xffff};
	std::array<ggpo::Inputs, pressure.size()> remote{};
	GameInput input;
	for (int frame = 0; frame < static_cast<int>(pressure.size()); ++frame)
	{
		const auto throttle = pressure[frame];
		const auto brake = pressure[pressure.size() - 1 - frame];
		ggpo::Inputs local{};
		local.u.analog.x = 42;
		local.setDreamcastTriggers(brake, throttle);
		input.init(frame, reinterpret_cast<char*>(&local), ggpo::DreamcastInputSize);
		ASSERT_TRUE(sync.AddLocalInput(0, input));

		remote[frame].u.analog.x = 99;
		remote[frame].setDreamcastTriggers(throttle, brake);
		if (frame == 0)
		{
			input.init(frame, reinterpret_cast<char*>(&remote[frame]), ggpo::DreamcastInputSize);
			sync.AddRemoteInput(1, input);
		}
		Inputs predicted{};
		sync.SynchronizeInputs(predicted.data(), predicted.size());
		// The peer has only reported frame zero. Local pressure keeps changing.
		EXPECT_EQ(0, std::memcmp(predicted.data(), &local, ggpo::DreamcastInputSize));
		EXPECT_EQ(0, std::memcmp(predicted.data() + ggpo::DreamcastInputSize, &remote[0], ggpo::DreamcastInputSize));
		sync.IncrementFrame();
	}

	for (int frame = 1; frame < static_cast<int>(pressure.size()); ++frame)
	{
		input.init(frame, reinterpret_cast<char*>(&remote[frame]), ggpo::DreamcastInputSize);
		sync.AddRemoteInput(1, input);
	}
	sync.CheckSimulation(0);
	ASSERT_EQ(pressure.size() - 1, replayed.size());
	for (std::size_t frame = 1; frame < pressure.size(); ++frame)
	{
		for (int player = 0; player < 2; ++player)
		{
			SCOPED_TRACE(::testing::Message() << "frame " << frame << ", player " << player);
			ggpo::Inputs packet{};
			std::memcpy(&packet, replayed[frame - 1].data() + player * ggpo::DreamcastInputSize, ggpo::DreamcastInputSize);
			std::uint16_t left, right;
			packet.getDreamcastTriggers(left, right);
			const auto opposite = pressure.size() - 1 - frame;
			EXPECT_EQ(pressure[player == 0 ? opposite : frame] >> 8, left >> 8);
			EXPECT_EQ(pressure[player == 0 ? frame : opposite] >> 8, right >> 8);
			EXPECT_EQ(player == 0 ? 42 : 99, packet.u.analog.x);
		}
	}
}

TEST(GgpoInputQueueTest, RepeatedDiscardOfAllInputsKeepsPredictionSeed)
{
	InputQueue queue(1);
	char value = 'A';
	GameInput input;
	input.init(0, &value, 1);
	queue.AddInput(input);
	queue.DiscardConfirmedFrames(0);
	queue.DiscardConfirmedFrames(0);
	EXPECT_EQ(0, queue.GetLength());
	EXPECT_FALSE(queue.GetInput(1, &input));
	EXPECT_EQ(value, input.bits[0]);
	input.init(1, &value, 1);
	queue.AddInput(input);
	EXPECT_TRUE(queue.GetInput(1, &input));
	EXPECT_EQ(1, queue.GetLength());
}
}
