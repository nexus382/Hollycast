# VMU Save Manager

Open **Tools → VMU Save Manager** from the game library, or **Settings → Controls → Memory Cards → Open VMU Save Manager**. An image selected in Settings opens in Card A. No BIOS boot is needed.

Use each pane's selector for files in the configured VMU folder, or Browse for a local .bin or .vmu image. On narrow screens the same two independent cards appear in tabs. The list is drawn from occupied directory records, not game-library icons. Select an entry to see its name, type, copy protection, allocation, timestamp and available package metadata/artwork. The editor displays the first icon frame. Non-ASCII legacy text is escaped for display; raw metadata is not recoded when copying.

## Working with saves

- Copy or move between distinct offline cards. Name conflicts (including ASCII case aliases), full directories and insufficient space are rejected, never overwritten. Mini-games require contiguous space starting at block zero.
- Delete requires confirmation. Copy-protected entries can be viewed and deliberately deleted but not copied, moved or exported. Restoring a DCI or VMI retains its protection flag.
- Import a DCI directly, a VMI with a unique matching VMS in the same folder, or a raw VMS. A raw VMS lacks a directory record: enter its exact in-game name and select the correct data/mini-game type. Raw VMS import creates a new directory timestamp. The manager does not fetch companions from the Internet.
- Export DCI for lossless round trips, including opaque saves with invalid or absent icon metadata. VMI + VMS export creates two new named files; it won't overwrite either. A VMI does not represent every reserved byte of a native directory record. Choose DCI when preserving those bytes matters.
- New card creates a fresh standard 128 KiB image from the emulator's blank-card template. It never formats an existing image. Exported basenames are deliberately restricted; raw VMU directory names are separate from host paths.
- Standard 200-user-block images only. Expanded cards, wrapped/full-card DCM, encrypted or other proprietary containers are not supported. Unsupported entries and reachable rows on damaged cards are shown, but mutation is blocked. A damaged/unreachable directory cannot be reconstructed by the editor. There is no repair command.
- Writes require an ordinary local filesystem with exclusive-create and sibling atomic-publish support. Content-provider/SAF destinations and Switch are deliberately read-only. Where available, use an app-accessible regular folder or move a disposable image to a desktop. The existing Transfer Saves subsystem and physical VMUs are not altered.

## Safety and recovery

Exit any game, including a paused game; finish pending save transfers. Keep other emulator instances and external tools away from both images throughout the operation. There is no inter-process lock. A configured slot name alone is not a live device: actual mounted emulated VMUs cause the editor to disable writes.

The editor stages and reads back the whole new image. It compares the selected image byte-for-byte with the current file before publishing. Changed originals receive adjacent, exclusive .bak, .bak.1, … backups; backups are retained even on success. Local symlink/hard-link destinations, unsupported atomic operations, stale images and failed verifications are refused, rather than falling back to truncation.

Two-file moves are **not** crash-atomic. The destination is written and reread before the source entry is removed. After a normal error, the destination can be rolled back if the source is still the original and the destination still matches what was just written. If either cannot be verified, keep both images and backups and inspect them before retrying. A crash between writes may leave a duplicate, not an intentionally source-first deletion. A failed VMI/VMS pair export cleans up an exclusively created payload only if untouched and no descriptor exists; otherwise it reports the paths for inspection. A process crash can leave one new export or a staging file. Restore offline from backup copies only after identifying which image must be recovered.

## Acceptance on disposable copies

1. Build the native application and the standalone vmu_save_editor regression target. Run the standalone CTest named vmu_save_editor or the integrated VmuSaveEditor.* Google Tests. These use memory fixtures, not the user's VMU directory.
2. Open from both the Tools menu and Controls settings. Cancel each mutating dialog; compare originals byte-for-byte. Open two standard test cards. Scroll in narrow/touch layout, select an iconless entry and inspect a corrupt directory read-only.
3. Copy, move and delete on disposable cards; close/reopen HollyCast between checks. Verify original backups, destination data, duplicate-name refusal, free block counts and proper menu updates.
4. Export/import both DCI and a VMI/VMS pair into fresh images. Try a missing companion, colliding exports, insufficient capacity and a protected save. Try a permitted local Android folder and a SAF folder separately. Confirm a paused game cannot edit a card.
5. On a separate test copy, interrupt a move or make the source file unwritable; verify the readable destination and original backups. Check stale files by changing a copy in a separate process **before** pressing Confirm, then closing that process.
6. Finally boot the title with the test image and verify it reads its save. UI, filesystem behavior, in-game acceptance and platform-specific behavior require real runs; source review does not establish them.
