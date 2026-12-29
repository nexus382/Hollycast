// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include <glm/vec2.hpp>

namespace fsr
{
enum class FrameStatus { Inactive, Active, NoUpscale, DisplayShader, Unsupported, Unavailable };

// A retained comparison can use a different profile from the last displayed frame.
FrameStatus status();
FrameStatus captureStatus();
}

namespace upscaling
{
// Read on the UI/render thread, from the retained presentation. A zero
// target means the frame used ordinary presentation without an upscaler.
struct FrameInfo
{
	glm::uvec2 input { 0 };
	glm::uvec2 target { 0 };
	glm::uvec2 viewport { 0 };
	int method = 0;
};

FrameInfo lastFrame();
}
