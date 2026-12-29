<!-- Portions Copyright 2026 The Hollycast Authors -->
# Library, artwork and saves

## Find and launch a game

Choose **All Games** to browse your folders. Star a game to put it in **Favourites**. Open **Continue Playing** to find games with save states. **Resume** loads a recent state when permitted. **Start Fresh** boots the game normally and leaves in-game VMU saves available. If a state is incompatible, use Start Fresh and load from the game’s own menu.

### Filter by system

**All Games** combines every system by default. Turn on **Settings → Library → Show system selectors** to browse **Dreamcast**, **Naomi 1**, **Naomi 2**, **Atomiswave**, **System SP** or **Hikaru** separately. Use **Filter** or the magnifying glass to search that system. Clear the search and choose **All Games** to return to the full list.

To reuse your last scan, turn off **Scan for ROMs on startup** under **Settings → Library**. The change takes effect the next time you open HollyCast. Choose **Rescan Content** after adding or moving games, or if you have no saved scan yet.

## Convert disc images to CHD

1. Extract any ZIP or 7z archives. Keep each CUE or GDI file with its tracks.
2. Open **Settings → CHD Convert**. Choose the input type and **Browse source**. Select one game or a mixed folder to include subfolders. For a standalone ISO, choose DVD or data CD as appropriate. Use a CUE sheet for a mixed-mode CD.
3. Choose **Browse output** and pick a writable folder. Run **Preconvert check** to find missing tracks, unsupported CDI layouts, duplicate names and space issues.
4. Pick a compression profile, leave **Verify CHD before saving** on and select **Run conversion now**. HollyCast keeps the originals and skips existing outputs. After correcting a problem, choose **Retry failed conversions** to rerun just those games.

For a folder of games, **Convert two games at once** can run two conversions in parallel. **Benchmark all profiles** writes a separate CHD for each profile, so allow extra disk space. To see the results in your library, include the output folder in your content folders and choose **Rescan Content**.

## Switch layouts and fill missing artwork

1. Open **Settings → Library → Library Themes**. Pick a layout or open **Browse themes** to preview and install one. **Library Scale** changes the size of library items. **Theme Icon Media** chooses the artwork for icons and thumbnails. On narrow screens, themes keep panels within the window and adapt crowded metadata.
2. In **Artwork Downloads**, choose [ScreenScraper](screenscraper.md), [LaunchBox](launchbox-artwork.md) or [TheGamesDB](thegamesdb.md). The selected theme determines which media the automatic downloader requests.
3. To fill specific gaps, choose the media types and **Download Selected Media**. **Download All Media for All Themes** prepares artwork for installed themes. After fixing a connection or matching problem, use **Retry Unmatched / Unavailable Media**.
4. For game icons from VMU saves, look for **VMU Icon Options** under **Box Art**. Choose a fallback to show artwork when no save icon is available.

[Library theme packages](Themes.md) control game layouts. [Custom UI themes](Custom%20UI%20themes.md) change the interface itself.

## Manage VMUs and states

A VMU holds the files a game writes to its memory card. A state captures the running emulator. Back up both if you use both.

- With the game stopped, open **Settings → Controls → VMU Settings**. Use **Create New Card** or select an existing card to **Copy**, **Rename** or **Insert** it. Insert the card into the slot your game reads.
- **Per Game VMU A1** automatically manages the first slot on controller A. Renaming its automatically named file can prevent the game from finding it. Copy the card first if you need it in another slot.
- Use **Settings → General → Automatic Save States** for automatic state behavior. See [manual slot backups](Save-state%20backups.md) for recovering an overwritten state.
- [Transfer Saves](Transfer%20Saves.md) moves cards and states between installations.

### Save before restarting

In **Settings → General → Automatic Save States**, enable **Save Protection** and turn off **Auto-Save on Exit** to be asked before restarting when save states are allowed. **Save & Restart** writes the hidden autosave slot. **Restart Without Saving** leaves that slot alone. With automatic saving enabled, Hollycast saves before restarting without asking.

## Find players with DCnet

Open the DCnet dashboard and use **Refresh**. **Owned games only** filters to your library. **Active games only** narrows the list to reported activity. Select a supported title and launch your copy, then use the game’s own online menu. Some titles lack live status. For a local multiplayer game played over the network, use [GGPO](Playing%20together.md) instead.
