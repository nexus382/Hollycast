<!-- Portions Copyright 2026 The Hollycast Authors -->
# Portable frame generation (experimental)

Hollycast uses built-in Vulkan interpolation. It inserts one estimated image between game frames and works independently of your scaling choice. A game running at 30 FPS can show about 60 pictures per second. Game speed and input sampling stay the same. The extra work can increase input delay or cause trails around moving objects.

### Choose a mode

In standalone Hollycast, open **Settings > Video**. Select **Vulkan** under **Graphics API** and **Per Triangle** or **Per Strip** under **Transparent Sorting**. Under **Frame Generation**, choose **30 to 60 FPS (Experimental)**.

| Mode | When to use it |
| --- | --- |
| Off (default) | Show only the game's own frames for the lowest input delay. |
| Performance | Use less GPU time by tracking larger areas over shorter distances. Try this if Quality feels uneven. |
| Quality | Start here for moving characters, railings and other fine detail. Uses a finer motion grid and depth data when available. |

Both modes protect HUD sprites and adjust pacing automatically. They work with 30 FPS games, including 29.97 FPS. Other frame rates, including 25 and 60 FPS, pass through without interpolation. A late generated frame can be skipped to keep the next real frame on time.

To check the result, enable FPS in the performance overlay or start a live comparison. Look for about 30 real + 30 generated frames per second. If generated FPS stays at zero, check the status message. Use a display capable of 60 Hz, clear display shaders and turn off full framebuffer emulation, rotation and side-by-side 3D. Menus, paused comparisons, online play and fast forward suspend generation.

### Inspect generated frames

In [Compare Graphics](Graphics%20comparison.md), choose **Frame Generation Diagnostics (B)**, then **Compare frame generation live**. A shows real frames. B uses the last selected preset, or Quality if you have never chosen one. The counters appear automatically. Choose **Normal** for regular playback. Diagnostics end when you leave the live comparison.

| View | What to look for |
| --- | --- |
| Generated frames only | The midpoint repeats in both display slots so you can inspect contours, scoreboards and trails without the real image alternating in. |
| Motion vectors | Gray means stationary. More red indicates movement to the right and more green indicates movement down. Blue shows confidence. |
| Motion confidence | White indicates a reliable motion estimate. Dark areas indicate uncertainty. |
| Fallback / held pixels | Orange marks pixels held from a real image. Cyan marks interpolation. Stable areas appear in dim grayscale. |
| Interpolation coverage | Look at the pixels that changed between real frames. Cyan marks a result distinct from both originals, orange marks a match with an original, and black marks unchanged pixels. |

Coverage samples a 128 × 96 grid. A pixel counts as changing when any color channel changes by at least 32 out of 255 between real frames. The midpoint counts as distinct when it differs from each original by more than two levels in at least one channel. A still scene or an empty sample shows **Interpolation coverage unavailable**. High coverage alone cannot tell you whether the motion looks correct.

A diagnostic repeats only when Hollycast can present a generated frame. During warmup, skipped frames or interruptions you may see the game image. The FPS counters continue to report game frames and extra presentations. Screenshots retain the original game image.
