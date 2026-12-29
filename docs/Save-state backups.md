<!-- Portions Copyright 2026 The Hollycast Authors -->
# Save-state backups

Hollycast keeps one previous save state per numbered manual slot. The backup is created when you save over an occupied slot. The first save into an empty slot has no previous state to keep.

When you [import a save state](Transfer%20Saves.md), **Keep both** moves the outgoing state to a free manual slot. **Replace** rotates the outgoing state into the backup for its slot. Both put the incoming state in the original slot.

## Load the previous save from a slot

1. Open the in-game menu and choose **Save State**. Saving to an occupied **Save Slot** keeps the previous state as that slot’s backup.
2. Open the in-game menu and choose **Load State**. On macOS, you can also use the native **Load State** menu to open the slot picker.
3. Select **Load Slot N (BKP, date and time)** for the numbered slot you want. It appears below the current save for that slot. Use the timestamp or screenshot, when available, to tell them apart.
4. Continue playing from the loaded state. The ordinary **Load Slot N** entry still holds the newer save until you overwrite that slot. If you want to keep both points, save the loaded backup to a different numbered slot.

Saving over the same slot again replaces its previous backup. Autosaves and in-game VMU saves use separate storage. Keep copies of important states when switching emulator builds, since state compatibility can change. Save-state loading is unavailable in RetroAchievements Hardcore and can be restricted during multiplayer.
