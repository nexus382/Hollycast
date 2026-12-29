/*
	Portions Copyright 2026 The Hollycast Authors

	This file is part of Flycast.

	Flycast is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 2 of the License, or
	(at your option) any later version.

	Flycast is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with Flycast.  If not, see <https://www.gnu.org/licenses/>.
*/
#pragma once

// Phase-shaped linear filtering with optional cubic detail and edge smoothing.
// The sampler must use linear filtering and clamp to the image edges.
static const char FastFragmentShaderSource[] = R"(
layout (set = 0, binding = 0) uniform sampler2D tex;
// QuadPipeline::FastPath selects the work needed for the whole draw.
layout (constant_id = 0) const uint fastPath = 0u;
const uint cubic = 0u;
const uint singleTap = 1u;

struct Detail {
	int sharpening;
	float sharpness;
	float edgeAA;
};

layout (push_constant) uniform pushBlock
{
	int scaling;
	int antiRinging;
	Detail detail;
	vec2 footprint;
} pc;
layout (location = 0) in vec2 inUV;
layout (location = 0) out vec4 FragColor;

void main()
{
	vec2 size = vec2(textureSize(tex, 0));
	vec2 texel = 1.0 / size;
	vec2 pixel = inUV * size - 0.5;
	vec2 phase = fract(pixel);
	float sharpness = pc.detail.sharpness;
	float edgeAA = pc.detail.edgeAA;
	// Blend linear phase toward smoothstep. The mapping stays monotonic,
	// keeps texel centers fixed and cannot overshoot the source colors.
	vec2 span = phase * (1.0 - phase);
	vec2 shift = span * (2.0 * phase - 1.0) * min(sharpness, 1.0);
	if (fastPath == singleTap)
	{
		FragColor = vec4(textureLod(tex, inUV + shift * texel, 0.0).rgb, 1.0);
		return;
	}

	// Bring in the outer taps continuously above 60%. At 100% and up
	// the original cubic weights and maximum sharpening are unchanged.
	vec2 base = (floor(pixel) + 0.5) * texel;
	float strength = fastPath == cubic
			? (0.50 * sharpness + 0.45) * smoothstep(0.60, 1.0, sharpness) * (1.0 - 0.65 * edgeAA)
			: 0.0;
	// Combine the two positive weights per axis into a single bilinear
	// sample. Four axial samples supply the negative cubic lobes.
	vec2 negative = -strength * span;
	vec2 leftWeight = negative * (1.0 - phase);
	vec2 rightWeight = negative * phase;
	vec2 middleWeight = 1.0 - negative;
	vec2 curve = phase + shift * (1.0 - 0.50 * edgeAA);
	vec2 middle = base + (fastPath == cubic ? (curve - leftWeight) / middleWeight : curve) * texel;

	vec3 center = textureLod(tex, middle, 0.0).rgb;
	vec3 left = textureLod(tex, vec2(base.x - texel.x, middle.y), 0.0).rgb;
	vec3 right = textureLod(tex, vec2(base.x + 2.0 * texel.x, middle.y), 0.0).rgb;
	vec3 top = textureLod(tex, vec2(middle.x, base.y - texel.y), 0.0).rgb;
	vec3 bottom = textureLod(tex, vec2(middle.x, base.y + 2.0 * texel.y), 0.0).rgb;
	// The small corner products are omitted to keep the filter at five
	// texture reads. Normalize the remaining weights to preserve flat color.
	vec3 color = center;
	if (fastPath == cubic)
		color = (center * (middleWeight.x * middleWeight.y)
				+ (left * leftWeight.x + right * rightWeight.x) * middleWeight.y
				+ (top * leftWeight.y + bottom * rightWeight.y) * middleWeight.x)
				/ (1.0 - negative.x * negative.y);
	// At higher AA settings, soften strong changes along both axes using the
	// existing axial samples. At zero AA, keep the cubic reconstruction.
	if (edgeAA > 0.0)
	{
		const vec3 luma = vec3(0.2126, 0.7152, 0.0722);
		vec2 slope = abs(vec2(dot(right - left, luma), dot(bottom - top, luma)));
		float diagonal = clamp((min(slope.x, slope.y) - 0.025) * 4.0, 0.0, 1.0);
		// The outer tap set changes at texel boundaries. Fade its AA
		// contribution to zero there so a pan cannot pop between sets.
		float coverage = 16.0 * span.x * span.y;
		color = mix(color, 0.25 * (left + right + top + bottom), 0.16 * edgeAA * diagonal * coverage);
	}
	vec3 low = min(center, min(min(left, right), min(top, bottom)));
	vec3 high = max(center, max(max(left, right), max(top, bottom)));
	// Suppress negative lobes at strong boundaries. Fine textures retain
	// the full reconstruction strength while text and narrow strokes keep
	// a more conservative response.
	vec3 range = high - low;
	float protection = clamp((dot(range, vec3(0.2126, 0.7152, 0.0722)) - 0.42) * 1.8, 0.0, 0.55);
	color = mix(color, center, protection);
	vec3 headroom = min(0.085 * range, vec3(0.016));
	FragColor = vec4(clamp(color, low - headroom, high + headroom), 1.0);
}
)";
