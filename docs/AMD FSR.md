<!-- Portions Copyright 2026 The Hollycast Authors -->
# AMD FidelityFX Super Resolution 1

In standalone Hollycast, choose **Settings > Video > Graphics API > Vulkan**. Under **Resolution and Upscaling**, set **Upscaling Method** to **AMD FSR 1**. In [Compare Graphics](Graphics%20comparison.md), use **Quick settings > Upscaling method**. Each profile remembers its method, quality and sharpness.

Set **Target Resolution** to the size you want FSR to produce. Start with **Quality** for fine detail. If the GPU needs more headroom, try **Balanced** or **Performance**. For a 4:3 game with a 1080p target, Performance normally renders 960 × 720 and enlarges it to 1440 × 1080. Match the target to the game area to avoid an additional resize. Choose **Manual** to set Internal Resolution yourself and upscale directly to the window.

FSR 1 estimates edge shapes from the current picture to enlarge it. It uses neither jitter nor earlier frames. **FSR Sharpness** at zero uses only the upscaling pass (EASU). Higher values add contrast-adaptive sharpening (RCAS) on the enlarged image. Start with 50% and lower it if text or thin lines acquire bright outlines. FSR 1 bypasses the regular sharpening and Output Edge AA controls.

Display shaders, side-by-side stereo and Hikaru bypass FSR. Matching or reducing the image size also bypasses FSR. Look at the last frame or captured profile status to check which path ran.

Increasing internal resolution can cost less GPU time than reconstructing a low-resolution picture in some games. Compare the same section of a game at a fixed display size. FSR 1 only changes how existing pictures are scaled.

The Vulkan shaders adapt AMD's [EASU and RCAS reference implementation](https://github.com/GPUOpen-Effects/FidelityFX-FSR/blob/a21ffb8f6c13233ba336352bdff293894c706575/ffx-fsr/ffx_fsr1.h). The source includes the original license.

You can also try [portable frame generation](Frame%20generation.md) with or without FSR 1.
