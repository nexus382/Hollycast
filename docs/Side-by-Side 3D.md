<!-- Portions Copyright 2026 The Hollycast Authors -->
# Side-by-side 3D

Side-by-Side 3D renders separate left and right views of a Dreamcast game. It is experimental in Dev standalone builds for Windows, Linux, and macOS. You need a 3D display or a viewer such as Virtual Desktop that can combine the two halves. A regular display shows both views side by side.

## Turn it on

1. Install a [current Dev build](https://github.com/nexus382/Hollycast/releases/tag/latest-dev) and start a Dreamcast game.
2. Open **Settings → Video**. Under **Graphics API**, choose standard Vulkan or OpenGL, or Direct3D 11 on Windows. Use **Per Triangle** or **Per Strip** transparency sorting. Per Pixel uses a different rendering path.
3. Turn off screen rotation, **Full Framebuffer Emulation**, and display shaders. Clear the active shader selection if a shader is still configured.
4. Enable **Side-by-Side 3D**, choose an **SBS Layout**, and return to the game.

## Choose a layout and set up your display

| Layout | What Hollycast sends | When to use it |
| --- | --- | --- |
| **Half SBS** | One frame with two views squeezed horizontally to fit. | Start here when your TV, monitor, or headset viewer expects Half SBS and stretches each half back out. |
| **Full SBS** | Two views that keep their proportions and fit inside their respective halves. You may see padding around them. | Use it with a viewer set up for Full SBS. Give the Hollycast window enough width to fit both eyes. |

On a 3D TV or monitor, show the Hollycast window on that display and turn on its matching side-by-side mode. In Virtual Desktop, open the desktop that shows Hollycast and select the side-by-side viewing mode that matches the layout you picked in Hollycast. Keep both halves of the game inside the captured desktop. If the result is stretched or clipped, match the layouts again and try Half SBS first. If the menu looks flat inside the viewer, that is expected. Hollycast shows the same menu in both eyes.

## Tune the image

- **3D Strength** controls how far apart the two views shift. Start low and raise it until the depth feels comfortable.
- **Convergence** sets the depth that lines up in both eyes and appears at the screen plane. Higher values bring that plane closer.
- **Swap Eyes** reverses the two views. Try it if depth looks inverted.
- **Near Depth Cutoff** helps flatten a HUD that appears too close. Enable it and adjust **Cutoff Depth** a little at a time. Lower values flatten more of the scene, so nearby game objects can lose depth too.
- **Reset 3D Tuning** restores the default strength, convergence, eye order, and cutoff settings. Change **SBS Layout** separately.

## Troubleshooting

- **The option is missing or disabled.** Confirm you are running a Dreamcast game in a supported standalone Dev build. Check the renderer and transparency mode, then turn off rotation and Full Framebuffer Emulation.
- **The game is flat or switches back to one view.** Clear display shaders and try a different supported renderer. Some effects and scenes may render differently or fall back to a single view.
- **The image looks wrong or feels uncomfortable.** Confirm that the viewer matches your SBS layout, lower 3D Strength, then adjust Convergence. Disable Side-by-Side 3D if the problem persists.
- **The game runs slower.** Hollycast renders a view for each eye. Lower the internal resolution if the game cannot hold speed.
