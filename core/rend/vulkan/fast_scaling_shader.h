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

// Five-sample cubic reconstruction with bounded sharpening and optional edge smoothing.
// The sampler must use linear filtering and clamp to the image edges.
static const char FastFragmentShaderSource[] = R"(
layout (set = 0, binding = 0) uniform sampler2D tex;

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
	vec2 base = (floor(pixel) + 0.5) * texel;
	float sharpness = pc.detail.sharpness;
	float edgeAA = pc.detail.edgeAA;
	// Calibrate the cubic response at the existing 60% default. Increasing
	// sharpness grows the negative outer weights without moving the inner
	// interpolation outside the source texel pair.
	float phaseAmount = min(1.0, sharpness * (1.0 / 0.60));
	float strength = (0.50 * sharpness + 0.45 * phaseAmount) * (1.0 - 0.65 * edgeAA);
	// Combine the two positive weights per axis into a single bilinear
	// sample. Four axial samples supply the negative cubic lobes.
	vec2 negative = -strength * phase * (1.0 - phase);
	vec2 leftWeight = negative * (1.0 - phase);
	vec2 rightWeight = negative * phase;
	vec2 middleWeight = 1.0 - negative;
	vec2 curve = mix(phase, phase * phase * (3.0 - 2.0 * phase), phaseAmount * (1.0 - 0.50 * edgeAA));
	vec2 middle = base + (curve - leftWeight) / middleWeight * texel;

	vec3 center = textureLod(tex, middle, 0.0).rgb;
	vec3 left = textureLod(tex, vec2(base.x - texel.x, middle.y), 0.0).rgb;
	vec3 right = textureLod(tex, vec2(base.x + 2.0 * texel.x, middle.y), 0.0).rgb;
	vec3 top = textureLod(tex, vec2(middle.x, base.y - texel.y), 0.0).rgb;
	vec3 bottom = textureLod(tex, vec2(middle.x, base.y + 2.0 * texel.y), 0.0).rgb;
	// The small corner products are omitted to keep the filter at five
	// texture reads. Normalize the remaining weights to preserve flat color.
	vec3 color = (center * (middleWeight.x * middleWeight.y)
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
		color = mix(color, 0.25 * (left + right + top + bottom), 0.16 * edgeAA * diagonal);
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
