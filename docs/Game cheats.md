<!-- Portions Copyright 2026 The Hollycast Authors -->
# 60 FPS and widescreen game cheats

Use the built-in patches for supported Dreamcast games. Support depends on the game, region, and disc revision. Widescreen and 60 FPS have separate switches. The 60 FPS option and startup support notice require Dev.

## Set up widescreen for a supported game

1. Open **Settings → Video** and turn on **Widescreen Game Cheats**. Start or restart the game. Hollycast selects a built-in patch by game ID and, where specified, revision.
2. Use an original 4:3 presentation as your reference. The general **Widescreen** option changes how the emulator renders the view. Start with that option off when checking a game-specific patch so you can see what the patch changes.
3. On Master builds from December 6 and on Dev, the USA release of Evolution: The World of Sacred Device (product ID `T17706N`) has a widescreen patch. Towns and battles can show clipping. If a patch causes missing objects, stretched output, or other problems, turn it off and restart.

## Enable a 60 FPS patch

1. On Dev, turn on **Settings → Video → 60 FPS Game Cheats** before launching the game. Restart a running game to apply the change. For the Dev libretro core, use **60 FPS Game Cheats (Restart Required)** in the core options.
2. Check the area the patch affects. Grandia II USA and Europe can run battles at 60 FPS while the rest of the game keeps its original timing. Speed Devils USA also has a patch for its supported revision.
3. If speed, physics, or gameplay breaks, turn the patch off and restart. Built-in 60 FPS patches are suspended in RetroAchievements Hardcore and while GGPO or Battle Cable is enabled.

## Check support when a game starts

On Dev standalone, turn on **Settings → On-screen display → Show Widescreen and 60 FPS at Boot**. It is on by default. **PATCH** means Hollycast has a matching built-in code, even if disabled. **NATIVE** means the game supports the feature itself. **NATIVE + PATCH** means both are available. **NO** means neither is listed for this release.

Native 60 FPS means gameplay can reach 60 FPS. Performance may vary by scene and video mode. A 60 Hz video signal or a smooth menu alone does not qualify. Some games require a built-in option or input code. For example, enter **FLYBOY** as your name in Re-Volt USA. In Sega Smash Pack Volume 1, the frame rate depends on the selected game.

Native widescreen may require an in-game setting or unlock, and some games restrict it in VGA mode.
