// Portions Copyright 2026 The Hollycast Authors
#include "opus_encoder.h"
#ifndef __ANDROID__
#include <SDL.h>
#endif
#include <opus.h>
#include <array>

namespace remoteplay {
namespace {
class Encoder final : public OpusAudioEncoder
{
public:
	Encoder(PacketCallback callback) : callback(std::move(callback))
	{
		int error;
		encoder = opus_encoder_create(48000, 2, OPUS_APPLICATION_RESTRICTED_LOWDELAY, &error);
#ifndef __ANDROID__
		stream = SDL_NewAudioStream(AUDIO_S16SYS, 2, 44100, AUDIO_S16SYS, 2, 48000);
#endif
		if (encoder) {
			opus_encoder_ctl(encoder, OPUS_SET_BITRATE(96000));
			opus_encoder_ctl(encoder, OPUS_SET_COMPLEXITY(5));
		}
	}
	~Encoder() override {
#ifndef __ANDROID__
		if (stream) SDL_FreeAudioStream(stream);
#endif
		if (encoder) opus_encoder_destroy(encoder);
	}
	bool valid() const {
#ifdef __ANDROID__
		return encoder != nullptr;
#else
		return encoder && stream;
#endif
	}
	void encode(const s16 *stereo, size_t frames) override
	{
#ifdef __ANDROID__
		// Resample 44.1 kHz to 48 kHz with a continuous 147:160 phase.
		for (size_t i = 0; i < frames; ++i, stereo += 2)
		{
			if (!havePrevious)
			{
				previous = { stereo[0], stereo[1] };
				havePrevious = true;
			}
			while (phase < 160)
			{
				for (size_t channel = 0; channel < 2; ++channel)
					pcm[used++] = (previous[channel] * (160 - phase) + stereo[channel] * phase) / 160;
				phase += 147;
				if (used == pcm.size())
				{
					encodePacket(pcm);
					used = 0;
				}
			}
			phase -= 160;
			previous = { stereo[0], stereo[1] };
		}
#else
		if (SDL_AudioStreamPut(stream, stereo, (int)(frames * 2 * sizeof(s16))) < 0)
			return;
		std::array<s16, 960 * 2> pcm;
		while (SDL_AudioStreamAvailable(stream) >= (int)sizeof(pcm))
		{
			if (SDL_AudioStreamGet(stream, pcm.data(), sizeof(pcm)) != sizeof(pcm)) break;
			encodePacket(pcm);
		}
#endif
	}
private:
	void encodePacket(const std::array<s16, 960 * 2>& samples)
	{
		std::array<u8, 4096> packet;
		int bytes = opus_encode(encoder, samples.data(), 960, packet.data(), packet.size());
		if (bytes > 0)
			callback(std::vector<u8>(packet.begin(), packet.begin() + bytes));
	}
	OpusEncoder *encoder = nullptr;
#ifdef __ANDROID__
	std::array<s16, 960 * 2> pcm {};
	std::array<s16, 2> previous {};
	size_t used = 0;
	int phase = 0;
	bool havePrevious = false;
#else
	SDL_AudioStream *stream = nullptr;
#endif
	PacketCallback callback;
};
}
std::unique_ptr<OpusAudioEncoder> OpusAudioEncoder::create(PacketCallback callback)
{
	auto encoder = std::make_unique<Encoder>(std::move(callback));
	if (!encoder->valid()) return nullptr;
	return encoder;
}
}
