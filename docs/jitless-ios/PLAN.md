# JITless iOS integration

The integration began on `dev` at `74e02a67de3522510eed39832b6e30ba669d0ad5`. It builds an iOS application for ordinary Apple signing, using interpreters for SH-4, ARM7 and AICA DSP. The existing JIT-capable desktop build serves as a control. The built-in firmware path permits testing without external BIOS files.

| Work | Verification |
| --- | --- |
| Bind interpreter selection to the build and exclude native code generation | Local build guards, runtime backend-selection logs and native regressions passed. |
| Preserve guest behavior across reset, save/load, MMU, DMA and firmware I/O | Local native coverage passed for the exercised paths. See [Interpreter coverage](CPU-COVERAGE.md). |
| Use a native GPU-backed iOS renderer | The normal Simulator and iPhone presets select Metal. The explicit OpenGL ES Simulator preset remains available for reference and fallback builds. |
| Produce Debug and Release Simulator apps and unsigned iPhone Release | Local builds and linker map inspections completed with Xcode 27.3. Debug real title launch and Release real gameplay verified. |
| Verify sustained real gameplay using stock settings | Keep the current binary's evidence separate from prior diagnostic and endurance results. The opt-in hosted test requires 25 minutes of Gravity Wave play and reports completed game scenes and guest cycles for the same process. |
| Reach stock guest execution and real game frame-rate targets | Compare matched windows with DSP enabled, stock cycles, and consistent render settings. The mapped interpreter completed the same 600-frame Simulator flight at 59.400 and 45.561 FPS in two sessions. The first native JIT reference completed 504 frames at 50.310 FPS. The measured Simulator clock rate was below 200 MHz in both sessions. |
| Cold-launch a signed build on a physical iPhone | Pending signing and hardware verification. |

See [Verification results](RESULTS.md), [Simulator procedure](SIMULATOR.md) and [Performance](PERFORMANCE.md) for artifact identities, test commands and outstanding limitations.

## Measurement work at `998ec2fbb`

| Task | Owner | Dependency and checkpoint |
| --- | --- | --- |
| Ordinary Simulator gameplay and native controls | iOS implementation and independent verification workers | Release completed local 25-minute runs. Check the hosted first-run and HUD regressions on the current automation with a fresh install. |
| Matched JIT and JITless game FPS | Replay verification worker | Three native pairs per scene are complete. The clean-host workflow builds both backends and generates its own public in-flight save. |
| Interpreter dispatch and precision | CPU implementation and independent verification workers | Exact raw state and intermediate work match for the mapped integration. The private program-counter variant improved native flight throughput by about 5% and produced 79–96 ms gaps in repeated trials. It is held out of the build pending Simulator evidence. |
| Acceptance and integration | Lead | The 200 MHz gate applies to unrounded measured guest cycles per second. The JIT comparator counts actual processed scenes and records scene cadence separately for the same saved input. See [results](RESULTS.md) and [performance](PERFORMANCE.md). |
