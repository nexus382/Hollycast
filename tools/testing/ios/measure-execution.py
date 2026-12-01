#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Measure a single time-bounded Simulator gameplay interval from its compact log."""
import argparse
import json
import math
import re
import sys
from pathlib import Path


def measure(lines, minimum_seconds, legacy_scheduler_only=False, require_game_frames=False):
    pattern = re.compile(
        r"Hollycast\[(\d+):[^]]+\].*?JITless timing event=([\w-]+) generation=(\d+) "
        r"monotonic_ms=(\d+) sh4_cycles=(\d+) guest_vblanks=(\d+) target_hz=(\d+)"
        r"(?: instruction_cost_scale=(\d+))?(?=\s|$)"
    )
    samples = []
    scene_counts = []
    for line in lines:
        if "JITless timing event=" not in line:
            continue
        match = pattern.search(line)
        if not match:
            raise ValueError("Unrecognized timing record. Use log show --style compact.")
        pid, event, generation, wall, cycles, vblanks, hz, cost_scale = match.groups()
        identity = (pid, generation, hz, cost_scale)
        if cost_scale != "1" and not legacy_scheduler_only:
            raise ValueError("Stock execution requires a verified interpreter instruction cost scale of 1.")
        if samples and (event != "progress" or identity != first_identity):
            raise ValueError("The window spans multiple sessions, loads, resets or target rates.")
        if not samples:
            first_identity = identity
        samples.append((int(wall), int(cycles), int(vblanks)))
        scene = re.search(r"\bdisplay_scenes=(\d+)\b", line)
        if scene:
            scene_counts.append(int(scene.group(1)))
    if len(samples) < 2:
        raise ValueError("Need at least two timing samples from active gameplay.")
    target_hz = int(first_identity[2])
    if target_hz != 200_000_000:
        raise ValueError(f"Expected the stock Dreamcast SH-4 target of 200 MHz, found {target_hz} Hz.")
    intervals = []
    gaps_ms = []
    for (t0, c0, v0), (t1, c1, v1) in zip(samples, samples[1:]):
        if t1 <= t0 or c1 <= c0 or v1 <= v0:
            raise ValueError("Guest or wall-clock counters failed to advance.")
        gaps_ms.append(t1 - t0)
        intervals.append((c1 - c0) * 100_000 / ((t1 - t0) * target_hz))
    wall_ms = samples[-1][0] - samples[0][0]
    if wall_ms < minimum_seconds * 1000:
        raise ValueError(f"Only {wall_ms / 1000:g} seconds of measured coverage.")
    cycles = samples[-1][1] - samples[0][1]
    vblanks = samples[-1][2] - samples[0][2]
    result = dict(samples=len(samples), wall_seconds=wall_ms / 1000, target_hz=target_hz,
                instruction_cost_scale=int(first_identity[3]) if first_identity[3] else None,
                measurement="stock_execution" if first_identity[3] == "1" else "scheduler_only",
                guest_cycles=cycles, guest_vblanks=vblanks, guest_vps=vblanks * 1000 / wall_ms,
                execution_percent=cycles * 100_000 / (wall_ms * target_hz),
                lowest_interval_percent=min(intervals), highest_interval_percent=max(intervals),
                max_sample_gap_ms=max(gaps_ms))
    if scene_counts:
        if len(scene_counts) != len(samples) or any(b < a for a, b in zip(scene_counts, scene_counts[1:])):
            raise ValueError("Display-scene samples are missing or went backwards in this window.")
        scenes = scene_counts[-1] - scene_counts[0]
        counts = [b - a for a, b in zip(scene_counts, scene_counts[1:])]
        rates = sorted(count * 1000 / gap for count, gap in zip(counts, gaps_ms))
        # Nearest-rank p05 of per-sample throughput. These roughly one-second
        # windows cannot provide individual frame times.
        result.update(processed_display_scenes=scenes, game_scene_fps=scenes * 1000 / wall_ms,
                      lowest_interval_scene_fps=rates[0],
                      p05_interval_scene_fps=rates[math.ceil(0.05 * len(rates)) - 1],
                      highest_interval_scene_fps=rates[-1],
                      intervals_without_display_scenes=counts.count(0))
    if require_game_frames and not result.get("processed_display_scenes"):
        raise ValueError("The selected window contains no measured completed game display scenes.")
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--minimum-seconds", type=float, required=True)
    parser.add_argument("--legacy-scheduler-only", action="store_true",
                        help="Read older or underclocked builds as scheduler-only measurements.")
    parser.add_argument("--require-game-frames", action="store_true",
                        help="Require completed display scenes in a gameplay FPS measurement.")
    parser.add_argument("--require-full-speed", action="store_true",
                        help="Require at least 100 percent of the stock SH-4 execution rate.")
    parser.add_argument("--jit-game-fps", type=float, metavar="FPS",
                        help="Require the completed game FPS measured on a matched JIT replay.")
    args = parser.parse_args()
    if not math.isfinite(args.minimum_seconds) or args.minimum_seconds <= 0:
        parser.error("--minimum-seconds must be finite and positive")
    if args.jit_game_fps is not None and (not math.isfinite(args.jit_game_fps) or args.jit_game_fps <= 0):
        parser.error("--jit-game-fps must be finite and positive")
    if args.legacy_scheduler_only and (args.require_full_speed or args.jit_game_fps is not None):
        parser.error("performance acceptance requires a stock-clock execution measurement")
    try:
        with args.log.open() as stream:
            result = measure(stream, args.minimum_seconds, args.legacy_scheduler_only,
                             args.require_game_frames or args.jit_game_fps is not None)
    except (OSError, ValueError) as error:
        sys.exit(str(error))
    failed = False
    if args.require_full_speed:
        result["meets_full_execution_rate"] = result["execution_percent"] >= 100
        failed = not result["meets_full_execution_rate"]
    if args.jit_game_fps is not None:
        result["reference_jit_game_fps"] = args.jit_game_fps
        result["meets_jit_game_fps"] = result["game_scene_fps"] >= args.jit_game_fps
        failed = failed or not result["meets_jit_game_fps"]
    print(json.dumps(result, indent=2))
    sys.exit(1 if failed else 0)
