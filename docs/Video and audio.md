<!-- Portions Copyright 2026 The Hollycast Authors -->
# Tune video and audio

Start with a scene you can repeat. Open the [performance overlay](Getting%20started.md#check-performance) and change one setting at a time. If a game runs at full speed but shows 30 FPS, check its original frame rate before lowering image quality.

## Pick a starting point

Open **Settings → Video → Quality Presets**. Try **Medium (Balanced)** for 720p, or **Low** for native 480p. If you’ve already got the game running how you like and just want a sharper picture, change **Internal Resolution** on its own. Presets can also change the SH4 clock, frame skipping and where your VMUs sit. **Custom** means your settings no longer match a preset.

## Picture quality and speed

1. Open **Settings → Video**. **Graphics API** lists the renderers available on your system. If a game shows a blank image or missing effects, try another available renderer with the same game settings.
2. Lower **Internal Resolution** if emulation slows during busy scenes. Raise it gradually if the game runs at full speed and 3D edges look rough.
3. Under **Transparent Sorting → Sorting Method**, start with **Per Triangle**. Try **Per Pixel** where available if glass, smoke or shadows overlap incorrectly. It can cost enough performance to require a lower resolution. **Per Strip** can introduce more sorting errors.
4. If the edges of the world disappear in **Widescreen**, turn it off and check the original view. A [widescreen game cheat](Game%20cheats.md) depends on the game revision. Test it separately.
5. For uneven motion at full speed, check [frame pacing and VRR](Frame%20pacing.md). For a softer or CRT-style picture, see [display shaders](Shaders.md).

## See the difference while you play

Start a game offline, open **Settings → Video** and choose **Texture Filtering Live Tune**. Try a filter on a menu or a sign you can read easily. Change the maximum texture width to limit the effect to smaller textures. If an upscaling change doesn’t show up right away, refresh the texture cache or restart the game. Live Tune needs a game you can pause and is unavailable during GGPO.

### What should I try on Dev?

- **The game runs at 30 FPS and I want smoother motion.** Try [Frame Generation](Frame%20generation.md) on standalone Vulkan. It adds intermediate pictures. A [60 FPS game cheat](Game%20cheats.md) changes how a supported game runs.
- **I want a sharper picture without rendering at full resolution.** Try [Fast Edge and HUD Enhancement](Graphics%20comparison.md#vulkan-rendering-options) or [AMD FSR 1](AMD%20FSR.md). Compare lettering, fences and moving edges in [Compare Graphics](Graphics%20comparison.md).
- **I want to check one frame at a time.** Map [Frame Step](Frame%20Step.md) and **Pause**.

### Change the Vulkan driver on Android

On supported Android devices running Dev, choose **Settings → Video → Graphics API → Vulkan**. Under **Vulkan Driver**, select **Install Driver ZIP** and choose a trusted package that supports your GPU. You can keep more than one version installed. Restart HollyCast for the selection to take effect. If you see glitches, choose **System driver** and restart. This setting only affects HollyCast.

## Sound and delay

Open **Settings → Audio**. Check **Volume Level** and **Audio Driver** if you hear nothing. **Enable DSP** controls Dreamcast sound processing.

- If audio breaks up during slow scenes, check emulation speed first. Lower the internal resolution and repeat the scene.
- If the game runs at full speed, try **Automatic Latency** where offered. For manual adjustment, increase **Audio Latency** in small steps until crackling stops.
- If sound follows the action noticeably late, lower the buffer in small steps. Return to the previous value if playback breaks up.

For sounds triggered by achievements, see [RetroAchievements sounds](retroachievements-sounds.md).
