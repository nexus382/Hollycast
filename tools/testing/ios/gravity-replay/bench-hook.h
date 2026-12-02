// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

// Private real-rendered benchmark adapter. This header is injected only into
// isolated diagnostic builds and never becomes part of the shipping binaries.
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>
#include <string_view>

namespace fps_parity {

constexpr unsigned Warmup = 120;
constexpr unsigned Window = 600;
constexpr unsigned CaptureAt = Warmup + Window + 30;
constexpr std::size_t Capacity = 12000;
enum class Kind { Vblank, WindowStart, WindowEnd, Submitted, Scene, Direct, HostSubmit, HostPresented, Capture };
struct Record
{
    Kind kind;
    std::uint64_t ns;
    std::uint64_t cycles;
    unsigned vblank;
    unsigned submissionVblank;
    unsigned frameId;
    unsigned controls;
};

inline std::atomic<bool> armed{false};
inline std::atomic<bool> captureRequested{false};
inline std::atomic<unsigned> observedInterpreterRatio{0};
inline std::mutex gate;
inline std::array<Record, Capacity> records{};
inline std::size_t recordCount;
inline unsigned vblankIndex;
inline unsigned inputIndex;
inline unsigned inputFrame;
inline unsigned sceneId;
inline unsigned captureFrame;
inline unsigned captureSourceVblank;
inline unsigned pendingSource;
inline unsigned pendingFrame;
inline const void *pendingContext;
inline std::uint64_t lastCycles;
inline std::uint64_t windowStart;
inline std::uint64_t windowEnd;
inline bool overflow;
inline bool interrupted;
inline bool effectiveJit;
inline int configuredRenderer, guestClockMHz, internalResolution, rawFrameskip, autoFrameskip, textureFilter;
inline bool threadedRenderer, guestDsp, vSync;
inline std::string configuredAudio;
inline std::string reiosContent;
inline std::string loadedState;
inline std::string loadedContent;
inline bool ordinaryAutoslot;
inline bool loadedReios;
inline std::string outputDir;

inline std::uint64_t nowNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

// All accesses are serialized by gate. No allocation or I/O in the timed path.
inline void append(Kind kind, std::uint64_t now, unsigned source = 0, unsigned id = 0, unsigned controls = 0)
{
    if (recordCount == records.size())
    {
        overflow = true;
        return;
    }
    records[recordCount++] = {kind, now, lastCycles, vblankIndex, source, id, controls};
}

inline void contentLoadStarted()
{
    const std::lock_guard lock(gate);
    reiosContent.clear();
    if (armed.load(std::memory_order_relaxed))
        interrupted = true;
}

inline void reiosDiscOpened(const std::string& path)
{
    const std::lock_guard lock(gate);
    reiosContent = path;
}

inline void stateLoaded(const std::string& filename, bool autoslot, const std::string& content,
                        bool jit, int renderer, bool threaded, bool dsp,
                        const std::string& audio, int resolution, int frameskip, int autoSkip,
                        bool vsync, int filter, int sh4ClockMHz)
{
    const char *path = std::getenv("HOLLYCAST_FPS_PARITY_STATE");
    const char *out = std::getenv("HOLLYCAST_FPS_PARITY_OUT");
    if (path == nullptr || out == nullptr || *out == '\0')
        return;
    const std::lock_guard lock(gate);
    if (armed.load(std::memory_order_relaxed))
    {
        // A second load invalidates the first run even when it names the same state.
        interrupted = true;
        return;
    }
    if (filename != path || recordCount != 0)
        return;
    loadedState = filename;
    loadedContent = content;
    ordinaryAutoslot = autoslot;
    loadedReios = !content.empty() && content == reiosContent;
    outputDir = out;
    effectiveJit = jit;
    configuredRenderer = renderer;
    threadedRenderer = threaded;
    guestDsp = dsp;
    configuredAudio = audio;
    internalResolution = resolution;
    rawFrameskip = frameskip;
    autoFrameskip = autoSkip;
    vSync = vsync;
    guestClockMHz = sh4ClockMHz;
    textureFilter = filter;
    armed.store(true, std::memory_order_release);
}

inline void interpreterRatio(unsigned ratio)
{
    if (armed.load(std::memory_order_relaxed) && observedInterpreterRatio.load(std::memory_order_relaxed) == 0)
        observedInterpreterRatio.store(ratio, std::memory_order_relaxed);
}

inline void vblank(std::uint64_t cycles, unsigned& port0, unsigned right,
                   unsigned a, unsigned b, unsigned x)
{
    if (!armed.load(std::memory_order_acquire))
        return;
    const auto now = nowNs();
    const std::lock_guard lock(gate);
    if (!armed.load(std::memory_order_relaxed))
        return;
    if (vblankIndex != 0 && cycles < lastCycles)
        interrupted = true;
    lastCycles = cycles;
    ++vblankIndex;
    const unsigned allControls = right | a | b | x;
    port0 |= allControls;
    const std::array<unsigned, 6> input{right, a, b, right, a, x};
    const unsigned current = input[inputIndex];
    const unsigned hold = current == right || current == a ? 54 : 10;
    if (inputFrame < hold)
        port0 &= ~current;
    if (++inputFrame == hold + 3)
    {
        inputFrame = 0;
        inputIndex = (inputIndex + 1) % input.size();
    }
    append(Kind::Vblank, now, 0, 0, (~port0) & allControls);
    if (vblankIndex == Warmup)
    {
        windowStart = now;
        append(Kind::WindowStart, now);
    }
    if (vblankIndex == Warmup + Window)
    {
        windowEnd = now;
        append(Kind::WindowEnd, now);
    }
}

inline void submitted(const void *context, bool display)
{
    if (!armed.load(std::memory_order_acquire))
        return;
    const auto now = nowNs();
    const std::lock_guard lock(gate);
    if (!armed.load(std::memory_order_relaxed))
        return;
    if (pendingContext != nullptr && vblankIndex >= Warmup)
        interrupted = true;
    // The production PVR context queue has at most one accepted unprocessed
    // context. A sample is bound to that specific submission, not a host guess.
    pendingContext = context;
    pendingSource = vblankIndex;
    pendingFrame = ++sceneId;
    if (display)
        append(Kind::Submitted, now, pendingSource, pendingFrame);
}

inline void processed(const void *context, bool display)
{
    if (!armed.load(std::memory_order_acquire))
        return;
    const auto now = nowNs();
    const std::lock_guard lock(gate);
    if (!armed.load(std::memory_order_relaxed))
        return;
    if (pendingContext != context)
    {
        if (vblankIndex >= Warmup)
            interrupted = true;
        return;
    }
    if (display)
    {
        append(Kind::Scene, now, pendingSource, pendingFrame);
        if (pendingSource >= CaptureAt && captureFrame == 0)
        {
            captureFrame = pendingFrame;
            captureSourceVblank = pendingSource;
            captureRequested.store(true, std::memory_order_release);
        }
    }
    pendingContext = nullptr;
}

inline void directFramebuffer()
{
    if (!armed.load(std::memory_order_acquire))
        return;
    const auto now = nowNs();
    const std::lock_guard lock(gate);
    if (armed.load(std::memory_order_relaxed))
        append(Kind::Direct, now);
}

inline void hostSubmitted()
{
    if (!armed.load(std::memory_order_acquire))
        return;
    const auto now = nowNs();
    const std::lock_guard lock(gate);
    if (armed.load(std::memory_order_relaxed))
        append(Kind::HostSubmit, now);
}

inline bool enabled()
{
    return armed.load(std::memory_order_acquire);
}

inline void hostPresented(std::uint64_t presentedNs)
{
    const std::lock_guard lock(gate);
    if (armed.load(std::memory_order_relaxed))
        append(Kind::HostPresented, presentedNs);
}

inline bool wantsCapture()
{
    return captureRequested.load(std::memory_order_acquire);
}

inline const char *kindName(Kind kind)
{
    switch (kind)
    {
    case Kind::Vblank: return "vblank";
    case Kind::WindowStart: return "window-start";
    case Kind::WindowEnd: return "window-end";
    case Kind::Submitted: return "display-submitted";
    case Kind::Scene: return "display-processed";
    case Kind::Direct: return "direct-framebuffer";
    case Kind::HostSubmit: return "metal-game-drawable-submit";
    case Kind::HostPresented: return "metal-game-drawable-presented";
    case Kind::Capture: return "capture";
    }
    return "invalid";
}

inline const std::string& captureDirectory()
{
    // Initialized on the load thread before armed/captureRequested are published.
    return outputDir;
}

inline void finishScreenshot(bool saved, int width, int height, const char *actualAudioBackend,
                              int displayWidth, int displayHeight, int viewportWidth, int viewportHeight)
{
    const std::lock_guard lock(gate);
    if (!armed.load(std::memory_order_relaxed) || !captureRequested.load(std::memory_order_relaxed))
        return;
    append(Kind::Capture, nowNs(), captureSourceVblank, captureFrame);
    captureRequested.store(false, std::memory_order_release);
    armed.store(false, std::memory_order_release);
    const std::string stage = outputDir + "/trace.partial";
    FILE *file = std::fopen(stage.c_str(), "w");
    if (file == nullptr)
        return;
    std::fprintf(file, "# loaded_state\t%s\n# loaded_content\t%s\n# ordinary_autoslot\t%d\n# firmware\t%s\n# effective_backend\t%s\n# graphics\tmetal\n"
        "# host_window_start_ns\t%llu\n# host_window_end_ns\t%llu\n"
        "# warmup_vblanks\t%u\n# window_vblanks\t%u\n# screenshot_pixels\t%dx%d\n"
        "# interpreter_cycle_ratio\t%u\n"
        "# sh4_clock_mhz\t%d\n# renderer_type\t%d\n# threaded_renderer\t%d\n# dsp_enabled\t%d\n# audio_config\t%s\n"
        "# audio_runtime\t%s\n"
        "# drawable_display\t%dx%d\n# guest_viewport\t%dx%d\n"
        "# resolution\t%d\n# frameskip\t%d\n# auto_frameskip\t%d\n# vsync\t%d\n# texture_filter\t%d\n"
        "# screenshot_saved\t%d\n# interrupted\t%d\n# overflow\t%d\n"
        "event\thost_ns\tcycles\tvblank\tsubmit_vblank\tframe_id\tcontrols\n",
        loadedState.c_str(), loadedContent.c_str(), ordinaryAutoslot, loadedReios ? "reios" : "unverified", effectiveJit ? "jit" : "interpreter",
        (unsigned long long)windowStart, (unsigned long long)windowEnd,
        Warmup, Window, width, height, observedInterpreterRatio.load(std::memory_order_relaxed),
        guestClockMHz, configuredRenderer, threadedRenderer, guestDsp, configuredAudio.c_str(), actualAudioBackend ? actualAudioBackend : "(none)", displayWidth, displayHeight, viewportWidth, viewportHeight, internalResolution,
        rawFrameskip, autoFrameskip, vSync, textureFilter, saved, interrupted, overflow);
    for (std::size_t i = 0; i < recordCount; ++i)
    {
        const Record& row = records[i];
        std::fprintf(file, "%s\t%llu\t%llu\t%u\t%u\t%u\t%x\n", kindName(row.kind),
            (unsigned long long)row.ns, (unsigned long long)row.cycles,
            row.vblank, row.submissionVblank, row.frameId, row.controls);
    }
    if (std::fclose(file) == 0)
        std::rename(stage.c_str(), (outputDir + "/trace.tsv").c_str());
}

}
