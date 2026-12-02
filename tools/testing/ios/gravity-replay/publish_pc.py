"""Publish only the public Gravity Wave diagnostic evidence and evaluate its gates."""
import argparse
import hashlib
import json
import os
from pathlib import Path

from publish import copy_if_present, load, publish

LANES = ("canonical", "candidate", "jit")
RELATIONS = ("candidate_vs_canonical", "canonical_vs_jit", "candidate_vs_jit")
IOS_MATCH = ("matched_fixed_window", "matched_guest_cycle_schedule", "matched_scene_schedule",
             "matched_checkpoint", "matched_active_hud", "matched_configuration", "matched_drawable")


SEED_SHOTS = {"first": "initial-flight", "progressed": "progressed-flight",
              "later": "later-flight", "readback": "readback"}


def seed_valid(evidence, destination):
    receipt = load(destination/"seed/native-seed.json", {})
    fixture = load(evidence/"fixture.json", {})
    source_overlay = load(destination/"build/native-seed-overlay.json", {})
    product_record = destination/"build/native-seed.sha256"
    provenance = load(destination/"build/pc-provenance.json", {})
    try:
        if fixture["seed_method"] != receipt["method"] or receipt["method"] != "native-mac-diagnostic":
            return False
        if receipt["media_sha256"] != fixture["disc_sha256"] or any(
                receipt[key] != fixture[key] for key in ("state_sha256", "initial_A1_sha256")):
            return False
        if receipt["binary_sha256"] != product_record.read_text().split()[0]:
            return False
        if (source_overlay["source_revision"], source_overlay["build_source_tree"], source_overlay["base_hook"]) != (
                provenance["source_revision"], provenance["source_tree"], provenance["hook_sha256"]):
            return False
        if set(source_overlay["sources"]) != {"core/emulator.cpp", "core/nullDC.cpp", "core/ui/mainui.cpp",
                                                "core/rend/metal/metal_context.mm", "core/fps-parity-native-seed.h"}:
            return False
        if receipt["seed_app_pid"] <= 0:
            return False
        if (receipt["builtin_firmware"], receipt["cpu"], receipt["graphics"], receipt["audio"],
                receipt["guest_clock_mhz_setting"]) != ("reios", "native-jit", "metal", "coreaudio", 200):
            return False
        hud = receipt["hud"]
        first, progressed, later, readback = (hud[key] for key in ("first", "progressed", "later", "readback"))
        if not (0 < first["score"] < progressed["score"] < later["score"]
                and 5 <= first["distance_tenths_km"] < progressed["distance_tenths_km"]
                and progressed["distance_tenths_km"] + 8 <= later["distance_tenths_km"]
                and progressed["score"] <= readback["score"]
                and progressed["distance_tenths_km"] <= readback["distance_tenths_km"] < later["distance_tenths_km"]
                and first["guest_vblank"] < progressed["guest_vblank"] <= receipt["saved_guest_vblank"]
                < later["guest_vblank"] <= receipt["reloaded_guest_vblank"] <= readback["guest_vblank"]):
            return False
        for key, label in SEED_SHOTS.items():
            png = (destination/"seed"/f"fps-seed-{label}.png").read_bytes()
            if not png.startswith(b"\x89PNG\r\n\x1a\n") or hashlib.sha256(png).hexdigest() != hud[key]["sha256"]:
                return False
        return True
    except (ValueError, TypeError, KeyError, IndexError, OSError):
        return False


def report(evidence, destination):
    rows = load(evidence/"comparisons.json", [])
    complete = [row["pair"] for row in rows] == [1, 2, 3]
    seed = seed_valid(evidence, destination)
    complete = complete and all(set(row["trials"]) == set(LANES) for row in rows)
    fixed = complete and all(row["comparisons"][relation]["matched_fixed_window"]
                             for row in rows for relation in RELATIONS)
    tail_failures = sum(bool(row["comparisons"][RELATIONS[0]]["tail_regressions"]) for row in rows)
    status = {
        "nine_replays_available": complete,
        "no_repeated_candidate_tail_regression": complete and tail_failures < 2,
        "native_mac_seed_and_captures_verified": seed,
        "matched_fixed_windows": fixed,
        "matched_ios_guest_work": complete and all(row["comparisons"][RELATIONS[0]][key]
                                                   for row in rows for key in IOS_MATCH),
        "canonical_stock_200mhz": complete and all(row["stock"]["canonical"] for row in rows),
        "candidate_stock_200mhz": complete and all(row["stock"]["candidate"] for row in rows),
    }
    for key in RELATIONS:
        status[f"{key}_fps"] = complete and all(row["comparisons"][key]["at_least_reference_fps"] for row in rows)
    (destination/"thresholds.json").write_text(json.dumps(status, indent=2)+"\n")
    lines = ["### Gravity Wave same-host comparison", "",
             "The seed came from native macOS gameplay and ordinary save/readback, with checked screenshots at each of the four milestones.",
             "Each iPad trial used a clean iOS Simulator app container and the same public Gravity Wave save and VMU image.",
             "The native JIT lane uses macOS on the same runner. Checkpoint evidence is a captured frame and HUD.",
             f"Candidate timing tails regressed in {tail_failures} sets. Two or more fail the pacing gate.",
             ""]
    lines += [f"- {key.replace('_', ' ')} **{'pass' if passed else 'fail'}**" for key, passed in status.items()]
    if rows:
        lines += ["", "| Set | Lane | SH-4 MHz | PVR FPS | Source FPS | p95 ms | p99 ms | Max ms | Gaps >50 ms |",
                  "|---|---|---:|---:|---:|---:|---:|---:|---:|"]
    for row in rows:
        for lane in row["order"]:
            trial = row["trials"][lane]
            perf = trial["processed"]
            lines.append(f"| {row['pair']} | {lane} | {trial['guest_mhz']:.6f} | {perf['fps']:.6f} | "
                         f"{trial['source_cohort']['processed_scenes_per_second']:.6f} | "
                         f"{perf['interval_ms_p95']:.3f} | {perf['interval_ms_p99']:.3f} | "
                         f"{perf['interval_ms_max']:.3f} | {perf['intervals_over_50ms']} |")
    for row in rows:
        lines += ["", f"Set {row['pair']} scene and checkpoint comparisons", ""]
        for key in RELATIONS:
            match = row["comparisons"][key]
            lines.append(f"- {key.replace('_', ' ')} · Scene schedule {match['matched_scene_schedule']} · "
                         f"Guest cycle schedule {match['matched_guest_cycle_schedule']} · "
                         f"Checkpoint {match['matched_checkpoint']} · Active HUD {match['matched_active_hud']}")
    result = "\n".join(lines)+"\n"
    (destination/"summary.md").write_text(result)
    if summary := os.environ.get("GITHUB_STEP_SUMMARY"):
        with Path(summary).open("a") as stream:
            stream.write(result)
    print(result)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    upload = sub.add_parser("publish")
    for name in ("build", "evidence", "destination", "overlay", "checkout"):
        upload.add_argument(name, type=Path)
    gate = sub.add_parser("gate")
    gate.add_argument("receipt", type=Path)
    args = parser.parse_args()
    if args.command == "gate":
        status = load(args.receipt, {})
        keys = ("nine_replays_available", "native_mac_seed_and_captures_verified", "matched_fixed_windows",
                "matched_ios_guest_work", "candidate_stock_200mhz", "candidate_vs_jit_fps",
                "candidate_vs_canonical_fps", "no_repeated_candidate_tail_regression")
        for key in keys:
            print(f"{key} = {status.get(key, False)}")
        raise SystemExit(0 if all(status.get(key, False) for key in keys) else 1)
    publish(args.build, args.evidence, args.destination, args.overlay, args.checkout)
    for name in ("pc-provenance.json", "ios-candidate-build.log", "ios-comparison-link-map-check.txt",
                 "ios-candidate-platform.txt", "ios-candidate-imports.txt", "ios-canonical-bundle.json",
                 "native-seed-build.log", "native-seed-platform.txt", "native-seed-overlay.json", "native-seed.sha256"):
        copy_if_present(args.build/name, args.destination/"build"/name)
    copy_if_present(args.evidence/"seed/native-seed.json", args.destination/"seed/native-seed.json")
    copy_if_present(args.evidence/"seed/fps-seed-later-flight.png",
                    args.destination/"seed/fps-seed-later-flight.png")
    copy_if_present(args.evidence/"seed/native-seed-samples.json", args.destination/"seed/native-seed-samples.json")
    for phase in range(3):
        for mark in ("first", "latest"):
            for suffix in ("png", "json"):
                name = f"rejected-phase-{phase}-{mark}.{suffix}"
                copy_if_present(args.evidence/"seed"/name, args.destination/"seed"/name)
    for pair in range(1, 4):
        for lane in LANES:
            name = f"pair-{pair}-{lane}"
            for filename in ("trace.tsv", "app.log", "manifest.json", "analysis.json", "hud.json",
                             "guest-frame-native.png"):
                copy_if_present(args.evidence/name/filename, args.destination/name/filename)
    report(args.evidence, args.destination)
