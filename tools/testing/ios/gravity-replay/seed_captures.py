# SPDX-License-Identifier: GPL-2.0-or-later
"""Archive the native seed test’s required stills independently of replay timing."""
import argparse
import json
from pathlib import Path
import subprocess

SEED_CAPTURES = ("fps-seed-initial-flight", "fps-seed-progressed-flight", "fps-seed-readback")


def export_seed_captures(archive, destination):
    export = destination / "attachments"
    command = ["xcrun", "xcresulttool", "export", "attachments"]
    options = subprocess.run([*command, "--help"], check=True, capture_output=True, text=True, timeout=15)
    if "--filter" in options.stdout:
        command.extend(["--filter", "fps-seed-*.png"])
    subprocess.run([*command, "--path", str(archive), "--output-path", str(export)],
                   check=True, timeout=165)
    entries = [attachment for result in json.loads((export / "manifest.json").read_text())
               for attachment in result["attachments"]]
    for name in SEED_CAPTURES:
        matches = [entry["exportedFileName"] for entry in entries
                   if entry["suggestedHumanReadableName"].startswith(name + "_")
                   and not entry.get("isAssociatedWithFailure", False)]
        if len(matches) != 1:
            raise RuntimeError(f"Expected one successful seed capture for {name}")
        filename, = matches
        assert Path(filename).name == filename and filename.endswith(".png")
        subprocess.run(["/usr/bin/sips", "-Z", "1180", str(export / filename),
                        "--out", str(destination / (name + ".png"))], check=True, timeout=10)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("seed", type=Path)
    seed = parser.parse_args().seed
    print("Archiving the native flight seed screenshots", flush=True)
    export_seed_captures(seed / "native.xcresult", seed)
