// Copyright 2026 The Hollycast Authors
// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui_sound.h"
#include "audiostream.h"
#include "cfg/option.h"
#include "emulator.h"
#include "oslib/oslib.h"
#include "oslib/resources.h"
#include "oslib/storage.h"
#include "stdclass.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>

namespace
{
using Clock = std::chrono::steady_clock;
constexpr auto IdleTimeout = std::chrono::seconds(3);
constexpr u32 LeadFrames = 2048; // Sent ahead of playback, to ride out a slow frame.
constexpr u32 FlushFrames = 1024; // Trailing silence: a backend can hold back a partial device buffer.
Clock::time_point lastPlayed, queueStart;
bool playedSinceIdle;
UiSoundQueue queue, achievementQueue;
Clock::time_point achievementQueueStart;
constexpr size_t MaxAchievementEvents = 8;
constexpr size_t MaxAchievementFileBytes = 512 * 1024;
constexpr struct {
	const char* name;
	const config::Option<bool>* enabled;
} AchievementSounds[] = {
	{"login.wav", &config::AchievementsLoginSound},
	{"unlock.wav", &config::AchievementsUnlockSound},
	{"leaderboard.wav", &config::AchievementsLeaderboardSound},
	{"game-complete.wav", &config::AchievementsGameCompleteSound},
	{"leaderboard-cancel.wav", &config::AchievementsLeaderboardCancelSound},
	{"game-set.wav", &config::AchievementsGameSetSound},
};
static_assert(std::size(AchievementSounds) == static_cast<size_t>(AchievementSound::Count));
constexpr char BundledAchievementSoundPath[] = "sounds/retroachievements/";
std::mutex achievementSoundMutex;
std::array<AchievementSound, MaxAchievementEvents> achievementEvents;
size_t achievementEventCount;
const std::vector<s16>* gameSound;
size_t gameSoundPosition;

const std::vector<s16>& achievementClip(AchievementSound sound)
{
	// Each clip is loaded on first use and kept until restart. The mixer only
	// borrows pointers to these immutable buffers.
	static std::array<std::vector<s16>, std::size(AchievementSounds)> clips;
	static std::array<bool, std::size(AchievementSounds)> loaded{};
	const size_t index = static_cast<size_t>(sound);
	auto& clip = clips[index];
	if (loaded[index])
		return clip;
	loaded[index] = true;

	const char* name = AchievementSounds[index].name;
	const std::string path = get_writable_data_path(std::string("sounds/") + name);
	try {
		std::unique_ptr<hostfs::File> file(hostfs::storage().openFile(path, "rb"));
		if (file != nullptr)
		{
			const s64 size = file->size();
			if (size > 0 && size <= static_cast<s64>(MaxAchievementFileBytes))
			{
				std::vector<u8> bytes(static_cast<size_t>(size));
				if (file->read(bytes.data(), 1, bytes.size()) == bytes.size()
						&& decodeUiSound(bytes.data(), bytes.size(), clip))
					return clip;
			}
			WARN_LOG(AUDIO, "Invalid RetroAchievements sound override: %s", path.c_str());
		}
	} catch (const FlycastException&) {
		// The storage provider can reject a missing or unreadable override.
	}
	size_t size = 0;
	const auto bytes = resource::load(std::string(BundledAchievementSoundPath) + name, size);
	if (bytes == nullptr || !decodeUiSound(bytes.get(), size, clip))
		WARN_LOG(AUDIO, "Cannot decode bundled RetroAchievements sound: %s", name);
	return clip;
}

u32 readLe(const u8* data, int bytes)
{
	u32 value = 0;
	for (int i = 0; i < bytes; ++i)
		value |= static_cast<u32>(data[i]) << (i * 8);
	return value;
}
}

bool decodeUiSound(const u8* data, size_t size, std::vector<s16>& stereo)
{
	stereo.clear();
	if (size < 12 || std::memcmp(data, "RIFF", 4) != 0 || std::memcmp(data + 8, "WAVE", 4) != 0)
		return false;
	u32 channels = 0;
	for (size_t pos = 12; pos + 8 <= size;)
	{
		const u32 chunkSize = readLe(data + pos + 4, 4);
		const size_t body = pos + 8;
		if (chunkSize > size - body)
			return false;
		if (std::memcmp(data + pos, "fmt ", 4) == 0)
		{
			if (chunkSize < 16 || readLe(data + body, 2) != 1 || readLe(data + body + 4, 4) != audio::OutputSampleRate
					|| readLe(data + body + 14, 2) != 16)
				return false;
			channels = readLe(data + body + 2, 2);
			if (channels != 1 && channels != 2)
				return false;
		}
		else if (std::memcmp(data + pos, "data", 4) == 0)
		{
			if (channels == 0 || chunkSize == 0 || chunkSize % (channels * 2) != 0)
				return false;
			const size_t frames = chunkSize / (channels * 2);
			stereo.reserve(frames * 2);
			for (size_t frame = 0; frame < frames; ++frame)
			{
				const u8* sample = data + body + frame * channels * 2;
				const s16 left = static_cast<s16>(readLe(sample, 2));
				stereo.push_back(left);
				stereo.push_back(channels == 2 ? static_cast<s16>(readLe(sample + 2, 2)) : left);
			}
			return !stereo.empty();
		}
		pos = body + chunkSize + (chunkSize & 1);
	}
	return false;
}

void UiSoundQueue::add(const std::vector<s16>& stereo)
{
	if (empty())
	{
		pending.clear();
		position = 0;
		framesTaken = 0;
	}
	const size_t needed = position + stereo.size() + FlushFrames * 2;
	if (pending.size() < needed)
		pending.resize(needed);
	for (size_t i = 0; i < stereo.size(); ++i)
	{
		const int mixed = pending[position + i] + stereo[i];
		pending[position + i] = static_cast<s16>(std::clamp(mixed, -32768, 32767));
	}
}

u32 UiSoundQueue::take(double elapsedSeconds, s16* stereo, u32 maxFrames)
{
	if (empty())
		return 0;
	const u64 due = static_cast<u64>(elapsedSeconds * audio::OutputSampleRate) + LeadFrames;
	if (framesTaken >= due)
		return 0;
	const u32 frames = static_cast<u32>(std::min<size_t>(maxFrames, (pending.size() - position) / 2));
	std::copy_n(pending.data() + position, frames * 2, stereo);
	position += frames * 2;
	framesTaken += frames;
	return frames;
}

static void pumpUiSound()
{
	if (!CanPushUiAudio())
		return;
	s16 chunk[SAMPLE_COUNT * 2];
	s16 cue[SAMPLE_COUNT * 2];
	const auto now = Clock::now();
	const double elapsed = std::chrono::duration<double>(now - queueStart).count();
	const double cueElapsed = std::chrono::duration<double>(now - achievementQueueStart).count();
	while (true)
	{
		const u32 frames = queue.take(elapsed, chunk, SAMPLE_COUNT);
		const u32 cueFrames = achievementQueue.take(cueElapsed, cue, SAMPLE_COUNT);
		if (frames == 0 && cueFrames == 0)
			break;
		for (u32 i = 0; i < cueFrames * 2; ++i)
			chunk[i] = i < frames * 2 ? std::clamp(chunk[i] + cue[i], -32768, 32767) : cue[i];
		PushUiAudio(chunk, std::max(frames, cueFrames));
	}
}

static void playMenuSound(const std::vector<s16>& stereo)
{
	if (stereo.empty())
		return;
	if (queue.empty())
		queueStart = Clock::now();
	queue.add(stereo);
	pumpUiSound();
	lastPlayed = Clock::now();
	playedSinceIdle = true;
}

void playUiSound(const std::string& path)
{
	static std::map<std::string, std::vector<s16>> sounds;
	auto sound = sounds.find(path);
	if (sound == sounds.end())
	{
		std::vector<s16> decoded;
		std::ifstream file(path, std::ios::binary);
		const std::vector<u8> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
		if (!decodeUiSound(bytes.data(), bytes.size(), decoded))
			WARN_LOG(AUDIO, "Cannot play interface sound %s", path.c_str());
		sound = sounds.emplace(path, std::move(decoded)).first;
	}
	playMenuSound(sound->second);
}

void queueAchievementSound(AchievementSound sound)
{
	const std::lock_guard lock(achievementSoundMutex);
	auto end = achievementEvents.begin() + achievementEventCount;
	const auto cancellation = std::find(achievementEvents.begin(), end, AchievementSound::LeaderboardCancel);
	if (sound == AchievementSound::LeaderboardCancel && cancellation != end)
		return; // A single game action can cancel multiple active leaderboards.
	if (end == achievementEvents.end())
	{
		if (cancellation == end)
			return;
		std::move(cancellation + 1, end, cancellation);
		--achievementEventCount;
	}
	achievementEvents[achievementEventCount++] = sound;
}

u32 takeAchievementAudio(s16* stereo, u32 maxFrames)
{
	const std::unique_lock lock(achievementSoundMutex, std::try_to_lock);
	if (!lock.owns_lock() || gameSound == nullptr)
		return 0;
	const auto& clip = *gameSound;
	const u32 frames = static_cast<u32>(std::min<size_t>(maxFrames, (clip.size() - gameSoundPosition) / 2));
	std::copy_n(clip.data() + gameSoundPosition, frames * 2, stereo);
	gameSoundPosition += frames * 2;
	if (gameSoundPosition == clip.size())
	gameSound = nullptr;
	return frames;
}

void clearAchievementAudio()
{
	const std::lock_guard lock(achievementSoundMutex);
	gameSound = nullptr;
	gameSoundPosition = 0;
	auto end = achievementEvents.begin() + achievementEventCount;
	achievementEventCount = std::remove_if(achievementEvents.begin(), end,
			[](AchievementSound sound) { return sound != AchievementSound::Login; }) - achievementEvents.begin();
}

static void tickAchievementSounds()
{
	std::array<AchievementSound, MaxAchievementEvents> events;
	size_t count;
	{
		const std::lock_guard lock(achievementSoundMutex);
		count = achievementEventCount;
		std::copy_n(achievementEvents.begin(), count, events.begin());
		achievementEventCount = 0;
	}
	if (!config::EnableAchievements || !config::ShowAchievementPopups || !config::AchievementsSoundEffects
			|| config::AudioVolume.dbPower() == 0)
	{
		clearAchievementAudio();
		achievementQueue = UiSoundQueue();
		return;
	}
	for (size_t i = 0; i < count; ++i)
	{
		const auto sound = events[i];
		if (!*AchievementSounds[static_cast<size_t>(sound)].enabled)
			continue;
		const auto& clip = achievementClip(sound);
		if (clip.empty())
			continue;
		if (emu.running())
		{
			const std::lock_guard lock(achievementSoundMutex);
			// The newest visible popup takes over from the previous cue.
			gameSound = &clip;
			gameSoundPosition = 0;
		}
		else
		{
			achievementQueue = UiSoundQueue();
			achievementQueueStart = Clock::now();
			achievementQueue.add(clip);
			playedSinceIdle = true;
		}
	}
}

void tickUiSound()
{
	// The menu mixer stops advancing during gameplay. Discard its tail on
	// resume rather than playing an old popup's cue on the next pause.
	if (!achievementQueue.empty() && emu.running())
		achievementQueue = UiSoundQueue();
	tickAchievementSounds();
	if (!queue.empty() || !achievementQueue.empty())
	{
		pumpUiSound();
		lastPlayed = Clock::now();
	}
	else if (playedSinceIdle && Clock::now() - lastPlayed > IdleTimeout)
	{
		playedSinceIdle = false;
		StopUiAudio();
	}
}

void cancelUiSound()
{
	queue = UiSoundQueue();
	achievementQueue = UiSoundQueue();
	playedSinceIdle = false;
	StopUiAudio();
}
