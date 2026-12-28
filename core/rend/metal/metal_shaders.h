// Copyright 2026 The Hollycast Authors
// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once
// Matches N2Uniforms in the Metal vertex shaders.
struct alignas(16) MetalNaomi2Uniforms {
    float modelView[16], normal[16], projection[16];
    int envMapping[2];
    int bumpMapping, lightModel;
    float glossCoef[2];
    int constantColor[2];
};
static_assert(sizeof(MetalNaomi2Uniforms) == 224);

extern const char *metalRegularShaderSource;
