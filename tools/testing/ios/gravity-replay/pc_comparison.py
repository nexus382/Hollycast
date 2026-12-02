"""Evaluate fixed work separately from the observed rates."""
def compare(a, b):
    inputs = ("state_sha256", "initial_vmu_a1_sha256", "disc_sha256", "source_tree", "hook_sha256")
    work = ("guest_cycles", "control_sequence_sha256", "controls_through_window_sha256")
    source = a["source_cohort"], b["source_cohort"]
    zero_direct_frames = a["direct_framebuffer_count"] == b["direct_framebuffer_count"] == 0
    return {
        "matched_fixed_window": zero_direct_frames and all(a[k] == b[k] for k in work)
        and all(a["manifest"][k] == b["manifest"][k] for k in inputs),
        "matched_guest_cycle_schedule": a["vblank_cycle_offsets_sha256"] == b["vblank_cycle_offsets_sha256"],
        "matched_scene_schedule": source[0]["scenes_per_source_vblank"] == source[1]["scenes_per_source_vblank"],
        "matched_checkpoint": a["screenshot_sha256"] == b["screenshot_sha256"] and all(
            source[0][key] == source[1][key] for key in ("capture_source_vblank", "capture_scene_index_at_vblank")),
        "matched_active_hud": a["active_flight_hud"] == b["active_flight_hud"],
        "at_least_reference_fps": a["processed"]["fps"] >= b["processed"]["fps"]
        and source[0]["processed_scenes_per_second"] >= source[1]["processed_scenes_per_second"],
    }


def compare_set(index, order, trials):
    relationships = {f"{a}_vs_{b}": compare(trials[a], trials[b]) for a, b in
                     (("candidate", "canonical"), ("canonical", "jit"), ("candidate", "jit"))}
    a, b = trials["candidate"], trials["canonical"]
    ios = relationships["candidate_vs_canonical"]
    ios["matched_configuration"] = a["manifest"]["config_sha256"] == b["manifest"]["config_sha256"]
    ios["matched_drawable"] = all(a["settings"][key] == b["settings"][key] for key in
                                  ("screenshot_pixels", "drawable_display", "guest_viewport"))
    limits = {"interval_ms_p95": 1.0, "interval_ms_p99": 1.0, "interval_ms_max": 5.0, "intervals_over_50ms": 0}
    ios["tail_regressions"] = [metric for metric, increase in limits.items()
                               if a["processed"][metric] - b["processed"][metric] > increase]
    return {"pair": index, "order": order, "trials": trials, "comparisons": relationships,
            "stock": {lane: trials[lane]["guest_mhz"] >= 200.0 for lane in ("canonical", "candidate")}}
