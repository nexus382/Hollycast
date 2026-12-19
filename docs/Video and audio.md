<!-- Portions Copyright 2026 The Hollycast Authors -->
# Tune video and audio

Start with a scene you can repeat. Open the [performance overlay](Getting%20started.md#check-performance) and change one setting at a time. If a game runs at full speed but shows 30 FPS, check its original frame rate before lowering image quality.

## Picture quality and speed

1. Open **Settings → Video**. **Graphics API** lists the renderers available on your system. If a game shows a blank image or missing effects, try another available renderer with the same game settings.
2. Lower **Internal Resolution** if emulation slows during busy scenes. Raise it gradually if the game runs at full speed and 3D edges look rough.
3. Under **Transparent Sorting → Sorting Method**, start with **Per Triangle**. Try **Per Pixel** where available if glass, smoke or shadows overlap incorrectly. It can cost enough performance to require a lower resolution. **Per Strip** can introduce more sorting errors.
4. If the edges of the world disappear in **Widescreen**, turn it off and check the original view. A [widescreen game cheat](Game%20cheats.md) depends on the game revision. Test it separately.
5. For uneven motion at full speed, check [frame pacing and VRR](Frame%20pacing.md). For a softer or CRT-style picture, see [display shaders](Shaders.md).

## Sound and delay

Open **Settings → Audio**. Check **Volume Level** and **Audio Driver** if you hear nothing. **Enable DSP** controls Dreamcast sound processing.

- If audio breaks up during slow scenes, check emulation speed first. Lower the internal resolution and repeat the scene.
- If the game runs at full speed, try **Automatic Latency** where offered. For manual adjustment, increase **Audio Latency** in small steps until crackling stops.
- If sound follows the action noticeably late, lower the buffer in small steps. Return to the previous value if playback breaks up.

For sounds triggered by achievements, see [RetroAchievements sounds](retroachievements-sounds.md).
