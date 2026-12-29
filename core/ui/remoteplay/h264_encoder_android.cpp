#include "h264_encoder.h"

#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <android/native_window.h>

#include <algorithm>
#include <chrono>
#include <cstring>

namespace remoteplay {
namespace {

constexpr char mime[] = "video/avc";

void appendNal(std::vector<u8>& output, const u8 *data, size_t size)
{
	for (int shift = 24; shift >= 0; shift -= 8)
		output.push_back(static_cast<u8>(size >> shift));
	output.insert(output.end(), data, data + size);
}

bool appendAnnexB(std::vector<u8>& output, const u8 *data, size_t size)
{
	size_t nal = size;
	for (size_t i = 0; i + 2 < size; ++i)
	{
		if (data[i] != 0 || data[i + 1] != 0)
			continue;
		const size_t prefix = data[i + 2] == 1 ? 3
				: data[i + 2] == 0 && i + 3 < size && data[i + 3] == 1 ? 4 : 0;
		if (prefix == 0)
			continue;
		if (nal < i)
			appendNal(output, data + nal, i - nal);
		nal = i + prefix;
		i = nal - 1;
	}
	if (nal < size)
	{
		appendNal(output, data + nal, size - nal);
		return true;
	}
	return false;
}

class AndroidEncoder final : public H264Encoder
{
public:
	AndroidEncoder(int width, int height, int fps, SampleCallback callback)
		: width(width), height(height), fps(fps), callback(std::move(callback)) {}

	~AndroidEncoder() override
	{
		if (surface != EGL_NO_SURFACE)
			eglDestroySurface(display, surface);
		window.reset();
		if (codec)
		{
			if (started)
				AMediaCodec_stop(codec);
			AMediaCodec_delete(codec);
		}
	}

	bool init(int bitrateKbps, bool surfaceInput = false)
	{
		codec = AMediaCodec_createEncoderByType(mime);
		if (!codec)
			return false;
		AMediaFormat *format = AMediaFormat_new();
		if (!format)
			return false;
		AMediaFormat_setString(format, "mime", mime);
		AMediaFormat_setInt32(format, "width", width);
		AMediaFormat_setInt32(format, "height", height);
		AMediaFormat_setInt32(format, "frame-rate", fps);
		AMediaFormat_setInt32(format, "bitrate", bitrateKbps * 1000);
		AMediaFormat_setInt32(format, "i-frame-interval", 1);
		AMediaFormat_setInt32(format, "color-format", surfaceInput ? 0x7f000789 : 21); // Surface or NV12
		AMediaFormat_setInt32(format, "profile", 1); // AVC Baseline
		AMediaFormat_setInt32(format, "max-bframes", 0);
		const auto result = AMediaCodec_configure(codec, format, nullptr, nullptr, AMEDIACODEC_CONFIGURE_FLAG_ENCODE);
		AMediaFormat_delete(format);
		if (result != AMEDIA_OK)
			return false;
		if (surfaceInput)
		{
			if (__builtin_available(android 26, *))
			{
				ANativeWindow *nativeWindow = nullptr;
				if (AMediaCodec_createInputSurface(codec, &nativeWindow) != AMEDIA_OK)
					return false;
				window.reset(nativeWindow, ANativeWindow_release);
			}
			else
				return false;
		}
		started = AMediaCodec_start(codec) == AMEDIA_OK;
		return started;
	}

	void encodeRgb(const u8 *rgb, int w, int h) override
	{
		if ((w & ~1) != width || (h & ~1) != height)
			return;
		drain();
		const ssize_t index = AMediaCodec_dequeueInputBuffer(codec, 0);
		if (index < 0)
			return;
		size_t capacity = 0;
		u8 *input = AMediaCodec_getInputBuffer(codec, index, &capacity);
		const size_t pixels = static_cast<size_t>(width) * height;
		const size_t bytes = pixels + pixels / 2;
		const uint64_t timestamp = frame++ * 1000000 / fps;
		if (!input || capacity < bytes)
		{
			AMediaCodec_queueInputBuffer(codec, index, 0, 0, timestamp, 0);
			return;
		}
		for (int y = 0; y < height; y += 2)
			for (int x = 0; x < width; x += 2)
			{
				int r = 0, g = 0, b = 0;
				for (int dy = 0; dy < 2; ++dy)
					for (int dx = 0; dx < 2; ++dx)
					{
						const size_t p = static_cast<size_t>(y + dy) * width + x + dx;
						const u8 *c = rgb + (static_cast<size_t>(y + dy) * w + x + dx) * 3;
						input[p] = ((66 * c[0] + 129 * c[1] + 25 * c[2] + 128) >> 8) + 16;
						r += c[0];
						g += c[1];
						b += c[2];
					}
				const size_t p = pixels + static_cast<size_t>(y / 2) * width + x;
				input[p] = ((-38 * r - 74 * g + 112 * b + 512) >> 10) + 128;
				input[p + 1] = ((112 * r - 94 * g - 18 * b + 512) >> 10) + 128;
			}
		AMediaCodec_queueInputBuffer(codec, index, 0, bytes, timestamp, 0);
		drain();
	}

	void requestKeyframe() override
	{
		// A one-second GOP also covers devices below API 26, where the
		// MediaCodec NDK cannot request a sync frame on demand.
	}

	const std::shared_ptr<ANativeWindow>& inputWindow() const override { return window; }

	bool submitSurfaceFrame(const std::function<void()>& drawFrame) override
	{
		const EGLDisplay currentDisplay = eglGetCurrentDisplay();
		const EGLContext context = eglGetCurrentContext();
		if (!window || currentDisplay == EGL_NO_DISPLAY || context == EGL_NO_CONTEXT)
			return false;
		if (surface == EGL_NO_SURFACE)
		{
			EGLint count;
			EGLConfig config;
			// The display surface can use RGBX, which some hardware encoders reject.
			const EGLint attributes[] = {
				EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
				EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR,
				EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
				EGL_RECORDABLE_ANDROID, EGL_TRUE, EGL_NONE
			};
			if (!eglChooseConfig(currentDisplay, attributes, &config, 1, &count) || count != 1)
				return false;
			display = currentDisplay;
			surface = eglCreateWindowSurface(display, config, window.get(), nullptr);
		}
		const EGLSurface draw = eglGetCurrentSurface(EGL_DRAW);
		const EGLSurface read = eglGetCurrentSurface(EGL_READ);
		if (surface == EGL_NO_SURFACE || display != currentDisplay
				|| !eglMakeCurrent(display, surface, surface, context))
			return false;
		drawFrame();
		const auto presentationTime = reinterpret_cast<PFNEGLPRESENTATIONTIMEANDROIDPROC>(
				eglGetProcAddress("eglPresentationTimeANDROID"));
		if (presentationTime)
			presentationTime(display, surface, std::chrono::duration_cast<std::chrono::nanoseconds>(
					std::chrono::steady_clock::now().time_since_epoch()).count());
		const bool swapped = eglSwapBuffers(display, surface);
		return eglMakeCurrent(display, draw, read, context) && swapped;
	}

	bool drain(int64_t timeoutUs = 0) override
	{
		for (;;)
		{
			AMediaCodecBufferInfo info {};
			const ssize_t index = AMediaCodec_dequeueOutputBuffer(codec, &info, timeoutUs);
			timeoutUs = 0;
			if (index == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED
					|| index == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED)
				continue;
			if (index < 0)
				return index == AMEDIACODEC_INFO_TRY_AGAIN_LATER;
			size_t capacity = 0;
			const u8 *data = AMediaCodec_getOutputBuffer(codec, index, &capacity);
			const bool keyframe = (info.flags & 1) != 0; // BUFFER_FLAG_KEY_FRAME
			std::vector<u8> sample;
			if (data && info.size > 0 && info.offset >= 0
					&& static_cast<size_t>(info.offset) + info.size <= capacity)
			{
				data += info.offset;
				if (info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG)
				{
					parameterSets.clear();
					appendAnnexB(parameterSets, data, info.size);
				}
				else
				{
					if (keyframe)
						sample = parameterSets;
					if (!appendAnnexB(sample, data, info.size))
						sample.clear();
				}
			}
			AMediaCodec_releaseOutputBuffer(codec, index, false);
			if (!sample.empty())
				callback(sample, keyframe);
		}
	}

private:
	EGLDisplay display = EGL_NO_DISPLAY;
	EGLSurface surface = EGL_NO_SURFACE;
	std::shared_ptr<ANativeWindow> window;
	const int width, height, fps;
	SampleCallback callback;
	AMediaCodec *codec = nullptr;
	bool started = false;
	uint64_t frame = 0;
	std::vector<u8> parameterSets;
};
} // namespace

std::unique_ptr<H264Encoder> H264Encoder::create(int width, int height, int fps, int bitrateKbps,
		SampleCallback callback)
{
	if (width < 2 || height < 2 || fps <= 0)
		return nullptr;
	// NV12 shares each chroma sample across a 2x2 block. Crop the last
	// row or column when the renderer's aspect calculation yields an odd size.
	auto encoder = std::make_unique<AndroidEncoder>(width & ~1, height & ~1, fps, std::move(callback));
	if (!encoder->init(bitrateKbps))
		return nullptr;
	return encoder;
}

std::unique_ptr<H264Encoder> H264Encoder::createSurface(int width, int height, int fps,
		int bitrateKbps, SampleCallback callback)
{
	if (width < 2 || height < 2 || fps <= 0)
		return nullptr;
	auto encoder = std::make_unique<AndroidEncoder>(width, height, fps, std::move(callback));
	if (!encoder->init(bitrateKbps, true))
		return nullptr;
	return encoder;
}

bool h264EncoderAvailable() { return true; }
} // namespace remoteplay
