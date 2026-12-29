// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include "hw/pvr/ta_ctx.h"
#include <algorithm>
#include <array>
#include <cmath>

namespace fast_hud
{
// makePrimRestartIndex can repeat the first vertex of a strip to reverse
// winding. Validation and tile marking must consume the same index range.
inline bool hasWindingPrefix(const u32 *indices, bool triangleList)
{
	return !triangleList && indices[0] == indices[1];
}

// Sorters can rotate the provoking vertex or merge several glyphs into a
// single draw. Validate both triangles of every rectangle before changing
// the sampler for the batch. No per-game positions or screen borders.
inline bool isSpriteBatch(const rend_context& scene, u32 first, u32 count, bool triangleList,
		const glm::mat4& projection)
{
	if (count < 4 || count > 768 || first >= scene.idx.size() || count > scene.idx.size() - first)
		return false;
	const u32 stride = triangleList ? 6 : 4;
	const u32 *indices = scene.idx.data() + first;
	float area = 0.f;
	while (count >= stride)
	{
		if (hasWindingPrefix(indices, triangleList))
		{
			++indices;
			if (--count < stride)
				return false;
		}
		for (u32 i = 0; i < stride; ++i)
			if (indices[i] >= scene.verts.size())
				return false;
		const Vertex& origin = scene.verts[indices[0]];
		const Vertex& b = scene.verts[indices[1]];
		const Vertex& c = scene.verts[indices[2]];
		const Vertex& col = b.x != origin.x ? b : c;
		const Vertex& row = b.y != origin.y ? b : c;
		const float width = std::abs((col.x - origin.x) * projection[0][0]) * 0.5f;
		const float height = std::abs((row.y - origin.y) * projection[1][1]) * 0.5f;
		area += width * height;
		if (!(width > 0.f && width <= 0.95f && height > 0.f && height <= 0.25f && width * height <= 0.12f)
				|| area > 0.25f || origin.z != scene.verts[scene.idx[first]].z
				|| !(origin.z > 0.f) || !std::isfinite(origin.z)
				|| !(std::abs(col.u - origin.u) <= 1.f && col.u != origin.u)
				|| !(std::abs(row.v - origin.v) <= 1.f && row.v != origin.v))
			return false;

		// The two triangles must cover all four corners and share a diagonal.
		unsigned corners[2] {};
		for (u32 i = 0; i < 6; ++i)
		{
			const u32 corner = triangleList || i < 3 ? i : i - 2;
			const Vertex& v = scene.verts[indices[corner]];
			const bool x = v.x != origin.x;
			const bool y = v.y != origin.y;
			if (v.z != origin.z || (x && v.x != col.x) || (y && v.y != row.y)
					|| v.u != (x ? col.u : origin.u) || v.v != (y ? row.v : origin.v))
				return false;
			const unsigned bit = 1u << (x + 2 * y);
			if (corners[i / 3] & bit)
				return false;
			corners[i / 3] |= bit;
		}
		const unsigned shared = corners[0] & corners[1];
		if (shared != 0b0110 && shared != 0b1001)
			return false;
		count -= stride;
		indices += stride;
		if (!count)
			return true;
		if (!triangleList)
		{
			if (*indices++ != UINT32_MAX)
				return false;
			--count;
		}
	}
	return false;
}

// Only called for validated sprite batches. Represent each quad separately,
// so disjoint glyphs do not suppress motion throughout the gap between them.
inline void markSprites(std::array<u32, 20>& rows, const rend_context& scene, u32 first, u32 count,
		bool triangleList, const glm::mat4& transform, u32 width, u32 height)
{
	if (!width || !height)
		return;
	const u32 stride = triangleList ? 6 : 5;
	for (u32 i = 0; i < count; i += stride)
	{
		const auto *idx = scene.idx.data() + first + i;
		if (hasWindingPrefix(idx, triangleList))
		{
			++idx;
			++i;
		}
		const auto& a = scene.verts[idx[0]];
		const auto& b = scene.verts[idx[1]];
		const auto& c = scene.verts[idx[2]];
		const auto p = transform * glm::vec4(a.x, a.y, 0.f, 1.f);
		const auto q = transform * glm::vec4(a.x == b.x ? c.x : b.x, a.y == b.y ? c.y : b.y, 0.f, 1.f);
		const float x0 = std::clamp(std::min(p.x, q.x) * 32 / width, 0.f, 32.f);
		const float x1 = std::clamp(std::max(p.x, q.x) * 32 / width, 0.f, 32.f);
		const float y0 = std::clamp(std::min(p.y, q.y) * 20 / height, 0.f, 20.f);
		const float y1 = std::clamp(std::max(p.y, q.y) * 20 / height, 0.f, 20.f);
		if (!(x1 > x0 && y1 > y0))
			continue;
		const u32 bits = (UINT32_MAX << u32(x0)) & (UINT32_MAX >> (32 - u32(std::ceil(x1))));
		for (u32 y = u32(y0); y < y1; ++y)
			rows[y] |= bits;
	}
}
}
