// Portions Copyright 2026 The Hollycast Authors
#pragma once

namespace portable_framegen_shaders
{
// A linear sample between four texel centers is a 2x2 box. Both endpoints
// share a texture so the coarse search can filter them in the same cache.
inline constexpr char pyramid[] = R"glsl(#version 450
layout(local_size_x=8, local_size_y=8) in;
layout(binding=0) uniform sampler2D current;
layout(binding=1) uniform sampler2D previous;
layout(binding=7, rgba8) writeonly uniform image2D levels;
void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = textureSize(current, 0);
	ivec2 corner = p * 2;
	if (any(greaterThanEqual(corner, size))) return;
	vec2 uv = vec2(corner + 1) / vec2(size);
	vec3 a = textureLod(previous, uv, 0.0).rgb;
	vec3 b = textureLod(current, uv, 0.0).rgb;
	const vec3 luma = vec3(0.299, 0.587, 0.114);
	imageStore(levels, p, vec4(dot(a, luma), dot(b, luma), a.r - a.b, b.r - b.b)
			* vec4(1.0, 1.0, 0.5, 0.5) + vec4(0.0, 0.0, 0.5, 0.5));
}
)glsl";

// Search one large patch per 4x4 group of fine tiles. Filtering the half
// resolution level between texels gives a wider footprint for the long steps.
inline constexpr char coarse[] = R"glsl(#version 450
layout(local_size_x=8, local_size_y=8) in;
layout(binding=3, rgba8) readonly uniform image2D motionMap;
layout(binding=8) uniform sampler2D levels;
layout(binding=9, rgba8) writeonly uniform image2D coarseMap;
layout(push_constant) uniform Params {
	int tileSize;
	int firstStep;
	layout(offset=12) int protectHud;
	layout(offset=36) uint hasMotion;
} pc;

// Eight vertically adjacent cells share their prior static-edge votes.
// Keep a two-cell border for the short gaps between fixed strokes.
const int stride = 5;
shared bool strokes[12 * stride];
bool heldStroke(ivec2 tile, ivec2 grid) {
	if (any(lessThan(tile, ivec2(0))) || any(greaterThanEqual(tile, grid))) return false;
	return imageLoad(motionMap, tile * 4).g == 1.0;
}

bool bridgeStroke(int cell, int axis) {
	bool left = strokes[cell - axis];
	bool right = strokes[cell + axis];
	return (left && right) || (left && strokes[cell + 2 * axis])
			|| (right && strokes[cell - 2 * axis]);
}

float cost(vec2 center, vec2 v, vec2 pixel, bool stationary) {
	vec2 a = center - v * 0.5;
	vec2 b = center + v * 0.5;
	if (any(lessThan(min(a, b), vec2(0.5))) || any(greaterThan(max(a, b), 1.0 / pixel - 0.5)))
		return 1.0;
	// Keep the coarse footprint independent of the fine grid. Narrow
	// taps can lock the camera vote onto a repeated edge during pans.
	const vec2 taps[5] = vec2[5](vec2(-6,-2), vec2(2,-6), vec2(6,2), vec2(-2,6), vec2(0));
	vec2 error = vec2(0);
	for (int i = 0; i < 5; ++i) {
		vec2 p = taps[i] * (8.0 / 6.0);
		vec4 left = textureLod(levels, (a + p) * pixel, 0.0);
		vec4 right = stationary ? left : textureLod(levels, (b + p) * pixel, 0.0);
		error += abs(left.rb - right.ga);
	}
	return dot(error, vec2(0.20, 0.05));
}

// Share the search for a patch across lanes. Alternate score banks so a
// fast lane cannot overwrite candidates still being reduced by its peers.
const int lanes = 8;
shared float scores[2][64];
void main() {
	ivec2 first = ivec2(gl_WorkGroupID.xy) * ivec2(1, 8);
	int row = int(gl_LocalInvocationID.y);
	ivec2 tile = first + ivec2(0, row);
	ivec2 grid = imageSize(coarseMap) - ivec2(0, 1);
	bool valid = all(lessThan(tile, grid));
	int lane = int(gl_LocalInvocationID.x);
	int base = row * lanes;
	bool protect = pc.hasMotion != 0u && pc.protectHud != 0;
	if (protect) {
		// The top and bottom borders need only the center column.
		int i = int(gl_LocalInvocationIndex);
		ivec2 offset = ivec2(i % stride, i / stride) - 2;
		if (i < strokes.length() && (offset.x == 0 || (offset.y >= 0 && offset.y < 8)))
			strokes[i] = heldStroke(first + offset, grid);
	}
	vec2 extent = vec2(textureSize(levels, 0) * 2);
	vec2 start = vec2(tile * (4 * pc.tileSize));
	vec2 center = (start + min(start + float(4 * pc.tileSize), extent)) * 0.5;
	vec2 pixel = 1.0 / extent;
	vec2 v = vec2(0);
	// One lane owns the initial cost. Its bank is free after the
	// first search barrier, before the second step can overwrite it.
	if (lane == 0)
		scores[1][base] = valid ? cost(center, v, pixel, true) : 0.0;
	barrier();
	float still = scores[1][base];
	float best = still;
	const vec2 directions[8] = vec2[8](vec2(-1,0), vec2(1,0), vec2(0,-1), vec2(0,1),
			vec2(-1,-1), vec2(-1,1), vec2(1,-1), vec2(1,1));
	int bank = 0;
	// Every invocation takes every barrier, including partial workgroups
	// and patches that have already converged. Preserve the serial tie order.
	for (int stepSize = 2 * pc.firstStep; stepSize >= 2; stepSize /= 2) {
		vec2 origin = v;
		bool search = best > 0.005;
		if (search) {
			vec2 d = origin + directions[lane] * float(stepSize);
			scores[bank][base + lane] = cost(center, d, pixel, false) + 0.00012 * length(d);
		}
		barrier();
		if (search) {
			vec2 direction = vec2(0);
			for (int i = 0; i < lanes; ++i) {
				float score = scores[bank][base + i];
				direction = score < best ? directions[i] : direction;
				best = min(best, score);
			}
			v = origin + direction * float(stepSize);
		}
		bank ^= 1;
	}
	if (lane != 0 || !valid) return;
	float gain = (still - best) / (still + 0.01);
	float confidence = smoothstep(0.18, 0.75, gain) * (1.0 - smoothstep(0.025, 0.09, best));
	// Alpha is a one-pair hint. Only actual stationary edges can renew it.
	bool pinned = false;
	if (protect) {
		int cell = (row + 2) * stride + 2;
		pinned = strokes[cell] || bridgeStroke(cell, 1) || bridgeStroke(cell, stride);
	}
	imageStore(coarseMap, tile, vec4((v + 128.0) / 255.0, confidence, float(pinned)));
}
)glsl";

// A single workgroup estimates camera motion from the most widely supported
// cluster. A moving player can then disagree with the camera on a local tile.
inline constexpr char camera[] = R"glsl(#version 450
layout(local_size_x=8, local_size_y=8) in;
layout(binding=9, rgba8) uniform image2D coarseMap;
shared vec3 votes[64];
shared uint winner;
void main() {
	ivec2 grid = imageSize(coarseMap) - ivec2(0,1);
	ivec2 tile = (ivec2(gl_LocalInvocationID.xy) * 2 + 1) * grid / 16;
	uint lane = gl_LocalInvocationIndex;
	vec3 sampleData = imageLoad(coarseMap, tile).rgb;
	vec2 v = round(sampleData.xy * 255.0) - 128.0;
	votes[lane] = vec3(v, sampleData.z);
	if (lane == 0u) winner = 0u;
	barrier();
	vec3 cluster = vec3(0.0);
	if (sampleData.z > 0.25) {
		for (int i = 0; i < 64; ++i) {
			vec3 tap = votes[i];
			vec2 d = tap.xy - v;
			cluster += vec3(tap.xy, 1.0) * tap.z * (1.0 - smoothstep(9.0, 64.0, dot(d,d)));
		}
		atomicMax(winner, (uint(cluster.z * 1024.0) << 6) | lane);
	}
	barrier();
	if ((winner & 63u) == lane) {
		float confidence = smoothstep(3.0, 12.0, cluster.z);
		vec2 camera = round(cluster.xy / max(0.001, cluster.z));
		imageStore(coarseMap, ivec2(0,grid.y), vec4((camera + 128.0) / 255.0, confidence, 0.0));
	}
}
)glsl";

// Search symmetrically around the midpoint. Store full endpoint displacement
// biased by 128, confidence and the unwarped change at each tile.
inline constexpr char motion[] = R"glsl(#version 450
layout(local_size_x=8, local_size_y=8) in;
layout(binding=0) uniform sampler2D current;
layout(binding=1) uniform sampler2D previous;
layout(binding=3, rgba8) uniform image2D motionMap;
layout(binding=9, rgba8) readonly uniform image2D coarseMap;
layout(push_constant) uniform Params {
	int tileSize;
	int firstStep;
	float protection;
	int protectHud;
	uvec4 geometry;
	uint hasDepth;
	uint hasMotion;
	uint limited;
	layout(offset=48) uint hudRows[20];
} pc;

// Each 4x4 quadrant nominates one well-matched displacement. Pack the rank
// above the signed pixel offsets so the workgroup vote has a stable tie-break.
shared uint proposals[4];
// Static high-contrast features vote to keep a changing glyph together.
shared uint anchors[4];

const vec2 taps[4] = vec2[4](vec2(-3,-1), vec2(1,-3), vec2(3,1), vec2(-1,3));
const vec3 luma = vec3(0.299, 0.587, 0.114);

float matchError(vec2 center, vec2 displacement, vec2 pixel, bool validate, bool protectEdges,
		out bool stationaryEdge) {
	stationaryEdge = false;
	// Keep the two footprints on the same sampling grid for odd motion.
	vec2 a = center - floor(displacement * 0.5);
	vec2 b = a + displacement;
	vec2 extent = vec2(1.0) / pixel;
	if (any(lessThan(min(a, b), vec2(0.5))) || any(greaterThan(max(a, b), extent - 0.5)))
		return 1.0;
	float dark = 1.0, light = 0.0;
	float error = 0.0;
	for (int i = 0; i < 4; ++i) {
		vec2 offset = taps[i] * (float(pc.tileSize) / 8.0);
		if (validate) offset.x = -offset.x;
		vec3 oldColor = textureLod(previous, (a + offset) * pixel, 0.0).rgb;
		vec3 newColor = textureLod(current, (b + offset) * pixel, 0.0).rgb;
		float delta = dot(abs(oldColor - newColor), luma);
		error += delta;
		if (protectEdges && delta <= 0.001) {
			float value = dot(oldColor, luma);
			dark = min(dark, value);
			light = max(light, value);
		}
	}
	// Two different tones that stay fixed are evidence of a stationary
	// edge. Mark it unchanged so a moving background cannot fill it in.
	stationaryEdge = protectEdges && light - dark >= 0.10;
	return 0.25 * error;
}

float matchError(vec2 center, vec2 displacement, vec2 pixel, bool validate) {
	bool unused;
	return matchError(center, displacement, pixel, validate, false, unused);
}

// In the one-pixel ring, changing either component by one moves only
// one endpoint. Each tap needs four positions per image for all eight
// candidates. Keep the scalar search at the clamp and image boundaries.
bool unitRing(vec2 center, vec2 origin, vec2 pixel, out vec4 axis, out vec4 diagonal) {
	vec2 a = center - floor(origin * 0.5);
	vec2 b = a + origin;
	// Even origins advance the selected samples. Odd origins retreat.
	vec2 direction = 1.0 - 2.0 * mod(origin, 2.0);
	if (any(greaterThan(abs(origin), vec2(62.0)))
			|| any(lessThan(min(a, b) + min(direction, vec2(0)), vec2(0.5)))
			|| any(greaterThan(max(a, b) + max(direction, vec2(0)), 1.0 / pixel - 0.5)))
		return false;
	vec2 dx = vec2(direction.x, 0.0);
	vec2 dy = vec2(0.0, direction.y);
	axis = vec4(0.0);
	diagonal = vec4(0.0);
	for (int i = 0; i < 4; ++i) {
		vec2 offset = taps[i] * (float(pc.tileSize) / 8.0);
		vec3 a0 = textureLod(previous, (a + offset) * pixel, 0.0).rgb;
		vec3 ax = textureLod(previous, (a + dx + offset) * pixel, 0.0).rgb;
		vec3 ay = textureLod(previous, (a + dy + offset) * pixel, 0.0).rgb;
		vec3 axy = textureLod(previous, (a + direction + offset) * pixel, 0.0).rgb;
		vec3 b0 = textureLod(current, (b + offset) * pixel, 0.0).rgb;
		vec3 bx = textureLod(current, (b + dx + offset) * pixel, 0.0).rgb;
		vec3 by = textureLod(current, (b + dy + offset) * pixel, 0.0).rgb;
		vec3 bxy = textureLod(current, (b + direction + offset) * pixel, 0.0).rgb;
		axis += vec4(dot(abs(ax - b0), luma), dot(abs(a0 - bx), luma),
				dot(abs(ay - b0), luma), dot(abs(a0 - by), luma));
		diagonal += vec4(dot(abs(axy - b0), luma), dot(abs(ax - by), luma),
				dot(abs(ay - bx), luma), dot(abs(a0 - bxy), luma));
	}
	// Odd components reverse which endpoint moves. Restore the original
	// candidate order so equally good fits keep the same winner.
	if (direction.x < 0.0) {
		axis = axis.yxzw;
		diagonal = diagonal.zwxy;
	}
	if (direction.y < 0.0) {
		axis = axis.xywz;
		diagonal = diagonal.yxwz;
	}
	axis *= 0.25;
	diagonal *= 0.25;
	return true;
}

void scoreMatch(vec2 candidate, float error, float distanceCost,
		inout vec2 v, inout float best, inout float bestScore, inout float second) {
	// Favor short matches on ambiguous edges, but taper the penalty
	// so a well-matched long pan can still beat a poor short match.
	float travel = abs(candidate.x) + abs(candidate.y);
	float score = error + distanceCost * min(travel, 6.0 + 0.125 * travel);
	if (score < bestScore) {
		second = bestScore;
		bestScore = score;
		best = error;
		v = candidate;
	} else if (any(notEqual(candidate, v))) {
		second = min(second, score);
	}
}

void consider(vec2 candidate, vec2 center, vec2 pixel, float distanceCost,
		inout vec2 v, inout float best, inout float bestScore, inout float second) {
	candidate = clamp(candidate, vec2(-63.0), vec2(63.0));
	float error = matchError(center, candidate, pixel, false);
	scoreMatch(candidate, error, distanceCost, v, best, bestScore, second);
}

// Projected triangles are sparse. Only propose a displacement close to the
// tracked surface, and subject it to exactly the same image tests as a search.
vec2 geometryHint(vec2 uv) {
	float radius2 = 0.0625;
	uint nearest = 0u;
	for (int i = 0; i < 4; ++i) {
		uint hint = pc.geometry[i];
		if (hint == 0u) continue;
		vec2 pos = vec2(uvec2(hint >> 16, hint >> 24) & 255u) / 255.0;
		vec2 delta = pos - uv;
		float r2 = dot(delta, delta);
		if (r2 < radius2) {
			radius2 = r2;
			nearest = hint;
		}
	}
	return nearest == 0u ? vec2(0.0) : vec2(uvec2(nearest, nearest >> 8) & 255u) - 128.0;
}

void main() {
	ivec2 tile = ivec2(gl_GlobalInvocationID.xy);
	ivec2 grid = imageSize(motionMap) / ivec2(1,2);
	// Even inactive lanes in a partial workgroup must reach both barriers.
	bool valid = all(lessThan(tile, grid));
	if (gl_LocalInvocationIndex < 4u) {
		proposals[gl_LocalInvocationIndex] = 0u;
		anchors[gl_LocalInvocationIndex] = 0u;
	}
	barrier();
	vec2 size = vec2(textureSize(current, 0));
	vec2 pixel = 1.0 / size;
	vec2 start = vec2(tile * pc.tileSize);
	vec2 center = 0.5 * (start + min(start + float(pc.tileSize), size));
	vec2 v = vec2(0.0);
	uint quadrant = gl_LocalInvocationID.x / 4u + 2u * (gl_LocalInvocationID.y / 4u);
	bool multiscale = pc.limited == 0u && pc.tileSize <= 8;
	bool autoHud = pc.protectHud != 0 && multiscale;
	bool stationaryEdge = false;
	float still = valid ? matchError(center, v, pixel, false, autoHud, stationaryEdge) : 0.0;
	if (stationaryEdge) {
		atomicAdd(anchors[quadrant], 1u);
		still = 0.0;
	}
	// A sprite rectangle can include moving background. Only suppress the
	// search when the patch itself also looks like a stationary overlay.
	if (pc.protectHud != 0 && valid && still < 0.04) {
		ivec2 cell = min(ivec2(center * vec2(32,20) / size), ivec2(31,19));
		if ((pc.hudRows[cell.y] & (1u << cell.x)) != 0u)
			still = 0.0;
	}
	float best = still;
	float bestScore = still;
	float second = 1.0;
	// A long pan across soft shading can have less contrast than the
	// absolute distance penalty. Keep the preference relative on gradients.
	float distanceCost = min(0.0005, 0.008 * still);
	// Reuse the independent taps if refinement keeps the same winner.
	float validated = -1.0;
	// A replacement wins strictly, so equal scores identify the same winner.
	float checkedScore = -1.0;
	uint coarseVotes = 0u;
	int search = multiscale ? 2 : pc.firstStep;
	bool changed = valid && still > 0.01;
	bool history = changed && pc.hasMotion != 0u && imageLoad(motionMap, ivec2(0, grid.y)).r < 0.5;
	// The same regional sample supplies the HUD carry and the first proposal.
	vec4 region = changed && multiscale ? imageLoad(coarseMap, tile / 4) : vec4(0.0);
	// Carried glyphs cannot vote for motion. Skip their search entirely.
	bool carry = autoHud && history && region.a > 0.5;
	if (carry) search = 0;
	if (changed && !carry) {
		vec2 hint = geometryHint(center * pixel);
		if (any(notEqual(hint, vec2(0.0))))
			consider(hint, center, pixel, distanceCost, v, best, bestScore, second);
		if (history) {
			vec4 last = imageLoad(motionMap, tile + ivec2(0, grid.y + 1));
			if (last.b > 0.75) {
				vec2 predicted = round((255.0 * last.xy - 128.0) * (0.5 / last.b));
				if (any(notEqual(predicted, vec2(0.0)))) {
					consider(predicted, center, pixel, distanceCost, v, best, bestScore, second);
					// Resolve close matches toward a motion already supported
					// by the last pair. Large changes still win on image cost.
					if (multiscale && dot(v, v) < 256.0 && all(equal(v, predicted)) && best < 0.35 * still)
						bestScore -= min(0.002, 0.020 * still) * last.b;
				}
			}
		}
		// The camera is a candidate, never a global override. A distinct
		// local match, including geometry or history, can beat it here.
		if (multiscale) {
			// The region and camera often repeat the history prediction.
			// A repeated displacement cannot improve either score.
			vec2 prior = v;
			for (int i = 0; i < 2; ++i) {
				vec3 proposal = i == 0 ? region.rgb
						: imageLoad(coarseMap, ivec2(0, imageSize(coarseMap).y - 1)).rgb;
				if (proposal.z <= 0.12) continue;
				vec2 encoded = round(255.0 * proposal.xy);
				vec2 candidate = encoded - 128.0;
				// Keep both coarse displacements in the same format as the votes.
				coarseVotes = (coarseVotes << 16) | (uint(encoded.y) << 8) | uint(encoded.x);
				if (all(equal(candidate, prior))) continue;
				prior = candidate;
				consider(candidate, center, pixel, distanceCost, v, best, bestScore, second);
			}
		}
		float tolerance = min(0.012, 0.15 * still);
		if (best > 0.004 && best <= tolerance) {
			validated = matchError(center, v, pixel, true);
			checkedScore = bestScore;
		}
		if (validated >= 0.0 && validated <= tolerance)
			search = 0;
	}
	const vec2 directions[8] = vec2[8](vec2(-1,0), vec2(1,0), vec2(0,-1), vec2(0,1),
			vec2(-1,-1), vec2(-1,1), vec2(1,-1), vec2(1,1));
	// An out-of-range center leaves every quadrant vote eligible until
	// a complete one-pixel ring has actually been scored.
	vec2 searched = vec2(128.0);
	// The coarse level already covers large displacements. Refine only
	// the last two rings there. On the single-scale path stagger the
	// first radius across tiles so neighboring searches cover the pan.
	int phase = (tile.x + 2 * tile.y) & 3;
	int firstRadius = phase == 0 ? pc.firstStep / 2 : pc.firstStep * phase;
	for (int stride = search; stride > 0 && best > 0.004; stride /= 2) {
		vec2 origin = v;
		int radius = stride == search && search >= 8 ? firstRadius : stride;
		vec4 axis, diagonal;
		if (multiscale && radius == 1 && unitRing(center, origin, pixel, axis, diagonal)) {
			searched = origin;
			for (int i = 0; i < 8; ++i) {
				float error = i < 4 ? axis[i] : diagonal[i - 4];
				scoreMatch(origin + directions[i], error, distanceCost, v, best, bestScore, second);
			}
			break;
		}
		// Quality includes diagonals on both rings. Balanced checks
		// them only on the final one-pixel refinement.
		int directionsToTry = multiscale && radius == 2 && pc.tileSize == 8 ? 4 : 8;
		for (int i = 0; i < directionsToTry; ++i) {
			vec2 candidate = origin + directions[i] * float(radius);
			consider(candidate, center, pixel, distanceCost, v, best, bestScore, second);
		}
	}
	float limit = mix(0.16, 0.055, pc.protection);
	if (best < min(limit, still * 0.6)) {
		float rank = (still - best) / (still + 0.01) * (1.0 - best / limit);
		uvec2 encoded = uvec2(v + 128.0);
		uint vote = (uint(rank * 65535.0) << 16) | (encoded.y << 8) | encoded.x;
		atomicMax(proposals[quadrant], vote);
	}
	barrier();
	if (!valid) return;
	// Raw R = 0 pins the overlay. G = 255 extends a strong vote by one
	// pair only. Neither value is reachable by a biased motion vector.
	// One stationary edge is enough only when a tile has no good
	// independent match. Keep moving detail next to an isolated vote.
	if (autoHud && (carry || anchors[quadrant] >= 2u
			|| (anchors[quadrant] != 0u && best >= 0.35 * still))) {
		bool renew = anchors[quadrant] >= 2u;
		// Keep the measured change for scene-cut detection on a carried tile.
		imageStore(motionMap, tile, vec4(0.0, float(renew), 0.0, carry ? still : 0.0));
		return;
	}
	// Different lanes reject different quadrants. Gather eligible votes
	// first so the remaining texture searches run together in vote order.
	uint pending = 0u;
	if (best > 0.004) {
		// Ignore rank. Even nonadjacent quadrants can repeat a displacement.
		uvec4 votes = uvec4(proposals[0], proposals[1], proposals[2], proposals[3]) & 0xffffu;
		if (any(equal(votes.xyz, uvec3(votes.w)))) votes.w = 0u;
		if (any(equal(votes.xy, uvec2(votes.z)))) votes.z = 0u;
		if (votes.x == votes.y) votes.y = 0u;
		for (int i = 0; i < 4; ++i) {
			uint vote = votes[i];
			if (vote == 0u || vote == (coarseVotes & 0xffffu) || vote == (coarseVotes >> 16)) continue;
			vec2 candidate = vec2(uvec2(vote, vote >> 8) & 255u) - 128.0;
			// A displaced winner and all previously searched neighbors
			// already contributed to the best and runner-up scores.
			if (all(equal(candidate, v)) || all(lessThanEqual(abs(candidate - searched), vec2(1.0)))) continue;
			pending |= 1u << i;
		}
	}
	while (pending != 0u && best > 0.004) {
		uint vote = proposals[findLSB(pending)];
		pending &= pending - 1u;
		vec2 candidate = vec2(uvec2(vote, vote >> 8) & 255u) - 128.0;
		consider(candidate, center, pixel, distanceCost, v, best, bestScore, second);
	}
	float gain = still - best;
	float confidence = 0.0;
	if (gain > max(0.005, still * mix(0.18, 0.5, pc.protection))
			&& best < limit && second > bestScore) {
		// Repeated patterns can have several distant, equally plausible matches.
		// Scale the margin with the distance penalty so a one-pixel
		// edge retains the same confidence on a faint background.
		float separation = smoothstep(0.0, 1.6 * distanceCost, second - bestScore);
		confidence = separation * (1.0 - smoothstep(0.25 * limit, limit, best));
		// Check the winner on four different taps. Repeating patterns can
		// otherwise look perfect at the search taps even on a hard pan.
		float fitted = checkedScore == bestScore
				? validated : matchError(center, v, pixel, true);
		// Shared proposals can make several tiles agree on the same false
		// match. Reserve full confidence for fits on both sample grids.
		confidence *= 1.0 - 0.18 * smoothstep(0.004, 0.028, max(fitted, best));
		// The clamped tolerance already determines the result outside
		// this interval. Only ambiguous matches need the static taps.
		if (fitted >= 1.15 * limit)
			confidence = 0.0;
		else if (fitted > 0.65 * 0.012) {
			float unchanged = matchError(center, vec2(0.0), pixel, true);
			float tolerance = clamp(unchanged, 0.012, limit);
			confidence *= 1.0 - smoothstep(0.65 * tolerance, 1.15 * tolerance, fitted);
		}
	}
	// In Quality the top of the raw change channel carries a turn (255)
	// or a signed 7 by 7 history offset (206..254). Keep the confidence
	// and displacement used for the next motion search at full precision.
	if (multiscale && pc.tileSize == 6 && still > 0.040) {
		still = min(still, 205.0 / 255.0);
		// Look up the prior layer only after the search finishes.
		// Its confidence and color evidence are independent of the winner.
		if (history && (dot(v, v) >= 64.0 || confidence < 0.45)) {
			vec4 last = imageLoad(motionMap, tile + ivec2(0, grid.y + 1));
			vec2 prior = round((last.xy * 255.0 - 128.0) * (0.5 / max(last.b, 0.75)));
			if (last.b > 0.75 && all(lessThanEqual(abs(prior), vec2(3.0)))) {
				vec3 area = imageLoad(coarseMap, tile / 4).rgb;
				vec2 wide = round(area.xy * 255.0) - 128.0;
				if (dot(v, v) >= 64.0 || still > 0.11 || (area.z > 0.18 && dot(wide, wide) >= 64.0))
					still = (230.0 + prior.x + 7.0 * prior.y) / 255.0;
			}
		}
		if (still > 0.095 && still < 205.5 / 255.0) {
			vec2 source = center - v;
			if (history && confidence >= 0.45 && all(greaterThanEqual(source, vec2(0.0)))
					&& all(lessThan(source, size))) {
				ivec2 prior = ivec2(source / float(pc.tileSize)) + ivec2(0, grid.y + 1);
				vec4 last = imageLoad(motionMap, prior);
				if (last.b >= 0.75) {
					vec2 forecast = (last.xy * 255.0 - 128.0) * (0.5 / last.b);
					vec2 delta = v - forecast;
					if (dot(delta, delta) >= max(16.0, max(dot(v, v), dot(forecast, forecast)) / 9.0))
						still = 1.0;
				}
			}
		}
	}
	imageStore(motionMap, tile, vec4((v + 128.0) / 255.0, confidence, still));
}
)glsl";

// One workgroup votes on scene changes. The remaining rows resolve the motion
// field into the other half of the image, reading only the raw search results.
inline constexpr char cut[] = R"glsl(#version 450
layout(local_size_x=8, local_size_y=8) in;
layout(binding=3, rgba8) uniform image2D motionMap;
layout(binding=9, rgba8) readonly uniform image2D coarseMap;
layout(binding=0) uniform sampler2D current;
layout(binding=1) uniform sampler2D previous;
layout(push_constant) uniform Params {
	int tileSize;
	layout(offset=36) uint hasMotion;
	uint limited;
} pc;
shared uint changed, supported, rejected, covered, revealed;
shared uint coveredMask, revealedMask;
shared vec4 revealSamples[64];
shared uint revealFit;

// A newly exposed surface has no match in the older frame. Vote for
// translation or expansion using only patches visible in both frames.
void fitReveal(vec2 position, vec4 sampleData) {
	vec2 flow = round(sampleData.xy * 255.0) - 128.0;
	bool valid = sampleData.z >= 0.30 && sampleData.a > 0.01 && dot(flow, flow) < 576.0;
	revealSamples[gl_LocalInvocationIndex] = vec4(position, valid ? flow : vec2(128.0));
	barrier();
	if (valid) {
		// Positions are relative to the image center in units of image width.
		float zoom = abs(position.x) > 0.12 ? round(4.0 * flow.x / position.x) * 0.25 : 0.0;
		vec2 shift = vec2(0.0, round(4.0 * (flow.y - zoom * position.y)) * 0.25);
		if (max(abs(zoom), abs(shift.y)) > 31.75) {
			zoom = 0.0;
			shift = flow;
		}
		vec2 score = vec2(0.0);
		for (int i = 0; i < 64; ++i) {
			vec4 tap = revealSamples[i];
			vec2 a = flow - tap.zw;
			vec2 b = shift + zoom * tap.xy - tap.zw;
			score += max(vec2(0.0), 1.0 - 0.16 * vec2(dot(a, a), dot(b, b)));
		}
		vec3 model = score.y > score.x ? vec3(shift, zoom) : vec3(flow, 0.0);
		// The high byte ranks support. Store the three coefficients in
		// quarter pixels so the winning vote and model are inseparable.
		float rank = min(255.0, floor(4.0 * max(score.x, score.y)));
		atomicMax(revealFit, packUnorm4x8(vec4(128.0 + 4.0 * model, rank) / 255.0));
	}
	barrier();
}

// A nearby obstruction can briefly cover a large part of the view. Look for
// the loss and subsequent return of texture across independent regions.
// Refit the consensus using only velocities near the winning model.
// A single quantized sample otherwise sets the position of a whole wall.
// Estimate translation and a common scale around the inliers' centroid.
vec4 refineReveal(uint vote) {
	vec4 result = unpackUnorm4x8(vote);
	vec3 model = (255.0 * result.rgb - 128.0) * 0.25;
	vec4 sums = vec4(0.0);
	vec2 moments = vec2(0.0);
	float weight = 0.0;
	for (int i = 0; i < 64; ++i) {
		vec4 tap = revealSamples[i];
		vec2 d = tap.zw - (model.xy + model.z * tap.xy);
		float w = max(0.0, 1.0 - dot(d, d) * 0.125);
		sums += w * tap;
		moments += w * vec2(dot(tap.xy, tap.zw), dot(tap.xy, tap.xy));
		weight += w;
	}
	if (weight < 3.0) return result;
	vec4 mean = sums / weight;
	float spread = moments.y - dot(mean.xy, sums.xy);
	// Regularize a narrow cluster toward its original scale.
	float slope = (moments.x - dot(mean.xy, sums.zw) + 0.10 * model.z) / (spread + 0.10);
	slope = clamp(slope, model.z - 2.0, model.z + 2.0);
	vec3 fit = vec3(mean.zw - slope * mean.xy, slope);
	result.rgb = (128.0 + 4.0 * mix(model, fit, smoothstep(2.0, 7.0, weight))) / 255.0;
	return result;
}

float detail(sampler2D frame, vec2 uv) {
	vec2 stepUV = vec2(0.015, 0.02);
	vec3 a = textureLod(frame, uv - stepUV, 0.0).rgb;
	vec3 b = textureLod(frame, uv + stepUV, 0.0).rgb;
	stepUV.y = -stepUV.y;
	vec3 c = textureLod(frame, uv - stepUV, 0.0).rgb;
	vec3 d = textureLod(frame, uv + stepUV, 0.0).rgb;
	vec3 span = max(max(a, b), max(c, d)) - min(min(a, b), min(c, d));
	return max(span.r, max(span.g, span.b));
}

// Validate a proposed midpoint trajectory in both real frames.
bool matchesPan(ivec2 tile, vec2 pan, float limit, vec2 shift) {
	vec2 size = vec2(textureSize(current, 0));
	vec2 start = vec2(tile * pc.tileSize);
	vec2 center = 0.5 * (start + min(start + float(pc.tileSize), size)) + shift;
	vec2 offset = 0.5 * pan;
	if (any(lessThan(center - abs(offset), vec2(0.5)))
			|| any(greaterThan(center + abs(offset), size - 0.5)))
		return false;
	vec3 early = textureLod(previous, (center - offset) / size, 0.0).rgb;
	vec3 late = textureLod(current, (center + offset) / size, 0.0).rgb;
	float error = dot(abs(early - late), vec3(0.299, 0.587, 0.114));
	return error < limit;
}

// A long edge can be ambiguous along the pan, even reversing the local
// vector. Seek independent support across the pan, where the same surface
// may remain visible beyond the group of mismatched tiles.
bool bridgeEdge(ivec2 tile, ivec2 grid, vec2 pan, int axis, inout vec2 motion, inout float confidence) {
	int lateral = 1 - axis;
	ivec2 across = axis == 0 ? ivec2(0, 1) : ivec2(1, 0);
	float direction = sign(pan[axis]);
	vec3 anchor = vec3(0.0);
	vec2 flow = vec2(0.0);
	float weight = 0.0;
	// If the entire strip is ambiguous, search a parallel strip ahead
	// of the edge. Check the proposed motion against both images below.
	for (int i = 0; i < 10; ++i) {
		int radius = i < 6 ? 2 + 3 * (i / 2) : 3 * (i / 2 - 2);
		ivec2 other = tile + across * ((i & 1) == 0 ? -radius : radius);
		if (i >= 6) other += across.yx * (3 * int(direction));
		if (any(lessThan(other, ivec2(0))) || any(greaterThanEqual(other, grid)))
			continue;
		vec3 tap = imageLoad(motionMap, other).rgb;
		tap.xy = round(255.0 * tap.xy) - 128.0;
		if (tap.z < 0.58 || tap[axis] * direction < 20.0)
			continue;
		if (anchor.z > 0.0 && abs(tap[axis] - anchor[axis]) <= 3.0) {
			// The edge constrains speed across it. Do not average two
			// different repeats of the pattern along its length.
			flow = abs(tap[lateral] - pan[lateral]) < abs(anchor[lateral] - pan[lateral])
					? tap.xy : anchor.xy;
			weight = min(tap.z, anchor.z);
			break;
		}
		if (tap.z > anchor.z) anchor = tap;
	}
	if (weight == 0.0) return false;

	// Compare the shape of the edge in both real frames. A matching
	// background color at one point cannot validate the trajectory.
	vec2 size = vec2(textureSize(current, 0));
	vec2 center = vec2(tile * pc.tileSize) + 0.5 * float(pc.tileSize);
	vec2 stride = vec2(across.yx) * 2.5;
	vec2 reach = 0.5 * abs(flow) + 2.0 * stride;
	if (any(lessThan(center - reach, vec2(0.5))) || any(greaterThan(center + reach, size - 0.5)))
		return false;
	const vec3 luma = vec3(0.299, 0.587, 0.114);
	vec2 low = vec2(1.0), high = vec2(0.0);
	float error = 0.0, worst = 0.0;
	for (int i = -2; i <= 2; ++i) {
		vec2 p = center + float(i) * stride;
		vec3 a = textureLod(previous, (p - 0.5 * flow) / size, 0.0).rgb;
		vec3 b = textureLod(current, (p + 0.5 * flow) / size, 0.0).rgb;
		vec2 tones = vec2(dot(a, luma), dot(b, luma));
		low = min(low, tones);
		high = max(high, tones);
		float residual = dot(abs(a - b), luma);
		worst = max(worst, residual);
		error += residual;
	}
	float contrast = min(high.x - low.x, high.y - low.y);
	// One tap may straddle the edge or fall behind a silhouette.
	// Keep part of that residual so a single unrelated spike fails.
	if (contrast < 0.085 || error - 0.55 * worst > 0.085 + 0.48 * contrast)
		return false;
	motion = flow;
	confidence = 0.76 + 0.18 * weight;
	return true;
}

// Repeated background patterns can reverse the motion at a thin edge.
// The camera vote supplies a direction, not proof that the tile moved.
void recoverPan(ivec2 tile, ivec2 grid, float still, vec2 pan, inout vec2 motion, inout float confidence) {
	int axis = abs(pan.x) > abs(pan.y) ? 0 : 1;
	if (abs(pan[axis]) < 18.0) return;
	float speed = motion[axis] * sign(pan[axis]);
	// A convincing foreground vector can be slower than the pan.
	if (confidence >= 0.84 && speed >= 0.0) return;
	bool uncertain = speed < 18.0 || confidence < 0.65
			|| abs(motion[1 - axis] - pan[1 - axis]) > 12.0;
	if (uncertain && bridgeEdge(tile, grid, pan, axis, motion, confidence))
		return;

	// Look beyond the largest half-displacement (31.5 pixels). A long
	// straight edge can slide along itself, so compare its dominant axis.
	const int reach = 32;
	int radius = (reach + pc.tileSize - 1) / pc.tileSize;
	ivec2 unit = axis == 0 ? ivec2(1, 0) : ivec2(0, 1);
	ivec2 span = radius * unit;
	if (any(lessThan(tile - span, ivec2(0))) || any(greaterThanEqual(tile + span, grid)))
		return;
	vec3 a = imageLoad(motionMap, tile - span).rgb;
	vec3 b = imageLoad(motionMap, tile + span).rgb;
	vec2 u = round(255.0 * a.xy) - 128.0;
	vec2 v = round(255.0 * b.xy) - 128.0;
	float strength = min(a.z, b.z);
	bool supported = (a.z > 0.70 && abs(u[axis] - pan[axis]) < 7.0)
			|| (b.z > 0.70 && abs(v[axis] - pan[axis]) < 7.0);

	// A foreground boundary can hide the forward match. Compare the
	// nearer samples against both sides of the edge before looking
	// farther away. A long edge constrains only its normal component.
	float direction = sign(pan[axis]);
	int lateral = 1 - axis;
	ivec2 stepTile = unit * int(direction);
	vec3 rear = direction > 0.0 ? vec3(u, a.z) : vec3(v, b.z);
	if (motion[axis] * direction < 14.0 || (!supported && confidence < 0.74)
			|| abs(motion[lateral] - pan[lateral]) > float(pc.tileSize)) {
		vec3 lead = direction > 0.0 ? vec3(v, b.z) : vec3(u, a.z);
		for (int i = 0; i < 4; ++i) {
			// The anchor itself cannot corroborate its own motion.
			int distanceTiles = radius + (i < 2 ? -1 - i : i - 1);
			ivec2 other = tile + stepTile * distanceTiles;
			if (any(lessThan(other, ivec2(0))) || any(greaterThanEqual(other, grid)))
				break;
			vec3 tap = imageLoad(motionMap, other).rgb;
			tap.xy = round(255.0 * tap.xy) - 128.0;
			if (tap.z <= 0.60 || tap[axis] * direction < float(reach))
				continue;
			vec3 anchor = lead;
			if (i < 2 && (lead.z <= 0.60 || abs(lead[axis] - tap[axis]) > 3.0))
				anchor = rear;
			float weight = min(anchor.z, tap.z);
			if (weight > 0.60 && abs(anchor[axis] - tap[axis]) <= 3.0) {
				vec2 candidate = abs(anchor[lateral] - pan[lateral]) < abs(tap[lateral] - pan[lateral])
						? anchor.xy : tap.xy;
				// A subpixel mismatch can put the center samples on
				// opposite sides of a sharp edge. Check its leading
				// shoulder only for a strong pair of matching vectors.
				bool valid = matchesPan(tile, candidate, 0.105, vec2(0.0));
				if (!valid && confidence < 0.60 && weight > 0.80
						&& abs(anchor[lateral] - tap[lateral]) <= 4.0 && abs(anchor[axis] - tap[axis]) <= 2.0)
					valid = matchesPan(tile, candidate, 0.055, vec2(stepTile) * 2.0);
				if (valid) {
					motion = candidate;
					confidence = 0.76 + 0.18 * weight;
					return;
				}
				if (i < 2) continue;
				break;
			}
			if (i == 2) lead = tap;
		}
	}
	// When the leading surface is occluded, use two agreeing samples
	// from the trailing side and check their trajectory in both frames.
	if (motion[axis] * direction < 14.0 || confidence < 0.65) {
		if (rear.z > 0.60 && rear[axis] * direction >= 24.0) {
			ivec2 other = tile - (radius - 1) * stepTile;
			vec3 tap = imageLoad(motionMap, other).rgb;
			tap.xy = round(255.0 * tap.xy) - 128.0;
			if (tap.z > 0.60 && abs(tap[axis] - rear[axis]) <= 3.0) {
				vec2 flow = abs(tap[lateral] - pan[lateral]) < abs(rear[lateral] - pan[lateral])
						? tap.xy : rear.xy;
				if (matchesPan(tile, flow, 0.12, vec2(0.0))) {
					motion = flow;
					confidence = 0.76 + 0.18 * min(rear.z, tap.z);
					return;
				}
			}
		}
	}
	if (!supported) {
		// Perspective can change the speed along the main axis even
		// when the background has no distinctive lateral detail.
		if (strength < 0.65 || u[axis] * pan[axis] <= 0.0 || abs(u[axis]) < 18.0
				|| abs(u[axis] - v[axis]) > 6.0)
			return;
		// Avoid averaging across different repeats of the same edge.
		pan = dot(u - v, u - v) <= 36.0 ? 0.5 * (u + v)
				: (abs(u[1 - axis] - pan[1 - axis]) < abs(v[1 - axis] - pan[1 - axis]) ? u : v);
	}

	if (matchesPan(tile, pan, min(0.085, still + 0.025), vec2(0.0))) {
		motion = pan;
		confidence = 0.76 + 0.18 * strength;
	}
}

float flowVote(vec3 tap, vec2 seed) {
	vec2 delta = tap.xy - seed;
	return tap.z * (1.0 - smoothstep(1.0, 9.0, dot(delta, delta)));
}

// Keep an observed velocity from the other side of a motion boundary.
// Averaging the two layers can project both samples off a thin edge.
vec3 alternateFlow(vec3 samples[8], vec4 local, vec2 motion, float confidence) {
	vec3 center = vec3(round(255.0 * local.xy) - 128.0, local.z);
	vec2 d = center.xy - motion;
	vec3 seed = confidence < 0.48 || dot(d, d) >= 6.25 ? center : vec3(0.0);
	for (int i = 0; i < 8; ++i) {
		vec3 tap = samples[i];
		vec2 delta = tap.xy - motion;
		if (tap.z > seed.z && (confidence < 0.48 || dot(delta, delta) >= 6.25))
			seed = tap;
	}
	if (seed.z < 0.40) return vec3(0.0);

	// One confident outlier cannot nominate itself. Diagonal neighbors
	// already carry their distance penalty from the initial resolution.
	float votes = flowVote(center, seed.xy);
	for (int i = 0; i < 8; ++i)
		votes += flowVote(samples[i], seed.xy);
	float backing = votes - seed.z;
	if (backing < 0.40) return vec3(0.0);
	return vec3(seed.xy, min(seed.z, backing));
}

float colorDistance(vec3 a, vec3 b) {
	return dot(abs(a - b), vec3(0.299, 0.587, 0.114));
}

// Track a point from each endpoint independently. The symmetric pair
// also tests what would actually be drawn at the intermediate position.
vec3 trajectoryError(vec2 uv, vec2 shift, vec3 early, vec3 late) {
	vec3 destination = textureLod(current, uv + shift, 0.0).rgb;
	vec3 origin = textureLod(previous, uv - shift, 0.0).rgb;
	vec3 a = textureLod(previous, uv - 0.5 * shift, 0.0).rgb;
	vec3 b = textureLod(current, uv + 0.5 * shift, 0.0).rgb;
	return vec3(colorDistance(early, destination), colorDistance(late, origin), colorDistance(a, b));
}

void resolveBoundary(ivec2 tile, vec3 proposal, inout vec2 motion, inout float confidence) {
	vec2 delta = motion - proposal.xy;
	bool same = dot(delta, delta) < 4.0;
	if (same && confidence >= 0.48) return;
	// A weak field can be confirmed against a stationary reference.
	bool stationary = same || confidence == 0.0;
	vec2 reference = stationary ? vec2(0.0) : motion;
	float quarter = 0.25 * float(pc.tileSize);
	vec2 center = vec2(tile * pc.tileSize) + 2.0 * quarter;
	vec2 size = vec2(textureSize(current, 0));
	vec2 reach = max(abs(proposal.xy), abs(reference)) + (quarter + 0.5);
	if (any(lessThan(min(center, size - center), reach))) return;

	vec2 pixel = 1.0 / size;
	vec3 gain = vec3(0.0);
	vec2 tracked = vec2(0.0);
	int wins = 0;
	// Each quadrant votes once, away from both motion search grids.
	// Bound every contribution so a single occlusion cannot decide a tile.
	for (int i = 0; i < 4; ++i) {
		vec2 offset = vec2((i & 1) == 0 ? -quarter : quarter, i < 2 ? -quarter : quarter);
		vec2 uv = (center + offset) * pixel;
		vec3 a = textureLod(previous, uv, 0.0).rgb;
		vec3 b = textureLod(current, uv, 0.0).rgb;
		float still = colorDistance(a, b);
		vec3 error = trajectoryError(uv, proposal.xy * pixel, a, b);
		vec3 prior = stationary ? vec3(still) : trajectoryError(uv, reference * pixel, a, b);
		vec3 improvement = clamp(prior - error, -0.10, 0.10);
		gain += improvement;
		tracked += clamp(vec2(still) - error.xy, -0.10, 0.10);
		if (error.z < 0.065 && improvement.x + improvement.y + improvement.z > 0.045)
			++wins;
		if (i == 2 && wins == 0) return;
	}
	// Allow one hidden endpoint if the midpoint improves. Keep a validated
	// pan when only one quadrant favors the other layer.
	if (wins < 2 || max(tracked.x, tracked.y) < 0.055 || min(gain.x, gain.y) < -0.025
			|| gain.z < 0.01 || gain.x + gain.y + gain.z < 0.085 + 0.07 * confidence)
		return;
	motion = proposal.xy;
	// Keep independent forward and backward agreement. A one-sided
	// gain suggests a partial occlusion.
	float both = smoothstep(0.0, 0.085, min(tracked.x, tracked.y));
	confidence = (0.64 + 0.26 * proposal.z) * mix(0.88, 1.0, both);
}

vec4 resolveTile(ivec2 tile, ivec2 grid) {
	const vec4 noMotion = vec4(128.0, 128.0, 0.0, 0.0) / 255.0;
	vec4 local = imageLoad(motionMap, tile);
	if (local.r == 0.0 || local.a < 0.005) return noMotion;

	// Check the whole neighborhood once per tile. A second seed lets a
	// coherent cluster recover a poor local match at a thin moving edge.
	const ivec2 offsets[8] = ivec2[8](ivec2(-1,0), ivec2(1,0), ivec2(0,-1), ivec2(0,1),
			ivec2(-1,-1), ivec2(-1,1), ivec2(1,-1), ivec2(1,1));
	vec3 samples[8];
	vec3 seed = vec3(0.0);
	for (int i = 0; i < 8; ++i) {
		ivec2 coord = tile + offsets[i];
		vec3 tap = vec3(0.0);
		if (all(greaterThanEqual(coord, ivec2(0))) && all(lessThan(coord, grid))) {
			tap = imageLoad(motionMap, coord).rgb;
			tap.xy = round(255.0 * tap.xy) - 128.0;
			if (i >= 4) tap.z *= 0.7071;
		}
		samples[i] = tap;
		if (tap.z > seed.z) seed = tap;
	}
	vec2 observed = round(255.0 * local.xy) - 128.0;
	vec2 motion = observed;
	vec3 nearLocal = vec3(0.0);
	vec3 nearSeed = vec3(0.0);
	for (int i = 0; i < 8; ++i) {
		vec3 tap = samples[i];
		vec2 d = tap.xy - motion;
		vec2 s = tap.xy - seed.xy;
		vec3 weighted = vec3(tap.xy, 1.0) * tap.z;
		nearLocal += weighted * (1.0 - smoothstep(1.0, 16.0, dot(d, d)));
		nearSeed += weighted * (1.0 - smoothstep(1.0, 16.0, dot(s, s)));
	}

	// Avoid borrowing across a silhouette when the central tile has a
	// well-supported match of its own. A lone neighbor cannot fill a hole.
	float own = local.z * smoothstep(0.15, 1.25, nearLocal.z);
	float borrowed = smoothstep(0.80, 2.2, nearSeed.z);
	float confidence;
	if (own >= 0.35 * borrowed) {
		// Sparse support can guide a small correction, but should not move
		// a high-contrast silhouette across an occlusion.
		confidence = own * mix(0.78, 1.0, smoothstep(1.5, 4.5, nearLocal.z));
		vec3 estimate = nearLocal + vec3(motion, 1.0) * (2.0 * local.z);
		motion = estimate.xy / max(estimate.z, 0.001);
	} else {
		confidence = 0.80 * borrowed;
		motion = nearSeed.xy / nearSeed.z;
	}
	// Fill holes only on changing tiles. Coarse flow backed by the camera
	// vote can bridge large gaps. Without consensus it gets lower trust and
	// must still pass both warped color and visibility checks per pixel.
	if (pc.limited == 0u && pc.tileSize <= 8) {
		vec3 pan = imageLoad(coarseMap, ivec2(0, imageSize(coarseMap).y - 1)).rgb;
		if (confidence < 0.64) {
			vec3 region = imageLoad(coarseMap, tile / 4).rgb;
			vec2 d = 255.0 * (region.xy - pan.xy);
			float agree = min(region.z, pan.z) * (1.0 - smoothstep(4.0, 36.0, dot(d,d)));
			float support = max(0.54 * region.z, 0.74 * agree);
			if (region.z < 0.16 && pan.z > 0.4) {
				region = pan;
				support = 0.42 * pan.z;
			}
			if (support > confidence) {
				motion = round(255.0 * region.xy) - 128.0;
				confidence = support;
			}
		}
		recoverPan(tile, grid, local.a, round(255.0 * pan.xy) - 128.0, motion, confidence);
		// Test the other layer on turns even when the local vector
		// looks convincing. Skip a settled camera translation.
		bool turning = pc.tileSize == 6 && local.a > 205.5 / 255.0;
		// A coherent minority can be a narrow moving object. Validate
		// the observed velocity against the camera before discarding it.
		vec2 gap = observed - motion;
		bool competing = pc.tileSize == 6 && local.z >= 0.48 && nearLocal.z >= 0.65
				&& dot(gap, gap) >= 9.0;
		if (local.a >= 0.034 && (competing || confidence < 0.56 || turning)) {
			vec3 proposal = competing ? vec3(observed, min(local.z, nearLocal.z))
					: alternateFlow(samples, local, motion, confidence);
			if (proposal.z > 0.0)
				resolveBoundary(tile, proposal, motion, confidence);
		}
	}

	// Premultiply before bilinear filtering. A zero-confidence tile adds
	// no displacement. Each component can span 63 pixels in Enhanced mode.
	float weight = round(confidence * 255.0) / 255.0;
	return vec4(128.0 + 2.0 * weight * motion, 255.0 * weight, 2.0 * weight * length(motion)) / 255.0;
}

void main() {
	ivec2 grid = imageSize(motionMap) / ivec2(1,2);
	if (gl_WorkGroupID.y != 0u) {
		ivec2 tile = ivec2(gl_GlobalInvocationID.xy) - ivec2(0,8);
		if (all(lessThan(tile, grid)))
			imageStore(motionMap, tile + ivec2(0, grid.y + 1), resolveTile(tile, grid));
		return;
	}
	if (gl_WorkGroupID.x != 0u) return;
	if (gl_LocalInvocationIndex == 0u) {
		changed = 0u;
		supported = 0u;
		rejected = 0u;
		covered = 0u;
		revealed = 0u;
		coveredMask = 0u;
		revealedMask = 0u;
		revealFit = 0u;
	}
	barrier();
	ivec2 tile = (ivec2(gl_LocalInvocationID.xy) * 2 + 1) * grid / 16;
	bool refine = pc.tileSize <= 8 && pc.limited == 0u;
	if (refine) {
		vec2 uv = (vec2(gl_LocalInvocationID.xy) + 0.5) / 8.0;
		float before = detail(previous, uv);
		float after = detail(current, uv);
		// A 4x4 mask prevents unrelated changes in opposite parts of
		// the image from confirming each other on consecutive frames.
		uint region = 1u << (gl_LocalInvocationID.x / 2u + 4u * (gl_LocalInvocationID.y / 2u));
		if (before > 0.07 && after < 0.02) {
			atomicAdd(covered, 1u);
			atomicOr(coveredMask, region);
		}
		if (after > 0.07 && before < 0.02) {
			atomicAdd(revealed, 1u);
			atomicOr(revealedMask, region);
		}
	}
	vec4 sampleData = imageLoad(motionMap, tile);
	if (sampleData.a > 0.025) {
		atomicAdd(changed, 1u);
		// A chance match on a repeating texture rarely agrees with two
		// adjacent patches. Coherent camera motion usually does.
		const ivec2 adjacent[4] = ivec2[4](ivec2(-1,0), ivec2(1,0), ivec2(0,-1), ivec2(0,1));
		int neighbors = 0;
		for (int i = 0; i < 4; ++i) {
			ivec2 coord = tile + adjacent[i];
			if (any(lessThan(coord, ivec2(0))) || any(greaterThanEqual(coord, grid))) continue;
			vec3 other = imageLoad(motionMap, coord).rgb;
			vec2 delta = 255.0 * (sampleData.xy - other.xy);
			if (other.z >= 0.25 && dot(delta, delta) <= 16.1) ++neighbors;
		}
		if (sampleData.b >= 0.25 && neighbors >= 2)
			atomicAdd(supported, 1u);
		else if (sampleData.a > 0.095 && sampleData.b < 0.25)
			atomicAdd(rejected, 1u);
	}
	barrier();
	if (refine && pc.tileSize == 6 && pc.hasMotion != 0u && revealed >= 12u + 2u * covered) {
		vec2 size = vec2(textureSize(current, 0));
		vec2 position = ((vec2(tile) + 0.5) * float(pc.tileSize) - 0.5 * size) / size.x;
		fitReveal(position, sampleData);
	}
	if (gl_LocalInvocationIndex == 0u) {
		// A fast pan can expose a lot of new scenery. Preserve it when
		// several independent parts of the frame still agree on motion.
		bool hold = (rejected >= 28u && supported < 6u) || (changed >= 24u && supported * 32u < changed);
		// Only this invocation owns the flag texel. The previous vote
		// is valid only while the same motion history is available.
		ivec2 flags = ivec2(0, grid.y);
		// R marks cuts. G encodes idle (0), fast pan (0.25),
		// reprojected reveal (0.75), or direct reveal (1).
		// BA preserves the 16 cover regions.
		uint mask = !hold && covered >= 12u + 2u * revealed ? coveredMask : 0u;
		bool cleared = false;
		if (!hold && pc.hasMotion != 0u && revealed >= 12u + 2u * covered) {
			uvec2 prior = uvec2(round(imageLoad(motionMap, flags).ba * 255.0));
			cleared = bitCount(revealedMask & (prior.x | (prior.y << 8u))) >= 3;
		}
		// Share one pan decision across the entire image. A reveal takes priority.
		float state = float(cleared);
		// Only use the projected surface with at least three votes of support.
		if (cleared && grid.x > 1 && (revealFit >> 24u) >= 12u) {
			imageStore(motionMap, ivec2(1, grid.y), refineReveal(revealFit));
			state = 0.75;
		}
		if (refine && !cleared) {
			vec2 pan = round(255.0 * imageLoad(coarseMap, ivec2(0, imageSize(coarseMap).y - 1)).xy) - 128.0;
			if (max(abs(pan.x), abs(pan.y)) >= 18.0) {
				state = 0.25;
				// Share the dominant direction in the otherwise unused flag row.
				if (grid.x > 1)
					imageStore(motionMap, ivec2(1, grid.y), vec4((pan + 128.0) / 255.0, 0.0, 0.0));
			}
		}
		imageStore(motionMap, flags, vec4(float(hold), state,
				vec2(mask & 255u, mask >> 8u) / 255.0));
	}
}
)glsl";

inline constexpr char interpolate[] = R"glsl(#version 450
layout(local_size_x=8, local_size_y=8) in;
layout(binding=0) uniform sampler2D current;
layout(binding=1) uniform sampler2D previous;
layout(binding=2) uniform sampler2D motionMap;
layout(binding=4, rgba8) writeonly uniform image2D midpoint;
layout(binding=6) uniform sampler2D sceneDepth;
layout(push_constant) uniform Params {
	int tileSize;
	int firstStep;
	float protection;
	int protectHud;
	layout(offset=32) uint hasDepth;
	uint hasMotion;
	uint limited;
	uint debugMode;
	layout(offset=48) uint hudRows[20];
} pc;

float difference(vec3 a, vec3 b) {
	return dot(abs(a - b), vec3(0.299, 0.587, 0.114));
}

float peak(vec3 delta) {
	vec3 d = abs(delta);
	return max(d.r, max(d.g, d.b));
}

float chromaSpan(vec3 color) {
	return max(color.r, max(color.g, color.b)) - min(color.r, min(color.g, color.b));
}

vec4 sampleField(vec2 tile, ivec2 grid) {
	// Clamp to the resolved rows, away from the raw vectors and cut flag.
	vec2 pos = clamp(tile, vec2(0.5), vec2(grid) - 0.5);
	pos.y += float(grid.y + 1);
	return textureLod(motionMap, pos / vec2(textureSize(motionMap, 0)), 0.0);
}

float support(vec4 field, vec2 motion) {
	// Compare premultiplied displacements so an empty tile cannot vote.
	vec2 delta = (field.xy * 255.0 - 128.0) * 0.5 - field.b * motion;
	return field.b * (1.0 - smoothstep(0.25, 4.0, dot(delta, delta)));
}

vec4 correctMotion(vec4 hold, vec3 estimate, float trust, float risk) {
	// Bound the largest channel change, including on saturated edges that
	// have very little luminance contrast. Leave coherent pans untouched.
	vec3 delta = (estimate - hold.rgb) * trust;
	float magnitude = peak(delta);
	float cap = mix(0.09, 0.04, pc.protection);
	return vec4(hold.rgb + delta * mix(1.0, cap / max(cap, magnitude), risk), hold.a);
}

// Confirm local foreground motion with the same color on both sides of the midpoint.
vec4 localContour(vec2 uv, vec2 pixel, vec3 target, float contrast, float reach) {
	vec2 axis = vec2(0.0, pixel.y * reach);
	vec3 minusSide = textureLod(previous, uv - axis, 0.0).rgb;
	vec3 plusSide = textureLod(previous, uv + axis, 0.0).rgb;
	bool useMinus = difference(minusSide, target) < difference(plusSide, target);
	vec3 nearColor = useMinus ? minusSide : plusSide;
	vec2 offset = useMinus ? axis : -axis;
	vec3 farColor = textureLod(current, uv + offset, 0.0).rgb;
	float error = max(difference(nearColor, farColor), difference(farColor, target));
	float weight = 1.0 - smoothstep(0.23, 0.62, error / contrast);
	// A stationary background can match on both sides of a narrow
	// silhouette. Verify that the proposed destination actually changed.
	vec3 prior = useMinus ? plusSide : minusSide;
	weight *= smoothstep(0.015, 0.065, difference(prior, farColor));
	if (pc.hasDepth != 0u) {
		float depth = texelFetch(sceneDepth, ivec2((uv + offset) / pixel), 0).r;
		float priorDepth = texelFetch(previous, ivec2((uv - offset) / pixel), 0).a;
		weight *= 1.0 - smoothstep(0.015, 0.045, abs(priorDepth - depth));
	}
	return vec4(0.5 * (nearColor + farColor), weight);
}

// The two source images can show background at the midpoint of a fast
// crossing. Require agreeing motion ahead of the edge and matching samples
// from both images before filling the gap.
bool crossingColor(vec2 pan, vec2 center, vec2 tile, ivec2 grid, vec2 size,
		vec3 before, vec3 after, out vec3 color) {
	int axis = abs(pan.x) > abs(pan.y) ? 0 : 1;
	vec2 stepTile = vec2(0.0);
	stepTile[axis] = sign(pan[axis]);
	stepTile *= 8.0 / float(pc.tileSize);
	vec2 endTile = tile + 4.0 * stepTile;
	if (endTile[axis] < 0.5 || endTile[axis] > float(grid[axis]) - 0.5) return false;

	vec4 lead = sampleField(tile + 3.0 * stepTile, grid);
	vec4 next = sampleField(endTile, grid);
	if (min(lead.b, next.b) <= 0.42) return false;
	vec2 flow = (255.0 * lead.xy - 128.0) * (0.5 / lead.b);
	float second = (255.0 * next[axis] - 128.0) * (0.5 / next.b);
	if (flow[axis] * sign(pan[axis]) <= 18.0 || abs(flow[axis] - second) >= 3.5) return false;

	vec2 delta = 0.5 * flow;
	vec2 margin = min(center, size - center) - abs(delta);
	if (min(margin.x, margin.y) < 0.5) return false;
	vec4 early = textureLod(previous, (center - delta) / size, 0.0);
	vec3 late = textureLod(current, (center + delta) / size, 0.0).rgb;
	float rise = dot(min(early.rgb, late) - max(before, after), vec3(0.299, 0.587, 0.114));
	if (rise <= 0.16 || difference(early.rgb, late) >= 0.085) return false;
	if (pc.hasDepth != 0u && abs(early.a - texelFetch(sceneDepth, ivec2(center + delta), 0).r) >= 0.025)
		return false;
	color = 0.5 * (early.rgb + late);
	return true;
}

// Near a silhouette, both tiles ahead can follow the occluder. Look
// along the edge for a visible section and check its motion against
// the two source images at this pixel before accepting the crossing.
bool sideCrossing(vec2 pan, vec2 center, vec2 tile, ivec2 grid, vec2 size, vec4 field,
		vec3 before, vec3 after, out vec3 color) {
	const vec3 luma = vec3(0.299, 0.587, 0.114);
	int axis = abs(pan.x) > abs(pan.y) ? 0 : 1;
	vec2 normal = vec2(0.0);
	normal[axis] = sign(pan[axis]);
	float local = (255.0 * field[axis] - 128.0) * 0.5 * normal[axis];
	if (field.b > 0.68 && abs(local - abs(pan[axis]) * field.b) < 4.0 * field.b)
		return false;

	bool departing = dot(before - after, luma) > 0.22;
	float scale = 1.0 / float(pc.tileSize);
	vec2 ahead = tile + (departing ? 32.0 : 16.0) * scale * normal;
	vec2 side = 40.0 * scale * normal.yx;
	vec4 left = sampleField(ahead - side, grid);
	vec4 right = sampleField(ahead + side, grid);
	// A clamped border tap is not an independent witness.
	int across = 1 - axis;
	if (ahead[across] - side[across] < 0.5 || ahead[across] - side[across] > float(grid[across]) - 0.5)
		left.b = 0.0;
	if (ahead[across] + side[across] < 0.5 || ahead[across] + side[across] > float(grid[across]) - 0.5)
		right.b = 0.0;
	bool useLeft = right.b < 0.48 || (left.b >= 0.48 && (left[axis] - right[axis]) * normal[axis] > 0.0);
	vec4 tap = useLeft ? left : right;
	if (tap.b < 0.48) return false;
	vec2 flow = (255.0 * tap.xy - 128.0) * (0.5 / tap.b);
	if (flow[axis] * normal[axis] < 18.0 || abs(flow[1 - axis]) > 0.70 * abs(flow[axis]))
		return false;
	vec2 anchor = ahead + (useLeft ? -side : side);
	vec2 check = anchor + 8.0 * scale * normal;
	if (any(lessThan(min(anchor, check), vec2(0.5)))
			|| any(greaterThan(max(anchor, check), vec2(grid) - 0.5))) return false;
	vec4 other = sampleField(check, grid);
	if (other.b < 0.42 || abs((other[axis] * 255.0 - 128.0) * 0.5 - flow[axis] * other.b) > 2.5 * other.b)
		return false;

	vec2 delta = 0.5 * flow;
	vec2 margin = min(center, size - center) - abs(delta);
	if (min(margin.x, margin.y) < 3.5) return false;
	vec4 early = textureLod(previous, (center - delta) / size, 0.0);
	vec3 late = textureLod(current, (center + delta) / size, 0.0).rgb;
	if (departing) {
		// Only replace an old outline with a background visible in
		// both images. Confirm the moving line below before doing so.
		if (difference(early.rgb, after) > 0.09) return false;
	} else if (dot(early.rgb - max(before, after), luma) < 0.17) {
		return false;
	}
	vec2 origin = departing ? center : center - delta;
	vec3 tip = departing ? before : early.rgb;
	vec2 shoulder = 3.0 * normal;
	vec3 a = textureLod(previous, (origin + shoulder) / size, 0.0).rgb;
	if (dot(tip - a, luma) < 0.16) return false;
	if (!departing && difference(early.rgb, late) < 0.12) {
		vec3 b = textureLod(current, (center + delta + shoulder) / size, 0.0).rgb;
		if (dot(late - b, luma) < 0.12) return false;
		if (pc.hasDepth != 0u && abs(early.a - texelFetch(sceneDepth, ivec2(center + delta), 0).r) >= 0.025)
			return false;
		color = 0.5 * (early.rgb + late);
		return true;
	}
	// The endpoint can land behind a foreground object. Require the
	// same edge profile to arrive intact just along the visible span.
	vec2 start = origin + (useLeft ? -28.0 : 28.0) * normal.yx;
	vec2 end = start + flow;
	if (any(lessThan(min(start, end), vec2(3.5))) || any(greaterThan(max(start, end), size - 3.5)))
		return false;
	vec4 source = textureLod(previous, start / size, 0.0);
	vec3 target = textureLod(current, end / size, 0.0).rgb;
	if (max(difference(tip, source.rgb), difference(tip, target)) > 0.105) return false;
	vec3 low = textureLod(previous, (start + shoulder) / size, 0.0).rgb;
	vec3 high = textureLod(current, (end + shoulder) / size, 0.0).rgb;
	if (dot(min(source.rgb, target) - max(low, high), luma) < 0.15) return false;
	if (pc.hasDepth != 0u) {
		float oldDepth = texelFetch(previous, ivec2(center), 0).a;
		float newDepth = texelFetch(sceneDepth, ivec2(center), 0).r;
		if (departing ? abs(early.a - newDepth) >= 0.025 : min(oldDepth, newDepth) > early.a + 0.025)
			return false;
		float depth = texelFetch(previous, ivec2(origin), 0).a;
		float arrival = texelFetch(sceneDepth, ivec2(end), 0).r;
		if (max(abs(depth - source.a), abs(depth - arrival)) >= 0.025) return false;
	}
	color = early.rgb;
	return true;
}

vec4 reconstruct(ivec2 p, ivec2 extent, vec4 hold, vec3 now, float still,
		vec4 flags, vec4 raw, inout bool pinned, inout float stroke) {
	float oldDepth = hold.a;
	if (pc.hasDepth != 0u) hold.a = 1.0;
	if (pinned) return hold;

	ivec2 grid = textureSize(motionMap, 0) / ivec2(1,2);
	vec2 center = vec2(p) + 0.5;
	vec2 tile = center / float(pc.tileSize);
	float threshold = mix(0.05, 0.16, pc.protection);
	bool refine = pc.limited == 0u && pc.tileSize <= 8;
	bool quality = refine && pc.tileSize == 6;
	// A diverging trajectory can mix two velocity layers. The marker
	// is valid only in the raw, unfiltered motion tile.
	bool turn = quality && raw.a > 205.5 / 255.0;
	float oldTint = chromaSpan(hold.rgb);
	float newTint = chromaSpan(now);
	float edgeTint = max(oldTint, newTint);
	vec4 field = sampleField(tile, grid);
	if (quality && !turn && raw.b > 0.60 && still > 0.060 && edgeTint > 0.105 && field.b > threshold) {
		vec2 local = round(raw.xy * 255.0) - 128.0;
		vec2 average = (field.xy * 255.0 - 128.0) * 0.5;
		vec2 drift = local * field.b - average;
		// A large direction disagreement is evidence against averaging
		// two motions. Favor the observed trajectory on a strong contour.
		if (dot(drift, drift) > 6.25
				&& dot(average, local) < dot(local, local) * field.b) {
			float evidence = smoothstep(0.60, 0.90, raw.b);
			field = mix(field, vec4(128.0 + 2.0 * raw.b * local,
					255.0 * raw.b, 2.0 * raw.b * length(local)) / 255.0, evidence);
		}
	}
	if (!refine && field.b <= threshold) return hold;
	if (pc.protectHud != 0) {
		ivec2 cell = min(p * ivec2(32,20) / extent, ivec2(31,19));
		bool sprite = (pc.hudRows[cell.y] & (1u << cell.x)) != 0u;
		if (sprite && (still < 0.10 || field.b < 0.75)) {
			pinned = true;
			return hold;
		}
	}

	// The cut pass marks regions where a broad obstruction is arriving.
	// A smooth new surface can win every match before it covers this pixel.
	if (refine && (flags.b > 0.0 || flags.a > 0.0)) {
		ivec2 cell = ivec2(vec2(p) * 4.0 / vec2(extent));
		ivec2 bits = ivec2(round(flags.ba * 255.0));
		if (((bits.x | (bits.y << 8)) & (1 << (cell.x + 4 * cell.y))) != 0) {
			vec2 uv = center / vec2(extent);
			vec2 stepUV = vec2(4.0, 3.0) / vec2(extent);
			float left = difference(now, textureLod(current, uv - stepUV, 0.0).rgb);
			float right = difference(now, textureLod(current, uv + stepUV, 0.0).rgb);
			if (max(left, right) < 0.016)
				return vec4(mix(hold.rgb, now, min(0.18, 0.060 / max(still, 0.001))), hold.a);
		}
	}

	// A fast obstruction can travel farther than the search radius.
	// Prefer the visible endpoint only on the smooth, covered surface.
	if (flags.g > 0.5) {
		vec2 uv = center / vec2(extent);
		vec2 stepUV = vec2(4.0, 3.0) / vec2(extent);
		float left = difference(hold.rgb, textureLod(previous, uv - stepUV, 0.0).rgb);
		float right = difference(hold.rgb, textureLod(previous, uv + stepUV, 0.0).rgb);
		if (max(left, right) < 0.016) {
			if (flags.g < 0.9 && grid.x > 1) {
				vec3 model = (texelFetch(motionMap, ivec2(1, grid.y), 0).rgb * 255.0 - 128.0) * 0.25;
				vec2 position = (center - 0.5 * vec2(extent)) / float(extent.x);
				vec2 flow = model.xy + position * model.z;
				// Near the focus of expansion, a foreground edge can move
				// independently within the camera vote tolerance. Avoid
				// pulling it backwards on such weak camera motion.
				float strength = smoothstep(4.0, 20.25, dot(flow, flow));
				vec2 source = center + 0.5 * strength * flow;
				if (all(greaterThanEqual(source, vec2(0.5))) && all(lessThanEqual(source, vec2(extent) - 0.5))) {
					// Exclude fixed glyphs from the newly exposed scenery.
					if (pc.protectHud != 0 && texelFetch(motionMap, ivec2(source / float(pc.tileSize)), 0).r == 0.0)
						return vec4(now, hold.a);
					// A depth break is evidence against camera-only motion.
					if (pc.hasDepth != 0u && abs(texelFetch(sceneDepth, p, 0).r
							- texelFetch(sceneDepth, ivec2(source), 0).r) > 0.025)
						return vec4(now, hold.a);
					// Preserve narrow lines when sampling subpixel displacements.
					vec2 phase = fract(source - 0.5);
					source += smoothstep(vec2(0.0), vec2(1.0), phase) - phase;
					return vec4(textureLod(current, source / vec2(extent), 0.0).rgb, hold.a);
				}
			}
			return vec4(now, hold.a);
		}
	}

	// When a slow object overlaps a fast pan, a background match may
	// span its entire width. Continue the previous layer for half a step
	// only at a material boundary with conflicting current motion.
	if (raw.a > 205.5 / 255.0 && raw.a < 1.0 && quality && flags.g <= 0.5
			&& still > 0.035 && edgeTint > 0.09 && chromaSpan(hold.rgb - now) > 0.035) {
		int code = int(round(255.0 * raw.a)) - 206;
		vec2 prior = vec2(code % 7 - 3, code / 7 - 3);
		vec2 source = center - 0.5 * prior;
		vec2 drift = (field.xy * 255.0 - 128.0) * 0.5 - prior * field.b;
		if ((field.b < 0.40 || dot(drift, drift) > 16.0)
				&& all(greaterThanEqual(source, vec2(0.5))) && all(lessThanEqual(source, vec2(extent) - 0.5))) {
			vec4 tracked = textureLod(previous, source / vec2(extent), 0.0);
			// Crossing a depth discontinuity invalidates the history sample.
			if (pc.hasDepth == 0u || abs(tracked.a - oldDepth) < 0.015) {
				float support = 1.0 - smoothstep(0.060, 0.180, difference(tracked.rgb, hold.rgb));
				return vec4(mix(hold.rgb, tracked.rgb, support), hold.a);
			}
		}
	}

	if (refine && flags.g > 0.0 && flags.g < 0.5 && grid.x > 1 && still > 0.002
			&& edgeTint < (still < 0.16 ? 0.115 : 0.17)) {
		vec2 pan = round(255.0 * texelFetch(motionMap, ivec2(1, grid.y), 0).xy) - 128.0;
		vec3 color;
		if (still < 0.11 && crossingColor(pan, center, tile, grid, vec2(extent), hold.rgb, now, color))
			return vec4(color, hold.a);
		if ((still < 0.16 || dot(hold.rgb - now, vec3(0.299, 0.587, 0.114)) > 0.22)
				&& sideCrossing(pan, center, tile, grid, vec2(extent), field, hold.rgb, now, color))
			return vec4(color, hold.a);
	}

	// When neither warp is reliable, ease small changes toward the
	// current image. Limit the change on high-contrast features so an
	// uncertain match cannot leave a strong second outline.
	vec4 fallback = hold;
	float visible = 0.0;
	float split = 0.0;
	float separation = 0.0;
	float silhouette = 0.0;
	if (refine) {
		float cap = mix(0.090, 0.040, pc.protection);
		// A small advance avoids a hold followed by a jump. Limit the
		// change on saturated contours to avoid a second silhouette.
		float saturation = smoothstep(0.060, 0.135, oldTint);
		float movement = (pc.tileSize == 6 ? smoothstep(0.025, 0.125, still)
				: smoothstep(0.095, 0.245, still)) * (1.0 - saturation);
		float ceiling = mix(cap, 0.094, movement);
		float base = mix(0.257, 0.128, smoothstep(0.016, 0.080, still));
		float blendLimit = mix(base, 0.199, movement);
		// Follow a gentle luminance ramp in a changing patch. Keep
		// the contour cap for sharp edges and changes of direction.
		if (quality && !turn && still < 0.085) {
			float ramp = smoothstep(0.012, 0.050, raw.a)
					* (1.0 - smoothstep(0.025, 0.085, still));
			blendLimit = mix(blendLimit, 0.42, ramp * (1.0 - smoothstep(0.09, 0.16, edgeTint)));
		}
		if (pc.tileSize == 6) {
			// Cap the correction on high-contrast background edges.
			float sweep = smoothstep(0.17, 0.42, still) * movement;
			ceiling += 0.070 * sweep;
			blendLimit += 0.038 * sweep;
		}
		float amount = min(blendLimit, ceiling / max(still, 0.001));
		if (quality && edgeTint > 0.095) {
			// A second pose can leak through the fallback even after
			// rejecting its motion. Distinguish a new surface spanning
			// the tile from the gradual arrival of a moving edge.
			visible = smoothstep(0.16, 0.24, min(peak(hold.rgb), peak(now)));
			split = visible * smoothstep(0.090, 0.165, edgeTint)
					* smoothstep(0.04, 0.11, chromaSpan(hold.rgb - now));
			// Keep the boundary evidence for the final composited color.
			float departure = smoothstep(0.080, 0.140, oldTint)
					* smoothstep(0.018, 0.070, oldTint - newTint);
			separation = max(smoothstep(0.020, 0.090, still) * split, departure);
			// On an abrupt change of direction, the tile's alpha holds
			// the turn flag. Keep the veto but allow local edge evidence.
			float span = turn ? 1.0 : smoothstep(0.23, 0.70, raw.a / max(still, 0.085));
			// Shading can reduce luminance contrast along a moving edge.
			// Keep the color separation test on the darker side as well.
			float incoming = visible * smoothstep(0.095, 0.150, newTint)
					* smoothstep(0.028, 0.080, newTint - oldTint);
			silhouette = incoming * span * smoothstep(0.055, 0.150, still);
			float allowance = mix(0.125, 0.050, smoothstep(0.085, 0.245, still));
			amount = mix(amount, min(amount, allowance), silhouette);
		}
		fallback.rgb = mix(hold.rgb, now, amount);
	}
	if (field.b <= threshold) return fallback;

	float invWeight = 0.5 / field.b;
	vec2 motion = (field.xy * 255.0 - 128.0) * invWeight;
	// Opposing motion can cancel when filtered, even at high confidence.
	// Compare the filtered speeds with the length of the filtered vector.
	float speed = length(motion);
	float conflict = field.a * 255.0 * invWeight - speed;
	float consistency = 1.0 - smoothstep(0.55, 2.5, conflict);
	float trust = smoothstep(threshold, refine ? 0.58 : 0.62, field.b) * consistency;
	// At a tile boundary the vectors can disagree even when the
	// departing edge and the newly exposed color are both traceable.
	if (trust < 0.01 && !(refine && field.b > 0.30 && speed > 3.0 && still > 0.06))
		return fallback;

	vec2 size = vec2(extent);
	vec2 pixel = 1.0 / size;
	vec2 offset = 0.5 * motion;
	float risk = smoothstep(3.0, 9.0, speed);
	float continuity = 0.0;
	if (risk > 0.0 && field.b > 0.60 && pc.limited == 0u) {
		// A locally convincing match can cross a silhouette. For fast,
		// high-contrast corrections check both sides of the trajectory.
		vec2 span = motion * min(0.5 / float(pc.tileSize), 2.0 / speed);
		float behind = support(sampleField(tile - span, grid), motion);
		float ahead = support(sampleField(tile + span, grid), motion);
		float supportBoth = min(behind, ahead);
		risk *= 1.0 - smoothstep(0.60, 0.88, field.b) * smoothstep(0.28, 0.75, supportBoth);
		if (refine)
			continuity = smoothstep(6.0, 14.0, speed) * smoothstep(0.08, 0.50, supportBoth);
	}
	if (any(lessThan(center - abs(offset), vec2(0.5))) ||
			any(greaterThan(center + abs(offset), size - 0.5))) {
		// At a panning boundary only one of the two samples may exist.
		// Follow the reliable trajectory on the visible side without
		// stretching the opposite image's clamped outer pixel.
		vec2 lo = vec2(0.5), hi = size - 0.5;
		vec2 a = center - offset, b = center + offset;
		bool prevVisible = all(equal(a, clamp(a, lo, hi)));
		bool nextVisible = all(equal(b, clamp(b, lo, hi)));
		if (prevVisible == nextVisible || trust < 0.75) return hold;
		vec3 visible = prevVisible ? textureLod(previous, a * pixel, 0.0).rgb
				: textureLod(current, b * pixel, 0.0).rgb;
		return correctMotion(hold, visible, trust, risk);
	}
	// A coherent displacement can blur a one-pixel edge twice.
	// Use the same fractional phase on both sides of the midpoint.
	if (quality) {
		vec2 phase = fract(offset);
		float stable = smoothstep(0.60, 0.95, trust) * (1.0 - risk);
		// Avoid snapping a weak transition back to the previous
		// texel when its displacement is only a fraction of a pixel.
		stable *= smoothstep(0.025, 0.16, still);
		offset += (smoothstep(vec2(0.0), vec2(1.0), phase) - phase) * (0.42 * stable);
	}
	vec4 warped = textureLod(previous, (center - offset) * pixel, 0.0);
	vec3 a = warped.rgb;
	vec3 b = textureLod(current, (center + offset) * pixel, 0.0).rgb;
	// Strongly disputed tiles can mix two independent surfaces.
	// A pan can also carry a narrow ridge entirely across this pixel.
	bool panEdge = flags.g > 0.0 && flags.g < 0.5 && continuity < 0.96
			&& edgeTint < 0.12 && (speed > 8.0 || still > 0.10);
	bool disputed = still > 0.035 && (consistency < 0.80 || difference(a, b) > 0.075) && edgeTint < 0.105;
	if (refine && (panEdge || disputed)) {
		vec4 pan;
		if (panEdge) {
			float span = 24.0 / float(pc.tileSize);
			vec2 side = abs(motion.x) < abs(motion.y) ? vec2(span, 0) : vec2(0, span);
			vec4 left = sampleField(tile - side, grid);
			vec4 right = sampleField(tile + side, grid);
			pan = left.a > right.a ? left : right;
		} else {
			pan = texelFetch(motionMap, ivec2(tile) + ivec2(0, grid.y + 1), 0);
		}
		if (pan.b > 0.40 && (!panEdge || pan.a > 0.11)) {
			vec2 flow = (pan.xy * 255.0 - 128.0) * (0.5 / pan.b);
			vec2 reach = 0.5 * abs(flow);
			if (all(greaterThanEqual(center - reach, vec2(0.5))) &&
					all(lessThanEqual(center + reach, size - 0.5))) {
				vec4 early = textureLod(previous, (center - 0.5 * flow) * pixel, 0.0);
				vec3 late = textureLod(current, (center + 0.5 * flow) * pixel, 0.0).rgb;
				float error = difference(early.rgb, late);
				float crossing = dot(min(early.rgb, late) - max(now, hold.rgb), vec3(0.299, 0.587, 0.114));
				bool ridge = crossing > 0.15 && error < min(0.14, difference(a, b) + 0.075);
				float match = max(difference(late, now), error);
				bool recovered = match < min(0.070, 0.32 * still) && error + 0.025 < difference(a, b);
				if (ridge || recovered) {
					motion = flow;
					offset = 0.5 * flow;
					speed = length(flow);
					field = pan;
					warped = early;
					a = early.rgb;
					b = late;
					consistency = max(consistency, 0.85);
					continuity = max(continuity, 0.85);
					trust = max(trust, 0.85);
					risk *= 0.15;
				}
			}
		}
	}
	// Allow modest sampling error on coherent motion even where the two
	// unwarped pixels happen to agree on a repeating texture.
	float residual = difference(a, b);
	float limit = mix(0.22, 0.08, pc.protection);
	limit = min(limit, mix(still + 0.012, limit, trust));
	float agreement = 1.0 - smoothstep(0.22 * limit, 1.35 * limit, residual);
	// Even a fast displacement is safe when the unwarped pixels change
	// and both independent samples land on the same color.
	float evidence = smoothstep(0.025, 0.14, still - residual) * (1.0 - smoothstep(0.01, 0.06, residual));
	risk *= 1.0 - evidence * smoothstep(0.30, 0.68, field.b);
	vec3 estimate = (a + b) * 0.5;

	// A thin foreground feature can disappear if both motion samples
	// land on the background. Check whether the previous surface can be
	// found at its predicted location in the current image.
	float change = difference(estimate, hold.rgb);
	float remaining = difference(estimate, now);
	float replacement = smoothstep(0.045, 0.14, change)
			* (1.0 - smoothstep(0.045, 0.145, remaining));
	// A high-contrast object can be narrower than its displacement,
	// with different background colors on either side of it.
	replacement = max(replacement, smoothstep(0.16, 0.32, change));
	// Similar endpoints can be a foreground surface that barely moved.
	// Check its predicted landing even when both warps agree on a
	// moderately different background.
	if (refine)
		replacement = max(replacement, smoothstep(0.085, 0.19, change - still));
	float fastMotion = smoothstep(8.0, 18.0, speed);
	float occlusion = 0.0;
	if (refine && replacement > 0.0) {
		vec2 landing = center + motion;
		float mismatch = difference(hold.rgb, textureLod(current, landing * pixel, 0.0).rgb);
		// A small error on a high-contrast moving edge can mimic a
		// disocclusion. Search up to 1.25 pixels along the trajectory.
		vec2 tolerance = offset * (2.5 / max(speed, 2.5));
		// A lower error cannot affect any weight below the first
		// threshold. Only search the shoulders for uncertain matches.
		if (mismatch > 0.012) {
			mismatch = min(mismatch, difference(hold.rgb,
					textureLod(current, (landing - tolerance) * pixel, 0.0).rgb));
			mismatch = min(mismatch, difference(hold.rgb,
					textureLod(current, (landing + tolerance) * pixel, 0.0).rgb));
		}
		// Fade the extra protection in continuously at the boundary
		// between different foreground and background colors.
		float crossing = smoothstep(0.035, 0.12, change - still) * smoothstep(0.0, 0.10, replacement);
		occlusion = max(replacement, crossing) * smoothstep(0.055, 0.165, mismatch);
		if (all(greaterThanEqual(landing, vec2(0.5)))
				&& all(lessThanEqual(landing, size - 0.5))) {
			// When both warps land on a duller surface, a match with
			// the background can punch a hole in the foreground.
			float chroma = oldTint;
			float chromaLoss = smoothstep(0.09, 0.17, chroma)
					* smoothstep(0.015, 0.075, chroma - chromaSpan(estimate))
					* smoothstep(0.035, 0.095, change);
			float persistent = 1.0 - smoothstep(0.025, 0.095, chromaSpan(hold.rgb - now));
			float verified = (1.0 - smoothstep(0.012, 0.070, mismatch))
					* mix(1.0, continuity, smoothstep(6.0, 14.0, speed));
			float foreground = chromaLoss * max(persistent, 1.0 - verified);
			float anchor = smoothstep(0.087, 0.130, chroma) * smoothstep(0.030, 0.10, chroma - chromaSpan(estimate));
			foreground = max(foreground, anchor * (1.0 - verified));
			float reveal = smoothstep(0.015, 0.08, change - remaining)
					* (1.0 - smoothstep(0.015, 0.055, max(residual, mismatch)))
					* smoothstep(0.12, 0.4, field.b);
			// A strong edge tolerates more absolute sampling error. Only
			// override conflicting vectors when both warps match the new
			// surface and the old edge is visible at its destination.
			float contrast = clamp(still, 0.10, 0.45);
			// Look past the center of a fast edge if the first search
			// narrowly misses its arrival in the other endpoint.
			if (mismatch > 0.055 && change > 0.15 && max(residual, remaining) < 0.11 && speed > 14.0) {
				vec2 wide = 3.0 * tolerance;
				mismatch = min(mismatch, difference(hold.rgb, textureLod(current, (landing - wide) * pixel, 0.0).rgb));
				mismatch = min(mismatch, difference(hold.rgb, textureLod(current, (landing + wide) * pixel, 0.0).rgb));
			}
			float error = max(mismatch, max(residual, 0.60 * remaining));
			float tracked = (1.0 - smoothstep(0.16 * contrast, 0.39 * contrast, error))
					* smoothstep(0.035, 0.12, still) * smoothstep(0.19, 0.48, field.b);
			// Keep a strong edge in motion if both warps agree on the
			// visible background even when the landing probe misses it.
			float exposedError = max(residual, remaining);
			float uncovered = (1.0 - smoothstep(0.20 * contrast, 0.46 * contrast, exposedError))
					* smoothstep(0.073, 0.218, change - remaining)
					* smoothstep(0.12, 0.35, field.b) * fastMotion;
			// Tolerate more tint on a bright edge crossing a dark surface.
			// A smaller contrast change can be part of the foreground.
			float edgeChroma = chroma * (1.0 - 0.28 * smoothstep(0.32, 0.55, still));
			tracked = max(tracked, uncovered * (1.0 - smoothstep(0.07, 0.13, edgeChroma)));
			trust = max(trust, max(consistency * reveal, tracked));
			occlusion = max(foreground, occlusion * (1.0 - tracked));
			agreement = max(agreement, tracked);
			risk *= 1.0 - max(reveal, tracked);
		}
	}
	// When the center lies on a moving line, neither stationary sample
	// need show it. Confirm both sides before letting the line through.
	if (refine && min(change, remaining) > 0.085 && residual < 0.105 && speed > 1.0) {
		float crossing = smoothstep(0.085, 0.190, min(change, remaining) - still * 0.35)
				* (1.0 - smoothstep(0.018, 0.105, residual))
				* smoothstep(0.36, 0.75, field.b) * consistency;
		crossing *= 1.0 - smoothstep(0.08, 0.16, min(oldTint, newTint));
		risk *= 1.0 - crossing;
		occlusion *= 1.0 - crossing;
		agreement = max(agreement, crossing);
		trust = max(trust, crossing);
	}
	// During coherent motion a narrow edge can cross the pixel
	// between both real frames. Sampling on slightly different sides
	// of it should not pull the estimate back to the old location.
	// Visibility starts above six pixels. A recovered boundary can
	// still carry continuity below that speed.
	if (refine && consistency > 0.0 && (continuity > 0.0 || speed > 6.0)) {
		float transport = continuity * (1.0 - smoothstep(0.18, 0.45, residual));
		// Strong agreement at a surface newly uncovered by the pan
		// can remove an outline even at an ambiguous tile boundary.
		float exposed = smoothstep(0.04, 0.14, change - remaining)
				* (1.0 - smoothstep(0.015, 0.055, max(residual, remaining)));
		float crossing = smoothstep(0.04, 0.16, min(change, remaining))
				* (1.0 - smoothstep(0.025, 0.12, residual));
		float visible = max(crossing, exposed) * smoothstep(0.30, 0.70, field.b)
				* smoothstep(6.0, 14.0, speed);
		// Both motion samples can cross a bright narrow feature between
		// darker endpoints. Allow subpixel differences across that edge.
		if (speed > 12.0 && field.b > 0.40 && residual < 0.32) {
			vec3 excess = min(a, b) - max(hold.rgb, now);
			float ridge = dot(excess, vec3(0.299, 0.587, 0.114));
			float through = smoothstep(0.105, 0.235, ridge)
					* (1.0 - smoothstep(0.13, 0.32, residual))
					* smoothstep(0.40, 0.72, field.b) * smoothstep(12.0, 24.0, speed);
			through *= consistency * (1.0 - smoothstep(0.55, 0.95, occlusion));
			occlusion *= 1.0 - through;
			visible = max(visible, through);
		}
		// Two background samples can agree through a foreground object.
		// Preserve the veto when the old surface cannot be found at its
		// destination, even if the surrounding camera motion is coherent.
		transport = max(transport, visible) * consistency * (1.0 - smoothstep(0.45, 0.90, occlusion));
		trust = max(trust, transport);
		agreement = max(agreement, transport);
		risk *= 1.0 - transport;
		occlusion *= 1.0 - transport;
	}
	if (refine) {
		// Outside the endpoint range, the two color distances sum to
		// more than the endpoint gap. Require a stronger match for
		// these crossings and for a jump straight to the new surface.
		float excess = smoothstep(0.060, 0.250, change + remaining - still);
		if (quality) {
			// Both stationary samples can miss a thin line crossing
			// between them. Avoid suppressing that line twice when the
			// shifted samples agree and the endpoints are near-neutral.
			float contourRisk = smoothstep(0.035, 0.12, max(max(still, edgeTint), residual));
			excess *= mix(0.30, 1.0 + 0.62 * (1.0 - continuity), contourRisk);
			// A fine stroke can cross between two flat endpoints.
			// Both shifted samples must show the same contrast polarity.
			if (speed > 1.0 && excess > 0.0 && residual < 0.065 && trust > 0.55) {
				const vec3 luma = vec3(0.299, 0.587, 0.114);
				float before = dot(hold.rgb, luma);
				float after = dot(now, luma);
				float x = dot(a, luma), y = dot(b, luma);
				float light = min(x, y) - max(before, after);
				float dark = min(before, after) - max(x, y);
				stroke = smoothstep(0.025, 0.100, max(light, dark))
						* (1.0 - smoothstep(0.016, 0.065, residual))
						* smoothstep(0.55, 0.90, trust) * (1.0 - risk);
				// A thin crossing needs both local evidence and a
				// direction supported by nearby motion.
				stroke *= mix(0.35, 1.0, max(continuity, consistency * field.b));
				excess *= 1.0 - 0.50 * stroke;
			}
		}
		float lead = smoothstep(0.050, 0.160, change - remaining);
		float supported = max(continuity, consistency * smoothstep(0.42, 0.80, field.b));
		float uncertain = max(1.0 - supported, smoothstep(0.020, 0.120, residual));
		// A smooth background can agree across a disappearing contour.
		// Leave some of the outgoing color at an uncertain boundary.
		float edge = 1.0 - smoothstep(0.35, 0.95, continuity);
		agreement *= 1.0 - max(0.31 * excess * uncertain, lead * max(0.24 * uncertain, 0.12 * max(0.50, edge)));
		// On a moving texture both half-step samples can already agree
		// on the exposed surface. Use their color to break a weak hold,
		// while preserving the outgoing and incoming foreground edges.
		if (pc.tileSize == 6 && still > 0.035) {
			float aligned = 1.0 - smoothstep(0.04, 0.17, max(residual, remaining));
			float advance = lead * aligned * (1.0 - smoothstep(0.09, 0.17, edgeTint));
			// Only compensate for missing support in the ordinary estimate.
			float slack = 1.0 - smoothstep(0.35, 0.80, trust * agreement);
			float clear = advance * (1.0 - silhouette);
			fallback.rgb = mix(fallback.rgb, estimate, 0.90 * clear * slack);
			// Limit the relaxation to neutral surfaces where both motion
			// samples agree with the revealed pixel.
			occlusion *= 1.0 - 0.74 * clear * (1.0 - smoothstep(0.040, 0.090, edgeTint));
		}
		float arrivingTint = chromaSpan(b);
		float arrival = min(arrivingTint, newTint) - oldTint;
		float pairedChroma = min(oldTint, newTint);
		// Only recover a partly covered edge when both motion samples
		// support its arrival. A single bright endpoint can lead the pose.
		if (arrival > 0.02 && speed < 18.0 && residual < 0.35 && consistency > 0.0) {
			float incoming = smoothstep(0.02, 0.065, arrival)
					* smoothstep(0.015, 0.050, difference(hold.rgb, b) - residual)
					* (1.0 - smoothstep(0.21, 0.35, residual))
					* (1.0 - smoothstep(0.04, 0.15, difference(now, b)))
					* (1.0 - smoothstep(5.0, 18.0, speed)) * consistency * smoothstep(0.16, 0.44, field.b);
			estimate = mix(estimate, b, incoming);
			change = difference(estimate, hold.rgb);
			trust = max(trust, incoming);
			agreement = max(agreement, incoming);
			occlusion *= 1.0 - incoming;
		}
		// Both half steps can agree on the new surface even on a tile
		// straddling two poses. A lone sample from the next pose is
		// insufficient, especially when the motion changes direction.
		if (quality && !turn && speed > 1.0 && residual < 0.055 && field.b > 0.55 && arrival > 0.035) {
			float error = max(residual, max(difference(a, now), difference(b, now)));
			float gain = min(chromaSpan(a) - oldTint, arrival);
			float match = smoothstep(0.035, 0.085, gain)
					* (1.0 - smoothstep(0.018, 0.055, error))
					* smoothstep(0.55, 0.85, field.b) * consistency;
			estimate = mix(estimate, 0.5 * (a + b), match);
			change = difference(estimate, hold.rgb);
			trust = max(trust, match);
			agreement = max(agreement, match);
			risk *= 1.0 - match;
			occlusion *= 1.0 - match;
		}
		// A displacement wider than a narrow contour can match the
		// exposed background on both sides. Limit abrupt losses of
		// color when that match spans multiple tiles or is uncertain.
		if (quality && edgeTint > 0.095) {
			float divergence = turn ? visible : 0.0;
			float ambiguity = max(max(uncertain, fastMotion), divergence);
			float departure = smoothstep(0.095, 0.175, oldTint)
					* smoothstep(0.018, 0.080, oldTint - chromaSpan(estimate));
			float arrivalEdge = smoothstep(0.025, 0.095, newTint - oldTint);
			float advance = smoothstep(0.095, 0.175, newTint) * arrivalEdge * lead;
			float loss = smoothstep(0.085, 0.155, oldTint)
					* smoothstep(0.005, 0.055, oldTint - chromaSpan(estimate));
			float keep = max(mix(departure, loss, visible), (0.80 + 0.10 * visible) * advance);
			float shifted = split * max(float(turn), fastMotion * (1.0 - continuity));
			occlusion = max(occlusion, max(keep * ambiguity, shifted * arrivalEdge));
			agreement *= 1.0 - 0.62 * shifted;
			if (separation > 0.0 && ambiguity < 1.0) {
				float resolved = (1.0 - smoothstep(0.020, 0.065, max(residual, remaining)))
						* smoothstep(0.35, 0.80, field.b) * consistency;
				separation *= 1.0 - resolved * (1.0 - ambiguity);
			}
			// When the arriving surface covers only one endpoint, the
			// fallback can print its outline even after rejecting the warp.
			// Transport the background from either half step that still
			// shows it. A matching pair can carry more texture contrast.
			if (silhouette > 0.0 && speed > 1.0) {
				// Penalize tint changes more than shading variations on
				// the same material. An unsupported arrival can follow
				// camera motion even on a coherent background tile.
				float early = difference(a, hold.rgb) + chromaSpan(a - hold.rgb);
				float late = difference(b, hold.rgb) + chromaSpan(b - hold.rgb);
				float tolerance = clamp(0.50 * (still + newTint - oldTint), 0.060, 0.165);
				float paired = 1.0 - smoothstep(0.014, 0.065, residual);
				float background = 1.0 - smoothstep(0.40 * tolerance, tolerance, min(early, late));
				float moving = smoothstep(1.0, 3.0, speed) * smoothstep(0.12, 0.24, field.b);
				float weight = silhouette * moving * background;
				vec3 surface = mix(early < late ? a : b, 0.5 * (a + b), paired);
				fallback.rgb = mix(fallback.rgb, surface, weight);
				// Discard the unmatched side without weakening a supported
				// crossing or pulling the result back to the old pixel.
				float isolated = weight * (1.0 - paired) * smoothstep(0.04, 0.12, abs(early - late));
				estimate = mix(estimate, surface, isolated);
				change = difference(estimate, hold.rgb);
				occlusion *= 1.0 - weight;
				risk *= 1.0 - weight;
			}
		}
		// A reliable local crossing can recover a slower contour even
		// when the tile follows the background on both sides of it.
		if (newTint - oldTint > 0.035 && still > 0.052 && newTint > 0.078
				&& newTint < 0.45 * max(now.r, max(now.g, now.b))
				&& (change < 0.75 * still || residual > 0.08) && (!turn || (still > 0.38 && newTint < 0.15))
				&& all(greaterThanEqual(min(center, size - center), vec2(quality ? 4.0 : 3.0)))) {
			// Widen a single search across high-contrast, low-chroma edges.
			float reach = quality && newTint < 0.17
					? 2.5 + 0.75 * smoothstep(0.38, 0.53, still) : 2.5;
			vec4 contour = localContour(center * pixel, pixel, now, still, reach);
			float weight = contour.a * smoothstep(0.035, 0.085, newTint - oldTint)
					* smoothstep(0.02, 0.065, chromaSpan(contour.rgb) - oldTint);
			weight *= smoothstep(0.12, 0.34, field.b);
			estimate = mix(estimate, contour.rgb, weight);
			change = difference(estimate, hold.rgb);
			agreement = max(agreement, weight);
			trust = max(trust, weight);
			risk *= 1.0 - weight;
			occlusion *= 1.0 - weight;
		}
		if (pairedChroma > 0.065) {
			float earlierTint = chromaSpan(a);
			float tintDelta = chromaSpan(hold.rgb - now);
			// A pan can track the background through a foreground edge.
			// Preserve matching endpoint colors that both warps lose.
			float lost = pairedChroma - max(earlierTint, arrivingTint);
			float retained = smoothstep(0.07, 0.105, pairedChroma) * smoothstep(0.01, 0.04, lost)
					* (1.0 - smoothstep(0.03, 0.115, tintDelta));
			agreement *= 1.0 - retained;
			// Shading can change across a foreground edge. Compare each
			// warp with its own endpoint so the darker side cannot mask
			// the loss of tint on the brighter side.
			float previousLoss = oldTint - earlierTint;
			float currentLoss = newTint - arrivingTint;
			float sharedTint = smoothstep(0.065, 0.11, pairedChroma)
					* (1.0 - smoothstep(0.04, 0.10, tintDelta));
			float fading = smoothstep(0.005, 0.035, min(previousLoss, currentLoss + 0.015));
			agreement *= 1.0 - sharedTint * fading * smoothstep(0.10, 0.24, change);
		}
	}
	agreement *= 1.0 - occlusion;
	// When a candidate crosses a silhouette, suppress that warp without
	// freezing the previous pixel on a newly exposed moving surface.
	if (refine) {
		float tint = min(oldTint, newTint);
		float matched = 1.0 - smoothstep(0.025, 0.085, chromaSpan(hold.rgb - now));
		float retained = max(smoothstep(0.06, 0.14, tint) * matched,
				0.65 * smoothstep(0.07, 0.14, oldTint));
		occlusion *= max(0.62 * retained, 1.0 - smoothstep(0.038, 0.15, still));
	}
	if (pc.hasDepth != 0u && pc.limited == 0u) {
		// Larger depth is nearer. When the two samples straddle an edge,
		// the background may be newly exposed or already visible at this
		// pixel in both real images. Never cross a stable foreground.
		float z = texelFetch(sceneDepth, ivec2(center + offset), 0).r;
		float dz = warped.a - z;
		float edge = smoothstep(0.015, 0.045, abs(dz));
		float nearest = max(warped.a, z);
		if (quality && edge == 0.0 && oldDepth > nearest + 0.008) {
			float currentDepth = texelFetch(sceneDepth, p, 0).r;
			float foreground = min(oldDepth, currentDepth) - nearest;
			float preserve = smoothstep(0.008, 0.030, foreground);
			if (preserve == 1.0) {
				pinned = true;
				return hold;
			}
			agreement *= 1.0 - preserve;
			fallback.rgb = mix(fallback.rgb, hold.rgb, preserve);
		}
		if (edge > 0.0) {
			fallback.rgb = mix(fallback.rgb, hold.rgb, edge);
			float newDepth = texelFetch(sceneDepth, p, 0).r;
			float background = min(warped.a, z);
			float gap = max(abs(oldDepth - background), abs(newDepth - background));
			float clear = 1.0 - smoothstep(0.008, 0.025, gap);
			float exposed = smoothstep(0.012, 0.045, (oldDepth - newDepth) * sign(dz));
			float visible = max(clear, 0.8 * exposed) * smoothstep(0.60, 0.95, field.b);
			estimate = mix(estimate, dz > 0.0 ? b : a, edge);
			agreement = mix(agreement, visible, edge);
			risk = max(risk, edge * (1.0 - visible));
		}
	}
	trust *= agreement;
	stroke *= trust;
	if (!refine && pc.protectHud != 0)
		trust *= max(smoothstep(0.003, 0.016, still), smoothstep(0.45, 0.85, field.b));

	vec4 result = correctMotion(hold, estimate, trust, risk);
	result.rgb += (fallback.rgb - hold.rgb) * (1.0 - trust) * (1.0 - occlusion);
	// A weak second pose can tint the outline of the first. Preserve
	// small luminance changes so a moving gradient does not pause
	// for a frame. Strong displacement and supported strokes pass through.
	if (separation > 0.0) {
		const vec3 luma = vec3(0.299, 0.587, 0.114);
		vec3 delta = result.rgb - hold.rgb;
		float partial = 1.0 - smoothstep(0.050, 0.165, dot(abs(delta), luma));
		float shift = clamp(dot(delta, luma), -0.024, 0.024);
		vec3 surface = clamp(hold.rgb + shift, 0.0, 1.0);
		result.rgb = mix(result.rgb, surface, 0.92 * separation * partial * (1.0 - stroke));
	}
	return result;
}

vec4 diagnostic(ivec2 p, vec3 result) {
	if (pc.debugMode <= 3u) {
		ivec2 grid = textureSize(motionMap, 0) / ivec2(1,2);
		vec4 field = sampleField((vec2(p) + 0.5) / float(pc.tileSize), grid);
		if (texelFetch(motionMap, ivec2(0, grid.y), 0).r > 0.5) field.b = 0.0;
		if (pc.debugMode == 3u) return vec4(vec3(field.b), 1.0);
		if (field.b < 0.01) return vec4(0.5, 0.5, 0.5, 1.0);
		vec2 v = (255.0 * field.xy - 128.0) * (0.5 / field.b);
		return vec4(0.5 + v / 128.0, field.b, 1.0);
	}
	vec3 a = texelFetch(previous, p, 0).rgb;
	vec3 b = texelFetch(current, p, 0).rgb;
	if (peak(a - b) < 31.5 / 255.0) {
		float gray = pc.debugMode == 5u ? 0.0 : dot(a, vec3(0.09, 0.18, 0.03));
		return vec4(vec3(gray), 1.0);
	}
	bool distinct = min(peak(result - a), peak(result - b)) > 2.5 / 255.0;
	return distinct ? vec4(0.0, 0.9, 1.0, 1.0) : vec4(1.0, 0.45, 0.0, 1.0);
}

// Keep local texture contrast when repairing an isolated brightness
// error. Both endpoints contribute to the gradient at each pixel.
shared uvec2 neighborhood[64];

vec4 bridgePixel(uint first, uint last, vec2 center, float level) {
	uvec2 left = neighborhood[first], right = neighborhood[last];
	vec3 a = unpackUnorm4x8(left.x).rgb;
	vec3 b = unpackUnorm4x8(right.x).rgb;
	vec2 l = unpackHalf2x16(left.y);
	vec2 r = unpackHalf2x16(right.y);
	vec2 delta = max(abs(l - center), abs(r - center));
	float scatter = max(delta.x, delta.y);
	float similarity = 1.0 - smoothstep(0.085, 0.22, scatter);
	vec3 mean = (a + b) * 0.5;
	float spread = difference(a, b);
	vec2 gradient = center - 0.5 * (l + r);
	// A stable stroke or gradient appears on the same side of both
	// endpoint means. Keep its contrast in the corrected pixel.
	float sharedGradient = clamp(0.0, min(gradient.x, gradient.y), max(gradient.x, gradient.y));
	float contrast = abs(dot(mean, vec3(0.299, 0.587, 0.114)) + sharedGradient - level);
	float support = 1.0 - smoothstep(0.026, 0.14, spread);
	float isolation = smoothstep(0.012, 0.065, contrast - 0.78 * spread);
	return vec4(mean + sharedGradient, support * isolation * similarity);
}

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(midpoint);
	bool valid = all(lessThan(p, size));
	ivec2 q = min(p, size - 1);
	vec4 a = texelFetch(previous, q, 0);
	vec4 b = texelFetch(current, q, 0);
	float still = difference(a.rgb, b.rgb);
	ivec2 cutFlag = ivec2(0, textureSize(motionMap, 0).y / 2);
	vec4 flags = texelFetch(motionMap, cutFlag, 0);
	bool refine = pc.tileSize <= 8 && pc.limited == 0u;
	// A pan behind a stationary glyph can fool both motion samples.
	// Never touch protected texels or scene cuts in either stage.
	vec4 raw = vec4(0.0);
	if (refine && (pc.protectHud != 0 || pc.tileSize == 6))
		raw = texelFetch(motionMap, ivec2((vec2(q) + 0.5) / float(pc.tileSize)), 0);
	bool pinned = !valid || flags.r > 0.5 || (refine && pc.protectHud != 0
			&& (still < 0.002 || raw.r == 0.0));
	float stroke = 0.0;
	vec4 result = reconstruct(q, size, a, b.rgb, still, flags, raw, pinned, stroke);
	if (refine) {
		uint lane = gl_LocalInvocationIndex;
		const vec3 luma = vec3(0.299, 0.587, 0.114);
		vec2 endpointLuma = vec2(dot(a.rgb, luma), dot(b.rgb, luma));
		neighborhood[lane] = uvec2(packUnorm4x8(result), packHalf2x16(endpointLuma));
		barrier();
		if (!pinned && still > 0.008) {
			float level = dot(result.rgb, luma);
			vec4 best = vec4(0.0);
			if ((lane & 7u) > 0u && (lane & 7u) < 7u && p.x + 1 < size.x)
				best = bridgePixel(lane - 1u, lane + 1u, endpointLuma, level);
			if (lane >= 8u && lane < 56u && p.y + 1 < size.y) {
				vec4 vertical = bridgePixel(lane - 8u, lane + 8u, endpointLuma, level);
				if (vertical.a > best.a) best = vertical;
			}
			result.rgb = mix(result.rgb, best.rgb, 0.82 * best.a * (1.0 - stroke));
			// Shading can wash out a moving contour while its hue still
			// follows the outgoing surface. Retain its chroma only where
			// both the new endpoint and the midpoint support that hue.
			if (pc.tileSize == 6) {
				float before = chromaSpan(a.rgb);
				float after = chromaSpan(b.rgb);
				float tint = chromaSpan(result.rgb);
				if (before > 0.065 && after < before && tint < before && after > 0.025) {
					vec3 hue = a.rgb / before;
					float error = max(chromaSpan(b.rgb - hue * after),
							chromaSpan(result.rgb - hue * tint));
					float support = smoothstep(0.025, 0.075, after) * (1.0 - smoothstep(0.025, 0.060, error));
					float retained = 1.0 - smoothstep(0.12, 0.35, (before - tint) / before);
					// Transfer only color, preserving the reconstructed luma
					// and leaving weak or stationary changes untouched.
					float shift = dot(result.rgb, luma) - endpointLuma.x;
					float weight = support * retained * smoothstep(0.016, 0.035, abs(shift));
					vec3 shaded = a.rgb + shift;
					if (weight > 0.0 && all(equal(shaded, clamp(shaded, 0.0, 1.0)))) {
						// Similar hues can belong to different surfaces.
						if (pc.hasDepth != 0u) {
							float depth = texelFetch(sceneDepth, p, 0).r;
							weight *= 1.0 - smoothstep(0.008, 0.030, abs(depth - a.a));
						}
						result.rgb = mix(result.rgb, shaded, 0.90 * weight);
					}
				}
			}
		}
	}
	if (!valid) return;
	if (pc.debugMode >= 2u) result = diagnostic(p, result.rgb);
	imageStore(midpoint, p, result);
}
)glsl";

// One workgroup samples the diagnostic mask. Only coverage mode submits this
// pass. The host reads two counts when the existing slot fence has signalled.
inline constexpr char coverage[] = R"glsl(#version 450
layout(local_size_x=8, local_size_y=8) in;
layout(binding=4, rgba8) readonly uniform image2D midpoint;
layout(binding=10, std430) writeonly buffer Counts { uvec2 counts; };
shared uint held, interpolated;
void main() {
	if (gl_LocalInvocationIndex == 0u) {
		held = 0u;
		interpolated = 0u;
	}
	barrier();
	uvec2 total = uvec2(0u);
	ivec2 size = imageSize(midpoint);
	for (int y = 0; y < 96; y += 8) {
		for (int x = 0; x < 128; x += 8) {
			ivec2 cell = ivec2(gl_LocalInvocationID.xy) + ivec2(x,y);
			ivec2 p = (cell * 2 + 1) * size / ivec2(256,192);
			total += uvec2(imageLoad(midpoint, p).rb + vec2(0.5));
		}
	}
	atomicAdd(held, total.x);
	atomicAdd(interpolated, total.y);
	barrier();
	if (gl_LocalInvocationIndex == 0u)
		counts = uvec2(held, interpolated);
}
)glsl";

// Keep only real scenes in history. Using a shader copy avoids requiring
// transfer-source usage or changing the layout of the borrowed scene.
inline constexpr char remember[] = R"glsl(#version 450
layout(local_size_x=8, local_size_y=8) in;
layout(binding=0) uniform sampler2D current;
layout(binding=4, rgba8) writeonly uniform image2D history;
layout(binding=6) uniform sampler2D sceneDepth;
layout(push_constant) uniform Params {
	layout(offset=32) uint hasDepth;
} pc;
void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(p, imageSize(history)))) return;
	// The presented scene is opaque. Reuse its history alpha for depth,
	// without a separate full-size copy or another dispatch.
	vec4 color = texelFetch(current, p, 0);
	if (pc.hasDepth != 0u) color.a = texelFetch(sceneDepth, p, 0).r;
	imageStore(history, p, color);
}
)glsl";
}
