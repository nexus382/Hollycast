# Paired iOS Simulator profiling

Run this after the Release simulator smoke check. For a proposed optimization, compare an unmodified JITless Release build from the same integration base with the candidate Release build. Record each source revision and any dirty patch, dependency revisions, build invocation and settings, Xcode and SDK, and the app and dSYM artifacts. Use the same build options for both builds.

Use one Mac and one fresh, dedicated, booted Simulator for profiling. Use a separate Simulator for smoke testing because the smoke runner leaves Hollycast installed. Keep the host plugged in, quit other workloads, finish builds before measuring, and avoid changing the Mac, simulator model/runtime, or rendering and audio settings between runs. Keep matching dSYMs and check their UUIDs against the executable UUIDs saved by the script. Compare only measurements taken on that Mac and Simulator.

## Run the comparison

1. Use the same locally available single-file Dreamcast image with audible, steady gameplay. Pick an active scene with a repeatable route or input sequence. Confirm positive gameplay progression during every measured window. Write down the scene, how to reach it and any settings that differ from a fresh install. The frame-color smoke fixture can verify rendering and wake-up, but is insufficient for audio or actual game performance.
2. On each launch, set the Performance Overlay to **Full**. Enable **Show Game FPS and VPS** and **Show Output FPS** and keep the same overlay fields on both builds. Use the same renderer, resolution, threaded rendering, frame-skip, speed and VSync settings. Keep audio enabled with the same backend, latency and host output. Keep the stock 200 MHz SH-4 clock, 100% speed limit, AICA DSP enabled, and fast-forward off. Use frameskip zero (`ta.skip=0`) and automatic frameskip off (`pvr.AutoSkipFrame=0`) on both builds. Verify the timing log reports `instruction_cost_scale=1` and record the effective DSP setting separately (`dsp=1`). Apply the same settings from a clean start each time. Compare the saved `emu.cfg` files for meaningful differences. Retain a screenshot if a nondefault setting is material.
3. Open Simulator and run this from the repository root with Xcode selected. The script verifies the Simulator's app inventory before each installation and stops if Hollycast is present or the inventory cannot be verified. It installs and removes its own test copy for each run, including that copy's temporary settings and data.

   ```sh
   tools/testing/ios/profile-guest.sh SIMULATOR_UDID \
     /path/to/baseline/Hollycast.app /path/to/candidate/Hollycast.app \
     /path/to/game.cdi /path/to/new-evidence
   ```

4. At each prompt, reproduce the recorded scene and press Return. For each run the script warms up for 30 seconds, captures the overlay and process CPU/RSS every five seconds for 30 seconds, then uses macOS `sample(1)` on that same Simulator app PID for 15 seconds. It collects the app's logs from the launch timestamp through the profiling window. Keep the game running throughout. Pair order alternates to reduce order effects. If you cannot reach the same scene, or a run is interrupted, repeat the comparison. The script preserves evidence from an interrupted run for diagnosis.

## Reproduce a real-game comparison

A fresh checkout can run Gravity Wave from its publicly available disc image. Build the ordinary Simulator Release and run the following on a dedicated Simulator. The script checks the disc digest and uses native touches to verify the title and advancing flight.

```sh
tools/testing/ios/run-gravity-wave.sh "$simulator" "$sim_app" "$new_evidence"
```

For a new JIT control, build the same revision twice for native macOS, using separate build directories and Release, Metal, and `HOLLYCAST_JITLESS=ON` or `OFF`. Enable the recompiler in the JIT build's settings. Load the same game save and memory card on both, replay a recorded route under the settings above, and collect Game FPS from the overlay across three alternating pairs. The timing checker below accepts the measured JIT value. The exact published flight comparison also used a private in-flight state, per-vblank input schedule and frame observer. Those inputs and traces are available in this checkout's `build-verification/game-fps-parity/` directory. A new save or a manual route supplies an independent comparison.

### Automated comparison on a clean Mac

Add `[run-ios-fps]` to the draft pull request body to start the same-runner comparison. The job builds both products, creates one fresh Gravity Wave in-flight save through the iPad app, checks it by reopening it and uses that save and its memory card for all three pairs. It publishes completed guest scene rates, the 95th and 99th percentile and maximum frame gaps, and whether both emulators generated the same scene schedule. A different image or capture ordinal is recorded in the results. The native JIT reference and Simulator use the same Mac. The build, input, source and analysis recipes are included in the [replay instructions](../../tools/testing/ios/gravity-replay/README.md).

Add `[run-ios-sustained]` to measure a separate 25-minute flight in the ordinary Release app. This yields a long-run execution rate and game FPS while a player steers, fights and restarts. It uses its own live route. An exact comparison to JIT uses the saved flight in the paired job.

## Read the results

- Transcribe the game FPS and VPS from each overlay screenshot separately. Game FPS counts completed non-render-to-texture guest PVR scenes. VPS counts guest video blanks. The resulting rates can legitimately differ. Output FPS counts host presentation when the frontend exposes it. The checked iOS Simulator frontends expose no confirmed output presentation rate. Record it as unavailable and do not infer display FPS from the other two metrics.
- Use each run's median Game FPS and VPS and its median CPU usage. Retain peak RSS and the per-run spread. The CPU percentage from `ps` can exceed 100% when multiple threads run. Report all three paired deltas and their variability. Treat differences smaller than repeat-to-repeat variation as inconclusive.
- Review `sample.txt` per thread alongside the FPS, VPS, CPU and RSS observations. Compare symbolized samples in SH-4 dispatch and opcode bodies, PVR/rendering and graphics drivers, AICA and audio, and host/UI work. Record unresolved frames as such. Sample counts show where threads were observed, and can include waits. Keep them separate from CPU measurements and any claim about speedup.
- Record any audible gaps or crackle. Without an audio observation, record acoustic continuity as unverified. Standard builds use the normal audio path and do not collect sample statistics. Run a separate diagnostic session when you need quantitative evidence from Dreamcast audio.

## Measure stock execution

Launch the installed build with timing evidence enabled. Record the PID from the launch response and the local wall-clock bounds of the active gameplay interval. Use the same timestamps for visible checkpoints, and choose an interval long enough to retain at least 28 seconds of telemetry.

```sh
SIMCTL_CHILD_HOLLYCAST_IOS_TIMING_EVIDENCE=1 \
  xcrun simctl launch --terminate-running-process "$simulator" org.hollycast.Hollycast

xcrun simctl spawn "$simulator" log show --start "$from" --end "$to" \
  --process "$pid" --style compact \
  --predicate 'eventMessage BEGINSWITH "JITless timing"' > timing.log
python3 tools/testing/ios/measure-execution.py timing.log --minimum-seconds 28 --require-game-frames
```

The script derives guest SH-4 throughput from scheduler cycle deltas divided by elapsed monotonic time. It uses the app’s raw uptime in nanoseconds when available, falls back to millisecond timestamps on older recordings, and compares integer elapsed time and cycles at the 200 MHz boundary. It also reports guest VPS and, when present for the entire interval, completed game scene FPS. The output includes the lowest, 5th-percentile and highest game FPS across the roughly one-second sample intervals. Individual frame times require a frame-level trace. Use `--require-game-frames` for titles that produce PVR display scenes. Record pauses, continues and restarts when interpreting a full gameplay session. Historical builds charged eight times the stock SH-4 instruction cost. Use revision `10a188190` or newer for stock throughput. The compatibility flag `--legacy-scheduler-only` admits older logs for diagnostics without establishing stock settings.

To enforce both requirements, pass the actual completed game FPS from a matching JIT run. Restore the same scene and input sequence, with the same guest clocks, renderer, DSP and frameskip settings on both runs. Compare the full-precision rates. The checker emits both outcomes in JSON and exits with status 1 when either misses its threshold.

```sh
python3 tools/testing/ios/measure-execution.py timing.log --minimum-seconds 28 \
  --require-full-speed --jit-game-fps "$matched_jit_fps"
```

## Recorded result

The native, rendered Gravity Wave comparison used the same Apple M1 Pro host, Metal renderer, save and successful flight segment. Both builds ran at stock settings with DSP enabled, 640 × 480 internal resolution, VSync and threaded rendering, and zero fixed and automatic frameskip. The JITless executable SHA-256 was `6cbb56a1100e8199e0b4f4ac0506c8f8e817457337d119b91b7fafb8339159ea`. The JIT control executable SHA-256 was `92b9cf5994f4a655c3105a5fb8c483294175dfea58a77fb345e0a7e0c5c35102`. Local evidence is in `build-verification/game-fps-parity/native-gravity-first-analysis.json` and `gravity-scene-cadence.md` in the same directory.

| Native arm64 Release backend | Raw guest SH-4 MHz | Completed game scenes/s |
| --- | ---: | ---: |
| JITless grouped interpreter, source `af8e5f4c3` | 98.356 | 29.480 |
| JIT reference | 199.823 | 50.310 |

The matching 600-guest-vblank windows contained 600 completed game scenes in JITless and 504 in JIT. The grouped interpreter in that 3D flight ran below both targets. A different matched 2D workload approached the native reference after grouped execution. The result applies to the observed workload and settings. Physical-device rates require a separate run.

### Mapped interpreter on iPad Simulator

The later interpreter handles 134 instruction forms in precompiled code and reads instructions from the live guest mapping. A backward branch with a NOP delay slot can enter the short integer groups. The remaining instructions retain per-instruction cycle charging. In a pilot on the same saved Gravity Wave flight, the original grouped iPad interpreter delivered 28.979 completed game frames/s and 96.684 MHz. The mapped iPad pilot reached 59.400 frames/s and 198.180 MHz, with a p95 game-frame interval of 17.66 ms and a maximum of 22.24 ms. Both processed 600 scenes, advanced exactly 2,001,825,280 guest cycles and ended on identical pixels. These are fixed-work diagnostic builds on the iPad (A16) simulator. The native JIT control above processed 504 scenes in its 600-vblank window. The Simulator exposes Metal drawable submission; compositor display timestamps were unavailable. Reproducibility details and per-frame traces are under the checkout's `build-verification/real-2d/native-parity-ios/` directory.

On December 2, the identical mapped diagnostic executable repeated the same flight at 45.561 game frames/s and 152.008 MHz (76.004% of stock). The p95 and longest completed-frame intervals were 24.39 and 36.95 ms. Both runs recorded identical input, cycles, completed scene counts and final pixels. The Mac was connected to power with Low Power Mode enabled during the second session. The first session had no matching host-power record. The observed 13.839 FPS difference prevents a sustained parity claim from the first pilot. [Local evidence procedure](#run-the-comparison)

### Three matched native Metal runs per scene

On December 2, both native arm64 backends used the same integration source tree (`b0eec575bfff6f179bafebc2b2e29d1097266687`), the same frame observer and the same game image, memory card, save, and scheduled controls for each scene. Capture began after 120 warmup vblanks and ended after 600 more. Runs alternated backend order. The M1 Pro was connected to AC power with Low Power Mode enabled. These rows measure native macOS performance. The separate Simulator timings above measure the iOS app.

| Saved game scene | Native JITless FPS, median (range) | Native JIT FPS, median (range) | JITless stock execution, median | Completed display scenes, JITless / JIT |
| --- | ---: | ---: | ---: | ---: |
| Gravity Wave flight | 48.227 (48.022–48.249) | 50.372 (50.317–50.486) | 80.452% | 600 / 504 |

The JITless executable was `67956a5b80dcfc42a08cb28d8e65e3f500a7dac5936427c003a891c4d8d1f8d8`, and the JIT control was `e6256a3fad3fae29326582715227151264a0faa4f8e7c2a9e49b430d2ad0683f`. Per-event traces and build provenance are in the local `build-verification/game-fps-parity/candidate-render/canonical-final-pairs-20261202/` and adjacent `canonical-native-followups-20261202/`. In the flight, the two backends advanced through the same 2,001,825,280 guest cycles and produced different scene counts. Additional locally supplied game scenes and their individual results are documented in the private checkout report.

### Sustained normal Release gameplay

The ordinary iPad (A16) Simulator Release at local revision `e02f4d3ea` completed 25 minutes of Gravity Wave with the stock clock, DSP and native touch controls. Between the first and last timing samples (1,498.401 seconds), it completed 67,946 display scenes at 45.346 game FPS and 75.691842% stock execution (151.384 MHz). The fifth percentile across roughly one-second scene-rate observations was 38.806 FPS and the lowest was 2.817 FPS. The audio callback requested 66,076,618 stereo frames and filled 16,060,237 of them with silence after underruns (24.305%). All 26 checkpoints came from one process. The live flight and boss encounters use different inputs from the saved native JIT segment above. Evidence is under `build-verification/real-2d/normal-gravity-endurance-retry-20261202/sustained/`.

### Short flight on the hosted iPad

The ordinary Release app built from GitHub's test merge `d7bc674b57566f5f442b2646ea6374bd68522975` (branch `389e624ff` on dev `c65f4862e`) started Gravity Wave on the iOS 26.5 iPad (A16) Simulator. From the first confirmed active HUD to the first checkpoint, score went from 1 to 140 and displayed distance went from 0.0 to 2.6 km. The 65 timing samples strictly inside the first 67 seconds cover 66.366 measured seconds in one app process and one timing generation.

| Measurement | Hosted live flight |
| --- | ---: |
| Completed game frames | 1,443 |
| Completed game FPS | 21.743 |
| Guest SH-4 cycles | 4,814,388,992 |
| SH-4 speed | 72.543 MHz (36.272% of stock) |
| Fifth percentile of the roughly one-second game FPS samples | 14.763 |
| RemoteIO frames filled with silence after an underrun | 1,830,480 of 2,876,496 (63.636%) |

The audio row uses 65 consecutive RemoteIO reports inside the game timing window, from the same callback generation, with no unmeasured callbacks. The longer test subsequently failed its progress assertion. This interval measures a short live route, with no matched JIT interval on that runner. The public job's Release review artifact contains the timing log and native gameplay checkpoints. [Hosted iPad run](https://github.com/nexus382/Hollycast/actions/runs/46834582864/job/143299759957)

### 25-minute flight on the hosted iPad

The ordinary Release app built from GitHub's test merge `e4a6f7042d9ba329c9eaa88787c06e118afbb323` (branch `e239acc8b` on dev `a4a54fefb`) completed a 25-minute Gravity Wave flight on the hosted iPad (A16), iOS 26.5. The test observed the active HUD 130 times, verified three defeats and retries, and captured 25 progress checkpoints. All 1,468 timing samples came from one process. The final checkpoint showed 80 points at 1.5 km after a retry. [Release job and downloadable evidence](https://github.com/nexus382/Hollycast/actions/runs/46896274145/job/143513409330)

| Measurement | Hosted 25-minute flight |
| --- | ---: |
| Measured time | 1,509.092 seconds |
| Completed game frames | 32,014 |
| Completed game FPS | 21.214 |
| Guest SH-4 cycles | 106,914,136,896 |
| SH-4 speed | 70.847 MHz (35.423333% of stock) |
| Fifth percentile across roughly one-second game FPS samples | 12.795 |
| Lowest and highest rates across those samples | 4.695–37.438 FPS |
| RemoteIO frames filled with silence after an underrun | 42,902,221 of 66,473,635 (64.540%) |

The 1,478 audio reports inside the flight boundaries cover 1,508.762 seconds with no unmeasured callbacks. Audio supplied 23,504,109 nonzero game frames and 67,305 zero-valued game frames. Sampled process memory rose from 129,440 KiB to 160,496 KiB and peaked at 318,176 KiB. An independent rerun of the original rate calculation reproduced the archived JSON byte for byte. Reprocessing the same timestamps at nanosecond precision gives 35.423331% of stock and 21.214080 FPS. This live flight missed the stock-speed gate. The same revision's separate matched-JIT job timed out creating its save before any measured trial. Frame-level pacing and JIT parity require the matched replay described above.

## Local iPad with Low Power Mode off

The M1 Pro on AC power ran three alternating pairs of the production mapped interpreter and a candidate that keeps the SH-4 instruction address in a local variable. The iOS 26.5 iPad (A16) restored the same Gravity Wave save, card and scheduled controls each time. Every iPad run advanced 2,001,825,280 guest cycles, processed 600 game frames, and ended on the same 640 × 480 checkpoint. A separate set of three native macOS JIT controls on this Mac used the same fixtures, power setting, clocks, audio and rendering configuration. Each JIT run processed 504 guest scenes in the same 600-video-blank window.

| Trial | Production iPad FPS | Candidate iPad FPS | Native JIT FPS | Production SH-4 MHz | Candidate SH-4 MHz |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1 | 57.1332 | 59.4399 | 50.3968 | 190.6179 | 198.3139 |
| 2 | 59.4792 | 59.9997 | 50.3607 | 198.4450 | 200.1814 |
| 3 | 59.1331 | 59.9993 | 50.3735 | 197.2903 | 200.1800 |

All six iPad flights exceeded the measured native JIT frame rate numerically. The different guest frame sequence, viewport and capture ordinal limit cross-backend visual comparisons. The production interpreter missed the 200 MHz threshold in all three runs. The candidate cleared it twice. Its longest intervals between completed game frames were 50.005, 18.855 and 17.193 ms, compared with 96.473, 22.159 and 87.987 ms in production. The candidate remains experimental while stock speed and frame pacing across titles are under evaluation. Raw timing, fixture and build receipts are in the private checkout under `build-verification/stable-ios-26-5/open-lid-recovery/first-after-lid-open/` and `build-verification/game-fps-parity/candidate-render/open-lid-lpm0-jit-plan/`.

### Ordinary local Release over 25 minutes

The standard Release executable `f478316025c99cd17f0d5f38059b793e3688aba376fa0a125378f7f77980cfc3` ran Gravity Wave on a fresh iOS 26.5 iPad (A16) Simulator with Low Power Mode off. The process log confirms REIOS, SH-4 interpretation, ARM7 interpretation and DSP interpretation. The test observed an active HUD 196 times, recorded 25 progress checkpoints and 20 defeats and retries, and finished showing 129 points at 2.3 km.

| Measurement | Local normal Release |
| --- | ---: |
| Measured seconds | 1,501.223 |
| Completed game frames | 79,348 |
| Completed game FPS | 52.856 |
| Guest cycles | 264,988,248,000 |
| Effective SH-4 speed | 176.515 MHz (88.257449% of stock) |
| Fifth percentile across roughly one-second game FPS samples | 35.821 |
| Lowest roughly one-second rate | 10.784 FPS |
| RemoteIO frames filled with silence after an underrun | 7,771,097 of 66,203,155 (11.738%) |

All 1,489 timing reports came from one process and every interval contained completed scenes. Within the flight window, 1,491 successive audio reports supplied 58,196,657 nonzero and 235,401 zero-valued game frames, with no unmeasured callbacks. Memory peaked at 720,672 KiB across 53 samples from launch through the end of the session. A small host-side test matcher compiled for approximately two seconds during capture. The reported rates include that interval. The result is a live route with defeats and retries. Use the separate fixed-work trials to compare with JIT. Local evidence is under `build-verification/stable-ios-26-5/open-lid-recovery/normal-gravity-lpm0-01/`.

## Simulator audio diagnostic

Launch the Simulator app with `SIMCTL_CHILD_HOLLYCAST_IOS_AUDIO_EVIDENCE=1` set on `xcrun simctl launch`, or set `HOLLYCAST_IOS_AUDIO_EVIDENCE=1` in the XCTest app launch environment. Use a single app PID and record its launch time. Filter that process's unified log for `RemoteIO output supplied`. The report records frames requested by RemoteIO, frames copied from the game with either stereo channel nonzero, frames copied with both channels zero, and silence inserted when the queue ran short. No PCM samples are stored. Use differences between samples and retain start, stop and generation markers.

For Color Test, compare several seconds in the blue and orange modes, then repeat orange after returning from the Home Screen. Exclude measurement windows where `unmeasured_callbacks` increases. A positive nonzero count after foregrounding demonstrates resumed delivery to the output unit. The host speaker and any external audio route require separate observation. Keep instrumentation identical across both sides of any audio comparison. Report deltas for nonzero frames, intentional zero frames and underruns within the same callback generation, and exclude failed sessions or intervals with unmeasured callbacks.
