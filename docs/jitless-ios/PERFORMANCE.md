# Paired iOS Simulator profiling

Run this after the Release simulator smoke check. For a proposed optimization, compare an unmodified JITless Release build from the same integration base with the candidate Release build. Record each source revision and any dirty patch, dependency revisions, build invocation and settings, Xcode and SDK, and the app and dSYM artifacts. Use the same build options for both builds.

Use one Mac and one fresh, dedicated, booted Simulator for profiling. Use a separate Simulator for smoke testing because the smoke runner leaves Hollycast installed. Keep the host plugged in, quit other workloads, finish builds before measuring, and avoid changing the Mac, simulator model/runtime, or rendering and audio settings between runs. Keep matching dSYMs and check their UUIDs against the executable UUIDs saved by the script. Compare only measurements taken on that Mac and Simulator.

## Run the comparison

1. Use the same locally available single-file Dreamcast image with audible, steady gameplay. Pick a scene that can be reached from a clean launch and left running without input. Write down the scene, how to reach it and any settings that differ from a fresh install. The frame-color smoke fixture can verify rendering and wake-up, but is insufficient for audio or actual game performance.
2. On each launch, set the Performance Overlay to **Full**. Enable **Show Game FPS and VPS** and **Show Output FPS** and keep the same overlay fields on both builds. Use the same renderer, resolution, threaded rendering, frame-skip, speed and VSync settings. Keep audio enabled with the same backend, latency and host output. Enable the usual 100% speed limit and leave fast-forward off. Apply the same settings from a clean start each time. Compare the saved `emu.cfg` files for meaningful differences. Retain a screenshot if a nondefault setting is material.
3. Open Simulator and run this from the repository root with Xcode selected. The script verifies the Simulator's app inventory before each installation and stops if Hollycast is present or the inventory cannot be verified. It installs and removes its own test copy for each run, including that copy's temporary settings and data.

   ```sh
   tools/testing/ios/profile-guest.sh SIMULATOR_UDID \
     /path/to/baseline/Hollycast.app /path/to/candidate/Hollycast.app \
     /path/to/game.cdi /path/to/new-evidence
   ```

4. At each prompt, reproduce the recorded scene and press Return. For each run the script warms up for 30 seconds, captures the overlay and process CPU/RSS every five seconds for 30 seconds, then uses macOS `sample(1)` on that same Simulator app PID for 15 seconds. It collects the app's logs from the launch timestamp through the profiling window. Keep the game running throughout. Pair order alternates to reduce order effects. If you cannot reach the same scene, or a run is interrupted, repeat the comparison. The script preserves evidence from an interrupted run for diagnosis.

## Read the results

- Transcribe the game FPS and VPS from each overlay screenshot separately. Game FPS counts completed non-render-to-texture guest PVR scenes. VPS counts guest video blanks. The resulting rates can legitimately differ. Output FPS counts host presentation when the frontend exposes it. The current iOS GLKit frontend reports that Output FPS is unavailable. Record it as unavailable and do not infer display FPS from the other two metrics.
- Use each run's median Game FPS and VPS and its median CPU usage. Retain peak RSS and the per-run spread. The CPU percentage from `ps` can exceed 100% when multiple threads run. Report all three paired deltas and their variability. Treat differences smaller than repeat-to-repeat variation as inconclusive.
- Review `sample.txt` per thread alongside the FPS, VPS, CPU and RSS observations. Compare symbolized samples in SH-4 dispatch and opcode bodies, PVR/rendering and graphics drivers, AICA and audio, and host/UI work. Record unresolved frames as such. Sample counts show where threads were observed, and can include waits. Keep them separate from CPU measurements and any claim about speedup.
- Record any audible gaps or crackle. Without an audio observation, record acoustic continuity as unverified. Standard builds use the normal audio path and do not collect sample statistics. Run a separate diagnostic session when you need quantitative evidence from Dreamcast audio.

## Simulator audio diagnostic

Launch the Simulator app with `SIMCTL_CHILD_HOLLYCAST_IOS_AUDIO_EVIDENCE=1` set on `xcrun simctl launch`, or set `HOLLYCAST_IOS_AUDIO_EVIDENCE=1` in the XCTest app launch environment. Use a single app PID and record its launch time. Filter that process's unified log for `RemoteIO output supplied`. The report records frames requested by RemoteIO, frames copied from the game with either stereo channel nonzero, frames copied with both channels zero, and silence inserted when the queue ran short. No PCM samples are stored. Use differences between samples and retain start, stop and generation markers.

For Color Test, compare several seconds in the blue and orange modes, then repeat orange after returning from the Home Screen. Exclude measurement windows where `unmeasured_callbacks` increases. A positive nonzero count after foregrounding demonstrates resumed delivery to the output unit. The host speaker and any external audio route require separate observation. Leave the diagnostic disabled in paired performance comparisons.
