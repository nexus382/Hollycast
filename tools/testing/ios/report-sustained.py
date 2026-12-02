#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Report stock execution and processed game scenes for the hosted flight window."""
import argparse
from datetime import datetime, timezone
from decimal import Decimal
import importlib.util
import json
from pathlib import Path
import re
from uuid import UUID

MARKER = re.compile(r"gravity-rate-marker run=([0-9a-fA-F-]{36}) test_pid=([1-9]\d*) "
                    r"phase=(begin|end|title|menu) clock=uptime-raw ns=(\d+) utc_ms=(\d+)")
TIMING = re.compile(r"Hollycast\[([1-9]\d*):[^]]+\].*JITless timing event=(\S+) generation=(\d+).*?"
                    r"host_uptime_ns=(\d+) backend=(\S+) configured_mhz=(\d+)\s*$")
MINIMUM_TEST_NS = 1_500_000_000_000
MINIMUM_MEASURED_MS = 1_490_000
MAX_ENDPOINT_SLACK_NS = 5_000_000_000
MAX_GAP_MS = 5000


def require(value, message):
    if not value:
        raise ValueError(message)


def measure_helper():
    spec = importlib.util.spec_from_file_location("measure_execution", Path(__file__).with_name("measure-execution.py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.measure


def markers(lines):
    found = []
    for line in lines:
        if "gravity-rate-marker " not in line:
            continue
        match = MARKER.search(line)
        require(match, "Malformed XCTest flight marker")
        run, test_pid, phase, ns, utc = match.groups()
        found.append((str(UUID(run)), int(test_pid), phase, int(ns), int(utc)))
    require(found, "No XCTest flight markers")
    require(len({entry[:2] for entry in found}) == 1, "Multiple XCTest test processes or run identifiers")
    require([entry[2] for entry in found] == ["begin", "end"],
            "Missing or duplicate flight boundaries, or a title/menu was observed")
    first, last = found
    require(last[3] - first[3] >= MINIMUM_TEST_NS, "XCTest measured less than 25 minutes of flight")
    return first, last


def report(xctest, telemetry, pid):
    first, last = markers(xctest)
    require(first[1] != pid, "XCTest and app PID must differ")
    start, end = first[3], last[3]
    samples = []
    for line in telemetry:
        # Unified logging can echo its own filter expression from the log process.
        if "Hollycast[" not in line or "JITless timing event=" not in line:
            continue
        timing = TIMING.search(line)
        require(timing, "Timing record lacks shared-clock, backend, or configured-clock evidence")
        app, event, generation, stamp, backend, mhz = timing.groups()
        stamp = int(stamp)
        if stamp < start or stamp > end:
            continue
        require(int(app) == pid, "Unexpected app PID in the flight window")
        require(event == "progress", f"Guest timing boundary in the flight window: {event}")
        require(backend == "interpreter" and mhz == "200", "Expected the stock 200 MHz interpreter")
        samples.append((stamp, generation, line))
    require(len(samples) >= 2, "Need two valid in-window timing records")
    require(len({generation for _, generation, _ in samples}) == 1, "Timing generation changed in the flight window")
    begin_slack = samples[0][0] - start
    end_slack = end - samples[-1][0]
    require(0 <= begin_slack <= MAX_ENDPOINT_SLACK_NS and 0 <= end_slack <= MAX_ENDPOINT_SLACK_NS,
            "Timing evidence leaves excessive flight endpoint gaps")
    require(all(0 < b[0] - a[0] <= MAX_GAP_MS * 1_000_000 for a, b in zip(samples, samples[1:])),
            "Missing or out-of-order shared-clock samples in the flight window")
    rate = measure_helper()((sample[2] for sample in samples), MINIMUM_MEASURED_MS / 1000,
                            require_game_frames=True)
    require(rate["max_sample_gap_ms"] <= MAX_GAP_MS, "Timing evidence has an excessive sample gap")
    wall_ms = int(Decimal(str(rate["wall_seconds"])) * 1000)
    require(wall_ms * 1_000_000 <= end - start, "Measured app duration exceeds the flight window")
    require(abs((samples[-1][0] - samples[0][0]) - wall_ms * 1_000_000) <= 100_000_000,
            "App and shared monotonic clock intervals disagree")
    cycles = rate["guest_cycles"]
    return {**rate, "status": "measured", "scope": "Gravity Wave flight session, including defeat and retry",
            "game_scene_metric": "completed PVR display scenes per second",
            "boundary_clock": "CLOCK_UPTIME_RAW", "test_run_id": first[0], "test_pid": first[1],
            "app_pid": pid, "timing_generation": int(samples[0][1]),
            "flight_start_uptime_ns": start, "flight_end_uptime_ns": end,
            "flight_start_utc": datetime.fromtimestamp(first[4] / 1000, timezone.utc).isoformat(),
            "flight_end_utc": datetime.fromtimestamp(last[4] / 1000, timezone.utc).isoformat(),
            "flight_wall_seconds": (end - start) / 1_000_000_000,
            "sample_start_slack_seconds": begin_slack / 1_000_000_000,
            "sample_end_slack_seconds": end_slack / 1_000_000_000,
            "measured_shared_clock_seconds": (samples[-1][0] - samples[0][0]) / 1_000_000_000,
            "configured_sh4_mhz": 200, "effective_sh4_mhz": cycles / (wall_ms * 1000),
            "meets_full_execution_rate": cycles * 1000 >= wall_ms * rate["target_hz"]}, [sample[2] for sample in samples]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("xctest", type=Path)
    parser.add_argument("telemetry", type=Path)
    parser.add_argument("app_pid", type=int)
    parser.add_argument("selected_log", type=Path)
    args = parser.parse_args()
    try:
        with args.xctest.open() as xctest, args.telemetry.open() as telemetry:
            result, selected = report(xctest, telemetry, args.app_pid)
        args.selected_log.write_text("".join(selected))
    except (OSError, ValueError) as error:
        print(json.dumps({"status": "unavailable", "reason": str(error)}, indent=2))
        return 2
    print(json.dumps(result, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
