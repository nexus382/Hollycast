# JITless iOS verification

## Scope and revisions

Work started from clean `dev` at `74e02a67de3522510eed39832b6e30ba669d0ad5`. The first published integration was `4572585465a234d2b846464320b61630dea58158`. The initial host regression runs below use the strict MMU and test fixture fixes in local commit `4f8e4167d9676cada2daf2fc5d78813d3202fbc2`, which includes the AICA aperture correction. Source-equivalent local and published commits were checked against Git tree hashes. Logs and GoogleTest XML are in the checkout's ignored `build-verification/` directory.

The local host is a MacBookPro18,3 with an 8-core Apple M1 Pro, 16 GiB RAM, macOS 26.7.3 (25G342), and 375 GiB initially available. Apple Command Line Tools 26.6 supplied Apple Clang 21 and the macOS SDK for the native regression runs. The supplied Apple-signed Xcode 27.3 beta 2 archive (SHA-256 `75b7dcd80c17700bd59b8fa5b27ce03740213f12569ed44fcb324deb281abad9`) was installed at `/Applications/Xcode-beta.app`. First-launch setup completed and `xcodebuild -showsdks` listed both iOS 27.3 SDKs. Xcode rejected the original iOS 14 Simulator deployment target. Both SDKs specify a minimum deployment target of 15.0.

## Mapped interpreter integration

The published mapped interpreter is `8c8bfb1f3`. The locally built `e02f4d3ea` has the identical tracked tree, and the hosted-test-only commit `ad536b6d5` has identical `core` and `shell` trees. The arm64 macOS Release passed 1,040 GoogleTests with 20 optional skips and three disabled, plus 24/24 project CTests. A separate replay used the ordinary native core objects with a diagnostic entry point. It ran 900 guest video intervals and reproduced five intermediate work records and every byte of the reference 28,100,035-byte save (SHA-256 `98c36537d101bfe762780cc21946f8d0b2e227386f42bb219d810373bb699942`). The standard iPad Release finished the 25-minute session below. The ordinary Debug app cold-launched Gravity Wave through built-in firmware, responded to game controls and produced nonzero audio during advancing flight. Integrated build reports are under `build-verification/final-mapped-acceptance/`. [Performance measurements](PERFORMANCE.md)

## Acceptance matrix

| Gate | Status | Configuration and evidence |
| --- | --- | --- |
| Plumb JITless selection into compiler and source list | PASS | Native macOS Release, interpreter integration. All 473 Hollycast compile commands carry `TARGET_NO_REC`, with zero native codegen sources. The default JIT configuration contains 27 native codegen sources. `build-verification/jit-allocation-guards.txt`, both host compile databases. |
| Reject accidental executable allocation | PASS | Same host tree. Seven independent compiler probes cover both allocation overloads, executable permissions, cache flushing, write protection and cache declaration. All were rejected in JITless and accepted with JIT. `build-verification/jit-allocation-guards.txt`. |
| Production backend and memory regressions | PASS | JITless macOS Release, `4f8e4167d`. The continuous Run loop, delayed-branch and IRQ boundaries, exception state, cache/rollback fault classification, ARM7 cycle debt, DSP output, per-game preference reload and save restore are covered by executed tests. `filtered-host-jitless.xml`, `gtest-host-jitless.xml`. |
| Native macOS GoogleTest with JITless | PASS | Canonical `e02f4d3ea` arm64 Release. Of 1,060 enabled tests, 1,040 passed and 20 skipped. Three additional tests were disabled. The complete executable ran through its normal GoogleTest entry point. Local evidence is in `final-mapped-acceptance/jitless-full.log` under `build-verification/`. |
| Native macOS GoogleTest with JIT | PASS | Canonical interpreter integration, same core as published `8c8bfb1f3`. Native arm64 Release with JIT ran 1,057 enabled tests: 1,037 passed and 20 optional tests skipped. Three more were disabled. Both JIT and JITless project CTest runs passed 24/24. See `build-verification/final-mapped-acceptance/{jit-full,ctest-jit,ctest-jitless}.log`. |
| Strict SH-4 and MMU checks | PASS | Native arm64 strict Debug ran 49 focused checks. The streaming-DMA test initially accessed privileged P1 memory while set to user mode. The test now selects privileged mode before the same DMA assertions. With that fixture change in `4de938110`, 48 checks passed and the optional firmware check skipped. Before/after results are in `build-verification/final-mapped-acceptance/strict-gd/`. |
| AddressSanitizer | PASS | Canonical mapped interpreter, native arm64 Debug, 65 focused tests passed and one optional firmware test skipped. See `build-verification/final-mapped-acceptance/asan-focused.log`. |
| Guest fixture execution on the host | PASS | JITless macOS, AICA aperture-correction tree. The real HLE BIOS booted Color Test for 240 guest vblanks. Maple A selected both palettes, four RGB565 values were observed and the guest changed AICA channel volume. Gravity Wave booted for 600 guest vblanks with alternating PVR addresses and active ARM7 firmware. The host probe disabled rendering. `guest-run/results.txt`, `color.log` and `gravity.log`. |
| Repository CTest regressions | PASS | Native macOS, `4f8e4167d`, 24/24 each in JIT and JITless. Includes `interpreter_coverage`. `project-ctest-host-jit*.log`. |
| Unfiltered CTest including bundled dependencies | PASS | macOS Release JITless integration before the final test-fixture adjustments, 48/48 enabled tests passed, one disabled. The full zstd fuzzer ran 30,000 iterations in 772.50 s, and zstreamtest finished in 205.89 s. The first run had one AICA assertion and two 300 s timeouts. The corrected run used a 900 s per-test timeout. `integration-ctest-all-host-jitless.log`. |
| Local Xcode project generation | PASS | Xcode 27.3 (27C5035i), arm64, iOS 27.3 Simulator SDK, `eb7373994` with the deployment target updated to 15.0. CMake selected all three interpreters. `configure-ios-simulator-target15.log`. |
| Local Debug Simulator | PASS | Standard Debug arm64 Metal on iPad (A16) Simulator 27.3. Executable SHA-256 `0b08bec90d9fa759315a3ba9e474174e5ecd2ac82c8acabd2a90806e9212a3e6`. Native Start, steering and actions entered Azure Reach, advanced distance from 0.0 to 0.1 km and produced nonzero audio. Native System pause stopped RemoteIO. Local evidence is in `build-verification/real-2d/normal-debug-gravity-20261202/`. |
| Local Release Simulator | PASS | The ordinary `e02f4d3ea` arm64 Metal app, SHA-256 `ed0840ea3306c94031518c5ccca85a2a23a90a33a7aaee48959d69a0b6ecf2a7`, installed, cold-launched, responded to native controls and completed 25 minutes of Gravity Wave on the iPad (A16). Local evidence is in `build-verification/real-2d/normal-gravity-endurance-retry-20261202/`. |
| Local unsigned iPhone build | PASS | The `ad536b6d5` ordinary iPhone Release preset produced arm64 platform `IOS`, deployment target 15.0, SDK 27.3, SHA-256 `b47991839221f50c0cb8e50ff4ae4543a64156cad5bc3b87351ee1dfb103e66c`. The build audit is in `build-verification/final-mapped-acceptance/apps.json`. |
| Three iOS interpreter backends and Metal linkage | PASS | All three ordinary Apple presets passed the repository linker-map audit. Their arm64 maps contain `sh4_mapped_unity.o` for SH-4, `arm7.o`, `dsp_interp.o` and the Metal renderer. The Debug and Release Simulator executables target IOSSIMULATOR and the unsigned device build targets IOS. Deployment target 15.0, SDK 27.3. See `build-verification/final-mapped-acceptance/apps.json`. |
| Built-in firmware and disc I/O | PASS | `97808514e` corrected the direct GD command vector and DMA stream request handling. Native regressions and cold real-game progression exercised the built-in firmware path. Native Release suites at that revision passed 1,022 JITless and 1,036 JIT tests, with 20 optional skips and three disabled in each build. |
| Grouped interpreter differential and regression suite | PASS | Native arm64 Release incremental JITless relink with stock-cycle, mapped-group, firmware and CPU-test updates. GoogleTest ran 1,049 tests, 1,029 passed and 20 skipped. Exit 0. Binary SHA-256 `1422d7f0fbc8a3ea315992a1633d155c1f48919a6b14f23e270793c7d2aa7924`. Build inputs and runtime evidence are under `build-verification/game-fps-parity/cpu-candidate/gtest/`. |
| Hosted Debug and Release Simulator cold launch on `ad536b6d5` | FAIL | Both jobs built, booted and produced two guest color phases. The first-run checklist stayed on screen after a native Done tap. Release reached Gravity Wave gameplay showing score 90 and 1.6 km, but the recognizer read `SC0RE`. The sustained hosted test was skipped after the cold check failed. [Hosted results](https://github.com/nexus382/Hollycast/actions/runs/46813424042) |
| Hosted first-run checklist, Debug and Release at `c838aac1f` | FAIL | Release accepted the single native Done tap and completed the color, input and state checks. Debug kept the same checklist before and after the tap. The short and sustained Release sessions both reached real Gravity Wave flight. The sustained test lost its HUD match after roughly 69 seconds of observed play. Its saved active frame reads 72 points and 1.3 km. [Hosted iOS run](https://github.com/nexus382/Hollycast/actions/runs/46820160717) |
| Local rebuild after the touch and test changes at `c838aac1f` | PASS | Standard arm64 Debug and Release Simulator and unsigned iPhone Release builds all passed their platform, Metal and interpreter audits. Executable SHA-256 prefixes are `ff60cb1755cd`, `5877c65d170f` and `3b3b9082862b`, respectively. Logs, full hashes and apps are under `build-verification/final-touch-acceptance/`. |
| Local repeat of gameplay on iOS 27.3 after the rebuild | BLOCKED | Both the formerly working iPad builds and the iPhone control stopped during application startup. Apple Settings also timed out on the iPhone. The per-user Simulator service was restarted and the original app, config, cards and saves were restored. These attempts produced no new frame measurements. See `build-verification/real-2d/final-pc-local-ipad-20261202/STARTUP-RESULTS.md` and `build-verification/final-touch-acceptance/iphone-recovery/`. |
| Hosted Linux and macOS regression tests | PASS | Both native jobs passed their unit and project CTest steps on `c838aac1f`. [Native workflow](https://github.com/nexus382/Hollycast/actions/runs/46820160695) |
| Hosted unsigned iPhone Release | PASS | The SDK build and bundle audit passed on `c838aac1f` and `998ec2fbb`. [Device job](https://github.com/nexus382/Hollycast/actions/runs/46829177357/job/143281677027) |
| Sustained real gameplay in the normal app | PASS | The Release iPad (A16) Simulator executable `c85083ba08c0b5b12d5db2b7de62fcbea1dc2b20739db1217a3dbd4fdff83466` completed a 25-minute real 2D game session with native controls, built-in firmware, DSP enabled, live frame progress, and stock instruction cost scale one in a single process. The capture records guest cycles, completed scenes, sampled process memory and RemoteIO output. The 100% execution and JIT frame-rate gates remain separate. The hosted opt-in exercises Gravity Wave. |
| Sustained actual 3D gameplay on the mapped interpreter | PASS | Standard Release `ed0840ea…` on iPad (A16) iOS 27.3 completed a 25-minute Gravity Wave session with genuine native inputs, changing flight and boss encounters, five successful retries, 26 checkpoints and continuous guest work. Its full-speed and audio measurements are below. [Measurements](PERFORMANCE.md) |
| Continuous audio supply in the 25-minute 3D session | FAIL | RemoteIO received nonzero game audio, and 24.305% of the requested sample frames were zero-filled because its queue was empty. |
| Sustained 100% stock guest execution | FAIL | Both sustained runs fell below 200 MHz. The 25-minute mapped 3D session reached 151.384 MHz (75.691842% of stock). The saved Gravity Wave flight reached 198.180 MHz on December 1 and 152.008 MHz on December 2 with the identical executable. [Performance measurements](PERFORMANCE.md) |
| Match JIT game FPS | FAIL | The identical mapped iPad build measured 59.400 and 45.561 completed game scenes/s on the same flight. The first native JIT reference was 50.310. The native JIT reference submitted fewer scenes per 600 guest video blanks. This is a cross-platform comparison on the same host. [Performance measurements](PERFORMANCE.md) |
| Native touch and audio across pause and return from Home | PASS | The iPad Release at `97808514e` stopped and restarted RemoteIO through System pause/resume and SpringBoard Home/return. Native controls advanced the same active game after both transitions. The local test retained four UI checkpoints and the audio-generation log. |
| Game-created memory card survives cold launch | PASS | In the same revision, Fruit’Y resumed a saved game at Stage 004 after the emulator state was removed. Separate card inspection verified the directory, FAT chains and checksums for its two save entries. The local evidence is in `build-verification/real-2d/fruity-cold-vmu/`. |
| Windows CE game with MMU enabled | BLOCKED | No Windows CE game was present in the supplied media. Native MMU tests cover translation and exception handling. |
| Physical iPhone execution | BLOCKED | No physical iPhone was available. A local unsigned device artifact is available for the signing handoff below. |

## Native reproduction

The project embeds GoogleTest in the Hollycast application target. A CTest discovery count alone does not establish that these suites ran. Use one build directory per backend. Initialize the pinned dependencies as described in SIMULATOR.md. CMake 4.5.1, Ninja 1.13.2 and the CLT macOS SDK were used locally.

```sh
cmake -S . -B build-host-jitless -G Ninja \
  -DHOLLYCAST_JITLESS=ON -DENABLE_CTEST=ON -DBUILD_TESTING=ON \
  -DUSE_VULKAN=OFF -DUSE_METAL=OFF -DUSE_OPENMP=OFF -DUSE_LUA=OFF \
  -DUSE_BREAKPAD=OFF -DUSE_DREAMLINK_DEVICES=OFF -DUSE_HIKARU=OFF \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build-host-jitless --parallel 5
binary="$PWD/build-host-jitless/Hollycast.app/Contents/MacOS/Hollycast"
runtime_dir="$(mktemp -d)"
(cd "$runtime_dir" && "$binary" --gtest_list_tests && "$binary")
ctest --test-dir build-host-jitless -N
ctest --test-dir build-host-jitless --output-on-failure \
  -R '^(interpreter_coverage|libretro_storage|hikaru_.*|updater_.*)$'
```

Use `build-host-jit` and `-DHOLLYCAST_JITLESS=OFF` for the positive recompiler control. On this host the Release compiler spent several minutes optimizing the bundled ReShade symbol table. The recorded run applied `-O1` to `core/deps/reshadefx/effect_symbol_table.cpp` alone via `-DCMAKE_PROJECT_Hollycast_INCLUDE="$PWD/build-verification/host-clang-optimizer-workaround.cmake"`. Both host results used this workaround. CPU, DSP and scheduling objects retained the Release flags. Optional skips include external shader collections, graphics-backend pixel checks and an external sound RAM dump. The default `FAST_MMU` build omits some invalid-TLB, protection and misaligned data-access checks in `MmuTest.cpp`. The firmware and media parser fixtures cover narrower paths than full commercial gameplay.

## Physical-device handoff

The `ios-device` preset disables provisioning for the link check. To make a separate installable build, supply your Apple development team locally, then open the generated project:

```sh
cmake --preset ios-device -B build-ios-signed \
  -DCMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED=YES \
  -DCMAKE_XCODE_ATTRIBUTE_CODE_SIGN_STYLE=Automatic \
  -DCMAKE_XCODE_ATTRIBUTE_DEVELOPMENT_TEAM="$APPLE_TEAM_ID"
open build-ios-signed/Hollycast.xcodeproj
```

Select the Hollycast scheme, Release configuration and an attached iPhone. Choose a bundle identifier registered to your team if Xcode requests one. Install the app, stop the debugging session, then cold-launch it from the Home Screen. Confirm the three-backend log marker after opening content. Repeat the fixture, input, save, interruption, orientation and sustained real-game checks in [Simulator verification](SIMULATOR.md). Record the device model, OS, build SHA, guest frame progress, audio continuity, memory and thermal behavior on that device.
