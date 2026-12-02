# SPDX-License-Identifier: GPL-2.0-or-later
"""Validate fixed-guest-work traces and calculate scene and drawable rates."""
import csv
import hashlib
import json
import math
from pathlib import Path
import statistics

def require(condition, description):
    if not condition:
        raise ValueError(description)

def nearest(data, percentile):
    ordered = sorted(data)
    return ordered[max(0, math.ceil(percentile * len(ordered)) - 1)]

def cadence(rows, elapsed):
    stamps = sorted(int(row["host_ns"]) for row in rows)
    intervals = [(after-before)/1e6 for before, after in zip(stamps, stamps[1:])]
    require(bool(intervals), "Fewer than two frame events in the timed window")
    return {"count": len(stamps), "fps":len(stamps)/elapsed,
            "interval_ms_p50":statistics.median(intervals),
            "interval_ms_p95":nearest(intervals, .95), "interval_ms_p99":nearest(intervals, .99),
            "intervals_over_50ms":sum(ms > 50 for ms in intervals), "interval_ms_max":max(intervals)}

def read_trial(path, manifest=None):
    settings = {}
    with (path/"trace.tsv").open() as f:
        line = f.readline()
        while line.startswith("# "):
            key, value = line[2:].rstrip("\n").split("\t",1)
            require(key not in settings, f"Duplicate header {key}")
            settings[key] = value
            line = f.readline()
        rows = list(csv.DictReader(f,fieldnames=line.rstrip("\n").split("\t"),delimiter="\t"))
    if manifest is None:
        manifest = json.loads((path/"manifest.json").read_text())
    for key,value in {"interrupted":"0","overflow":"0","screenshot_saved":"1","graphics":"metal",
                      "loaded_state":manifest["loaded_state"],"loaded_content":manifest["loaded_content"],
                      "ordinary_autoslot":"1","firmware":"reios","effective_backend":manifest["expected_backend"],
                      "sh4_clock_mhz":"200","dsp_enabled":"1","threaded_renderer":"1","renderer_type":"7","audio_config":"coreaudio",
                      "audio_runtime":"coreaudio","resolution":"480","frameskip":"0","auto_frameskip":"0","vsync":"1","texture_filter":"0"}.items():
        require(settings.get(key) == value, f"{key}={settings.get(key)} expected {value}")
    if settings["effective_backend"] == "interpreter":
        require(settings["interpreter_cycle_ratio"] == "1", "Interpreter did not prove stock cost")
    window = int(settings["window_vblanks"])
    warmup = int(settings["warmup_vblanks"])
    require((warmup,window)==(120,600),"Window size mismatch")
    start, end = (int(settings[k]) for k in ("host_window_start_ns","host_window_end_ns"))
    elapsed = (end-start)/1e9
    require(elapsed > 0,"Invalid monotonic interval")
    idxs = lambda rows: [int(r["vblank"]) for r in rows]
    event = lambda kind: [r for r in rows if r["event"]==kind]
    first, = event("window-start")
    last, = event("window-end")
    require(int(first["host_ns"])==start and int(last["host_ns"])==end,"Boundary timestamp mismatch")
    require(idxs((first,last))==[warmup,warmup+window],"Boundary ordinal mismatch")
    match = lambda row: start <= int(row["host_ns"]) < end
    source_match = lambda row: warmup <= int(row["submit_vblank"]) < warmup+window
    through_end = [r for r in event("vblank") if 1 <= int(r["vblank"]) <= warmup+window]
    require(idxs(through_end)==list(range(1,warmup+window+1)),"Vblank loss/duplication")
    vblanks = through_end[warmup-1:-1]
    for tick, boundary in ((vblanks[0], first), (through_end[-1], last)):
        require(all(tick[key] == boundary[key] for key in ("host_ns", "cycles")),
                "Timer boundary does not match the corresponding guest vblank")
    require(all(int(a["host_ns"]) < int(b["host_ns"]) and int(a["cycles"]) < int(b["cycles"])
                for a, b in zip(through_end, through_end[1:])), "Non-monotonic guest vblank trace")
    controls = [r["controls"] for r in vblanks]
    frames = event("display-submitted")
    scenes = event("display-processed")
    frame_ids = {r["frame_id"]:r for r in frames}
    scene_ids = {r["frame_id"]:r for r in scenes}
    require(len(frame_ids)==len(frames) and len(scene_ids)==len(scenes),"Duplicate scene identity")
    for row in scenes:
        submitted = frame_ids.get(row["frame_id"])
        require(submitted and submitted["submit_vblank"]==row["submit_vblank"],"Unmatched processed scene")
    for row in frames:
        if source_match(row):
            require(row["frame_id"] in scene_ids, "Display submission did not finish during drain")
    capture, = event("capture")
    capture_scene = scene_ids.get(capture["frame_id"])
    require(capture_scene and capture_scene["submit_vblank"] == capture["submit_vblank"]
            and int(capture_scene["host_ns"]) <= int(capture["host_ns"]),
            "Capture marker did not match a processed scene")
    require(int(capture["submit_vblank"])>=warmup+window+30,"Capture overlaps the settling window")
    require(int(capture["host_ns"])>end,"Screenshot captured inside timing window")
    png = (path/"guest-frame-native.png").read_bytes()
    require(png.startswith(b"\x89PNG\r\n\x1a\n"),"Invalid screenshot")
    dimensions = f'{int.from_bytes(png[16:20],"big")}x{int.from_bytes(png[20:24],"big")}'
    require(dimensions==settings["screenshot_pixels"],"Screenshot dimension mismatch")
    cycles = int(last["cycles"])-int(first["cycles"])
    require(cycles>0,"Cycle counter did not advance")
    presented = [r for r in event("metal-game-drawable-presented") if match(r)]
    source_scenes = [r for r in scenes if source_match(r)]
    host_scenes = [r for r in scenes if match(r)]
    source_ids = {r["frame_id"] for r in source_scenes}
    host_ids = {r["frame_id"] for r in host_scenes}
    sequence = [0] * window
    for row in source_scenes:
        sequence[int(row["submit_vblank"]) - warmup] += 1
    source_cohort = {
        "processed_scenes_per_second": len(source_ids) / elapsed,
        "host_window_carry_in": len(host_ids - source_ids),
        "host_window_carry_out": len(source_ids - host_ids),
        "scenes_per_source_vblank": sequence,
        "capture_source_vblank": int(capture["submit_vblank"]),
        "capture_scene_index_at_vblank": sum(
            r["submit_vblank"] == capture["submit_vblank"] and int(r["frame_id"]) < int(capture["frame_id"])
            for r in scenes),
    }
    result = dict(manifest=manifest,settings=settings,elapsed_seconds=elapsed,guest_cycles=cycles,
                  guest_mhz=cycles/elapsed/1e6,guest_vps=window/elapsed,
                  source_window_display_scenes=len(source_scenes), source_cohort=source_cohort,
                  processed=cadence(host_scenes,elapsed),
                  metal_game_drawable_submission=cadence([r for r in event("metal-game-drawable-submit") if match(r)],elapsed),
                  metal_game_displayed=cadence(presented,elapsed) if len(presented)>1 else None,
                  direct_framebuffer_count=sum(match(r) for r in event("direct-framebuffer")),
                  screenshot_sha256=hashlib.sha256(png).hexdigest(),
                  controls_through_window_sha256=hashlib.sha256(
                      " ".join(r["controls"] for r in through_end).encode()).hexdigest(),
                  vblank_cycle_offsets_sha256=hashlib.sha256(
                      " ".join(str(int(r["cycles"]) - int(first["cycles"])) for r in through_end).encode()).hexdigest(),
                  control_sequence_sha256=hashlib.sha256(" ".join(controls).encode()).hexdigest())
    return result
