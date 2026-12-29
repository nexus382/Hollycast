<!-- Portions Copyright 2026 The Hollycast Authors -->
# Controls and hotkeys

## Map a keyboard or controller

1. Connect the controller, then open **Settings → Controls → Physical Devices**. Find the device and assign the port your game uses, usually **A** for player one.
2. Choose **Map** beside the device. In **Controller Mapping**, select **Dreamcast Controls** or **Arcade Controls**. Check the port if a port selector appears.
3. Choose **Map** beside an action and press the physical control you want. Use **Unmap** to clear a binding. Choose **Done** to keep your changes.
4. In **Dreamcast Devices**, check what is plugged into the emulated port. A controller assigned to A still needs the right emulated device on A. See [phone controls](Phone%20Accessories.md) for the wheel and fishing rod.

For a NAOMI game that uses extra inputs, check **Arcade Controls** on Dev for buttons 9–14. Both players need compatible builds for those inputs in netplay.

Use **Make Game Config** when available to customize just the current title. **Delete Game Config** removes its override. Use **Reset...** only if you want the default layout again.

On Dev, you can also [map Frame Step](Frame%20Step.md) to advance a game one frame at a time.

## Move and resize the touch controls

1. Under **Settings → Controls → Physical Devices**, choose **Settings** beside **Virtual Gamepad**. Turn on **Show Virtual Controller**.
2. Pick **Dreamcast** or **Arcade** under **Controller Layout**. Tap a control to select it, then drag it where you want it. You can set up the two layouts separately.
3. If you keep missing A but don’t want a bigger button covering your game, increase **Touch Size**. The blue outline shows where a tap will register. **Scaling** changes the size of the control itself. **Finger Size** changes how much space a touch covers across the pad.
4. To change the artwork, open **Dreamcast Images** or **Arcade Images**. Choose a built-in set or use **CHOOSE IMG...** to select a compatible PNG.
5. **Reset Unit** puts just the selected control back. **Reset Layout** resets the layout. Choose **Done** to save or **Cancel** to leave without keeping the changes.

## Resize a VMU screen

Under **Settings → On-screen display**, enable **Show VMU In-Game** and **Move VMU** on supported builds. Drag the display into place and adjust **VMU Size** independently of the interface scale. The range is 50% to 2,000% on desktop and 50% to 400% on Android. Choose 100% for the original size. Turn off **Move VMU** to lock the position.

To display a card on a separate device, see [Phone VMU](Phone%20VMU.md).

### Use a second screen on Android

On Dev, connect your second display, then enable **Settings → On-screen display → Show VMU on Secondary Display**. This puts controller A’s VMU on the other screen. Under **Secondary Display Scaling**, try **Fit** first. **Integer** keeps the pixel grid even. **Stretch** fills the display and can change the proportions. For a phone browser instead, use [Phone Accessories](Phone%20Accessories.md).

## Fast forward

- Map **Fast Forward (Hold)** for a temporary boost. Hold the button during offline play and release it to end the boost.
- Map **Fast Forward (Toggle)** to switch fast forward on and off with separate presses. If releasing Hold leaves the game running fast, turn off the toggle and release any other held fast-forward buttons.
- On touch builds, choose **Settings** beside the virtual device in **Controls → Physical Devices**. In the layout editor, check **Hold to Fast Forward** and choose **Done**. The on-screen fast-forward button now works while pressed.

Hold is disabled during online and multiboard play. If a binding seems to do nothing, check the selected layout and per-game configuration before remapping.

Under **Settings → Advanced → CPU & Emulation**, set **Fast-Forward Speed** to a cap or **Infinite** and choose whether to use **Fast-Forward Audio**.

## Rewind and states

Enable [Rewind](Rewind.md) before starting the game, then map **Rewind (hold)**. The touch editor also offers **Place Rewind (hold) button**. Release to resume from the earlier point.

**Save State** and **Load State** operate on the selected state slot. Check the slot first and use separate buttons for saving and loading. [Recover a previous manual state](Save-state%20backups.md) if you overwrite one. RetroAchievements Hardcore restricts loading states and rewinding.
