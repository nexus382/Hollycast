# iOS Simulator smoke test

Use a Mac with full Xcode, an installed iOS Simulator runtime, CMake with Xcode generator support, Node.js, and the repository's submodules. Use a dedicated Simulator to keep the fixture and its save states separate from other libraries. The Simulator preset builds for Apple Silicon by default. Pass `-DCMAKE_OSX_ARCHITECTURES=x86_64` at configure time on an Intel Mac.

```sh
git submodule update --init --recursive
cmake --preset ios-simulator
cmake --build --preset ios-simulator
xcrun simctl list devices booted
```

For a Debug build, use `cmake --build --preset ios-simulator-debug` and select `build-ios-simulator/Debug-iphonesimulator/Hollycast.app`. Use the same configuration for both sides of a comparison.

Boot a device in Xcode or Simulator if the list is empty. From the repository root, give the smoke runner that device's exact UDID, the built Simulator app, and a fresh evidence directory. If Xcode places the bundle elsewhere, use the actual `Hollycast.app` path.

```sh
tools/testing/ios/simulator-smoke.sh YOUR_SIMULATOR_UDID \
  build-ios-simulator/Release-iphonesimulator/Hollycast.app \
  /tmp/hollycast-ios-smoke
```

The runner checks the Mach-O platform in every slice and requires `IOSSIMULATOR`. Both physical iPhones and Apple Silicon Simulators use arm64. The platform check distinguishes those artifacts before installation. The runner then stages the fixture in the app's Documents directory and starts a fresh process through `simctl launch --terminate-running-process`. It captures the binary hash, device list, launch response, screenshots after two and six seconds, a process check, and a filtered unified log. Installation preserves the app's data. Use a newly created Simulator if you need first-install and onboarding coverage. Inspect both screenshots for the library or onboarding and check the log for startup errors.

## Guest checkpoints

The runner generates an original GDI from `tools/testing/ios/make-color-test.mjs`. It contains no BIOS, downloaded art, commercial game data, or licensed SDK content. The title uses the built-in HLE BIOS. For a standalone copy, run `node tools/testing/ios/make-color-test.mjs NEW_OUTPUT_DIRECTORY` and keep the GDI beside its three tracks.

1. Finish onboarding if shown. Open **Hollycast Color Test** in the library and choose to start fresh if asked. If this Simulator already has a Dreamcast BIOS configured, turn on **HLE BIOS** for the test. Use a standard controller in port A and make sure sound is enabled.
2. Verify that the guest alternates two cool blue shades about twice per second. Capture a short screen recording or sequential screenshots after the in-game overlay appears. A static screen, startup alert, or library view does not count as guest frames.
3. Use Simulator's pointer to tap the on-screen **A** button. The guest should latch into alternating warm orange shades with a quiet continuous tone. Releasing A should preserve that mode. Tap A again and look for the blue shades and silence. Record the visible response and whether you heard the tone separately. Simulator screen recordings are evidence of the display.
4. While the guest is orange, select **Save State** from the in-game menu and note the slot. Return to the guest and toggle it blue. Load the same slot and check that the orange state and tone return. Cold-launch the app again and repeat the load to verify persistence. Record any save/load dialog or error.
5. With the guest running, return to the Simulator Home Screen, wait at least ten seconds, and reopen Hollycast. Record whether the guest resumes, whether the phase is moving, and whether touch and audio still work. Count any unintended resets, stalls, or audio interruptions. Do not use terminate or relaunch commands to simulate backgrounding.
6. Leave the fixture running for 25 minutes at normal speed. Record start/end screenshots and elapsed time, and repeat the touch, sound, and pause/resume checks afterward. Report any crashes or interruptions with timestamps.

Once the chosen title is showing genuine changing frames, capture the guest initialization evidence from that same cold launch. Use the default logging configuration so the console includes BOOT messages. Cold-launch separately for each workload because the backend selection is reported once when the emulator initializes. The verifier looks for the full interpreter selection in that launch process and captures a screenshot for visual confirmation.

```sh
tools/testing/ios/verify-guest.sh /tmp/hollycast-ios-smoke
xcrun simctl io YOUR_SIMULATOR_UDID screenshot /tmp/hollycast-ios-smoke/guest-orange.png
xcrun simctl io YOUR_SIMULATOR_UDID recordVideo /tmp/hollycast-ios-smoke/guest.mp4
```

Stop the video capture with Control-C. Use Simulator's normal UI for touches and Home Screen gestures. Rerun the verifier at the end of the sustained run to capture a unified log from launch through the test. Preserve the first guest screenshot before rerunning it. See Apple's Simulator tools walkthrough for the screenshot, video, and container commands. [Getting the Most Out of Simulator](https://devstreaming-cdn.apple.com/videos/wwdc/2019/418o9bbtoe880sauh/418/418_getting_the_most_out_of_simulator.pdf)

## Hosted sustained Color Test

The **JITless iOS** workflow runs the short iPhone Simulator smoke checks by default. Add `[run-ios-sustained]` to the body of a qualifying PR against `dev` to opt in. The tag remains in effect on later pushes until removed. Manual dispatch also runs sustained acceptance for the selected ref once GitHub exposes the workflow on the repository's default branch.

The opt-in Release job uses an iPad (A16) Simulator. It runs three checks and uploads their evidence even if one fails:

1. A normal cold launch checks the library. A separate debugger-free `simctl` launch starts the staged fixture and checks the three interpreter selections and both blue shades.
2. An XCUITest presses the virtual A button, checks both orange shades, backgrounds through the system Home action for ten seconds, and checks continued orange phase changes after foregrounding. It uses the mapped iPad Tab key to open the in-game menu and taps Save State in the rendered menu. It changes the guest to blue, loads the slot and observes orange again, then verifies the saved mode can be recovered after a new launch. The job checks for a new nonempty save file and includes its SHA-256.
3. Another debugger-free cold launch starts a 25-minute observation. The runner records the app PID and process start time, samples host RSS and CPU once a minute, and requires both blue shades at every checkpoint. It keeps the two screenshots and their timestamps from each checkpoint. A second XCUITest repeats the touch and Home/resume checks on that same process after the last checkpoint.

Download the `ios-simulator-evidence` artifact while the workflow's seven-day retention window is open. Open the `.xcresult` bundles in Xcode for the native test results and screenshots. The `sustained` folder contains the process and guest evidence, including `samples.csv`, `phases.csv`, and the launch-scoped system log. The phase checks establish progress at the recorded checkpoints. Audio, stalls between samples, game and output performance measurements, and the 3D workload require separate evidence.

## 3D workload

Use Rich Stokes's **Gravity Wave**, a Dreamcast homebrew game with textured 3D terrain, aircraft, particles, and audio. Use the self-booting CDI published on December 1, 2026 from source commit `54657e143d8f6c18779d649387caa5743c3f6a6d`. The original code is MIT-licensed and uses the separately licensed KallistiOS SDK. [Pinned source and controls](https://github.com/richstokes/dreamcast-homebrew/tree/54657e143d8f6c18779d649387caa5743c3f6a6d/projects/games/gravity-wave) · [Upstream license](https://github.com/richstokes/dreamcast-homebrew/blob/54657e143d8f6c18779d649387caa5743c3f6a6d/LICENSE)

```sh
curl -fL -o /tmp/hollycast-gravity-wave.cdi \
  https://github.com/richstokes/dreamcast-homebrew/releases/download/continuous/gravity-wave.cdi
printf '%s  %s\n' e07ad57e6e1740c1b86c3cc0d93c779412e4e564b37e13a0d25c1e64f0a82d01 \
  /tmp/hollycast-gravity-wave.cdi | shasum -a 256 -c
tools/testing/ios/simulator-smoke.sh YOUR_SIMULATOR_UDID \
  build-ios-simulator/Release-iphonesimulator/Hollycast.app \
  /tmp/hollycast-ios-gravity /tmp/hollycast-gravity-wave.cdi
```

The `continuous` release is rolling. Keep a verified copy of the pinned download for repeat runs. If upstream replaces it, the runner rejects the new bytes. Record a missing fixture if the pinned bytes are unavailable. [Upstream release](https://github.com/richstokes/dreamcast-homebrew/releases/tag/continuous)

Choose **Gravity Wave** in Hollycast, choose **Start Flight** with A or Start, and verify advancing terrain and audible music. Fly with the D-pad and hold A to fire. Start pauses. If defeated during the sustained test, record the time and restart with A or Start.

## Paired runs

For a before/after comparison, use two separately built artifacts on the same Simulator model, runtime, and Mac. Keep the fixture, settings, controller configuration, audio route, speed, and observation intervals the same. Record each commit, app hash, build configuration, Simulator runtime, and whether each run started with fresh app data.

Run three cold-launch pairs for each workload. For each run, record the time from cold launch to a usable library and from selecting the title to the first changing guest frame. In **OSD → Performance Overlay**, choose **Full** and enable **Game FPS and VPS**, **Output FPS**, **Dreamcast SH4 Rate**, and **Frame Times**. Capture readings at 15, 30, and 45 seconds into active gameplay. Keep the Color Test in its initial blue mode. For Gravity Wave, choose **Start Flight** and hold A with the direction pad and other controls neutral. If the guest is paused, defeated, or loading at a sampling point, record that state with the timestamp and repeat the matched pair for active gameplay readings. Record intervals between host presents separately from guest FPS and VPS. Direct-framebuffer Color Test may advance VPS while reporting few or no PVR game scenes.

On iOS the overlay reports **Output FPS: unavailable (framework-managed presentation)** because GLKView owns screen presentation. Record it as unavailable. Guest Game FPS counts completed PVR scenes and guest VPS counts vertical blanks. The changing fixture colors provide independent evidence of visible guest progress.

Report every run's time to usable UI and guest frames, overlay readings, visible progress, touch response, audio interruptions, and lifecycle and save results. Include the 25-minute sustained checkpoint for each workload, alongside the short paired samples. For a physical-device repeat, record the exact model and OS and compare runs on that same device. Simulator results are separate from physical-device data.

A build, an install, a live process, a usable library, and guest frames are separate checkpoints. Mark the first blocked checkpoint and attach its evidence. An old build that requires a privileged setup or a runtime with no working graphics context cannot provide a paired gameplay measurement under this procedure.
