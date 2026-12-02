// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace native_gravity_seed
{
inline const char *directory()
{
    static const char *const path = std::getenv("HOLLYCAST_NATIVE_GRAVITY_SEED");
    return path != nullptr && path[0] == '/' ? path : nullptr;
}

inline std::atomic<unsigned> ticks{0};
inline std::atomic<unsigned> aPulses{0};
inline std::atomic<unsigned> lastAPulse{0};
inline std::atomic<bool> inputStopped{false};
inline unsigned lastCaptureTick = 0;
inline unsigned captureCount = 0;
inline unsigned phase = 0;
inline std::atomic<bool> loadedExact{false};

inline void vblank(unsigned& port, unsigned a, unsigned start)
{
    if (!directory())
        return;
    const unsigned tick = ticks.fetch_add(1, std::memory_order_relaxed);
    // The default Gravity Wave title selection accepts A. Start toggles
    // pause during play, so the seed port always leaves Start released.
    port |= a | start;
    if (!inputStopped.load(std::memory_order_relaxed) && tick < 720
            && tick % 90 >= 15 && tick % 90 < 24)
    {
        port &= ~a;
        if (tick % 90 == 15)
        {
            aPulses.fetch_add(1, std::memory_order_relaxed);
            lastAPulse.store(tick, std::memory_order_relaxed);
        }
    }
}

inline void loaded(const std::string& filename)
{
    if (!directory())
        return;
    const char *expected = std::getenv("HOLLYCAST_NATIVE_GRAVITY_SEED_STATE");
    if (expected != nullptr && filename == expected)
        loadedExact.store(true, std::memory_order_relaxed);
}

inline bool fileExists(const std::string& filename)
{
    if (FILE *file = std::fopen(filename.c_str(), "rb"))
    {
        std::fclose(file);
        return true;
    }
    return false;
}

inline bool marker(const std::string& root, const char *name)
{
    const std::string path = root + "/" + name;
    const std::string temporary = path + ".partial";
    FILE *file = std::fopen(temporary.c_str(), "w");
    if (file == nullptr)
        return false;
    const int written = std::fprintf(file, "%u %u\n", phase, ticks.load(std::memory_order_relaxed));
    return std::fclose(file) == 0 && written > 0 && std::rename(temporary.c_str(), path.c_str()) == 0;
}

// Main UI and Metal presentation share the render thread in this diagnostic.
// Never stop or load the emulator from its guest vblank callback.
template<class Save, class Load>
bool command(const std::string& game, bool ready, Save save, Load load)
{
    if (!directory() || !ready || game != "IND-108505" || captureCount == 0)
        return false;
    const std::string root = directory();
    if (!inputStopped.load(std::memory_order_relaxed) && fileExists(root + "/input-stop.request"))
    {
        inputStopped.store(true, std::memory_order_relaxed);
        std::fprintf(stderr, "Native seed input stopped vblank=%u a_pulses=%u last_a_vblank=%u\n",
            ticks.load(std::memory_order_relaxed), aPulses.load(std::memory_order_relaxed),
            lastAPulse.load(std::memory_order_relaxed));
    }
    if (phase == 0 && fileExists(root + "/save.request"))
    {
        const char *expected = std::getenv("HOLLYCAST_NATIVE_GRAVITY_SEED_STATE");
        if (expected == nullptr || fileExists(expected))
            return marker(root, "save.failed"), true;
        save();
        if (!fileExists(expected))
            return marker(root, "save.failed"), true;
        phase = 1;
        if (!marker(root, "saved"))
            return true;
    }
    else if (phase == 1 && fileExists(root + "/reload.request"))
    {
        loadedExact.store(false, std::memory_order_relaxed);
        load();
        if (!loadedExact.load(std::memory_order_relaxed))
            return marker(root, "reload.failed"), true;
        phase = 2;
        // The first post-load native frame should be sampled promptly.
        lastCaptureTick = 0;
        if (!marker(root, "reloaded"))
            return true;
    }
    else if (phase == 2 && fileExists(root + "/done.request"))
        return marker(root, "finished");
    return false;
}

template<class ReadFrame>
void capture(const char *audio, ReadFrame read)
{
    const char *root = directory();
    if (root == nullptr || audio == nullptr || std::string(audio) != "coreaudio" || captureCount >= 75)
        return;
    const unsigned tick = ticks.load(std::memory_order_relaxed);
    if (tick < 30 || (lastCaptureTick != 0 && tick - lastCaptureTick < 30))
        return;
    const std::string file = std::string(root) + "/" + std::to_string(phase) + "-"
        + std::to_string(++captureCount) + "-" + std::to_string(tick) + ".png";
    lastCaptureTick = tick;
    const std::string temporary = file + ".partial";
    const bool written = read(temporary) && std::rename(temporary.c_str(), file.c_str()) == 0;
    std::fprintf(stderr, "Native seed capture phase=%u frame=%u vblank=%u written=%d a_pulses=%u last_a_vblank=%u\n",
        phase, captureCount, tick, written, aPulses.load(std::memory_order_relaxed),
        lastAPulse.load(std::memory_order_relaxed));
}
}
