// Copyright 2026 The Hollycast Authors
// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once
#include "rend/transform_matrix.h"
#include "metal_common.h"
#include <array>

inline MTLCullMode metalModvolCullMode(unsigned ispCullMode)
{
    // Metal's viewport reverses the winding relative to the GL modifier path.
    const unsigned cull = ispCullMode ^ 1;
    return cull < 2 ? MTLCullModeNone : cull == 2 ? MTLCullModeFront : MTLCullModeBack;
}

inline void metalBindModifierGeometry(id<MTLRenderCommandEncoder> encoder,
        const rend_context& context, const ModifierVolumeParam& param,
        id<MTLRenderPipelineState> regular, id<MTLRenderPipelineState> naomi2)
{
    if (param.isNaomi2()) {
        if (size_t(param.mvMatrix) >= context.matrices.size() || size_t(param.projMatrix) >= context.matrices.size())
            throw RendererException("Invalid Metal Naomi 2 modifier transform");
        const N2Matrix transforms[] = {context.matrices[param.mvMatrix], context.matrices[param.projMatrix]};
        [encoder setVertexBytes:transforms length:sizeof(transforms) atIndex:2];
        [encoder setRenderPipelineState:naomi2];
    } else {
        [encoder setRenderPipelineState:regular];
    }
}

// Inclusion and exclusion replay the whole group. Naomi 2 can change
// transforms between lists, so combine only adjacent ranges with the same state.
template<typename Mode, typename Draw>
inline void metalReplayModifierGroup(const ModifierVolumeParam *params, int first, int last, Mode mode, const Draw& draw)
{
    const ModifierVolumeParam *range = nullptr;
    u32 triangles = 0;
    for (int i = first; i <= last; ++i) {
        const auto& p = params[i];
        if (!p.count) continue;
        if (range && (range->first + triangles != p.first || range->mvMatrix != p.mvMatrix
                || range->projMatrix != p.projMatrix || range->tileclip != p.tileclip
                || range->isp.CullMode != p.isp.CullMode)) {
            draw(*range, mode, range->first, triangles);
            triangles = 0;
        }
        if (!triangles) range = &p;
        triangles += p.count;
    }
    if (range) draw(*range, mode, range->first, triangles);
}

class MetalModifierVolumes
{
public:
    void Init(id<MTLDevice> device);
    void Term();
    void Draw(id<MTLRenderCommandEncoder> encoder, const rend_context& context,
              TransformMatrix& matrices, int first, int count, int width, int height, bool finalize = true);
    void ClearStencil(id<MTLRenderCommandEncoder> encoder, int width, int height);
private:
    enum Mode { Xor, Or, Inclusion, Exclusion, Final, ModeCount };
    id<MTLDevice> device = nil;
    id<MTLRenderPipelineState> geometryPipeline = nil, finalPipeline = nil, clearPipeline = nil;
    id<MTLRenderPipelineState> naomi2Pipeline = nil;
    std::array<id<MTLDepthStencilState>, ModeCount> states {};
};
