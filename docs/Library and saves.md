<!-- Portions Copyright 2026 The Hollycast Authors -->
# Library, artwork and saves

## Find and launch a game

Choose **All Games** to browse your folders. Star a game to put it in **Favourites**. Open **Continue Playing** to find games with save states. **Resume** loads a recent state when permitted. **Start Fresh** boots the game normally and leaves in-game VMU saves available. If a state is incompatible, use Start Fresh and load from the game’s own menu.

### Filter by system

On Dev, open **Settings → Game library** and turn on **Show system selectors**. If you like all your games together, leave it off. On Master 1.4.7 the system buttons are already there.

Choose **Dreamcast**, **Naomi 1**, **Naomi 2**, **Atomiswave**, **System SP** or **Hikaru** in the library. Use **Filter** to search inside that system. In themes with a magnifying glass, select it to open the search field. Clear the search and choose **All Games** to return to the full list.

### Find newly added games

On Dev, **Settings → Game library → Scan for ROMs on startup** checks your folders when you open HollyCast. Turn it off to use the last completed scan. If you’ve just added a game, converted a folder to [CHD](CHD%20Convert.md) or have an empty list, choose **Rescan Content**.

## Switch layouts and fill missing artwork

1. Open **Settings → Game library → Library Themes**. Pick an installed theme or choose **Download Themes** to open **Browse themes**. Pick one you like, choose **Download and install**, then **Use theme**. **Library Scale** changes the size of library items. **Theme Icon Media** chooses the artwork for icons and thumbnails. On narrow screens, themes keep panels within the window and adapt crowded metadata.
2. In **Artwork Downloads**, choose [ScreenScraper](screenscraper.md), [LaunchBox](launchbox-artwork.md) or [TheGamesDB](thegamesdb.md). The selected theme determines which media the automatic downloader requests.
3. To fill specific gaps, choose the media types and **Download Selected Media**. **Download All Media for All Themes** prepares artwork for installed themes. After fixing a connection or matching problem, use **Retry Unmatched / Unavailable Media**.
4. For game icons from VMU saves, look for **VMU Icon Options** under **Box Art**. Choose a fallback to show artwork when no save icon is available.

[Library theme packages](Themes.md) control game layouts. [Custom UI themes](Custom%20UI%20themes.md) change the interface itself.

### Use your own box art

Open **Tools → Custom Boxart** from the desktop menu, or open **Settings → Game library** and set **Box Art Source** to **Custom Boxart**. Pick your **Custom Boxart Folder**. For a game called `Crazy Taxi.chd`, put `Crazy Taxi.png` or `Crazy Taxi.jpg` in that folder and choose **Current Artwork**.

Already have your art in ES-DE? Select the system folder, for example `downloaded_media/dreamcast`, with the covers, screenshots and other folders still inside. Choose the media you want under **Custom Boxart Source**. Use **Refresh** after changing files.

## Manage VMUs and states

A VMU holds the files a game writes to its memory card. A state captures the running emulator. Back up both if you use both.

- With the game stopped, open **Settings → Controls → VMU Settings**. Use **Create New Card** or select an existing card to **Copy**, **Rename** or **Insert** it. Insert the card into the slot your game reads.
- **Per Game VMU A1** automatically manages the first slot on controller A. Renaming its automatically named file can prevent the game from finding it. Copy the card first if you need it in another slot.
- Use **Settings → General → Automatic Save States** for automatic state behavior. See [manual slot backups](Save-state%20backups.md) for recovering an overwritten state.
- On Dev, use [VMU Save Manager](VMU-Save-Manager.md) to copy just one game’s save to another card.
- [Transfer Saves](Transfer%20Saves.md) moves cards and states between installations.

### Save before restarting

In **Settings → General → Automatic Save States**, enable **Save Protection** and turn off **Auto-Save on Exit** to be asked before restarting when save states are allowed. **Save & Restart** writes the hidden autosave slot. **Restart Without Saving** leaves that slot alone. With automatic saving enabled, Hollycast saves before restarting without asking.

## Find players with DCnet

Open the DCnet dashboard and use **Refresh**. **Owned games only** filters to your library. **Active games only** narrows the list to reported activity. Select a supported title and launch your copy, then use the game’s own online menu. Some titles lack live status. For a local multiplayer game played over the network, use [GGPO](Playing%20together.md) instead.
