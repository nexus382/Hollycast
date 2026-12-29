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

// Reconstruct sharp strokes and smooth slanted contours in a single pass.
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

float fastLuma(vec3 rgb)
{
	return dot(rgb, vec3(0.2126, 0.7152, 0.0722));
}

void main()
{
	vec2 size = vec2(textureSize(tex, 0));
	vec2 texel = 1.0 / size;
	vec2 diagonal = 0.70 * texel;
	vec3 topLeft = textureLod(tex, inUV - diagonal, 0.0).rgb;
	vec3 topRight = textureLod(tex, inUV + vec2(diagonal.x, -diagonal.y), 0.0).rgb;
	vec3 bottomLeft = textureLod(tex, inUV + vec2(-diagonal.x, diagonal.y), 0.0).rgb;
	vec3 bottomRight = textureLod(tex, inUV + diagonal, 0.0).rgb;

	vec2 delta = vec2(fastLuma(bottomRight - topLeft), fastLuma(bottomLeft - topRight));
	const float minGradient = 0.016;
	float gradient = max(abs(delta.x), abs(delta.y));

	// Equal diagonal magnitudes indicate a horizontal or vertical edge.
	vec2 slope = delta / max(gradient, minGradient);
	float oblique = abs(abs(slope.x) - abs(slope.y));

	// Tighten bilinear interpolation near high-contrast strokes. Preserve
	// the texel centers and halfway points so glyph widths stay stable.
	float highContrast = clamp((gradient - 0.35) * 5.10, 0.0, 1.0);
	float alignedStroke = highContrast * clamp(1.33 - 3.26 * oblique, 0.0, 1.0);
	vec2 phase = fract(inUV * size - 0.5);
	float tightening = 0.35 + 0.25 * pc.detail.sharpness;
	vec2 shift = clamp(phase + tightening * (phase - 0.5), 0.0, 1.0) - phase;
	vec3 center = textureLod(tex, inUV + shift * alignedStroke * texel, 0.0).rgb;
	if (gradient <= minGradient || alignedStroke >= 1.0)
	{
		FragColor = vec4(center, 1.0);
		return;
	}

	// Follow the contour even at high contrast. Keep the two taps
	// closer together on sharp diagonals to avoid crossing thin lines.
	vec2 tangent = vec2(slope.x + slope.y, slope.y - slope.x);
	float reach = mix(0.25 + 0.67 * oblique, 0.57, highContrast);
	vec2 offset = tangent * reach * texel;
	vec3 along = 0.5 * (textureLod(tex, inUV - offset, 0.0).rgb
			+ textureLod(tex, inUV + offset, 0.0).rgb);
	// Edge AA strengthens contour smoothing above the base reconstruction.
	// At zero this is exactly the previous fixed mix, so existing Fast
	// Edge output is unchanged unless the user raises Output Edge AA.
	float edgeAA = clamp(pc.detail.edgeAA, 0.0, 1.0);
	vec3 filtered = mix(center, along, mix(0.54, 0.85, edgeAA));

	// Limit sharpening to colors already in the neighborhood.
	vec3 low = min(min(topLeft, topRight), min(bottomLeft, bottomRight));
	vec3 high = max(max(topLeft, topRight), max(bottomLeft, bottomRight));
	// Keep more texture contrast while retaining the full AA reduction on diagonals.
	float gain = (0.19 + 0.99 * pc.detail.sharpness) * (1.0 - 0.41 * highContrast)
			* (1.0 - mix(0.30, 0.50, oblique) * edgeAA);
	vec3 midpoint = 0.5 * (low + high);
	vec3 restored = clamp(filtered + gain * (filtered - midpoint), min(low, center), max(high, center));
	float strength = smoothstep(minGradient, 0.13, gradient) * (1.0 - alignedStroke);
	FragColor = vec4(mix(center, restored, strength), 1.0);
}
)";
