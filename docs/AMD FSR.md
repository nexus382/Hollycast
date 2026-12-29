<!-- Portions Copyright 2026 The Hollycast Authors -->
# AMD FidelityFX Super Resolution 1

In standalone Hollycast, choose **Settings > Video > Graphics API > Vulkan**. Under **Rendering Options**, set **Final Scaling** to **AMD FSR 1**. In [Compare Graphics](Graphics%20comparison.md), use **Quick settings > Final scaling** to try it on one side. Each graphics profile remembers the scaling method and FSR sharpness.

Choose an internal resolution smaller than the game area. The suggestion button uses the available height and aspect ratio. On a 1920 × 1080 display, a 4:3 game normally occupies 1440 × 1080. Try 720p internal for a 960 × 720 input. A 1920p setting renders a 2560 × 1920 picture at 4:3, already larger than this display.

FSR 1 estimates edge shapes from the current picture to enlarge it. It uses neither jitter nor earlier frames. **FSR Sharpness** at zero uses only the upscaling pass (EASU). Higher values add contrast-adaptive sharpening (RCAS) on the enlarged image. Start with 50% and lower it if text or thin lines acquire bright outlines. FSR 1 bypasses the regular sharpening and Output Edge AA controls.

Display shaders, side-by-side stereo and Hikaru bypass FSR. Matching or reducing the image size also bypasses FSR. Look at the last frame or captured profile status to check which path ran.

Increasing internal resolution can cost less GPU time than reconstructing a low-resolution picture in some games. Compare the same section of a game at a fixed display size. FSR 1 only changes how existing pictures are scaled.

The Vulkan shaders adapt AMD's [EASU and RCAS reference implementation](https://github.com/GPUOpen-Effects/FidelityFX-FSR/blob/a21ffb8f6c13233ba336352bdff293894c706575/ffx-fsr/ffx_fsr1.h). The source includes the original license.

You can also try [portable frame generation](Frame%20generation.md) with or without FSR 1.
