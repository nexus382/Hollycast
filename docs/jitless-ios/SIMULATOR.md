# iOS Simulator smoke test

Use a Mac with full Xcode, an installed iOS Simulator runtime, CMake with Xcode generator support, Node.js, and the repository's submodules. Use a dedicated Simulator to keep the fixture and its save states separate from other libraries. The Simulator preset builds for Apple Silicon by default. Pass `-DCMAKE_OSX_ARCHITECTURES=x86_64` at configure time on an Intel Mac.

```sh
git submodule update --init --recursive
cmake --preset ios-simulator
cmake --build --preset ios-simulator
xcrun simctl list devices booted
```

The standard Simulator and device presets use native Metal. Configure and build with `ios-simulator-opengles` for the explicit OpenGL ES reference in `build-ios-simulator-opengles/`. For a Debug build, use `cmake --build --preset ios-simulator-debug` and select `build-ios-simulator/Debug-iphonesimulator/Hollycast.app`. Use the same configuration for both sides of a comparison.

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
6. Record the duration, both guest phases and any interruptions. Use an actual game for the sustained acceptance below.

Once the chosen title is showing genuine changing frames, capture the guest initialization evidence from that same cold launch. Use the default logging configuration so the console includes BOOT messages. Cold-launch separately for each workload because the backend selection is reported once when the emulator initializes. The verifier looks for the full interpreter selection in that launch process and captures a screenshot for visual confirmation.

```sh
tools/testing/ios/verify-guest.sh /tmp/hollycast-ios-smoke
xcrun simctl io YOUR_SIMULATOR_UDID screenshot /tmp/hollycast-ios-smoke/guest-orange.png
xcrun simctl io YOUR_SIMULATOR_UDID recordVideo /tmp/hollycast-ios-smoke/guest.mp4
```

Stop the video capture with Control-C. Use Simulator's normal UI for touches and Home Screen gestures. Rerun the verifier at the end of the sustained run to capture a unified log from launch through the test. Preserve the first guest screenshot before rerunning it. See Apple's Simulator tools walkthrough for the screenshot, video, and container commands. [Getting the Most Out of Simulator](https://devstreaming-cdn.apple.com/videos/wwdc/2019/418o9bbtoe880sauh/418/418_getting_the_most_out_of_simulator.pdf)

## Hosted sustained gameplay

The **JITless iOS** workflow runs the short iPhone Simulator checks by default. Add `[run-ios-sustained]` to a qualifying PR body to enable the separate sustained Release job, or dispatch the workflow manually. The short original Color Test checks guest initialization, touch, save/load and Home Screen resume.

The sustained job opens the pinned Gravity Wave game, uses native A and steering, and requires repeated increases in live flight score and distance across the 25-minute run. It keeps the app PID and process start time fixed and records RSS, CPU use, checkpoints and launch-scoped logs. A visible defeat is recorded and followed by a native restart. The next flight starts a new progress comparison. Menus, pauses and defeat screens are excluded as evidence of live play.

The ordinary app measures guest clock progress and completed game frames throughout the sustained run. For a three-pair comparison with native JIT on one machine, add `[run-ios-fps]` to the PR body. Its separate job generates and validates an in-flight save from the public game. [Matched replay procedure](../../tools/testing/ios/gravity-replay/README.md)

Download the uploaded evidence while it is retained. Inspect the native test results, screenshots, process records and logs for guest progress and failures. Use the separate [performance procedure](PERFORMANCE.md) to measure actual game scenes, guest speed and audio callback health.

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

After installing the app with the smoke runner, use a new evidence directory for the tracked native Gravity Wave test. Add `--sustained` for the 25-minute check.

```sh
HOLLYCAST_GRAVITY_WAVE_CDI=/tmp/hollycast-gravity-wave.cdi \
  tools/testing/ios/run-gravity-wave.sh YOUR_SIMULATOR_UDID \
    build-ios-simulator/Release-iphonesimulator/Hollycast.app \
    /tmp/hollycast-ios-gravity-native
```

## Paired runs

Follow [Paired iOS Simulator profiling](PERFORMANCE.md) with two builds on the same Mac, Simulator device and runtime. Record a usable library, first changing guest frames, active gameplay progress and paired measurement windows as separate checkpoints. Report any interruption, restart, save/load failure or inability to reproduce the same scene. Record physical-device evidence separately.
