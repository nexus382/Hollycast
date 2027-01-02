// Portions Copyright 2026 The Hollycast Authors
#pragma once
#include "sample_rate.h"
#include "types.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <string>
#include <vector>

class AudioBackend
{
public:
	virtual ~AudioBackend() = default;

	virtual bool init() = 0;
	virtual u32 push(const void *data, u32 frames, bool wait) = 0;
	virtual void term() {}
	virtual void clear() {}
	virtual u32 queuedFrames() { return 0; }
	virtual bool hasQueueControl() const { return false; }

	struct Option {
		std::string name;
		std::string caption;
		enum { integer, checkbox, list } type;

		int minValue;
		int maxValue;
		std::vector<std::string> values;
	};
	virtual const Option *getOptions(int *count) {
		*count = 0;
		return nullptr;
	}

	virtual bool initRecord(u32 sampling_freq) { return false; }
	virtual u32 record(void *, u32) { return 0; }
	virtual void termRecord() {}

	std::string slug;
	virtual std::string getName() const { return name; }

	static size_t getCount() { return backends == nullptr ? 0 : backends->size(); }
	static AudioBackend *getBackend(size_t index) { return backends == nullptr ? nullptr : (*backends)[index]; }
	static AudioBackend *getBackend(const std::string& slug, bool logSelection = true);

protected:
	AudioBackend(const std::string& slug, const std::string& name)
		: slug(slug), name(name) {
		registerAudioBackend(this);
	}
	std::string name;

private:
	static void registerAudioBackend(AudioBackend *backend)
	{
		if (backends == nullptr)
			backends = new std::vector<AudioBackend *>();
		backends->push_back(backend);
		std::sort(backends->begin(), backends->end(), [](AudioBackend *b1, AudioBackend *b2) { return b1->slug < b2->slug; });
	}

	static std::vector<AudioBackend *> *backends;
};

void RegisterAudioEvents();
void InitAudio();
void TermAudio();
void ClearAudioOutput();
u32 AudioOutputQueuedFrames();
void WriteSample(s16 right, s16 left);
// Record unscaled console audio until the game unloads or the WAV file reaches its size limit.
bool StartAudioCapture(const std::string& path, std::string& error);
// Returns false and sets error if recording ended early or the file couldn't be finished.
bool StopAudioCapture(std::string& error);
#ifdef HOLLYCAST_HAVE_WEBRTC
// The tap receives borrowed interleaved L/R PCM16 frames at 44.1 kHz,
// before host volume. It must copy promptly and never wait for the consumer.
using AudioOutputTap = void (*)(const void *frames, u32 count);
void SetAudioOutputTap(AudioOutputTap tap);
#endif
// Plays interleaved stereo frames while no game is running, opening the backend if needed.
bool CanPushUiAudio();
void PushUiAudio(const s16 *frames, u32 count);
// Closes a backend opened by PushUiAudio. A running game's backend is left alone.
void StopUiAudio();

// Monotonic backend counters for opt-in diagnostics. The audio callback only
// updates atomics; reporting happens on the emulation thread.
struct AudioOutputDiagnostics {
	u64 requestedFrames, silentFrames, underruns, droppedFrames;
};
AudioOutputDiagnostics audioOutputDiagnostics();
const char* audioOutputBackend();
void audioOutputRequested(u32 frames);
void audioOutputUnderrun(u32 silentFrames);
void audioOutputDropped(u32 frames);
void audioOutputWaited(u64 nanoseconds);
double audioOutputBlockedSeconds();

void StartAudioRecording(bool eight_khz);
u32 RecordAudio(void *buffer, u32 samples);
void StopAudioRecording();

constexpr u32 SAMPLE_COUNT = 512;	// AudioBackend::push() is always called with that many frames

class RingBuffer
{
	std::vector<u8> buffer;
	alignas(64) std::atomic_int readCursor { 0 };
	alignas(64) std::atomic_int writeCursor { 0 };

	u32 readSize() {
		return (u32)((writeCursor - readCursor + buffer.size()) % buffer.size());
	}
	u32 writeSize() {
		return (u32)((readCursor - writeCursor + buffer.size() - 1) % buffer.size());
	}

public:
	bool write(const u8 *data, u32 size)
	{
		if (size > writeSize())
			return false;
		u32 wc = writeCursor;
		u32 chunkSize = std::min<u32>(size, (u32)buffer.size() - wc);
		memcpy(&buffer[wc], data, chunkSize);
		wc = (wc + chunkSize) % buffer.size();
		size -= chunkSize;
		if (size > 0)
		{
			data += chunkSize;
			memcpy(&buffer[wc], data, size);
			wc = (wc + size) % buffer.size();
		}
		writeCursor = wc;
		return true;
	}

	bool read(u8 *data, u32 size)
	{
		if (size > readSize())
			return false;
		u32 rc = readCursor;
		u32 chunkSize = std::min<u32>(size, (u32)buffer.size() - rc);
		memcpy(data, &buffer[rc], chunkSize);
		rc = (rc + chunkSize) % buffer.size();
		size -= chunkSize;
		if (size > 0)
		{
			data += chunkSize;
			memcpy(data, &buffer[rc], size);
			rc = (rc + size) % buffer.size();
		}
		readCursor = rc;
		return true;
	}

	void setCapacity(size_t size)
	{
		std::fill(buffer.begin(), buffer.end(), 0);
		buffer.resize(size);
		readCursor = 0;
		writeCursor = 0;
	}
};
