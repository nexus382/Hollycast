#!/usr/bin/env python3
# Copyright 2026 The Hollycast Authors
# SPDX-License-Identifier: GPL-2.0-or-later
"""Alternate native workload runs, checking outputs before reporting medians."""

import argparse
import json
import os
from pathlib import Path
from statistics import median
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent


def options():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path, help="Baseline workload executable")
    parser.add_argument("after", type=Path, help="Modified workload executable")
    parser.add_argument("--pairs", type=int, default=5)
    parser.add_argument("--game", type=Path, help="Dreamcast image with data at FAD 45150")
    parser.add_argument("--state", type=Path, help="Matching playable state")
    parser.add_argument("--slots", type=Path, help="Save folder for this image")
    parser.add_argument("--raw-track", type=Path, help="Optional 2352-byte data track")
    parser.add_argument("--mixed-frames", type=Path, help="Optional directory of unrelated frame-N.bin files")
    parser.add_argument("--before-sync", type=Path, help="Baseline phone_vmu_sync.h (requires Node)")
    parser.add_argument("--output", type=Path, help="Save unaggregated measurements to a new JSON file")
    args = parser.parse_args()
    if args.pairs < 1:
        parser.error("--pairs must be positive")
    if bool(args.game) != bool(args.state) or (args.slots and not args.game):
        parser.error("Supply --game and --state together, also when using --slots")
    if args.output and args.output.exists():
        parser.error("Choose an unused output path")
    return args


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def run(command, root, **values):
    root.mkdir()
    env = {key: value for key, value in os.environ.items() if not key.startswith("HC_")}
    env.update({"HC_" + key: str(value) for key, value in values.items()})
    env["HC_HOME"] = str(root)
    result = subprocess.run(command, env=env, cwd=root, text=True, capture_output=True, timeout=300)
    require(result.returncode == 0, result.stdout[-1600:] + result.stderr[-800:])
    return result.stdout.splitlines()


def native(binary, root, case, **values):
    lines = run([binary, "--gtest_filter=Workload." + case], root, **values)
    metrics, checks = {}, {}
    for line in lines:
        if line.startswith("MEASURE "):
            _, name, count, wall, cpu, size, check, peak = line.split()
            metrics[name] = dict(count=int(count), wallMs=float(wall) * 1000,
                                 cpuMs=float(cpu) * 1000, peakBytes=int(peak))
            checks[name] = (int(count), int(check))
            if name in ("guest", "scheduler"):
                checks[name] += (int(size),)
            else:
                metrics[name]["bytes"] = int(size)
        elif line.startswith("IO "):
            _, group, reads, seeks = line.split()
            metrics.setdefault("io" + group, {}).update(reads=int(reads), seeks=int(seeks))
        elif line.startswith(("VBLANKS ", "MEMORY ", "WARMED ")):
            checks[line.split()[0]] = line.split()[1:]
        elif line.startswith("HISTORY "):
            _, frames, size = line.split()
            metrics["guest"].update(history=int(frames), historyBytes=int(size))
    require(metrics and any("[  PASSED  ] 1 test" in s for s in lines), "Missing test: " + case)
    if case == "Guest":
        require({"VBLANKS", "MEMORY", "WARMED", "guest"} <= checks.keys(), "Incomplete guest output")
    return metrics, checks


def phone(header, root):
    lines = run(["node", HERE / "phone-vmu.mjs", header], root)
    metrics, checks = {}, {}
    for line in lines:
        item = json.loads(line)
        name = "changed" if item.pop("changed") else "unchanged"
        checks[name] = item["count"], item["uploads"]
        metrics[name] = item
    require(len(metrics) == 2, "Missing VMU measurements")
    return metrics, checks


def report(samples):
    for name, records in samples.items():
        for field in records[0][0]:
            left, right = (median(run[side][field] for run in records) for side in (0, 1))
            if left == right or field == "count":
                continue
            change = f"{(right / left - 1):+.4%}" if left else "n/a"
            print(f"{name + '.' + field:40s} {left:15,.3f} {right:15,.3f} {change:>10s}")


def compare(args, tmp):
    executables = [path.resolve(strict=True) for path in (args.before, args.after)]
    cases = {"mixer": ("Mixer", {}), "scheduler": ("Scheduler", {})}
    samples, references = {}, {}
    if args.game:
        game, state = (path.resolve(strict=True) for path in (args.game, args.state))
        guest = dict(GAME=game, STATE=state, FRAMES=900, WARMUP=60, INPUT=1)
        cases.update(guest=("Guest", dict(guest, FRAMES=1800)),
                     live=("Guest", dict(guest, LIVE_REWIND=1)),
                     ram=("Guest", dict(guest, SAVING="ram")),
                     disk=("Guest", dict(guest, SAVING="disk")),
                     disc=("Disc", dict(GAME=game, COUNT_IO=1)))
        if args.slots:
            cases["menu"] = "Slots", dict(SAVES=args.slots.resolve(strict=True), TITLE=game.name)
        # Generate the trace only once. No emulator data goes into the report.
        capture = tmp / "trace"
        _, checks = native(executables[0], capture, "Guest", **guest, CAPTURE=15)
        require(checks["serialize"][0] == 60, "Incomplete trace")
        cases["trace"] = "Rewind", dict(SNAPSHOTS=capture, COUNT=60)
    if args.raw_track:
        cases["raw"] = "Disc", dict(RAW=args.raw_track.resolve(strict=True), COUNT_IO=1)
    if args.mixed_frames:
        frames = args.mixed_frames.resolve(strict=True)
        count = len(list(frames.glob("frame-*.bin")))
        require(count > 1, "At least two unrelated snapshots are required")
        cases["mixed"] = "Rewind", dict(SNAPSHOTS=frames, COUNT=count)
    if args.before_sync:
        headers = [args.before_sync.resolve(strict=True), HERE.parents[1] / "core/network/phone_vmu_sync.h"]
        cases["phone"] = "Phone", {}

    for label, (case, values) in cases.items():
        print(f"{label} ({args.pairs} pairs)", flush=True)
        for pair in range(args.pairs):
            with tempfile.TemporaryDirectory(dir=tmp) as work:
                roots = [Path(work) / str(i) for i in range(2)]
                for side in ((1, 0) if pair % 2 else (0, 1)):
                    if case == "Phone":
                        metrics, checks = phone(headers[side], roots[side])
                    else:
                        metrics, checks = native(executables[side], roots[side], case, **values)
                    require(references.setdefault(label, checks) == checks,
                            f"{label} output mismatch in pair {pair + 1}: {references[label]} vs {checks}")
                    for name, sample in metrics.items():
                        key = label + "." + name
                        rows = samples.setdefault(key, [])
                        if len(rows) == pair:
                            rows.append([None, None])
                        rows[pair][side] = sample
                if label == "disk" and pair == 0:
                    # Load each version's actual on-disk save in its counterpart.
                    for side in (0, 1):
                        slots = list((roots[1 - side] / "data").rglob("*_3.state"))
                        require(len(slots) == 1, "Missing slot 3")
                        _, loaded = native(executables[side], Path(work) / f"cross{side}",
                                           "Guest", **dict(guest, STATE=slots[0]))
                        require(all(checks[k] == value for k, value in loaded.items()), "Incompatible disk save")
    return samples


def main():
    args = options()
    with tempfile.TemporaryDirectory(prefix="hollycast-bench-") as directory:
        samples = compare(args, Path(directory).resolve())
    if args.output:
        with args.output.open("x", encoding="utf-8") as report_file:
            json.dump(samples, report_file, indent=2)
            report_file.write("\n")
    print(f"{'Measurement':40s} {'Before':>15s} {'After':>15s} {'Change':>10s}")
    report(samples)


if __name__ == "__main__":
    main()
