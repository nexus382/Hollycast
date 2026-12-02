#!/usr/bin/env python3
"""Verify the stock-speed decision on either side of its clock boundary."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

MEASURE = Path(__file__).resolve().parents[2] / "tools/testing/ios/measure-execution.py"


class ExecutionRateTest(unittest.TestCase):
    def run_window(self, duration_ns=None, first_clock=True):
        def row(milliseconds, cycles, vblanks, ns):
            stamp = "" if ns is None else f" host_uptime_ns={ns}"
            return (f"Hollycast[10:1] JITless timing event=progress generation=2 "
                    f"monotonic_ms={milliseconds} sh4_cycles={cycles} guest_vblanks={vblanks} "
                    f"target_hz=200000000 instruction_cost_scale=1 display_scenes={vblanks}{stamp}\n")

        start_ns = 5_000_000_000
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "flight.log"
            path.write_text(row(1000, 100, 1, start_ns if first_clock and duration_ns is not None else None)
                            + row(2000, 200_000_100, 61, start_ns + duration_ns if duration_ns is not None else None))
            return subprocess.run([sys.executable, str(MEASURE), str(path), "--minimum-seconds", "0.9",
                                   "--require-game-frames", "--require-full-speed"],
                                  capture_output=True, text=True)

    def test_one_nanosecond_changes_stock_speed_outcome(self):
        for duration_ns, passed in [(999_999_999, True), (1_000_000_000, True), (1_000_000_001, False)]:
            with self.subTest(duration_ns=duration_ns):
                run = self.run_window(duration_ns)
                self.assertEqual(run.returncode, 0 if passed else 1, run.stderr)
                result = json.loads(run.stdout)
                self.assertEqual(result["wall_nanoseconds"], duration_ns)
                self.assertEqual(result["meets_full_execution_rate"], passed)
                self.assertEqual(result["game_scene_fps"], 60_000_000_000 / duration_ns)

    def test_legacy_millisecond_window(self):
        run = self.run_window()
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertEqual(json.loads(run.stdout)["wall_clock"], "monotonic_ms")

    def test_mixed_clock_window_fails(self):
        run = self.run_window(1_000_000_000, first_clock=False)
        self.assertNotEqual(run.returncode, 0)
        self.assertIn("Missing host uptime", run.stderr)


if __name__ == "__main__":
    unittest.main()
