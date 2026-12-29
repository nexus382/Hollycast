// SPDX-License-Identifier: GPL-2.0-or-later
// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include "hw/pvr/ta_ctx.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace framegen
{
// PVR vertices are already projected. Ordered texture coordinates identify
// the same triangle even when the game changes the submission order.
class GeometryMotion
{
public:
	void reset() { lastWidth = 0; }

	std::array<u32, 4> update(const rend_context& scene, const glm::mat4& viewport, u32 width, u32 height)
	{
		if (!width || !height || scene.isRTT)
		{
			reset();
			return {};
		}
		const Frame& previous = frames[active];
		active ^= 1;
		Frame& current = frames[active];
		current.keys.fill(0);
		const glm::vec2 scale(viewport[0][0], viewport[1][1]);
		const glm::vec2 offset(viewport[3]);
		const glm::vec2 extent(width, height);

		// The PVR merger leaves empty entries after each combined strip.
		// Probe at most four entries per bucket and never walk an index list.
		const auto& polys = scene.global_param_op;
		const size_t step = 1 + polys.size() / 192;
		unsigned tailBudget = 64;
		for (size_t i = 1; i < polys.size(); i += step)
		{
			size_t entry = i;
			while (entry + 1 < polys.size() && entry + 1 < i + step && entry < i + 3 && !polys[entry].count)
				++entry;
			const PolyParam& p = polys[entry];
			if (p.count < 3 || !p.pcw.Texture || p.isp.ZWriteDis || !p.isp.DepthMode || p.isNaomi2()
					|| p.first >= scene.idx.size() || p.count > scene.idx.size() - p.first)
				continue;
			const u32 *idx = scene.idx.data() + p.first;
			auto sample = [&](const u32 *tri) {
				if (tri[0] >= scene.verts.size() || tri[1] >= scene.verts.size() || tri[2] >= scene.verts.size())
					return;
				const Vertex *a = &scene.verts[tri[0]], *b = &scene.verts[tri[1]], *c = &scene.verts[tri[2]];
				// Anchor correspondence to UVs, not the provoking vertex or
				// strip winding. The signed area still detects a true fold.
				auto order = [](const Vertex *&lhs, const Vertex *&rhs) {
					if (lhs->v > rhs->v || (lhs->v == rhs->v && lhs->u > rhs->u))
						std::swap(lhs, rhs);
				};
				order(a, b);
				order(b, c);
				order(a, b);
				current.add(p, *a, *b, *c, scale, offset, extent);
			};
			// A duplicate index changes winding without adding a triangle.
			const u32 first = idx[0] == idx[1] && p.count > 3 ? 1 : 0;
			sample(idx + first);
			if (tailBudget && p.count - 3 > first)
			{
				--tailBudget;
				sample(idx + p.count - 3);
			}
		}

		const bool continuous = width == lastWidth && height == lastHeight && scale == lastScale && offset == lastOffset;
		lastWidth = width;
		lastHeight = height;
		lastScale = scale;
		lastOffset = offset;
		if (!continuous)
			return {};

		// Retain a second surface in case the strongest match is hidden.
		struct Candidate
		{
			float score;
			u32 hint;
			size_t oldSlot, newSlot;
		};
		std::array<u32, 4> hints {};
		std::array<Candidate, 4> best {}, fallback {};
		for (size_t i = 0; i < current.keys.size(); ++i)
		{
			const u32 key = current.keys[i];
			if (key < 2)
				continue;
			const size_t old = previous.findSlot(key);
			if (old == previous.keys.size() || previous.keys[old] != key)
				continue;
			const Triangle& before = previous.triangles[old];
			const Triangle& after = current.triangles[i];
			// The summed reciprocal depth can stay constant when two
			// corners exchange depth. Reject folds and ambiguous keys too.
			if (before.area == 0.f || after.area == 0.f || (before.area < 0.f) != (after.area < 0.f)
					|| glm::any(glm::greaterThan(glm::abs(before.depth - after.depth), before.depth * 0.125f)))
				continue;
			const auto da = after.a - before.a, db = after.b - before.b, dc = after.c - before.c;
			const auto delta = (da + db + dc) / 3.f;
			const float speed = std::max(std::abs(delta.x), std::abs(delta.y));
			if (speed < 0.5f || speed > 63.f)
				continue;
			const auto spread = glm::max(glm::abs(da - delta), glm::max(glm::abs(db - delta), glm::abs(dc - delta)));
			const float drift = std::max(spread.x, spread.y);
			if (drift > 1.f + 0.05f * speed)
				continue;
			const auto midpoint = ((before.a + before.b + before.c) / 3.f + delta * 0.5f) / extent;
			const unsigned quadrant = (midpoint.x >= 0.5f) + 2 * (midpoint.y >= 0.5f);
			// A large wall has ample image support already. Cap its advantage
			// at 1% of the screen and favor the nearer coherent surface.
			const float support = std::min(std::abs(after.area), extent.x * extent.y * 0.02f)
					* after.depthSum();
			const float score = support / (1.f + drift);
			if (score > fallback[quadrant].score)
			{
				const glm::ivec2 motion(glm::round(delta));
				const glm::uvec2 center(midpoint * 255.f + 0.5f);
				const u32 hint = u32(motion.x + 128) | (u32(motion.y + 128) << 8)
						| (center.x << 16) | (center.y << 24);
				fallback[quadrant] = { score, hint, old, i };
				if (score > best[quadrant].score)
					std::swap(best[quadrant], fallback[quadrant]);
			}
		}
		// Test the runner-up only if a centroid disappears at either end.
		auto visible = [&](const Candidate& candidate) {
			return candidate.hint && !previous.occluded(candidate.oldSlot) && !current.occluded(candidate.newSlot);
		};
		for (size_t q = 0; q < hints.size(); ++q)
			if (visible(best[q]))
				hints[q] = best[q].hint;
			else if (visible(fallback[q]))
				hints[q] = fallback[q].hint;
		return hints;
	}

private:
	struct Triangle
	{
		glm::vec2 a, b, c;
		glm::vec3 depth;
		float area;
		bool canOcclude = false;

		float depthSum() const { return depth.x + depth.y + depth.z; }
	};
	struct Frame
	{
		std::array<u32, 128> keys;
		std::array<Triangle, 128> triangles;

		// Empty slots are never reclaimed during collection. A repeated
		// key stays in place so a third copy cannot look unique again.
		size_t findSlot(u32 key) const
		{
			const size_t start = (key ^ (key >> 16)) % keys.size();
			for (size_t probe = 0; probe < 4; ++probe)
			{
				const size_t i = (start + probe) % keys.size();
				if (keys[i] == 0 || keys[i] == key)
					return i;
			}
			return keys.size();
		}

		bool occluded(size_t slot) const
		{
			const auto& target = triangles[slot];
			const auto point = (target.a + target.b + target.c) / 3.f;
			const float depth = target.depthSum() / 3.f;
			for (size_t i = 0; i < keys.size(); ++i)
			{
				if (!keys[i] || i == slot)
					continue;
				const auto& t = triangles[i];
				// Larger PVR reciprocal depth is nearer. Only use blockers
				// whose entire depth range lies in front of the centroid.
				if (!t.canOcclude || t.area == 0.f || t.depth.x <= depth || t.depth.y <= depth || t.depth.z <= depth)
					continue;
				// An edge hit alone cannot establish coverage for either winding.
				auto inside = [&](glm::vec2 a, glm::vec2 b) {
					const float cross = (b.x - a.x) * (point.y - a.y) - (b.y - a.y) * (point.x - a.x);
					return t.area > 0.f ? cross > 0.f : cross < 0.f;
				};
				if (inside(t.a, t.b) && inside(t.b, t.c) && inside(t.c, t.a))
					return true;
			}
			return false;
		}

		void add(const PolyParam& p, const Vertex& a, const Vertex& b, const Vertex& c,
				glm::vec2 scale, glm::vec2 offset, glm::vec2 extent)
		{
			const float depth = a.z + b.z + c.z;
			if (!(a.z > 0.f && b.z > 0.f && c.z > 0.f) || !std::isfinite(depth))
				return;
			// Flat, axis-aligned HUD rectangles can also occur in the opaque list.
			if (a.z == b.z && b.z == c.z && (a.x == b.x || a.x == c.x || b.x == c.x)
					&& (a.y == b.y || a.y == c.y || b.y == c.y))
				return;
			auto project = [&](const Vertex& v) { return glm::vec2(v.x, v.y) * scale + offset; };
			const auto x = project(a), y = project(b), z = project(c);
			for (const auto& pos : { x, y, z })
				if (!(pos.x >= 0.f && pos.x <= extent.x && pos.y >= 0.f && pos.y <= extent.y))
					return;
			const float area = (y.x - x.x) * (z.y - x.y) - (z.x - x.x) * (y.y - x.y);
			if (std::abs(area) < 32.f || (b.u - a.u) * (c.v - a.v) == (c.u - a.u) * (b.v - a.v))
				return;
			u32 key = p.tcw.full ^ (p.tsp.full * 0x9e3779b9u);
			for (float uv : { a.u, a.v, b.u, b.v, c.u, c.v })
			{
				if (!std::isfinite(uv))
					return;
				u32 bits;
				std::memcpy(&bits, &uv, sizeof(bits));
				key = (key ^ bits) * 16777619u;
			}
			key = (key ^ (key >> 16)) * 0x9e3779b9u;
			const size_t slot = findSlot(key);
			if (key < 2 || slot == keys.size())
				return;
			if (keys[slot] == key)
			{
				triangles[slot].area = 0.f;
				return;
			}
			keys[slot] = key;
			// Keep motion matches even when face culling or tile clipping
			// makes coverage of another surface uncertain.
			const bool canOcclude = p.isp.CullMode < 2 && (p.tileclip >> 28) < 2;
			triangles[slot] = { x, y, z, { a.z, b.z, c.z }, area, canOcclude };
		}
	};

	std::array<Frame, 2> frames;
	unsigned active = 0;
	u32 lastWidth = 0, lastHeight = 0;
	glm::vec2 lastScale {}, lastOffset {};
};
}
