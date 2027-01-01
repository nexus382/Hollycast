<!-- Portions Copyright 2026 The Hollycast Authors -->
# Compare graphics

During offline play, open the pause menu and choose **Compare Graphics**. You can also choose **Compare A/B** from **Shader Preview** or **Texture Filtering Live Tune**. The game advances to a frame Hollycast can capture, then pauses. No save slot is used.

1. Choose **Edit A**, **Edit B** or **Edit C**. In Quick settings, an eligible Vulkan image smaller than the game area starts with your current setting on A and Fast Edge on B. If you started with Fast Edge, A uses linear scaling and B retains your settings. C starts at a higher internal resolution and renders on demand. The shader and filtering entry points preserve the settings you were tuning.
2. Choose **Quick settings**, **Video**, **Shaders** or **Filtering**. Adjust the selected profile. **Copy from A**, **Copy from B** and **Copy from C** copy settings into the selected side. **Changes** lists differences between profiles. A read-only game setting can limit what changes.
3. Select **A / B / C** for a three-way horizontal or vertical split. Drag either divider. Choose **A / B**, **A / C** or **B / C** for a blend or a difference view. Each side also has a full-screen view.
4. **Expand** gives the picture more room. **Flip** switches full-frame views and **Hold** temporarily shows the other side. Zoom to 2x or 4x and move the pointer over the picture to magnify the same position in every view. The X and Y sliders also move the zoom area. Small screens put extra controls in the mode picker.
5. Choose **12**, **30** or **60 frames** below **Record motion**. **Full** uses the same resolution as the still. **Half** and **Quarter** reduce each dimension of the completed picture to save memory. These choices apply to your next recording.
6. Select **Record motion**. This advances gameplay even if you later cancel. Once paused, Hollycast replays the same recorded drawing commands for the selected profiles. Switching pairs reuses the common profile where possible.
7. **100%** follows recorded game timing. Choose **50%** or **25%** for slower playback. Pause, use the arrows or drag the frame slider to inspect a full-resolution image. A reduced recording may take a moment to re-render when paused. **Still frame** shows the last frame of the clip.
8. The difference modes always compare the full-size images. Switching to a difference view during reduced playback can rebuild the loop with fewer frames. Available memory, command size and recording time can shorten a clip. The slider shows the actual frame count. All selected profiles must use a compatible Dreamcast renderer with full framebuffer emulation off. Leaving Compare Graphics releases the recording.
9. Choose **Use A**, **Use B** or **Use C** to keep settings. **Cancel** restores your original settings. Optional **Graphics A/B (Flip)** and **Graphics A/B (Hold)** bindings work on the selected views.

## Compare frame generation live

For a 30 FPS Vulkan Dreamcast game, choose **Compare frame generation live**. A shows real frames and B uses the last selected frame generation preset (Quality by default). The sides switch every four seconds or when you press **Graphics A/B (Flip)**. Pause to stop. This resumes gameplay with the original video settings and discards unsaved comparison edits.

Use **Frame Generation Diagnostics (B)** before starting to inspect [generated frames, motion and coverage](Frame%20generation.md#inspect-generated-frames). The selection applies only to the live B view. It leaves normal gameplay and paused profiles unchanged.

## Saving settings

For a three-way test, use linear scaling on A, Fast Edge on B and [AMD FSR 1](AMD%20FSR.md) on C. Use **Manual** for both upscalers and set the same input resolution below the display area on all three. Compare lettering, thin lines and moving edges.

To compare spatial scaling on a 1080p screen, try **A** at 1080p with Upscaling Method off, **B** with Fast Edge and **C** with AMD FSR 1. Set both upscalers to a 1080p target and **Performance**. A 4:3 picture occupies 1440 × 1080 pixels on this screen. A 720p input supplies 960 × 720 pixels. Compare at the same window size. This compares the two reconstructed images against a full-resolution render.

### Vulkan rendering options

In **Settings > Video > Resolution and Upscaling** or **Compare Graphics > Quick settings**, choose **Upscaling Method**. With **Fast Edge** or **AMD FSR 1**, choose **Target Resolution**, then **Upscaling Quality**. The same resolution selector sets **Internal Resolution** when the method is Off or the quality is Manual. [Frame generation](Frame%20generation.md) is independent.

| Upscaling Quality | Input for a 1080p target | Scene pixels vs. full resolution |
| --- | --- | --- |
| Quality | 960p | 79% |
| Balanced | 840p | 60% |
| Performance | 720p | 44% |
| Manual | Your chosen input | Depends on the input |

The quality row shows the typical input and target for the selected preset. During a game, **Last frame** reports the actual Vulkan input and upscaled size. **Game area** appears when the image also needs to fit a different viewport. A bypass message means the upscaler did not run on that frame. Adaptive Resolution and unusual game video modes can change the input.

Changing the target keeps the preset. At 4:3, Quality renders a typical scene at 1280 × 960 and reconstructs it at 1440 × 1080. At 16:9, the same 1080p target produces 1920 × 1080. Resizing the window keeps the target height. Match the target to the visible game area to avoid a final resize. When the target matches the screen height and the menu bar takes up part of it, Fast Edge and FSR can upscale directly to the remaining game area. This requires an unrotated picture and an input smaller than the game area on both axes. Higher targets can add work even if the window is small. The percentages describe the scene pixel count. Actual GPU savings depend on the game and the cost of the upscaler.

**Manual** enlarges your chosen input directly to the game area when it is smaller. Turning upscaling off renders at the selected resolution. Older profiles without a quality setting keep their original input sizes. Integer scaling, full framebuffer emulation and display shaders suspend automatic sizing. **Advanced Scaling** in Video holds the resize filter, integer scaling, edge smoothing and scene options.

**Fast Edge** adjusts where each pixel samples the original image. At 0–60% sharpness with Output Edge AA off, it uses one bilinear sample per output pixel. Above 60%, it gradually adds four neighboring samples for extra texture contrast. Strong edges get less sharpening to limit halos. Sharpness supports 0–300% and defaults to 60%. Existing settings and saved profiles keep their values. Higher settings can increase grain and edge shimmer in motion. Zero disables added sharpening and keeps resize filtering available. Compare thin railings, text and slow camera pans. Raise **Output Edge AA** to reduce sharpening and soften strong diagonal contrast using four neighboring samples.

**HUD Enhancement** for Fast Edge averages four samples for small, flat, alpha-blended rectangles. When the game enlarges a linearly filtered sprite, it preserves the game's bilinear weights so the final sharpening pass is applied only once. Point-filtered and shrinking sprites keep the original four subpixel samples. Each color is weighted by opacity to keep transparent texels from staining the edges of letters. This happens at the internal resolution before upscaling. Switch it off to compare thin type and sprites. Use Per Triangle or Per Strip sorting, automatic texture filtering and no extra sample filter. Depth, clipping and draw order stay with the original scene.

**Selective texture supersampling** takes additional samples on high-contrast opaque textures. On GPUs with Vulkan triangle coordinates it also samples near triangle edges and excludes samples outside the triangle. Polygon coverage stays unchanged. This adds work and has no effect on punch-through polygons, translucent surfaces, paletted textures, bump maps, advanced texture filters or render-to-texture passes.

**Mixed Resolution** draws GPU render-to-texture effects at their original guest size while keeping the main scene at the selected resolution. It only affects games that use these passes. It skips textures copied back to video memory. Check mirrors, monitors and reflections in live play because a paused replay can reuse textures from the original frame.

**Adaptive Resolution** uses GPU timing to reduce the main scene's size under sustained load and restore detail when there is headroom. The selected input resolution sets the ceiling. Minimum Internal Resolution sets the floor as a percentage of that height. The controller cannot speed up a CPU-bound game. It pauses during Compare Graphics so each profile has a repeatable resolution. Use live play to evaluate it.

When Fast Edge or mixed resolution is selected, the controller reserves 10% of the frame budget for work outside the timed screen pass. Android Battery Saver or a moderate thermal warning can limit the scale to 90%. Severe thermal pressure can limit it to 80%. The user’s minimum takes precedence. These limits only affect Adaptive Resolution. When pressure drops, the controller recovers detail gradually.

The three scene options require standalone Vulkan with Per Triangle or Per Strip sorting. Turn off full framebuffer emulation. Adaptive Resolution also requires GPU timing and suspends while frame generation or selective texture supersampling is active.

Open **Saved graphics profiles** in Compare or **Settings > Video**. Select **All games** or **This game**, pick one of three slots and enter an optional name. Saving records the graphics settings and shader choices. Overwriting requires confirmation. These slots load manually. In Compare, **Load profile** changes the selected side. Cancelling a comparison leaves any explicitly saved slots intact.

## Reading the comparison

**Color difference** shows the absolute change in each RGB channel. **Sharpness** highlights stronger local detail in cyan for the first image or amber for the second. **Edge changes** highlights shifts in edge position, strength or direction. Black indicates a match for the selected measure. Gain amplifies small differences. A larger change alone cannot tell you which picture is more accurate.

Vulkan can refresh final scaling, smoothing and sharpening on a retained still without replaying the scene. If the original image is no longer available or an earlier stage changes, Hollycast rebuilds the preview.

Each preview reports **Render** for the game input and **Display** for the final game area when the renderer supplies those sizes. **Capture** is the size of the saved preview when its dimensions differ.

Hollycast can replay the same captured PowerVR drawing commands with different graphics settings. The renderer uses the textures available at pause. Games with multiple screen passes, dynamic textures or time-dependent effects can look different in motion. Check the result while playing too.

**Capture next frame** advances the game, clears the loop and replaces one still. Use it for a new moment or when a mode such as full framebuffer emulation or Hikaru needs another game frame. The viewer indicates when the pictures come from different moments. A stereo capture uses the left eye.

Changes to frame pacing, threading or frame skipping need gameplay to evaluate. Replacement textures and texture upscaling can require a cache refresh or a reload. Widescreen and frame rate cheats take effect at launch. Display shaders bypass Fast Edge and AMD FSR 1. Check the status below the controls to confirm the actual effect.

Online sessions, Hardcore mode and linked boards do not support this preview.
