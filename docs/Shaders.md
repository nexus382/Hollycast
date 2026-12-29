<!-- Portions Copyright 2026 The Hollycast Authors -->
# Display shaders

Display shaders process the finished game image. Hollycast supports GLSL and
Slang shaders and presets, plus supported ReShade FX effects. Compatibility
depends on the shader, graphics API and device. Keep shader packages and their
associated files together.

1. Open the **Shader** settings page. Under **Shader Library**, choose **Change
   Folder** to select your shader folder, or use the default folder. Hollycast
   scans it recursively; use **Refresh List** after adding files.
2. Select the shaders you want from the recognized list. Use the filter to find
   them. **Active Shader Layers** shows the selected stack and lets you change
   its order. A preset may itself contain multiple passes.
3. Check **Status and Parameters** for activation errors and adjustable options.
   Missing assets or unsupported requirements can prevent activation.
4. With a game running, choose **Preview and Adjust** to see changes beside the
   game. Live preview requires a supported renderer and a pausable game; it is
   unavailable during online play.

On supported macOS hardware, the experimental native Metal renderer also offers
MetalFX upscaling under **Video > Resolution and Upscaling**. Spatial and optional
temporal upscaling are described in the [Metal renderer guide](Native%20Metal%20renderer.md).
