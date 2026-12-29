# Hollycast performance checks

See the [Apple Silicon measurements and validation commands](RESULTS.md) for a seven-pair run against `dev`.

This opt-in harness runs the same workloads on two native Google Test builds. It uses a CMake overlay so the older checkout can run the current tests without a source patch. It adds nothing to regular builds or CI. Use a 64-bit macOS or Linux host, Python 3.9+, CMake, Ninja and the normal Hollycast dependencies. The optional phone workload also uses Node.js 24.

## Build two revisions

Start from this revision of Hollycast. Set `BASE` to a separate checkout of the comparison revision with its submodules initialised. Use the same architecture, toolchain and flags on both sides. For the recorded Apple Silicon runs the comparison revision was `b652c5c2118eea76d94b2a5549a6dec18925feac`.

```bash
git submodule update --init --recursive
git -C "$BASE" submodule update --init --recursive
overlay="$PWD/tools/performance/setup.cmake"
configure_workload() {
    cmake -S "$1" -B "$2" -G Ninja -DCMAKE_PROJECT_INCLUDE="$overlay" \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo -DENABLE_CTEST=ON -DBUILD_TESTING=ON \
        -DUSE_VULKAN=OFF -DUSE_BREAKPAD=OFF -DUSE_DISCORD=OFF \
        -DUSE_OPENMP=OFF -DUSE_LUA=OFF -DHOLLYCAST_REQUIRE_SCREENSCRAPER=OFF \
        -DCMAKE_C_COMPILER_LAUNCHER= -DCMAKE_CXX_COMPILER_LAUNCHER= \
        -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=12.0
    cmake --build "$2" --target Hollycast --parallel 6
}
configure_workload "$BASE" build-perf/dev-build
configure_workload . build-perf/candidate-build
exe=Hollycast.app/Contents/MacOS/Hollycast
before="build-perf/dev-build/$exe"
after="build-perf/candidate-build/$exe"
```

On Linux omit the two macOS options and use `exe=Hollycast`. Run only the isolated workloads with `compare.py`. An entire Google Test run in these special builds would include benchmarks that need external inputs.

## Compare

A run without game media exercises the AICA mixer, SH-4 scheduler and, with `--before-sync`, the phone VMU. The VMU code executes the repository's LC86K input fixture with a local acknowledgement stub. It checks every reconstructed card against the live 128 KiB flash image, including a page reload.

```bash
python3 tools/performance/compare.py "$before" "$after" --pairs 5 \
    --before-sync "$BASE/core/network/phone_vmu_sync.h"
```

For the complete run, supply your own Dreamcast GDI with at least 32,768 readable sectors starting at FAD 45150, a matching playable state and a save folder containing previews. The last two media options are independent and can be omitted. `RAW_TRACK` is a 2352-byte-per-sector data track. `MIXED_FRAMES` contains unrelated uncompressed serialized states named `frame-0.bin`, `frame-1.bin` and so on. The normal trace requires roughly 1.7 GB of temporary storage. Keep media, save files and extracted frames local.

```bash
python3 tools/performance/compare.py "$before" "$after" --pairs 7 \
    --game "$GAME" --state "$STATE" --slots "$SLOTS" \
    --raw-track "$RAW_TRACK" --mixed-frames "$MIXED_FRAMES" \
    --before-sync "$BASE/core/network/phone_vmu_sync.h" \
    --output build-perf/results.json
```

Each sample runs in a new process and temporary working directory. Guest writes go to an isolated data directory. The menu opens the supplied slot files for reading. The runner alternates execution order each pair, compares results across runs and prints the median for each build. A nonzero exit indicates a failed test, mismatched output or missing input. The JSON contains paired samples in `[before, after]` order. No timings are enforced as correctness assertions.

## Reading the results

- **Guest** runs 60 warm-up frames and 1,800 measured emulator iterations with scripted buttons and directions. It uses the native CPU and audio emulation, an unthrottled checksum audio sink, shared emulation and rendering, and the no-output renderer. It checks elapsed guest cycles, render frame count, VBlanks, PCM sample count and CRCs of audio, main RAM, VRAM and AICA RAM. This measures emulator work without display or GPU presentation costs.
- **Live rewind** runs 900 iterations with a 250 ms capture interval, 30 seconds of history and fast compression. It reports completed checkpoints at the end of the measured loop, then verifies that stepping moves backward and a storage write invalidates history. The background worker competes with a guest running faster than real time. The two builds may complete different amounts of work.
- **Trace** captures every fifteenth frame once on the baseline and replays all 60 identical snapshots into each buffer. The optional mixed set exercises abrupt state changes. Timers exclude file reads and comparisons. Every restored snapshot must match its original byte for byte. Buffer bytes count retained payloads. Peak resident memory also includes the test, temporary buffers and libraries.
- **Save** measures RAM and disk round trips in separate processes so a retained quicksave cannot inflate the disk run's peak memory. It mutates RAM before each load and verifies the restored clock and memory. On the first pair each build also opens the other build's disk save and continues the same input sequence.
- **Menu** measures one cold open and 600 redraws using the actual ImGui menu. A counting texture driver records RGBA bytes submitted for upload. Rendered vertex counts must agree. No GPU timing is inferred.
- **Disc** reads 256 MiB of logical data per request size using groups of 1, 32 and 1,024 sectors with a warm filesystem cache. The raw-track option also exercises mode conversion. Read and seek counts are calls to the storage abstraction. Physical device requests can differ.
- **Mixer and scheduler** are deterministic component workloads. They check stereo PCM CRCs for 0, 1, 8, 32 and 64 voices and timer callback counts and timing checksums over 10 million timeslices, including clock rollover.
- **Phone** measures 100 changed and 100 idle checkpoints after warm-up. Body bytes exclude headers, HTTP polling and radio overhead. Storage bytes are the accumulated UTF-8 lengths of values passed to `sessionStorage.setItem`. Record bytes measure the last recovery value. First syncs, dense changes, retries and older peers can use a full image.

CPU timings include process threads during each timed region. Wall times can include scheduling delays. Peak resident bytes are process high-water marks up to that point. Compare like workloads on an otherwise idle host and inspect individual pairs when changes are small.
