# SPDX-License-Identifier: GPL-2.0-or-later
"""Collect a fresh public title seed through the native app's normal state operations."""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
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
    counts = {}
    input_stop_requested = False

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

        def reject(phase, index, tick, path, reason):
            key = f"phase_{phase}:{reason}"
            counts[key] = counts.get(key, 0) + 1
            # At most the first and latest rejected original PNG per phase.
            for suffix in ("first", "latest"):
                target = seed / f"rejected-phase-{phase}-{suffix}.png"
                if suffix == "first" and target.exists():
                    continue
                shutil.copyfile(path, target)
                (target.with_suffix(".json")).write_text(json.dumps(
                    {"frame_index": index, "guest_vblank": tick, "reason": reason,
                     "capture_mtime_unix_ns": path.stat().st_mtime_ns, "sha256": digest(path)}) + "\n")

        def frame(phase, accept):
            nonlocal input_stop_requested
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
                # Select the latest two completed captures. Stale backlog cannot
                # consume the deadline, and one stalled sample cannot kill it.
                batch = sorted(frames)[-2:]
                seen.update(frames_item[2] for frames_item in frames)
                for index, tick, path in batch:
                    check()
                    remaining = deadline - time.monotonic()
                    if remaining <= 0:
                        raise TimeoutError("Native seed OCR exceeded its wall deadline")
                    try:
                        ocr = subprocess.run([str(build / "inspect-flight"), str(path), "--seed-hud"],
                                             text=True, capture_output=True, timeout=min(8, remaining))
                    except subprocess.TimeoutExpired:
                        reject(phase, index, tick, path, "timeout")
                        print(f"Native seed OCR missed {path.name}; advancing to a fresh frame", flush=True)
                        continue
                    if ocr.returncode:
                        reject(phase, index, tick, path, "unrecognized_hud")
                        continue
                    hud = json.loads(ocr.stdout.splitlines()[-1])
                    score, distance = hud["score"], hud["distance_tenths_km"]
                    # Pinned game source awards 0.055 score per travelled metre
                    # plus bonuses. The one-decimal km HUD rounds by ±50 m.
                    # Two points cover float/integer accumulation at the lower edge.
                    min_score = max(0, (max(0, distance * 100 - 50) * 55) // 1000 - 2)
                    if not (score > 0 and distance >= 0 and score >= min_score):
                        reject(phase, index, tick, path, "implausible_hud")
                        continue
                    if phase == 0 and not input_stop_requested:
                        request("input-stop")
                        input_stop_requested = True
                        print(f"Native seed A release requested from frame={index} vblank={tick}", flush=True)
                    if distance > 0 and accept(score, distance):
                        # Let the caller consume any unprocessed newer sample.
                        seen.difference_update(item[2] for item in batch if item[0] > index)
                        return {**hud, "guest_vblank": tick, "frame_index": index,
                                "capture_mtime_unix_ns": path.stat().st_mtime_ns}, path
                    reject(phase, index, tick, path, "milestone_pending")

        def retain(sample, label):
            hud, path = sample
            shot = seed / f"fps-seed-{label}.png"
            assert not shot.exists()
            shutil.copyfile(path, shot)
            print(f"Native seed {label}: {json.dumps(hud)}", flush=True)
            return {**hud, "sha256": digest(shot)}

        try:
            anchor = frame(0, lambda score, distance: distance >= 5)
            while True:
                next_frame = frame(0, lambda score, distance: distance >= 5)
                earlier, now = anchor[0], next_frame[0]
                if now["score"] > earlier["score"] and now["distance_tenths_km"] > earlier["distance_tenths_km"]:
                    first = retain(anchor, "initial-flight")
                    progressed = retain(next_frame, "progressed-flight")
                    break
                # Replace a stale or noisy anchor so it can never permanently
                # set the threshold for the next recognized image.
                anchor = next_frame
            request("save")
            saved_phase, saved_tick = marker("saved")
            assert saved_phase == 1 and saved_tick >= progressed["guest_vblank"]
            assert state.is_file() and state.stat().st_size > 0
            state_sha = digest(state)
            later = retain(frame(1, lambda score, distance: score > progressed["score"]
                                 and distance >= progressed["distance_tenths_km"] + 8), "later-flight")
            assert later["guest_vblank"] > saved_tick
            request("reload")
            reload_phase, reload_tick = marker("reloaded")
            assert reload_phase == 2 and reload_tick >= later["guest_vblank"]
            readback = retain(frame(2, lambda score, distance: score >= progressed["score"]
                                    and progressed["distance_tenths_km"] <= distance < later["distance_tenths_km"]),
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

            (seed / "native-seed-samples.json").write_text(json.dumps(
                {"rejected_samples": counts, "distinct_capture_files_examined_or_skipped": len(seen),
                 "input_stop_requested": input_stop_requested}, indent=2) + "\n")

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
