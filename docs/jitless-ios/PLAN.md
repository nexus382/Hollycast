# JITless iOS integration

Base `dev` at `74e02a67de3522510eed39832b6e30ba669d0ad5`. Integration branch `jitless-ios`. The checkout began clean, with the gitlinks uninitialized. The exact dependency revisions are in the base tree (`git ls-tree -r HEAD | grep '^160000'`). The integration commit and test run records are in RESULTS.md.

## Decisions

- Use the existing SH-4, ARM7 and DSP interpreters. The separate `origin/feat/jitless-shil-vm` experiment (tip `35ac34dd8`, common ancestor `c517c3661`) changes dispatch and introduces cache validity obligations. It has no baseline measurement for this app on this Mac. Keep dispatch, guest clocks, the interpreter's existing cycle model, FPU contraction, and save-state format as on dev.
- Select the backends at compile and link time. Emulator-owned code caches and executable allocation entry points must be unavailable to an interpreter-only caller. Runtime preferences may contain old desktop values. Every execution and SH-4 cache decision must still select the compiled backend.
- Use the native UIKit/GLKit frontend for both Apple targets. Build each against its own SDK. The macOS Metal renderer and desktop test bridge do not implement the iOS frontend.
- Use one full build at a time on this 8-core, 16 GiB M1 Pro. Keep unit tests apart from playable builds. Reserve a single task-owned Simulator for interactive work and suspend compilation during benchmarks.

## Task ledger

| ID | Owner | Dependencies | Deliverable |
| --- | --- | --- | --- |
| B1 | Sol-low build worker | Base | CMake, source selection, Debug/Release Simulator and device presets |
| F1 | Sol-low frontend worker | B1 interface | Launch and lifecycle on ordinary UIKit, SDK graphics capabilities |
| T1 | Sol-low interpreter worker | Base | Production SH-4 Run, scheduler, ARM7 and DSP tests |
| M1/V1 | Sol-low interpreter worker | T1, review | RAM fault classification, reset timing, old config and saved-state regressions |
| C1 | Astra | B1, F1, R1 | Executable allocation guards, effective backend selection, diagnostics |
| S1/S2 | Sol-low frontend worker | B1, F1 | Real-app automation, open guest fixtures, visible and sustained checks |
| H1/R2 | Sol-low build worker | Integrated changes | Host JITless, JIT regression and sanitizer runs, independent memory review |
| R1/R3 | Sol-low interpreter and frontend workers, Astra | B1, C1, T1, M1 | Cross-review build, CPU, memory, timing, fixtures and lifecycle |
| A1 | Astra | Integrated Release, installed full Xcode and runtime | Actual install, cold launch, gameplay, saves, audio, screenshot/log evidence |
| P1 | Astra | A1, reproducible scenes | Baseline, profile, three paired Release runs and variability before accepting any optimization |
| H2 | Sol-low strict MMU worker, independent review by hosted-runner worker | T1, H1 | Move the shared MMU helper without changing its behavior, correct strict test setup and run the integrated native suites |
| HC-CI2 / HC-GLES | Separate Sol-low diagnostic and renderer workers | Hosted Xcode build | Locate the first SDK build failure, verify ES format capabilities and preserve desktop formats |
| HC-NATIVE | Sol-low UI worker | Local Release app and runtime | Own the dedicated iPad, run visible guest, save/load, lifecycle and sustained checks |
| HC-DEVICE | Sol-low build worker | Local Xcode and integrated renderer | Build the unsigned iphoneos target, inspect its platform and actual linker inputs |
| HC-S1R / HC-S1F | Independent Sol-low UI reviewer | P1 tooling | Check profiling metrics and make repeated comparison installs preserve existing user data |

The live dependency gate and individual dispositions are in RESULTS.md. The model overrides were explicitly set on each fresh worker. The primary session reports `gpt-6.2-astra` and each implementation/verification worker was launched as `gpt-6.2-sol` at low effort.
