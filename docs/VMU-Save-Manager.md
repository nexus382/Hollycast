<!-- Portions Copyright 2026 The Hollycast Authors -->
# VMU Save Manager

Open **Tools â†’ VMU Save Manager** from the library, or **Settings â†’ Controls â†’ Memory Cards â†’ Open VMU Save Manager**. A card selected in Settings opens in Card A. You can edit offline images without booting the BIOS.

## Copy one save

1. Open the card with the save in **Card A** and the card you want to put it on in **Card B**. On a narrow screen, switch between the two tabs.
2. Select the save on A. Check the name and free blocks on B. If B already has a save with that name, choose another card.
3. Choose **Copy** and check the destination before you confirm. Leave **Back up on edit** on.
4. Select the destination card in VMU Settings and load the save from inside the game. Keep the original until you’ve checked it.

## Choose two cards

Select shared or per-game images from the configured VMU folder. Use **Browse** for another local `.bin` or `.vmu` file. Select **Path** to see the full location. The same image cannot be selected in both panes.

With per-game VMUs enabled, Hollycast creates the A1 card when a game starts. On normal game exit, it removes only a new, untouched card that still matches the blank template in memory and on disk. Any storage write, including an autosave or settings change, keeps the card. Existing cards, shared cards and manually created images are left in place. If the device was reconnected, a state was restored or the file cannot be verified, Hollycast keeps the image.

Only standard 128 KiB images with 200 user blocks are editable. **New card** creates a separate image using Hollycast's blank-card template. Existing files and reserved system names such as `dc_nvmem.bin` are refused.

Each occupied directory record gets a row, including saves with missing or damaged artwork. Icons animate in both the list and the selected save's details. Hover over a row for a quick preview or select it to see its type, size, protection, timestamp and available descriptions. Hover over a control for help, including why an action is unavailable. Legacy text bytes outside printable ASCII appear as hexadecimal escapes. Card transfers preserve the original bytes.

Expanded images, DCM containers and proprietary or encrypted formats are unsupported. The editor shows safely reachable entries on damaged cards and disables changes. It cannot recover an unreachable directory.

## Manage saves

- **Copy** keeps the source. **Move** removes the source entry after verifying the destination. Both require distinct cards and enough free blocks and directory space. Mini-games need consecutive free blocks starting at zero. A matching name, even with different ASCII capitalization, prevents the transfer.
- You can copy or move a **copy-protected** save between cards. The destination keeps the protection flag. Individual export stays disabled for protected saves.
- **Delete** requires confirmation, including for protected saves.
- **Import** accepts a DCI, a VMI with a unique matching VMS in the same folder, or a raw VMS. DCI and VMI restore protection flags. A raw VMS lacks the directory record. Supply the exact VMU name and type. Hollycast creates a new timestamp for it.
- **Export** defaults to DCI, which preserves the complete directory record and all allocated bytes. VMI + VMS creates two new files and rejects case variants of either name. This format cannot represent every directory byte. If a declared payload ends before nonzero trailing data, use DCI to preserve the entire save.

## Safety and recovery

Exit any game, including a paused game, and finish pending transfers. Mounted emulated VMUs block editing. Close other emulator instances and external editors using these images for the entire operation. There is no inter-process lock.

Use a local folder that supports exclusive creation, atomic replacement and synchronization. Switch, UWP and content-provider destinations such as Android SAF are read-only in this editor. The manager does not access physical VMUs.

**Back up on edit** is on by default. The manager remembers this setting for all cards. Each edit keeps one verified copy of the previous card beside the original, for example `vmu_save_A1.bin.auto.bak`. The next edit replaces that copy. Copy backs up the destination, move backs up both cards, and import or delete backs up the affected card. Opening a card, exporting a save and saving during gameplay do not create these backups.

Turn **Back up on edit** off to skip automatic backups. Existing backups stay in place. **Back up card** still creates a separate, verified manual copy of the entire image, even for a full 128 KiB card with a damaged directory. Manual copies use `.bak`, `.bak.1` and so on. The manager leaves older numbered backups alone.

Backup files stay out of the card list. **Last backups** shows the paths from the latest successful backup or edit in this session. Choose **Restore backup** to list automatic and manual backups in your VMU folder, select one and create a separate card from it. Use **Choose backup folder** for backups stored elsewhere. The backup and original card are kept, and existing output files cannot be overwritten. Complete but damaged backups can also be restored as separate images.

With either setting, Hollycast writes each new image to a sibling file, syncs it, closes it and checks the bytes. It compares the on-disk originals with the loaded images before replacement. Linked destinations and read-only files are refused. If automatic backups are enabled and the manager cannot verify one, the edit stops before either card is replaced.

A move verifies the destination before removing the source entry. POSIX hosts sync the parent directory after publication. Desktop Windows uses write-through moves. **The two card replacements are separate operations.** An interruption between them can leave a duplicate. No software can guarantee persistence if a device ignores flush requests.

If the second write fails, the manager restores the destination only when the source still matches its original bytes and the destination still matches the new image. If verification or synchronization fails, inspect both images and the reported backups before retrying. Keep copies of all files until you know which version to restore.

A failed VMI/VMS export removes its newly created payload only when the bytes are unchanged and no descriptor exists. Otherwise it reports the paths for inspection. A crash can leave a partial pair or staging file.

## Verify on disposable images

1. Run the standalone CTest `vmu_save_editor` and the integrated GoogleTest filter `VmuSaveEditor.*:VmuHostStore.*`. The latter exercises host storage, backups, rollback, alias detection and the mounted-device guard using temporary files.
2. Open both entry points. Check hover help, animation in the list and details, an iconless entry, a damaged card and narrow-screen navigation. Back up the same card manually twice and verify both copies byte for byte. Restore an automatic backup and a numbered manual backup as new cards. Confirm existing filenames and incomplete backups are refused.
3. Cancel a protected move and check the originals. Confirm the move and verify the flag and payload. Edit a card twice and verify its single `.auto.bak` matches the image immediately before the second edit. Turn backups off and restart Hollycast. Check that the setting persists, edits refresh both panes, and existing backups stay unchanged.
4. Round-trip DCI and VMI/VMS into fresh images. Try a missing companion, case collisions, insufficient capacity and a protected entry.
5. Try an unwritable source and a stale card. Change a disposable image before pressing **Confirm**, then close the external editor. Verify that the changed image survives.
6. Confirm that a paused game cannot edit a VMU. On Android, check an app-accessible local folder and a SAF folder separately. Boot a title with the disposable image and check that it reads its save.
