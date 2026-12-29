<!-- Portions Copyright 2026 The Hollycast Authors -->
# Portable frame generation (experimental)

Hollycast uses built-in Vulkan interpolation. It inserts one estimated image between game frames and works independently of your scaling choice. A game running at 30 FPS can show about 60 pictures per second. Game speed and input sampling stay the same. The extra work can increase input delay or cause trails around moving objects.

### Try a 30 FPS Dreamcast game

1. In standalone Hollycast, open **Settings > Video**. Choose **Vulkan** under **Graphics API** and **Per Triangle** or **Per Strip** under **Transparent Sorting**.
2. Under **Frame Generation**, turn on **Enable Frame Generation (Experimental)**. It defaults to off. Start with **Auto**, **60 FPS** and **Balanced** quality.
3. Set **Frame Generation Stats** to **Both**. Resume gameplay and look for roughly 30 real + 30 generated frames per second, for 60 FPS total. The counters also work with the performance overlay off.
4. Watch a moving camera, a score or timer, and scenery revealed behind moving objects. If generated FPS stays at zero, check the status under the counters or reopen **Frame Generation**. Turn off display shaders, full framebuffer emulation, rotation and side-by-side 3D. Menus, paused comparisons, online play and fast forward suspend generation.

**Auto** leaves 60 FPS games alone. For a 60 FPS game on a 120 Hz or faster display, try **On** and **120 FPS**. The 60, 90 and 120 FPS targets are ceilings. Each real frame can produce at most one extra frame, so raising the ceiling above 60 cannot turn a 30 FPS game into a 90 or 120 FPS game. With vertical sync, the display must be able to show both pictures in each game frame interval.

Use the live frame generation comparison in [Compare Graphics](Graphics%20comparison.md) to see the difference in motion. **A** shows real frames and **B** requests frame generation. The counters appear during the comparison regardless of your regular stats setting. If B shows zero generated FPS, check the reason below the counters. The paused graphics profiles retain their own scaling settings.

### Inspect generated frames

Open **Settings > Video > Frame Generation > Frame Generation Diagnostics**. Choose **Normal** to restore alternating real and generated frames.

| View | What to look for |
| --- | --- |
| Generated frames only | The midpoint repeats in both display slots so you can inspect contours, scoreboards and trails without the real image alternating in. |
| Motion vectors | Gray means stationary. More red indicates movement to the right and more green indicates movement down. Blue shows confidence. |
| Motion confidence | White indicates a reliable motion estimate. Dark areas indicate uncertainty. |
| Fallback / held pixels | Orange marks pixels held from a real image. Cyan marks interpolation. Stable areas appear in dim grayscale. |
| Interpolation coverage | Look at the pixels that changed between real frames. Cyan marks a result distinct from both originals, orange marks a match with an original, and black marks unchanged pixels. |

Coverage samples a 128 × 96 grid. A pixel counts as changing when any color channel changes by at least 32 out of 255 between real frames. The midpoint counts as distinct when it differs from each original by more than two levels in at least one channel. The percentage appears even with **Frame Generation Stats** off. A still scene or an empty sample shows **Interpolation coverage unavailable**. High coverage alone cannot tell you whether the motion looks correct.

A diagnostic repeats only when Hollycast can present a generated frame. During warmup, skipped frames or interruptions you may see the game image. The FPS counters continue to report game frames and extra presentations. Screenshots retain the original game image.

### Tuning

**Balanced** and **Quality** first look for broad motion at half resolution. The renderer compares the camera estimate with nearby motion, previous frames and tracked surfaces before refining individual tiles at full resolution. This lets the camera pan while an object moves in another direction. **Performance** skips the wider search. Automatic pacing can also skip it when the renderer repeatedly misses its deadlines.

For a slower GPU, try **Low Power**. It uses larger tiles and a shorter motion search. Fine moving edges can lose detail. Turn Low Power off to restore your quality and motion settings.

| If you see | Try |
| --- | --- |
| Lower real FPS | Choose **Performance** quality or **Standard** motion estimation. |
| Broken edges or trails in motion | Try **Enhanced** motion estimation or increase **Artifact Protection**. Higher protection can make movement less smooth. |
| Wobbling scores or timers | Enable **HUD Protection**. Turn it off if parts of the scene appear stuck. |
| Uneven motion | Start with **Automatic** pacing, which adjusts for late frames. Try **Fixed** for a steady game frame rate. |
| Delayed controls | Disable generation and compare the same sequence. |
