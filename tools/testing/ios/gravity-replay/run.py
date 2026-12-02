# SPDX-License-Identifier: GPL-2.0-or-later
"""Generate a fresh native flight save, then alternate same-host real-scene replays."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import time

from analyze import read_trial
from pc_comparison import compare_set
from native_seed import create as create_native_seed

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("device")
parser.add_argument("build", type=Path)
parser.add_argument("overlay_manifest", type=Path)
parser.add_argument("evidence", type=Path)
args = parser.parse_args()
build, out = args.build.resolve(), args.evidence.resolve()
out.mkdir()
BUNDLE = "org.hollycast.Hollycast"
TITLE = "Gravity Wave"
DISC = TITLE + ".cdi"
CARD = "IND-108505_vmu_save_A1.bin"
AUTOSLOT = TITLE + "_10.state"
CDI_SHA = "e07ad57e6e1740c1b86c3cc0d93c779412e4e564b37e13a0d25c1e64f0a82d01"
CDI_URL = "https://github.com/richstokes/dreamcast-homebrew/releases/download/continuous/gravity-wave.cdi"
CDI_SOURCE = "https://github.com/richstokes/dreamcast-homebrew/tree/54657e143d8f6c18779d649387caa5743c3f6a6d"
clean_env = {k: v for k, v in os.environ.items() if not (k.startswith("HOLLYCAST_") or k.startswith("SIMCTL_CHILD_HOLLYCAST_"))}


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def tool(*keys, timeout=45, extra=None, check=True):
    try:
        return subprocess.run(keys, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env={**clean_env, **(extra or {})},
                              text=True, check=check, timeout=timeout)
    except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as error:
        output = error.stdout or ""
        if isinstance(output, bytes):
            output = output.decode(errors="replace")
        if output:
            print(output, flush=True)
        raise


def sim(*keys, extra=None, check=True, timeout=45):
    return tool("xcrun", "simctl", *keys, extra=extra, check=check, timeout=timeout).stdout.strip()

def archive_ios_log(device, pid, started, destination):
    if pid is None:
        return
    command = ("xcrun", "simctl", "spawn", device, "log", "show", "--start", started,
               "--process", pid, "--info", "--style", "compact")
    try:
        with destination.open("w") as log:
            try:
                result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT,
                                        env=clean_env, timeout=8, check=False)
                if result.returncode:
                    print(f"Optional unified log exited with status {result.returncode}.", file=log)
            except (OSError, subprocess.TimeoutExpired) as error:
                print(f"Optional unified log unavailable: {error}", file=log)
    except OSError as error:
        print(f"Optional unified log could not be saved: {error}", flush=True)

def booted_inventory(expected_udid, expected_runtime, expected_type, query):
    for attempt in range(1, 3):
        try:
            raw = query("list", "devices", "booted", "-j", timeout=75)
            break
        except subprocess.TimeoutExpired:
            print(f"Simulator inventory attempt {attempt}/2 exceeded 75 seconds.", flush=True)
            if attempt == 2:
                raise
    info = json.loads(raw)
    booted = [(runtime, device) for runtime, devices in info["devices"].items()
              for device in devices if device["state"] == "Booted"]
    if len(booted) == 1:
        runtime, device = booted[0]
        if (runtime == expected_runtime and device["udid"] == expected_udid
                and device["deviceTypeIdentifier"] == expected_type and device["isAvailable"] is True):
            return raw
    raise RuntimeError(f"Expected only booted {expected_udid} ({expected_runtime}, {expected_type}): {raw}")


def data():
    return Path(sim("get_app_container", args.device, BUNDLE, "data"))


def stop_ios(pid):
    sim("terminate", args.device, BUNDLE, check=False)
    if not pid:
        return
    for _ in range(40):
        process = tool("/bin/ps", "-p", pid, "-o", "pid=", check=False)
        if process.returncode:
            return
        time.sleep(.15)
    raise RuntimeError(f"iOS app {pid} still running; refuse an overlapping trial")


def config(backend):
    return f"""[config]
PerGameVmu = yes
Dreamcast.AutoLoadState = yes
Dreamcast.AutoSaveState = no
Dynarec.Enabled = {'yes' if backend == 'jit' else 'no'}
Sh4Clock = 200
pvr.rend = 7
rend.ThreadedRendering = yes
aica.DSPEnabled = yes
aica.BufferSize = 2822
rend.Resolution = 480
ta.skip = 0
pvr.AutoSkipFrame = 0
rend.vsync = yes
rend.TextureFiltering = 0

[window]
width = 1180
height = 820
fullscreen = no
maximized = no

[hollycast]
SetupChecklistPending = no

[audio]
backend = coreaudio
"""


def wait_result(directory, process=None):
    end = time.monotonic() + 110
    while time.monotonic() < end:
        if all((directory / name).is_file() and (directory / name).stat().st_size
               for name in ("trace.tsv", "guest-frame-native.png")):
            return
        if process and process.poll() is not None:
            raise RuntimeError("Native game terminated before completing replay")
        time.sleep(0.3)
    raise TimeoutError(f"Missing replay at {directory}")


def launch_ios(environment=None, *, timeout=45):
    result = tool("xcrun", "simctl", "launch", args.device, BUNDLE, extra=environment,
                  check=False, timeout=timeout)
    receipt = result.stdout.strip()
    matches = re.findall(rf"^{re.escape(BUNDLE)}:[ \t]*(\d+)$", receipt, re.MULTILINE)
    if result.returncode or len(matches) != 1:
        raise RuntimeError(f"Simulator did not report the Hollycast process ID: {receipt}")
    return matches[0]


assert tool("/usr/bin/uname", "-m").stdout.strip() == "arm64"
# The workflow already waited for bootstatus on the fresh, explicitly created UDID.
# Use one validated inventory for both the preflight and the archived evidence.
(out/"simulator.json").write_text(booted_inventory(
    args.device, os.environ["GRAVITY_RUNTIME"], os.environ["GRAVITY_DEVICE_TYPE"], sim) + "\n")
for filename, command in (("host.txt", ("/usr/bin/sw_vers",)), ("xcode.txt", ("xcodebuild", "-version"))):
    (out/filename).write_text(tool(*command).stdout)

products = {"canonical": build/"ios.app/Hollycast", "candidate": build/"ios-candidate.app/Hollycast",
            "jit": build/"mac/Hollycast.app/Contents/MacOS/Hollycast"}
provenance = json.loads((build/"pc-provenance.json").read_text())
assert provenance["products"] == {str(path.relative_to(build)): sha(path) for path in products.values()}
for line in (build/"products.sha256").read_text().splitlines():
    expected, name = line.split("  ", 1)
    assert sha(Path(name)) == expected
overlay = json.loads(args.overlay_manifest.read_text())
shutil.copyfile(args.overlay_manifest, out/"overlay.json")
assert provenance["source_revision"] == overlay["revision"] and provenance["source_tree"] == overlay["source_tree"]
assert provenance["hook_sha256"] == overlay["hook_sha256"]
disc = out/DISC
tool("curl", "--fail", "--location", "--silent", "--show-error", "--retry", "2", "--max-time", "90",
     CDI_URL, "--output", str(disc), timeout=110)
assert sha(disc) == CDI_SHA

seed = out/"seed"
seed.mkdir()
print("Creating a fresh flight seed with real native VBlank input and a normal save/readback", flush=True)
create_native_seed(build, seed, disc, config("jit"), clean_env, CDI_SHA, CARD)
assert (seed/CARD).stat().st_size == 131072
seed_receipt = json.loads((seed/"native-seed.json").read_text())
fixture = {"seed_method": "native-mac-diagnostic", "media_url": CDI_URL, "source": CDI_SOURCE,
           "license": "MIT", "disc_sha256": CDI_SHA, "state_sha256": sha(seed/"flight.state"),
           "initial_A1_sha256": sha(seed/CARD)}
assert seed_receipt["method"] == fixture["seed_method"] and seed_receipt["media_sha256"] == CDI_SHA
assert all(seed_receipt[key] == fixture[key] for key in ("state_sha256", "initial_A1_sha256"))
(out/"fixture.json").write_text(json.dumps(fixture, indent=2)+"\n")
ios_installed = False


def checkpoint_hud(inspector, image, seed_hud):
    # These timed products save the pinned game's original 640×480 framebuffer.
    # Anchored pixel evidence resolves Vision failures and numeric disagreements.
    fixed = tool(str(inspector), str(image), "--checkpoint-hud", timeout=8)
    hud = json.loads(fixed.stdout.splitlines()[-1])
    score, distance = hud["score"], hud["distance_tenths_km"]
    min_score = max(0, (max(0, distance * 100 - 50) * 55) // 1000 - 2)
    if not (score >= min_score and score > seed_hud["score"] and distance > seed_hud["distance_tenths_km"]):
        raise ValueError(f"Checkpoint did not show plausible advancement from the seed: {hud}")
    try:
        vision = tool(str(inspector), str(image), timeout=12, check=False)
        if not vision.returncode and json.loads(vision.stdout.splitlines()[-1]) == hud:
            return hud, "vision_and_fixed_geometry"
    except (subprocess.TimeoutExpired, IndexError, ValueError):
        pass
    return hud, "fixed_geometry"


def trial(pair, order, lane):
    global ios_installed
    backend = "jit" if lane == "jit" else "interpreter"
    evidence=out/f"pair-{pair}-{lane}"; evidence.mkdir()
    print(f"Set {pair}: starting {lane}", flush=True)
    if backend == "interpreter":
        # Canonical and candidate each begin in a newly installed app container.
        # Keep and restore the same seed outside the Simulator for every trial.
        if ios_installed:
            sim("uninstall", args.device, BUNDLE, timeout=90)
        sim("install", args.device, str(products[lane].parent), timeout=90)
        ios_installed = True
        docs = data()/"Documents"
        docs.mkdir(exist_ok=True)
        assert not list(docs.iterdir()), "Replay requires a clean app container"
        installed = Path(sim("get_app_container", args.device, BUNDLE, "app"))/"Hollycast"
        assert sha(installed) == sha(products[lane])
        shutil.copyfile(disc, docs/DISC)
        assert sha(docs/DISC) == CDI_SHA
    profile=evidence/"profile"; profile.mkdir()
    content = docs if backend=="interpreter" else profile/"data"
    content.mkdir(exist_ok=True)
    config_path=(docs if backend=="interpreter" else profile)/"emu.cfg"
    config_path.write_text(config(backend))
    shutil.copyfile(config_path, evidence/"emu.cfg")
    state=content/AUTOSLOT
    shutil.copyfile(seed/"flight.state", state)
    shutil.copyfile(seed/CARD, content/CARD)
    assert sha(state)==sha(seed/"flight.state") and sha(content/CARD)==sha(seed/CARD)
    metadata={"scene":"gravity-flight","pair":pair,"order":order,"expected_backend":backend,
              "loaded_state": str(state), "loaded_content": str(docs/DISC if backend=="interpreter" else disc),
              "source_tree": overlay["source_tree"], "hook_sha256":overlay["hook_sha256"],
              "lane": lane, "executable_sha256":sha(products[lane]),
              "mapped_header_sha256": (provenance["candidate_header_sha256"] if lane == "candidate"
                                        else provenance["canonical_header_sha256"] if lane == "canonical" else None),
              "state_sha256":sha(state),"initial_vmu_a1_sha256":sha(content/CARD),
              "disc_sha256":CDI_SHA,"config_sha256":sha(config_path)}
    (evidence/"manifest.json").write_text(json.dumps(metadata,indent=2)+"\n")
    if backend=="interpreter":
        observed=data()/"tmp"/f"portable-replay-{pair}-{lane}"
        observed.mkdir(parents=True)
        pid=None
        started=time.strftime("%Y-%m-%d %H:%M:%S%z")
        try:
            pid=launch_ios({"SIMCTL_CHILD_HOLLYCAST_PRIVATE_REPLAY_AUTOLOAD":"1",
                            "SIMCTL_CHILD_HOLLYCAST_PRIVATE_REPLAY_GAME":"gravity-wave",
                            "SIMCTL_CHILD_HOLLYCAST_FPS_PARITY_STATE":str(state),"SIMCTL_CHILD_HOLLYCAST_FPS_PARITY_OUT":str(observed)}, timeout=120)
            wait_result(observed)
            assert sha(installed) == metadata["executable_sha256"]
            metadata["app_pid"] = int(pid)
            (evidence/"manifest.json").write_text(json.dumps(metadata,indent=2)+"\n")
            for name in ("trace.tsv","guest-frame-native.png"):
                shutil.copyfile(observed/name,evidence/name)
            assert sha(docs/DISC)==CDI_SHA
        finally:
            stop_ios(pid)
            archive_ios_log(args.device, pid, started, evidence/"app.log")
    else:
        env={**clean_env,"HOLLYCAST_FPS_PARITY_ROOT":str(profile),"HOLLYCAST_FPS_PARITY_STATE":str(state),
             "HOLLYCAST_FPS_PARITY_OUT":str(evidence)}
        with (evidence/"app.log").open("w") as log:
            proc=subprocess.Popen([str(products[lane]),str(disc)],cwd=profile,env=env,stdout=log,stderr=subprocess.STDOUT)
            try:
                wait_result(evidence,proc)
            finally:
                if proc.poll() is None:
                    proc.terminate()
                    try:
                        proc.wait(timeout=7)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait()
    analysis=read_trial(evidence)
    screenshot = evidence/"guest-frame-native.png"
    hud, hud_method = checkpoint_hud(build/"inspect-flight", screenshot, seed_receipt["hud"]["readback"])
    assert sha(screenshot) == analysis["screenshot_sha256"]
    (evidence/"hud.json").write_text(json.dumps({**hud, "method": hud_method,
                                                  "screenshot_sha256": analysis["screenshot_sha256"]}, indent=2)+"\n")
    analysis["active_flight_hud"] = hud
    analysis["active_flight_hud_method"] = hud_method
    (evidence/"analysis.json").write_text(json.dumps(analysis,indent=2)+"\n")
    return analysis


print("Native save and readback verified; starting nine timed replays", flush=True)
results = []
for pair in range(1, 4):
    order = ("canonical", "candidate", "jit") if pair % 2 else ("jit", "candidate", "canonical")
    variants = {lane: trial(pair, order, lane) for lane in order}
    results.append(compare_set(pair, order, variants))
    (out/"comparisons.json").write_text(json.dumps(results, indent=2)+"\n")
    print(f"Completed set {pair}", flush=True)
