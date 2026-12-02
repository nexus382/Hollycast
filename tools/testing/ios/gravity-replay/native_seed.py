# SPDX-License-Identifier: GPL-2.0-or-later
"""Collect a fresh public title seed through the native app's normal state operations."""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import time


def create(build, seed, disc, config, clean_env, disc_sha, card):
    digest = lambda path: hashlib.sha256(path.read_bytes()).hexdigest()
    assert digest(disc) == disc_sha
    product = build / "native-seed.app/Contents/MacOS/Hollycast"
    expected, name = (build / "native-seed.sha256").read_text().strip().split("  ", 1)
    assert Path(name) == product and digest(product) == expected
    profile = seed / "native-profile"
    output = seed / "native-frames"
    data = profile / "data"
    data.mkdir(parents=True)
    output.mkdir()
    (profile / "emu.cfg").write_text(config.replace("Dreamcast.AutoLoadState = yes", "Dreamcast.AutoLoadState = no"))
    state = data / "Gravity Wave.state"
    env = {**clean_env, "HOLLYCAST_FPS_PARITY_ROOT": str(profile), "HOLLYCAST_NATIVE_GRAVITY_SEED": str(output),
           "HOLLYCAST_NATIVE_GRAVITY_SEED_DISC": str(disc), "HOLLYCAST_NATIVE_GRAVITY_SEED_STATE": str(state)}
    app_log = seed / "native.log"
    deadline = time.monotonic() + 165
    seen = set()
    ocr_input = seed / "ocr-resampled.png"

    with app_log.open("w") as log:
        app = subprocess.Popen([str(product), str(disc)], env=env, cwd=profile,
                               stdout=log, stderr=subprocess.STDOUT)
        def check():
            if app.poll() is not None:
                raise RuntimeError("Native seed app exited before the seed was verified")
            if time.monotonic() >= deadline:
                raise TimeoutError("Native seed did not reach all HUD/checkpoint gates")
            if any(output.glob("*.failed")):
                raise RuntimeError("Ordinary native state operation failed")

        def request(action):
            temporary = output / (action + ".partial")
            temporary.touch(exist_ok=False)
            temporary.rename(output / (action + ".request"))

        def marker(name):
            while not (output / name).is_file():
                check()
                time.sleep(.1)
            return list(map(int, (output / name).read_text().split()))

        def frame(phase, accept, label):
            while True:
                check()
                frames = []
                for path in output.glob(f"{phase}-*.png"):
                    match = re.fullmatch(r"(\d+)-(\d+)-(\d+)\.png", path.name)
                    assert match is not None
                    _, index, tick = map(int, match.groups())
                    if path not in seen:
                        frames.append((index, tick, path))
                if not frames:
                    time.sleep(.12)
                    continue
                # This process can lag the game. Drop stale backlog and sample
                # the newest complete image for the current save/readback phase.
                index, tick, path = max(frames)
                seen.update(item[2] for item in frames)
                # The guest's small pixel font can turn 000.4 into 600.4 in
                # Vision. Upsample without changing the original evidence PNG.
                with path.open("rb") as capture:
                    header = capture.read(24)
                if len(header) != 24 or header[:8] != b"\x89PNG\r\n\x1a\n":
                    continue
                width, height = struct.unpack(">II", header[16:24])
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError("Native seed OCR exceeded its wall deadline")
                try:
                    converted = subprocess.run(["/usr/bin/sips", "-z", str(height * 2), str(width * 2),
                                                str(path), "--out", str(ocr_input)], capture_output=True,
                                               timeout=min(3, remaining))
                    if converted.returncode:
                        continue
                    remaining = deadline - time.monotonic()
                    if remaining <= 0:
                        raise TimeoutError("Native seed OCR exceeded its wall deadline")
                    ocr = subprocess.run([str(build / "inspect-flight"), str(ocr_input)], text=True,
                                         capture_output=True, timeout=min(8, remaining))
                except subprocess.TimeoutExpired:
                    # One attempt per selected image. Retry the search using
                    # the newest unexamined frame, within the same deadline.
                    print(f"Native seed OCR missed {path.name}; advancing to a fresh frame", flush=True)
                    continue
                if ocr.returncode:
                    continue
                hud = json.loads(ocr.stdout.splitlines()[-1])
                score, distance = hud["score"], hud["distance_tenths_km"]
                if score > 0 and distance > 0 and accept(score, distance):
                    shot = seed / f"fps-seed-{label}.png"
                    shutil.copyfile(path, shot)
                    captured = path.stat().st_mtime_ns
                    print(f"Native seed {label}: score={score} distance_tenths_km={distance} "
                          f"guest_vblank={tick} capture_mtime_unix_ns={captured}", flush=True)
                    return {**hud, "guest_vblank": tick, "frame_index": index,
                            "capture_mtime_unix_ns": captured, "sha256": digest(shot),
                            "ocr_input_sha256": digest(ocr_input),
                            "ocr_input_dimensions": [width * 2, height * 2]}
                time.sleep(.12)

        try:
            first = frame(0, lambda score, distance: distance >= 5, "initial-flight")
            progressed = frame(0, lambda score, distance: score > first["score"]
                               and distance > first["distance_tenths_km"], "progressed-flight")
            request("save")
            saved_phase, saved_tick = marker("saved")
            assert saved_phase == 1 and saved_tick >= progressed["guest_vblank"]
            assert state.is_file() and state.stat().st_size > 0
            state_sha = digest(state)
            later = frame(1, lambda score, distance: score > progressed["score"]
                          and distance >= progressed["distance_tenths_km"] + 8, "later-flight")
            assert later["guest_vblank"] > saved_tick
            request("reload")
            reload_phase, reload_tick = marker("reloaded")
            assert reload_phase == 2 and reload_tick >= later["guest_vblank"]
            readback = frame(2, lambda score, distance: score >= progressed["score"]
                             and progressed["distance_tenths_km"] <= distance < later["distance_tenths_km"],
                             "readback")
            assert readback["guest_vblank"] >= reload_tick
            request("done")
            marker("finished")
            assert app.wait(timeout=min(10, max(.1, deadline - time.monotonic()))) == 0
        finally:
            if app.poll() is None:
                app.terminate()
                try:
                    app.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    app.kill()
                    app.wait()

    assert "Did not load BIOS, using reios" in app_log.read_text()
    assert digest(state) == state_sha
    assert (data / card).stat().st_size == 131072
    shutil.copyfile(state, seed / "flight.state")
    shutil.copyfile(data / card, seed / card)
    assert digest(seed / "flight.state") == state_sha and digest(seed / card) == digest(data / card)
    receipt = {"method": "native-mac-diagnostic", "binary_sha256": expected, "media_sha256": disc_sha,
               "state_sha256": state_sha, "initial_A1_sha256": digest(seed / card), "seed_app_pid": app.pid,
               "builtin_firmware": "reios", "cpu": "native-jit", "graphics": "metal",
               "audio": "coreaudio", "guest_clock_mhz_setting": 200,
               "saved_guest_vblank": saved_tick, "reloaded_guest_vblank": reload_tick,
               "hud": {"first": first, "progressed": progressed, "later": later, "readback": readback}}
    (seed / "native-seed.json").write_text(json.dumps(receipt, indent=2) + "\n")
