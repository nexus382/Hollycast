<!-- Portions Copyright 2026 The Hollycast Authors -->
# Set up the standalone app

1. Grab [Master](https://github.com/nexus382/Hollycast/releases/latest) for everyday play or [Dev](https://github.com/nexus382/Hollycast/releases/tag/latest-dev) to try the latest features. On Android, download and open the `.apk` directly. For any download that ends in `.zip`, extract it first. For a libretro core, use your frontend’s setup and update controls instead.
2. In the **Ready to Play Checklist**, choose **Choose Game Folder**, or add folders under **Settings → General → Content Paths**. Keep a GDI or CUE file together with the tracks it references. A CHD contains the disc in a single file.
3. Many Dreamcast games can use the built-in replacement BIOS. For your own Dreamcast firmware, put `dc_boot.bin` and `dc_flash.bin` in the data folder or add a BIOS folder under **General → Custom Paths → BIOS Folders**. Arcade games may require matching BIOS, parent and disc files. See [Hikaru](Hikaru.md) for its separate setup.
4. [Map the controller](Controls%20and%20Hotkeys.md), then launch a game from **All Games**. If a game is missing, check folder access and that all tracks are present. For cover art or resuming a game, see [Library and saves](Library%20and%20saves.md).

## Find a setting

Open **Settings** and select **Search settings**. On a keyboard, press **Ctrl+K** or **Command+K** on Mac. Try typing **artwork** and press **Enter** to open **Game library**. You can also select a matching page from the results.

Changed the menus to English and your game’s still in Japanese? Under **Settings → General**, **App language → Interface language** changes the menus. **System default** follows your device. **Dreamcast defaults → Game language** sets the preference for games that support it. The language still has to be on the disc.

## Check for updates

On supported builds, open **Help → Check for Updates**. Check **Update track** before choosing **Check now**. Read the changes, stop your game and follow the update prompt. If your platform has no built-in installer, use the [download page](https://nexus382.github.io/Hollycast/).

On Android, go to **Settings → Advanced → Updates → Check for Updates**. Pick **Master** or **Dev** and tap **Install update**. If Android asks, allow Hollycast to install apps, return to Hollycast and tap **Install update** again. Confirm the install in Android. If your installed build is newer, wait for the other track to catch up.

To check automatically, open **Settings → Advanced → Updates → Check for updates on startup**. If an update seems missing, compare the track and build in **Help → About Hollycast** with the published download. A branch may contain changes newer than the last complete build.

Numbered releases show a version such as **1.4.7 (Master)** in About and Updates. Dev builds show their channel and short Git hash. When reporting an issue, include the hash and build date from About.

On Windows, if you update from Dev build `3fcef529f` and the window closes, allow the updater at least ten seconds to handle the stalled process. It checks the executable before closing that instance and finishing the installation.

## Check performance

Open **Settings → On-screen display → Performance Overlay**. **Minimal** shows frame rates. Choose **Full** to select individual metrics. Game FPS counts rendered game frames, VPS tracks emulated video timing and Output FPS counts host presentations where available. A 30 FPS game can run at full speed with about 60 VPS on NTSC. Check emulation speed before changing resolution or [frame pacing](Frame%20pacing.md).

For a reproducible problem, use **Help → Report Bug**. Include the build and track, platform, game revision, renderer, and steps to reproduce.
