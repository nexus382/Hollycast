// Portions Copyright 2026 The Hollycast Authors
#pragma once
#include <cstdint>
#include <vector>

struct TA_context;
namespace postprocess { struct ShaderPresentation; }

namespace graphics_compare
{
enum class Panel { Quick, Video, Shaders, Filtering, Changes };

// Input and lifecycle callbacks may be delivered off the render thread.
bool active();
bool ownsConfig();
void flip();
void setHold(bool held);
void cancel();
void invalidate();

// All emulation, configuration and image operations run on the render thread.
bool available();
void open(Panel panel);
void record(TA_context& source);
void presented(std::uint64_t cycles = 0, std::uint32_t fieldCycles = 0);
void poll();
bool renderPending();
bool replaying();
bool needsImage();
#if defined(USE_VULKAN) && !defined(LIBRETRO)
// IDs identify a retained pre-filter source. Zero means replay is required.
std::uint64_t retainedOutputId();
bool readRetainedOutput(std::uint64_t id, std::vector<std::uint8_t>& data, int& width, int& height);
#endif
void setFrameDimensions(int width, int height, int displayWidth, int displayHeight);
void setShaderPresentation(const postprocess::ShaderPresentation& presentation);
bool preparingShader();
void draw();
}
