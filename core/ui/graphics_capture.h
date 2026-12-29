// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include "hw/pvr/ta_ctx.h"
#include "rend/postprocess/shader_chain.h"

#include <cstdint>
#include <utility>

namespace graphics_compare
{
class CapturedRenderState
{
public:
	void capture(const rend_context& source, RenderType renderer)
	{
		initial = source;
		bgra = isDirectX(renderer);
		for (auto *list : { &initial.global_param_op, &initial.global_param_pt, &initial.global_param_tr })
			for (auto& poly : *list)
				poly.texture = poly.texture1 = nullptr;
	}

	void restore(rend_context& replay, RenderType renderer) const
	{
		replay = initial;
		if (bgra == isDirectX(renderer))
			return;
		// FillBGP and Naomi 2 have already packed these colors. The TA
		// parser will decode the remaining vertices for the new renderer.
		for (auto& v : replay.verts)
			for (auto color : { v.col, v.spc, v.col1, v.spc1 })
				std::swap(color[0], color[2]);
	}

private:
	rend_context initial {};
	bool bgra = false;
};

// A display-space pass can include the window bars. Map both endpoints to
// readback pixels so a scaled capture keeps the same game rectangle.
inline Rect captureRect(const postprocess::ShaderPresentation& presentation, int width, int height)
{
	if (!presentation.hasBorders())
		return { { 0, 0 }, { width, height } };
	const auto scale = [](int position, int source, int output) {
		return int((std::int64_t(position) * output + source / 2) / source);
	};
	const int x = scale(presentation.x, presentation.width, width);
	const int y = scale(presentation.y, presentation.height, height);
	const int right = scale(presentation.x + presentation.contentWidth, presentation.width, width);
	const int bottom = scale(presentation.y + presentation.contentHeight, presentation.height, height);
	return { { x, y }, { right - x, bottom - y } };
}
}
