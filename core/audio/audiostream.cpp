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
#include <nowide/cstdio.hpp>

#include <cstring>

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

// The RIFF chunk size is 32 bits and also counts the 36 header bytes that follow it
constexpr u32 MAX_CAPTURE_BYTES = (0xffffffffu - 36) / sizeof(SoundFrame) * sizeof(SoundFrame);

static std::mutex captureMutex;
static std::atomic<bool> capturing{false};	// lets WriteSample() skip the lock when no capture is running
static FILE *captureFile;
static u32 captureDataBytes;
static SoundFrame captureBuffer[SAMPLE_COUNT];
static u32 captureWritePtr;
static std::string captureError;	// why the capture ended early. Cleared once reported to the caller.

static void writeLe16(u8 *dst, u16 v)
{
	dst[0] = (u8)(v & 0xff);
	dst[1] = (u8)((v >> 8) & 0xff);
}

static void writeLe32(u8 *dst, u32 v)
{
	dst[0] = (u8)(v & 0xff);
	dst[1] = (u8)((v >> 8) & 0xff);
	dst[2] = (u8)((v >> 16) & 0xff);
	dst[3] = (u8)((v >> 24) & 0xff);
}

static bool writeWavHeader(FILE *f, u32 dataBytes)
{
	u8 hdr[44];
	std::memcpy(hdr + 0, "RIFF", 4);
	writeLe32(hdr + 4, 36 + dataBytes);
	std::memcpy(hdr + 8, "WAVE", 4);
	std::memcpy(hdr + 12, "fmt ", 4);
	writeLe32(hdr + 16, 16);        // PCM chunk size
	writeLe16(hdr + 20, 1);         // PCM format
	writeLe16(hdr + 22, 2);         // stereo
	writeLe32(hdr + 24, audio::OutputSampleRate);
	writeLe32(hdr + 28, audio::OutputSampleRate * sizeof(SoundFrame)); // byte rate
	writeLe16(hdr + 32, sizeof(SoundFrame)); // block align
	writeLe16(hdr + 34, 16);        // bits per sample
	std::memcpy(hdr + 36, "data", 4);
	writeLe32(hdr + 40, dataBytes);
	return std::fseek(f, 0, SEEK_SET) == 0
			&& std::fwrite(hdr, sizeof(hdr), 1, f) == 1;
}

// Writes the buffered samples. Sets captureError if some of them can't be written.
static void flushCaptureLocked()
{
	const u32 room = (MAX_CAPTURE_BYTES - captureDataBytes) / sizeof(SoundFrame);
	const u32 count = std::min(captureWritePtr, room);
	const u32 written = (u32)std::fwrite(captureBuffer, sizeof(SoundFrame), count, captureFile);
	captureDataBytes += written * sizeof(SoundFrame);
	if (written != count)
		captureError = "Failed to write to the audio capture file";
	else if (count != captureWritePtr)
		captureError = "The audio capture reached the maximum size of a WAV file";
	captureWritePtr = 0;
}

static void closeCaptureLocked()
{
	capturing = false;
	bool success = writeWavHeader(captureFile, captureDataBytes);
	if (std::fclose(captureFile) != 0)
		success = false;
	captureFile = nullptr;
	if (!success && captureError.empty())
		captureError = "Failed to finish the audio capture file";
	if (!captureError.empty())
		ERROR_LOG(AUDIO, "%s", captureError.c_str());
}

static void stopCaptureLocked()
{
	if (captureFile != nullptr)
	{
		flushCaptureLocked();
		closeCaptureLocked();
	}
}

bool StartAudioCapture(const std::string& path, std::string& error)
{
	// Lua can start a capture before the first backend opens.
	RegisterAudioEvents();
	const std::lock_guard lock(captureMutex);
	stopCaptureLocked();
	captureError.clear();
	error.clear();
	FILE *f = nowide::fopen(path.c_str(), "wb");
	if (f == nullptr) {
		error = "Failed to open audio capture file: " + path;
		return false;
	}
	// Samples are already written in blocks. Without a second buffer, a write error is reported right away
	// and captureDataBytes is what the file really contains.
	if (std::setvbuf(f, nullptr, _IONBF, 0) != 0 || !writeWavHeader(f, 0)) {
		error = "Failed to write audio capture file: " + path;
		std::fclose(f);
		nowide::remove(path.c_str());
		return false;
	}
	captureFile = f;
	captureDataBytes = 0;
	captureWritePtr = 0;
	capturing = true;
	return true;
}

bool StopAudioCapture(std::string& error)
{
	const std::lock_guard lock(captureMutex);
	stopCaptureLocked();
	error = std::move(captureError);
	captureError.clear();
	return error.empty();
}

AudioBackend *AudioBackend::getBackend(const std::string& slug, bool logSelection)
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
		if (logSelection)
			INFO_LOG(AUDIO, "Auto-selected audio backend \"%s\" (%s).", autoBackend->slug.c_str(), autoBackend->getName().c_str());

		return autoBackend;
	}
	for (auto backend : *backends)
	{
		if (backend->slug == slug)
			return backend;
	}
	if (logSelection)
		WARN_LOG(AUDIO, "WARNING: Audio backend \"%s\" not found!", slug.c_str());
	return nullptr;
}

void WriteSample(s16 r, s16 l)
{
	if (capturing)
	{
		const std::lock_guard lock(captureMutex);
		// The capture may have been stopped in the meantime
		if (captureFile != nullptr)
		{
			captureBuffer[captureWritePtr].l = l;
			captureBuffer[captureWritePtr].r = r;
			if (++captureWritePtr == SAMPLE_COUNT)
			{
				flushCaptureLocked();
				if (!captureError.empty())
					closeCaptureLocked();
			}
		}
	}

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
	RegisterAudioEvents();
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

void RegisterAudioEvents()
{
	static std::once_flag once;
	std::call_once(once, [] {
		EventManager::listen(Event::Terminate, [](Event, void *) {
			writePtr = 0;
			const std::lock_guard lock(captureMutex);
			stopCaptureLocked();
		});
		EventManager::listen(Event::LoadState, [](Event, void *) { writePtr = 0; });
	});
}
