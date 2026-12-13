<!-- Portions Copyright 2026 The Hollycast Authors -->
# Developing Dreamcast achievements on Windows

Use **Tools → RetroAchievements Dev Tools → Memory Inspector** to open the official RetroAchievements window. Its search, bookmarks, notes and asset tools come from [RAIntegration](https://github.com/RetroAchievements/RAIntegration). **Tools → Memory Inspector** opens HollyCast’s separate memory search and cheat research tool. Reading a note there does not change anything on RetroAchievements.

## Install the developer tools

1. Use the standalone Windows x64 build. Open **Settings → RetroAchievements** and enable RetroAchievements and **Windows Developer Tools**.
2. Choose **Download RAIntegration**, or use [RetroAchievements’ official x64 download](https://retroachievements.org/bin/RA_Integration-x64.dll). Keep the name `RA_Integration-x64.dll`.
3. Close HollyCast. Put the DLL beside `Hollycast.exe`. If you keep a separate copy in the `RAIntegration` subfolder beside the executable, HollyCast prefers that copy. Keep the DLL out of the games folder.
4. Restart HollyCast. The settings tab shows **Loaded** when the toolkit is ready. A saved login is used after initialization. Otherwise, sign in on the same tab.
5. Open a recognized Dreamcast disc, then open **Tools → RetroAchievements Dev Tools**. The available commands come from the installed DLL. Your RetroAchievements account determines your publishing permissions.

Normal achievement tracking works without the optional DLL. To turn the toolkit off, save your work, clear **Windows Developer Tools** and restart. RAIntegration requires Windows desktop. The separate HollyCast inspector can also be used on other supported builds.

## Inspect memory and test an achievement

1. Use Casual mode for development. If opening the official inspector asks to leave Hardcore, accept only if you intend to switch. Keep the game offline from multiplayer.
2. Start a search for an observable value such as a timer or lap counter. Change the value in the game and filter the results. Add promising addresses to Memory Bookmarks.
3. Dreamcast addresses in RA are offsets from system RAM. Offset `0x000000` maps to `0x0C000000` and `0xFFFFFF` maps to `0x0CFFFFFF`. Use the offset when comparing a bookmark with a memory note. Other arcade boards may use different mappings.
4. In the toolkit’s Asset List, create a local achievement and edit its conditions. Activate it and reproduce both the intended trigger and a case that should not trigger. Use pause conditions and Casual save states to repeat difficult sequences.
5. A local or modified unlock is a test result. Check the asset state and your account before expecting server credit. Save local changes in the toolkit before switching games, signing out, disabling achievements or exiting. Cancelling the unsaved changes warning keeps the current game open.

See the official [Memory Inspector guide](https://docs.retroachievements.org/developer-docs/memory-inspector) and [developer setup instructions](https://docs.retroachievements.org/developer-docs/emulator-setup-for-developers) for tool-specific controls.

## Return to Hardcore

Save through the game’s own VMU system first. Choose **Start Fresh** with Hardcore enabled. Choosing **Resume** starts that session in Casual and keeps your preference for the next fresh boot. If the toolkit requests a reset while entering Hardcore, HollyCast reloads the game from a clean boot and skips automatic state loading. Cancelling the reload leaves the existing session in Casual. The setting in HollyCast applies on a fresh game start. A custom achievements host or active GDB server prevents Hardcore play.

## Troubleshooting

- **Not loaded** — Check the DLL name, architecture and folder, including the preferred subfolder. Restart with an internet connection so RA can check its minimum toolkit version. If the DLL is missing, ordinary achievement login is still available.
- **Missing menu** — Make sure RetroAchievements and Windows Developer Tools are enabled. Wait for the DLL to load. The menu is provided by the toolkit and changes with sign-in status.
- **Wrong disc or empty notes** — Check the disc revision and region. Public notes in the HollyCast inspector use the disc hash. A game with no matching RA entry may still be useful for local development.
- **Cannot edit memory** — Check Hardcore and multiplayer state. Exit network play first. Use the official Asset Editor for RA changes.

The presence of the tools does not imply [RetroAchievements Hardcore approval](https://docs.retroachievements.org/general/hardcore-compliance-requirements).
