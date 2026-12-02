# SPDX-License-Identifier: GPL-2.0-or-later
"""Publish an explicit allowlist and evaluate strict FPS and stock execution gates."""
import argparse
import json
import os
from pathlib import Path
import shutil


from seed_captures import SEED_CAPTURES

def load(path, default):
    return json.loads(path.read_text()) if path.is_file() else default


def copy_if_present(source, destination):
    if source.is_file():
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, destination)


def publish(build, evidence, destination, overlay, recorded_head):
    destination.mkdir(parents=True, exist_ok=True)
    for name in ("ios-configure.log", "ios-build.log", "mac-configure.log", "mac-build.log",
                 "test-build.log", "vision-build.log", "ios-link-map-check.txt", "ios-platform.txt", "mac-platform.txt",
                 "products.sha256"):
        copy_if_present(build / name, destination / "build" / name)
    for name in ("host.txt", "xcode.txt", "simulator.json", "fixture.json", "comparisons.json", "run.log"):
        copy_if_present(evidence / name, destination / name)
    copy_if_present(overlay, destination / "overlay.json")
    copy_if_present(recorded_head, destination / "checkout.txt")
    copy_if_present(evidence / "seed/native.log", destination / "seed-native.log")
    copy_if_present(evidence / "seed/seed-preferences.cfg", destination / "seed-preferences.cfg")
    for name in SEED_CAPTURES:
        copy_if_present(evidence / "seed" / (name + ".png"), destination / "seed" / (name + ".png"))
    for pair in range(1, 4):
        for backend in ("jit", "interpreter"):
            trial = f"pair-{pair}-{backend}"
            for name in ("trace.tsv", "app.log", "manifest.json", "hud.json", "guest-frame-native.png"):
                copy_if_present(evidence / trial / name, destination / trial / name)


def summarize(evidence, destination):
    comparison = load(evidence / "comparisons.json", [])
    complete = len(comparison) == 3 and [row["pair"] for row in comparison] == [1, 2, 3]
    captures = all((destination / "seed" / (name + ".png")).is_file() for name in SEED_CAPTURES)
    stock = complete and all(row["stock_execution_pass"] for row in comparison)
    fps = complete and all(row["jit_frame_rate_pass"] for row in comparison)
    result = {
        "valid_timing_evidence": complete,
        "valid_evidence": complete and captures,
        "native_seed_captures_complete": captures,
        "stock_200mhz_all_pairs": stock,
        "jit_fps_all_pairs": fps,
        "same_scene_schedule_all_pairs": complete and all(row["same_scene_pattern"] for row in comparison),
        "same_checkpoint_all_pairs": complete and all(row["same_capture_point"] and row["same_capture_bytes"] for row in comparison),
    }
    (destination / "thresholds.json").write_text(json.dumps(result, indent=2) + "\n")
    summary = [
        "### Gravity Wave same-runner game FPS",
        "",
        "- Valid evidence requires all three completed, validated pairs and the native seed captures.",
        "- Stock gate requires at least 200.000 MHz effective iOS SH-4 execution in every pair.",
        "- FPS gate requires iOS to meet both native JIT game FPS rates in every pair. Scene schedule and checkpoint equality are reported separately.",
        "",
        f"Scene schedules **{result['same_scene_schedule_all_pairs']}** · Checkpoints **{result['same_checkpoint_all_pairs']}**",
        f"Timed replays **{'complete' if complete else 'incomplete'}** · Native seed captures **{'complete' if captures else 'incomplete'}**",
        f"Valid evidence **{'yes' if result['valid_evidence'] else 'no'}** · Stock gate **{'pass' if stock else 'fail'}** · FPS gate **{'pass' if fps else 'fail'}**",
        "",
    ]
    if comparison:
        summary += [
            "| Pair | iOS SH-4 MHz | iOS / JIT PVR FPS | iOS / JIT source FPS | iOS / JIT frame p95 ms | Scenes match | Checkpoint match |",
            "|---|---:|---:|---:|---:|---|---|",
        ]
        for result_row in comparison:
            ios, jit = result_row["interpreter"], result_row["jit"]
            summary.append(
                f"| {result_row['pair']} | {ios['guest_mhz']:.3f} | "
                f"{ios['processed']['fps']:.3f} / {jit['processed']['fps']:.3f} | "
                f"{ios['source_cohort']['processed_scenes_per_second']:.3f} / "
                f"{jit['source_cohort']['processed_scenes_per_second']:.3f} | "
                f"{ios['processed']['interval_ms_p95']:.2f} / {jit['processed']['interval_ms_p95']:.2f} | "
                f"{'yes' if result_row['same_scene_pattern'] else 'no'} | "
                f"{'yes' if result_row['same_capture_point'] and result_row['same_capture_bytes'] else 'no'} |"
            )
    summary_text = "\n".join(summary) + "\n"
    (destination / "summary.md").write_text(summary_text)
    if github_summary := os.environ.get("GITHUB_STEP_SUMMARY"):
        with Path(github_summary).open("a") as output:
            output.write(summary_text)
    print(summary_text)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    evidence = sub.add_parser("publish")
    for name in ("build", "evidence", "destination", "overlay", "checkout"):
        evidence.add_argument(name, type=Path)
    threshold = sub.add_parser("gate")
    threshold.add_argument("receipt", type=Path)
    args = parser.parse_args()
    if args.command == "publish":
        publish(args.build, args.evidence, args.destination, args.overlay, args.checkout)
        summarize(args.evidence, args.destination)
    else:
        status = load(args.receipt, {})
        for name in ("valid_evidence", "stock_200mhz_all_pairs", "jit_fps_all_pairs"):
            print(f"{name} = {status.get(name, False)}")
        if not all(status.get(key, False) for key in
                   ("valid_evidence", "stock_200mhz_all_pairs", "jit_fps_all_pairs")):
            raise SystemExit(1)


if __name__ == "__main__":
    main()
