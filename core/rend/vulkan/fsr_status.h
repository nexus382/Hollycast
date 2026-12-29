// Portions Copyright 2026 The Hollycast Authors
#pragma once

namespace fsr
{
enum class FrameStatus { Inactive, Active, NoUpscale, DisplayShader, Unsupported, Unavailable };

// A retained comparison can use a different profile from the last displayed frame.
FrameStatus status();
FrameStatus captureStatus();
}
