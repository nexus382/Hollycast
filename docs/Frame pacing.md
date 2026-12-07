<!-- Portions Copyright 2026 The Hollycast Authors -->
# VRR and smooth frame pacing

These options are available in current Dev standalone builds under **Settings → Video**. They are unavailable in the Hikaru video settings.

## Smooth Frame Pacing

Leave **Smooth Frame Pacing** enabled for normal offline play. It is on by default and spaces presentations using the game's own video timing. It improves the spacing of frames while keeping the game's original frame rate.

On Android, **Frame Pacing (Experimental)** is a separate option. With VSync enabled it can pace frames in modes where the shared pacer is inactive, including online play.

## Variable Refresh Rate

1. Check that your display supports VRR. Enable adaptive sync in the display menu and the system or graphics driver settings.
2. In Hollycast, enable **Variable Refresh Rate (VRR)**. It is off by default. Use borderless mode with Direct3D 11.
3. Play a familiar game and check for tearing or uneven motion. If VRR causes tearing, confirm your display and driver are both using it. If the issue persists, turn VRR off and enable VSync.

VRR takes priority over VSync and Duplicate Frames. To use **Duplicate Frames** with Vulkan on a high refresh rate display, enable VSync and turn off both VRR and Smooth Frame Pacing.
