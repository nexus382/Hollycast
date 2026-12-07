/*
    Copyright 2013 nullDC
    Portions Copyright 2019 flyinghead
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

#include "audiostream.h"
#include "ui_sound.h"
#include "cfg/option.h"
#include "emulator.h"
#include <chrono>
#include <limits>
#include <mutex>

#include <cstring>

static void registerForEvents();
static void initAudio();
static void termAudio();

struct SoundFrame { s16 l; s16 r; };

static SoundFrame Buffer[SAMPLE_COUNT];
static u32 writePtr;  // next sample index
#ifdef HOLLYCAST_HAVE_WEBRTC
static std::atomic<AudioOutputTap> outputTap { nullptr };

void SetAudioOutputTap(AudioOutputTap tap) { outputTap.store(tap); }
#endif

static AudioBackend *currentBackend;
static std::atomic<u64> requestedFrames, silentFrames, underruns, droppedFrames, blockedNanoseconds;

AudioOutputDiagnostics audioOutputDiagnostics()
{
	return {requestedFrames.load(), silentFrames.load(), underruns.load(), droppedFrames.load()};
}
const char* audioOutputBackend() { return currentBackend ? currentBackend->slug.c_str() : "none"; }
void audioOutputRequested(u32 frames) { requestedFrames.fetch_add(frames, std::memory_order_relaxed); }
void audioOutputUnderrun(u32 frames) { silentFrames.fetch_add(frames, std::memory_order_relaxed); underruns.fetch_add(1, std::memory_order_relaxed); }
void audioOutputDropped(u32 frames) { droppedFrames.fetch_add(frames, std::memory_order_relaxed); }
void audioOutputWaited(u64 ns) { blockedNanoseconds.fetch_add(ns, std::memory_order_relaxed); }
double audioOutputBlockedSeconds() { return blockedNanoseconds.load(std::memory_order_relaxed) / 1000000000.0; }
std::vector<AudioBackend *> *AudioBackend::backends;

static bool audio_recording_started;
static bool eight_khz;
static bool uiAudioOpen; // The backend was opened for interface sounds, not a game.
static std::mutex audioLifecycleMutex;

AudioBackend *AudioBackend::getBackend(const std::string& slug)
{
	if (backends == nullptr)
		return nullptr;
	if (slug == "auto")
	{
		// Prefer sdl2 if available and avoid the null driver
		AudioBackend *sdlBackend = nullptr;
		AudioBackend *autoBackend = nullptr;
		for (auto backend : *backends)
		{
			if (backend->slug == "sdl2")
				sdlBackend = backend;
			if (backend->slug != "null" && autoBackend == nullptr)
				autoBackend = backend;
		}
		if (sdlBackend != nullptr)
			autoBackend = sdlBackend;
		if (autoBackend == nullptr)
			autoBackend = backends->front();
		INFO_LOG(AUDIO, "Auto-selected audio backend \"%s\" (%s).", autoBackend->slug.c_str(), autoBackend->getName().c_str());

		return autoBackend;
	}
	for (auto backend : *backends)
	{
		if (backend->slug == slug)
			return backend;
	}
	WARN_LOG(AUDIO, "WARNING: Audio backend \"%s\" not found!", slug.c_str());
	return nullptr;
}

void WriteSample(s16 r, s16 l)
{
#ifdef HOLLYCAST_HAVE_WEBRTC
	Buffer[writePtr].r = r;
	Buffer[writePtr].l = l;
#else
	Buffer[writePtr].r = r * config::AudioVolume.dbPower();
	Buffer[writePtr].l = l * config::AudioVolume.dbPower();
#endif

	if (++writePtr == SAMPLE_COUNT)
	{
#ifdef HOLLYCAST_HAVE_WEBRTC
		if (auto tap = outputTap.load())
			tap(Buffer, SAMPLE_COUNT);
#endif
		if (currentBackend != nullptr)
		{
#ifdef HOLLYCAST_HAVE_WEBRTC
			SoundFrame output[SAMPLE_COUNT];
			const float volume = config::AudioVolume.dbPower();
			for (u32 i = 0; i < SAMPLE_COUNT; i++) {
				output[i].l = Buffer[i].l * volume;
				output[i].r = Buffer[i].r * volume;
			}
#else
			auto& output = Buffer;
#endif
			s16 cue[SAMPLE_COUNT * 2];
			const float cueVolume = config::AudioVolume.dbPower();
			const u32 cueFrames = takeAchievementAudio(cue, SAMPLE_COUNT);
			for (u32 i = 0; i < cueFrames; ++i)
			{
				output[i].l = std::clamp(output[i].l + static_cast<int>(cue[i * 2] * cueVolume), -32768, 32767);
				output[i].r = std::clamp(output[i].r + static_cast<int>(cue[i * 2 + 1] * cueVolume), -32768, 32767);
			}
			const bool wait = config::LimitFPS && !settings.input.fastForwardMode;
			if (settings.platform.isHikaru() && wait && !currentBackend->hasQueueControl()) {
				const auto start = std::chrono::steady_clock::now();
				currentBackend->push(output, SAMPLE_COUNT, wait);
				audioOutputWaited(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count());
			} else
				currentBackend->push(output, SAMPLE_COUNT, wait);
		}
		writePtr = 0;
	}
}

bool CanPushUiAudio()
{
	const std::lock_guard lock(audioLifecycleMutex);
	return !emu.running() && (currentBackend == nullptr || uiAudioOpen);
}

void PushUiAudio(const s16 *frames, u32 count)
{
	const std::lock_guard lock(audioLifecycleMutex);
	// Android can report a paused game before its emulation thread has closed
	// the backend. Only write UI audio to an output opened by the UI.
	if (emu.running() || (currentBackend != nullptr && !uiAudioOpen))
		return;
	if (currentBackend == nullptr)
	{
		initAudio();
		uiAudioOpen = currentBackend != nullptr;
	}
	if (currentBackend == nullptr)
		return;
	const float volume = config::AudioVolume.dbPower();
	SoundFrame chunk[SAMPLE_COUNT];
	for (u32 offset = 0; offset < count; offset += SAMPLE_COUNT)
	{
		std::memset(chunk, 0, sizeof(chunk));
		for (u32 i = 0; i < SAMPLE_COUNT && offset + i < count; ++i)
		{
			chunk[i].l = frames[(offset + i) * 2] * volume;
			chunk[i].r = frames[(offset + i) * 2 + 1] * volume;
		}
		// Never wait: a full buffer drops the end of a sound rather than stalling the interface.
		currentBackend->push(chunk, SAMPLE_COUNT, false);
	}
}

void StopUiAudio()
{
	const std::lock_guard lock(audioLifecycleMutex);
	if (uiAudioOpen)
		termAudio();
}

void InitAudio()
{
	const std::lock_guard lock(audioLifecycleMutex);
	initAudio();
}

static void initAudio()
{
	registerForEvents();
	termAudio();
	requestedFrames = 0; silentFrames = 0; underruns = 0; droppedFrames = 0;

	std::string slug = config::AudioBackend;
	currentBackend = AudioBackend::getBackend(slug);
	if (currentBackend == nullptr && slug != "auto")
	{
		slug = "auto";
		currentBackend = AudioBackend::getBackend(slug);
	}
	if (currentBackend != nullptr)
	{
		INFO_LOG(AUDIO, "Initializing audio backend \"%s\" (%s)...", currentBackend->slug.c_str(), currentBackend->getName().c_str());
		if (!currentBackend->init())
		{
			currentBackend = nullptr;
			if (slug != "auto")
			{
				WARN_LOG(AUDIO, "Audio driver %s failed to initialize. Defaulting to 'auto'", slug.c_str());
				slug = "auto";
				currentBackend = AudioBackend::getBackend(slug);
				if (!currentBackend->init())
					currentBackend = nullptr;
			}
		}
	}

	if (currentBackend == nullptr)
	{
		WARN_LOG(AUDIO, "Running without audio!");
		return;
	}

	if (audio_recording_started)
	{
		// Restart recording
		audio_recording_started = false;
		StartAudioRecording(eight_khz);
	}
}

void TermAudio()
{
	const std::lock_guard lock(audioLifecycleMutex);
	termAudio();
}

static void termAudio()
{
	clearAchievementAudio();
	uiAudioOpen = false;
	if (currentBackend == nullptr)
		return;

	// Save recording state before stopping
	bool rec_started = audio_recording_started;
	StopAudioRecording();
	audio_recording_started = rec_started;
	currentBackend->term();
	INFO_LOG(AUDIO, "Terminating audio backend \"%s\" (%s)...", currentBackend->slug.c_str(), currentBackend->getName().c_str());
	currentBackend = nullptr;
}

void ClearAudioOutput()
{
	clearAchievementAudio();
	writePtr = 0;
	if (currentBackend != nullptr) {
		if (currentBackend->hasQueueControl())
			currentBackend->clear();
		else {
			// Backends without a queue API must be reopened to discard old PCM.
			TermAudio();
			InitAudio();
		}
	}
}

u32 AudioOutputQueuedFrames()
{
	if (!currentBackend || !currentBackend->hasQueueControl())
		return std::numeric_limits<u32>::max();
	return writePtr + currentBackend->queuedFrames();
}

void StartAudioRecording(bool eight_khz)
{
	::eight_khz = eight_khz;
	if (currentBackend != nullptr)
		audio_recording_started = currentBackend->initRecord(eight_khz ? 8000 : 11025);
	else
		// might be called between TermAudio/InitAudio
		audio_recording_started = true;
}

u32 RecordAudio(void *buffer, u32 samples)
{
	if (!audio_recording_started || currentBackend == nullptr)
		return 0;
	return currentBackend->record(buffer, samples);
}

void StopAudioRecording()
{
	// might be called between TermAudio/InitAudio
	if (audio_recording_started && currentBackend != nullptr)
		currentBackend->termRecord();
	audio_recording_started = false;
}

static void registerForEvents()
{
	static bool done;
	if (done)
		return;
	done = true;
	// Empty the audio buffer when loading a state or terminating the game
	const auto& callback = [](Event, void *) {
		writePtr = 0;
	};
	EventManager::listen(Event::Terminate, callback);
	EventManager::listen(Event::LoadState, callback);
}
