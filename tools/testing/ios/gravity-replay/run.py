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

def booted():
    info = json.loads(sim("list", "devices", "booted", "-j"))
    return [device["udid"] for devices in info["devices"].values() for device in devices if device["state"] == "Booted"]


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
assert booted() == [args.device]
for filename, command in (("host.txt", ("/usr/bin/sw_vers",)), ("xcode.txt", ("xcodebuild", "-version")),
                          ("simulator.json", ("xcrun", "simctl", "list", "devices", "booted", "-j"))):
    (out/filename).write_text(tool(*command).stdout)
products = {"interpreter": build/"ios.app/Hollycast", "jit": build/"mac/Hollycast.app/Contents/MacOS/Hollycast"}
for line in (build/"products.sha256").read_text().splitlines():
    expected, name = line.split("  ", 1)
    assert sha(Path(name)) == expected
overlay = json.loads(args.overlay_manifest.read_text())
shutil.copyfile(args.overlay_manifest, out/"overlay.json")
disc = out/DISC
tool("curl", "--fail", "--location", "--silent", "--show-error", "--retry", "2", "--max-time", "90",
     CDI_URL, "--output", str(disc), timeout=110)
assert sha(disc) == CDI_SHA

sim("install", args.device, str(build/"ios.app"), timeout=90)
docs = data()/"Documents"
docs.mkdir(exist_ok=True)
assert not list(docs.iterdir()), "Seed test requires a fresh task-owned simulator app container"
shutil.copyfile(disc, docs/DISC)
ios_binary = Path(sim("get_app_container", args.device, BUNDLE, "app"))/"Hollycast"
assert sha(ios_binary) == sha(products["interpreter"])
runner, = (build/"native-checks/Build/Products").glob("NativeChecks_iphonesimulator*.xctestrun")
seed = out/"seed"
seed.mkdir()
# The cold-start workflow tests the checklist separately. This private
# benchmark container starts from normal saved preferences, then uses the
# ordinary library, controller input, and save/load UI to produce its seed.
seed_config = seed/"seed-preferences.cfg"
seed_config.write_text("""[config]
Dynarec.Enabled = no
Sh4Clock = 200
aica.DSPEnabled = yes
UseReios = yes

[hollycast]
SetupChecklistPending = no

[updates]
startup = no
""")
shutil.copyfile(seed_config, docs/"emu.cfg")
print("Launching the ordinary iPad app to create the verified flight seed", flush=True)
pid = launch_ios(timeout=120)
try:
    print(f"Running the native flight seed test on app PID {pid}", flush=True)
    command = ["xcodebuild", "test-without-building", "-xctestrun", str(runner), "-destination",
               f"platform=iOS Simulator,id={args.device}", "-parallel-testing-enabled", "NO",
               "-only-testing:NativeChecks/NativeChecks/testSavePortableGravityFlight",
               "-resultBundlePath", str(seed/"native.xcresult")]
    with (seed/"native.log").open("w") as log:
        result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, env=clean_env,
                                timeout=320, check=False)
    assert not result.returncode, "The native seed test failed before completing the verified save"
    assert tool("/bin/ps", "-p", pid, "-o", "pid=").stdout.strip() == pid
finally:
    stop_ios(pid)
states = sorted(docs.glob("*.state"))
assert len(states)==1 and states[0].name == TITLE+".state" and states[0].stat().st_size>0, states
assert (docs/CARD).stat().st_size == 131072
shutil.copyfile(states[0], seed/"flight.state")
shutil.copyfile(docs/CARD, seed/CARD)
(out/"fixture.json").write_text(json.dumps({"media_url": CDI_URL, "source": CDI_SOURCE, "license": "MIT", "disc_sha256": CDI_SHA, "state_sha256": sha(seed/"flight.state"),
                                           "initial_A1_sha256": sha(seed/CARD)}, indent=2)+"\n")


def trial(pair, order, backend):
    evidence=out/f"pair-{pair}-{backend}"; evidence.mkdir()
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
              "executable_sha256":sha(products[backend]),"state_sha256":sha(state),"initial_vmu_a1_sha256":sha(content/CARD),
              "disc_sha256":CDI_SHA,"config_sha256":sha(config_path)}
    (evidence/"manifest.json").write_text(json.dumps(metadata,indent=2)+"\n")
    if backend=="interpreter":
        observed=data()/"tmp"/f"portable-replay-{pair}"
        observed.mkdir(parents=True)
        pid=None
        started=time.strftime("%Y-%m-%d %H:%M:%S%z")
        try:
            pid=launch_ios({"SIMCTL_CHILD_HOLLYCAST_PRIVATE_REPLAY_AUTOLOAD":"1",
                            "SIMCTL_CHILD_HOLLYCAST_PRIVATE_REPLAY_GAME":"gravity-wave",
                            "SIMCTL_CHILD_HOLLYCAST_FPS_PARITY_STATE":str(state),"SIMCTL_CHILD_HOLLYCAST_FPS_PARITY_OUT":str(observed)}, timeout=120)
            wait_result(observed)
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
            proc=subprocess.Popen([str(products[backend]),str(disc)],cwd=profile,env=env,stdout=log,stderr=subprocess.STDOUT)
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
    hud_result = tool(str(build / "inspect-flight"), str(evidence / "guest-frame-native.png"))
    hud = json.loads(hud_result.stdout.splitlines()[-1])
    (evidence / "hud.json").write_text(json.dumps(hud, indent=2) + "\n")
    analysis["active_flight_hud"] = hud
    (evidence/"analysis.json").write_text(json.dumps(analysis,indent=2)+"\n")
    return analysis


print("Native save and readback verified; starting the six timed replays", flush=True)
results=[]
for pair in range(1,4):
    order=("jit","interpreter") if pair%2 else ("interpreter","jit")
    variants={backend:trial(pair,order,backend) for backend in order}
    native, ios=variants["jit"],variants["interpreter"]
    for key in ("guest_cycles", "control_sequence_sha256", "controls_through_window_sha256"):
        assert native[key]==ios[key],key
    for key in ("state_sha256","initial_vmu_a1_sha256","disc_sha256"):
        assert native["manifest"][key]==ios["manifest"][key],key
    result={"pair":pair,"jit":native,"interpreter":ios,
            "stock_execution_pass":ios["guest_mhz"]>=200,
            "same_scene_pattern":native["source_cohort"]["scenes_per_source_vblank"]==ios["source_cohort"]["scenes_per_source_vblank"],
            "same_capture_point":all(native["source_cohort"][k]==ios["source_cohort"][k] for k in ("capture_source_vblank","capture_scene_index_at_vblank")),
            "same_capture_bytes":native["screenshot_sha256"]==ios["screenshot_sha256"]}
    result["jit_frame_rate_pass"] = (
        ios["processed"]["fps"] >= native["processed"]["fps"]
        and ios["source_cohort"]["processed_scenes_per_second"] >= native["source_cohort"]["processed_scenes_per_second"]
    )
    assert ios["direct_framebuffer_count"] == native["direct_framebuffer_count"] == 0, "Expected PVR scenes"
    results.append(result)
    (out/"comparisons.json").write_text(json.dumps(results,indent=2)+"\n")
    print(f"Completed pair {pair}",flush=True)
