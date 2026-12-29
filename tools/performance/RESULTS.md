# Hollycast measurements on Apple Silicon

The Dreamcast workload used **17.5% less CPU time** and finished **10.7% sooner**. Recording the same 60 rewind checkpoints took **187 ms instead of 20.59 s**. The largest improvements apply to repeated operations. Displayed game frame rates, battery life and total device traffic remain unmeasured.

## Setup

Compared `dev` at `b652c5c2118eea76d94b2a5549a6dec18925feac` with this change on an Apple M5 (10 cores, 32 GiB), macOS 27.2.1 arm64, Apple Clang 21, CMake 4.4.3 and Node 24.22.1. Both builds used the same Ninja RelWithDebInfo options and the same workload sources. The candidate used bundled Zstandard for in-memory compression. See the [build and run instructions](README.md) for the full `compare.py` command with `--pairs 7`.

Each pair ran in separate processes with alternating order. Tables use the median for each build. A negative change means lower cost. The CPU wins column counts pairs where the candidate used less CPU time. Wall speedup is baseline median divided by candidate median. Times include normal scheduling variation on a shared host.

## Time

| Workload | CPU before (ms) | CPU after (ms) | CPU change | CPU wins | Wall before (ms) | Wall after (ms) | Wall speedup |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Dreamcast, 1,800 iterations | 1,472.61 | 1,215.05 | −17.5% | 6/7 | 1,778.41 | 1,588.97 | 1.12× |
| Live rewind, 900 iterations | 1,552.57 | 770.00 | −50.4% | 7/7 | 851.71 | 702.36 | 1.21× |
| Record 60 checkpoints | 15,286.59 | 152.05 | −99.0% | 7/7 | 20,589.07 | 187.21 | 109.98× |
| Restore 60 checkpoints | 2,100.65 | 61.10 | −97.1% | 7/7 | 2,695.87 | 70.45 | 38.26× |
| Record 4 unrelated states | 821.07 | 122.76 | −85.0% | 7/7 | 846.43 | 126.72 | 6.68× |
| Restore 4 unrelated states | 118.75 | 54.18 | −54.4% | 7/7 | 123.45 | 55.85 | 2.21× |
| RAM quicksave | 543.88 | 61.91 | −88.6% | 7/7 | 554.22 | 64.14 | 8.64× |
| RAM quickload | 30.09 | 14.70 | −51.1% | 7/7 | 30.63 | 15.35 | 2.00× |
| Disk save | 633.89 | 622.77 | −1.8% | 4/7 | 706.88 | 760.95 | 0.93× |
| Disk load | 33.13 | 32.59 | −1.6% | 4/7 | 35.21 | 35.37 | 1.00× |
| Open save menu | 24.57 | 21.87 | −11.0% | 5/7 | 42.83 | 54.39 | 0.79× |
| Redraw menu 600 times | 340.03 | 2.194 | −99.4% | 7/7 | 695.93 | 4.877 | 142.70× |
| VMU, 100 edits | 5,154.39 | 38.69 | −99.2% | 7/7 | 6,939.95 | 34.62 | 200.47× |
| VMU, 100 idle checks | 97.34 | 3.366 | −96.5% | 7/7 | 110.46 | 3.256 | 33.92× |
| SH-4, 10M timeslices | 91.15 | 36.73 | −59.7% | 7/7 | 93.36 | 38.63 | 2.42× |
| AICA, 0 voices | 35.20 | 3.374 | −90.4% | 7/7 | 36.47 | 3.573 | 10.21× |
| AICA, 1 voice | 41.50 | 6.002 | −85.5% | 7/7 | 44.58 | 6.349 | 7.02× |
| AICA, 8 voices | 68.53 | 40.30 | −41.2% | 7/7 | 76.11 | 45.53 | 1.67× |
| AICA, 32 voices | 136.40 | 133.79 | −1.9% | 4/7 | 171.81 | 149.30 | 1.15× |
| AICA, 64 voices | 226.59 | 242.52 | +7.0% | 4/7 | 309.37 | 256.10 | 1.21× |
| GDI, 1 sector | 77.70 | 57.63 | −25.8% | 7/7 | 96.59 | 81.43 | 1.19× |
| GDI, 32 sectors | 76.21 | 22.80 | −70.1% | 7/7 | 119.76 | 25.99 | 4.61× |
| GDI, 1,024 sectors | 76.85 | 20.18 | −73.7% | 7/7 | 111.27 | 24.34 | 4.57× |
| Raw conversion, 1 sector | 59.98 | 55.25 | −7.9% | 7/7 | 61.48 | 57.07 | 1.08× |
| Raw conversion, 32 sectors | 56.51 | 54.71 | −3.2% | 6/7 | 59.49 | 55.80 | 1.07× |
| Raw conversion, 1,024 sectors | 56.65 | 55.60 | −1.8% | 5/7 | 57.81 | 58.13 | 0.99× |

- **Playback** used a local Dreamcast GDI and playable save, 60 warm-up iterations, scripted controller input, CPU and sound emulation and a no-output renderer. The harness ran unthrottled. CPU time fell in six pairs and elapsed time in four.
- **Live rewind** completed a median of 60 captures versus 3. With the same guest time and a 250 ms interval, the older worker could not keep up. The separate 60-checkpoint trace holds input and capture count constant. Each checkpoint came from the baseline at 15-frame intervals. The trace measures buffer operations and excludes file reads, serialization and validation.
- **Audio** processed 441,000 stereo samples per voice count with DSP off. Savings were largest when few voices were active. The 64-voice case used 7.0% more median CPU despite four individual wins.
- **Menu and saves** showed substantial variation on first open and persistent writes. The first open took 27.0% longer and disk save 7.6% longer by median wall time. The redraw loop used the real ImGui menu with a counting texture driver. The disk and RAM runs each started in a fresh process.

### Follow-up on slower cases

Eleven additional pairs interleaved the same mixer, menu and disk workloads, starting with the candidate in the first pair and alternating order. Outputs matched again. These repeats are separate from the seven-pair tables.

| Measurement | Before (ms) | After (ms) | Pairs with lower cost |
| --- | ---: | ---: | ---: |
| AICA, 64 voices, CPU | 242.28 | 231.76 | 8/11 |
| First menu open, elapsed | 25.75 | 25.62 | 7/11 |
| Disk save, elapsed | 662.54 | 683.74 | 4/11 |
| Disk load, elapsed | 38.12 | 36.20 | 4/11 |

The 64-voice and first-open slowdowns did not repeat consistently. Median disk save latency increased again, by 3.2%. Streaming preserves the file format and avoids the full serialization buffer, with little change in the measured process peak for this round trip.

## Peak resident memory

The process high-water mark includes libraries and temporary buffers. The save figures include loading the starting state and the complete round trip. The live runs cover different amounts of completed history.

| Workload | Before (MiB) | After (MiB) | Change |
| --- | ---: | ---: | ---: |
| Dreamcast playback | 131.11 | 129.83 | −1.0% |
| Live rewind (different counts) | 181.70 | 160.06 | −11.9% |
| 60 checkpoints after recording | 620.25 | 106.44 | −82.8% |
| 60 checkpoints through restore | 620.27 | 106.52 | −82.8% |
| Unrelated states after recording | 108.14 | 115.45 | +6.8% |
| Unrelated states through restore | 108.16 | 115.69 | +7.0% |
| RAM round trip | 110.23 | 112.13 | +1.7% |
| Disk round trip | 102.63 | 101.55 | −1.1% |
| Menu through 600 redraws | 25.72 | 25.64 | −0.3% |

The four unrelated snapshots force the fallback to full compressed chunks. Peak memory during capture rose by 7.31 MiB. Normal rewind benefits from storing one recent image and the changed blocks needed to restore its predecessors. The RAM quicksave also raised the round-trip peak slightly.

## Bytes and storage calls

| Payload | Before (bytes) | After (bytes) | Change |
| --- | ---: | ---: | ---: |
| VMU upload bodies | 13,107,200 | 600 | −99.9954% |
| VMU session writes | 52,468,408 | 250,308 | −99.5229% |
| VMU last recovery record | 174,925 | 1,216 | −99.3048% |
| Menu texture uploads | 3,678,720 | 9,216 | −99.7495% |
| 60 retained checkpoints | 572,639,951 | 32,888,984 | −94.2566% |
| 4 retained unrelated states | 36,851,798 | 36,166,415 | −1.8598% |
| Disk save file | 8,899,679 | 8,899,678 | −0.000011% |

The phone workload exercised the LC86K input fixture with synchronous local acknowledgements. After six warm-up checkpoints, both builds made 100 uploads and 200 browser storage writes for 100 small edits. Both made zero uploads and zero writes for 100 idle checks. Body bytes exclude HTTP headers and polling. Session storage counts UTF-8 value bytes passed to the browser API. Full images remain necessary for first sync, dense changes, retries and older desktops. No physical phone, network latency or radio traffic was measured.

The menu figures count RGBA bytes submitted on first open. Retained checkpoint bytes exclude scratch space. The persistent save format stayed the same and its size differed by only one byte between medians.

| Track | Sectors per request | Reads before | Reads after | Seeks before | Seeks after |
| --- | ---: | ---: | ---: | ---: | ---: |
| GDI | 1 | 131,072 | 131,072 | 131,072 | 4 |
| GDI | 32 | 131,072 | 4,096 | 131,072 | 4 |
| GDI | 1,024 | 131,072 | 128 | 131,072 | 4 |
| Raw conversion | 1 | 131,072 | 131,072 | 131,072 | 4 |
| Raw conversion | 32 | 131,072 | 131,072 | 131,072 | 4 |
| Raw conversion | 1,024 | 131,072 | 131,072 | 131,072 | 4 |

Each row transferred 256 MiB of logical data with a warm filesystem cache. Counts measure calls to Hollycast's file abstraction. Conversion of 2,352-byte sectors to 2,048 bytes still reads each sector separately. Physical device requests depend on the host.

## Correctness checks

The paired run checked guest clocks, frame and VBlank counts, stereo PCM and memory checksums, disc output, menu geometry and VMU recovery. Each build opened the other's persistent save and continued the scripted input sequence. All 60 trace snapshots and all four unrelated snapshots restored byte for byte in every pair.

The native Debug bundle passed 1,196 tests with 24 skips and three disabled ScreenScraper live tests. The skips comprised 12 Vulkan geometry shader cases, three unavailable GL context or profile cases, five external shader inputs, two Hikaru sound captures and two LaunchBox checks. The filtered CTest suite passed all 27 checks.

```bash
cmake --preset darwin-unit-tests-debug -DCMAKE_OSX_ARCHITECTURES="$(uname -m)" \
    -DMOLTENVK_DYLIB="$(brew --prefix molten-vk)/lib/libMoltenVK.dylib"
cmake --build --preset darwin-unit-tests-debug --parallel 5
HOLLYCAST_NATIVE_VULKAN_TESTS=1 HOLLYCAST_SHADER_GL_TESTS=1 HOLLYCAST_SHADER_METAL_TESTS=1 \
    ./build-unit-tests-debug/Debug/Hollycast.app/Contents/MacOS/Hollycast
ctest --test-dir build-unit-tests-debug -C Debug --output-on-failure -R '^(hikaru_|updater_|libretro_storage)'
```

The optimized candidate passed 109 focused tests. The standalone Release suites passed all 8 phone VMU and 11 native VMU checks. The server tests use loopback and the interactive VMU test needs a display.

```bash
"$after" --gtest_filter='SavePreviewTest.*:LibrarySavestateTest.*:SavestateWriteTest.*:DynarecBranchTest.*:TimerTest.*:MixerTest.*:RawTrackTest.*:Rewind*:Serializer*'
cmake -S tests/phone_vmu -B build-perf/phone -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-perf/phone
ctest --test-dir build-perf/phone -C Release --output-on-failure
cmake -S tests/vmu -B build-perf/vmu -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-perf/vmu
ctest --test-dir build-perf/vmu -C Release --output-on-failure
```

Both Zstandard and zlib passed all 27 rewind tests with AddressSanitizer and UndefinedBehaviorSanitizer. The following uses the bundled dependencies in the optimized build.

```bash
build=build-perf/candidate-build
zstd=core/deps/libchdr/deps/zstd-1.5.6
for library in zstd zlib; do
    extra=(-lz)
    if [[ "$library" == zstd ]]; then
        extra=(-DHOLLYCAST_STATE_ZSTD "-I$zstd/lib" "$build/$zstd/build/cmake/lib/libzstd.a")
    fi
    xcrun clang++ -std=c++17 -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined \
        -Icore -Icore/deps/googletest/googletest/include core/util/{rewind_buffer,state_compression}.cpp \
        tests/src/util/RewindBufferTest.cpp "$build"/lib/{libgtest_main.a,libgtest.a} \
        "${extra[@]}" -o "build-perf/rewind-$library"
    UBSAN_OPTIONS=halt_on_error=1 "build-perf/rewind-$library"
done
```

Only the macOS arm64 host was tested. The local linker warned about Homebrew libpng and OpenSSL builds targeting a newer macOS version than the 12.0 deployment target. No older macOS release, packaged executable, other operating system or physical device was validated.
