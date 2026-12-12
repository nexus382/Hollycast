<!-- Portions Copyright 2026 The Hollycast Authors -->
# MetalFX upscaling

MetalFX is available in the December 6 Master build and in Dev on compatible Macs. It runs through the experimental native Metal renderer.

1. Open **Settings → Video → Graphics API** and choose **Metal (Experimental)**.
2. In Video settings, enable **MetalFX Upscaling**. Spatial upscaling sharpens the image when it is rendered smaller than its display area. To see its effect, try a larger window with the same internal resolution.
3. If available, turn on **Use Temporal Upscaling**. It uses motion and depth across frames and requires macOS 13 or later and supported hardware. Hollycast falls back to spatial upscaling when temporal inputs are unavailable. Hikaru uses spatial upscaling.
4. If the temporal result looks worse in motion, turn **Use Temporal Upscaling** off and keep spatial upscaling on. If the main MetalFX control is unavailable, check that native Metal is selected and the Mac supports MetalFX.

See the [native Metal renderer guide](Native%20Metal%20renderer.md) for renderer selection and transparency sorting.
