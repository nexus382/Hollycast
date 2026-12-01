# JITless iOS verification

## Scope and revisions

Work started from clean `dev` at `74e02a67de3522510eed39832b6e30ba669d0ad5`. The first published integration was `4572585465a234d2b846464320b61630dea58158`. The final host regression runs below use the strict MMU and test fixture fixes in local commit `4f8e4167d9676cada2daf2fc5d78813d3202fbc2`, which includes the AICA aperture correction. Source-equivalent local and published commits were checked against Git tree hashes. Logs and GoogleTest XML are in the checkout's ignored `build-verification/` directory.

The local host is a MacBookPro18,3 with an 8-core Apple M1 Pro, 16 GiB RAM, macOS 26.7.3 (25G342), and 375 GiB initially available. Apple Command Line Tools 26.6 supplied Apple Clang 21 and the macOS SDK for the native regression runs. The supplied Apple-signed Xcode 27.3 beta 2 archive (SHA-256 `75b7dcd80c17700bd59b8fa5b27ce03740213f12569ed44fcb324deb281abad9`) was installed at `/Applications/Xcode-beta.app`. First-launch setup completed and `xcodebuild -showsdks` listed both iOS 27.3 SDKs. Xcode rejected the original iOS 14 Simulator deployment target. Both SDKs specify a minimum deployment target of 15.0.

## Acceptance matrix

| Gate | Status | Configuration and evidence |
| --- | --- | --- |
| Plumb JITless selection into compiler and source list | PASS | Native macOS Release, interpreter integration. All 473 Hollycast compile commands carry `TARGET_NO_REC`, with zero native codegen sources. The default JIT configuration contains 27 native codegen sources. `build-verification/jit-allocation-guards.txt`, both host compile databases. |
| Reject accidental executable allocation | PASS | Same host tree. Seven independent compiler probes cover both allocation overloads, executable permissions, cache flushing, write protection and cache declaration. All were rejected in JITless and accepted with JIT. `build-verification/jit-allocation-guards.txt`. |
| Production backend and memory regressions | PASS | JITless macOS Release, `4f8e4167d`. The continuous Run loop, delayed-branch and IRQ boundaries, exception state, cache/rollback fault classification, ARM7 cycle debt, DSP output, per-game preference reload and save restore are covered by executed tests. `filtered-host-jitless.xml`, `gtest-host-jitless.xml`. |
| Native macOS GoogleTest with JITless | PASS | Release, native arm64 process, `4f8e4167d`. 1,041 discovered across 128 suites, 1,038 executed, 1,018 passed, 20 skipped, three disabled. Exit 0. Binary SHA-256 `ef857c693671ca5255ff84fe7fc4227428f3c368652d8915983535e88e52d9a1`. |
| Native macOS GoogleTest with JIT | PASS | Release, native arm64 process, `4f8e4167d`. 1,055 discovered across 130 suites, 1,052 executed, 1,032 passed, 20 skipped, three disabled. Exit 0. Binary SHA-256 `620899dd2aa3d2d77f297c7d30b1f2e76c654905d051d55595af409287087e8b`. `gtest-host-jit.xml` and `linkage-host-jit.log`. |
| Strict SH-4 and MMU checks | PASS | macOS arm64 Debug with `STRICT_MODE` and `TARGET_NO_REC`, `4f8e4167d`. 31/31 passed, including both FMAC results, delay-slot exceptions, strict address alignment and TLB protections. `filtered-host-jitless-strict.xml`. |
| AddressSanitizer | PASS | macOS arm64 Debug, same revision. 90 passed, one optional firmware skip. `filtered-host-jitless-asan.xml` and `dylibs-host-jitless-asan.log`. |
| Guest fixture execution on the host | PASS | JITless macOS, AICA aperture-correction tree. The real HLE BIOS booted Color Test for 240 guest vblanks. Maple A selected both palettes, four RGB565 values were observed and the guest changed AICA channel volume. Gravity Wave booted for 600 guest vblanks with alternating PVR addresses and active ARM7 firmware. The host probe disabled rendering. `guest-run/results.txt`, `color.log` and `gravity.log`. |
| Repository CTest regressions | PASS | Native macOS, `4f8e4167d`, 24/24 each in JIT and JITless. Includes `interpreter_coverage`. `project-ctest-host-jit*.log`. |
| Unfiltered CTest including bundled dependencies | PASS | macOS Release JITless integration before the final test-fixture adjustments, 48/48 enabled tests passed, one disabled. The full zstd fuzzer ran 30,000 iterations in 772.50 s, and zstreamtest finished in 205.89 s. The first run had one AICA assertion and two 300 s timeouts. The corrected run used a 900 s per-test timeout. `integration-ctest-all-host-jitless.log`. |
| Local Xcode project generation | PASS | Xcode 27.3 (27C5035i), arm64, iOS 27.3 Simulator SDK, `eb7373994` with the deployment target updated to 15.0. CMake selected all three interpreters. `configure-ios-simulator-target15.log`. |
| Local Debug and Release app builds, install and cold launch | NOT RUN | Release compilation began. A dedicated iPad (A16) booted iOS 27.3 (24C5049d), and Xcode built the native test runner. `local-ios-ipad.txt`, `local-ios-ipad-boot.log`, `local-ios-xctest-build.log`. |
| First hosted iOS Simulator build | FAIL | Release, Xcode 26.5, arm64, `457258546`. Apple’s GLES headers omit three desktop 16-bit texture format names used in the shader chain. Xcode reported a compile failure. The original build pipeline masked the exit code, and the following inspection encountered an incomplete bundle. No app launched. GitHub cancelled Debug and device jobs before they produced build evidence. [Job log](https://github.com/nexus382/Hollycast/actions/runs/46687662917/job/142786009574) |
| Simulator library, import, gameplay, touch, audio, save/load, VMU, switching, orientation and lifecycle | NOT RUN | The smoke runner stages the original color fixture and records cold process, platform, logs and screenshots. The manual and hosted procedures have distinct evidence requirements in SIMULATOR.md. |
| Sustained 25-minute session, profile and three paired Release comparisons | NOT RUN | A running Release app and repeatable scenes are required. No throughput, battery, thermal or iPhone performance claim. |
| Physical iPhone | BLOCKED | Requires a physical iPhone and ordinary Apple signing. |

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

Use `build-host-jit` and `-DHOLLYCAST_JITLESS=OFF` for the positive recompiler control. On this host the Release compiler spent several minutes optimizing the bundled ReShade symbol table. The recorded run applied `-O1` to `core/deps/reshadefx/effect_symbol_table.cpp` alone via `-DCMAKE_PROJECT_Hollycast_INCLUDE="$PWD/build-verification/host-clang-optimizer-workaround.cmake"`. Both host results used this workaround. CPU, DSP and scheduling objects retained the Release flags. Optional skips include external shader collections, graphics-backend pixel checks and the Air Trix sound RAM dump. The default `FAST_MMU` build omits some invalid-TLB, protection and misaligned data-access checks in `MmuTest.cpp`. The firmware and media parser fixtures cover narrower paths than full commercial gameplay.

## Physical-device handoff

The `ios-device` preset disables provisioning for the link check. To make a separate installable build, supply your Apple development team locally, then open the generated project:

```sh
cmake --preset ios-device -B build-ios-signed \
  -DCMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED=YES \
  -DCMAKE_XCODE_ATTRIBUTE_CODE_SIGN_STYLE=Automatic \
  -DCMAKE_XCODE_ATTRIBUTE_DEVELOPMENT_TEAM="$APPLE_TEAM_ID"
open build-ios-signed/Hollycast.xcodeproj
```

Select the Hollycast scheme, Release configuration and an attached iPhone. Choose a bundle identifier registered to your team if Xcode requests one. Install the app, stop the debugging session, then cold-launch it from the Home Screen. Confirm the three-backend log marker after opening content. Repeat the fixture, input, save, interruption, orientation and 25-minute checks in SIMULATOR.md. Record the device model, OS, build SHA, guest frame progress, audio continuity, memory and thermal behavior on that device.
