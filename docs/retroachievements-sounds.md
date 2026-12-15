<!-- Portions Copyright 2026 The Hollycast Authors -->

# RetroAchievements sounds

First [enable RetroAchievements and sign in](RetroAchievements.md).

In **Settings → General → Retro Achievements**, turn on **Achievement Sounds** to reveal six individual sound toggles. The master switch and each cue are off by default. Turning off the master switch hides the controls and silences RetroAchievements without resetting your choices.

To replace a cue, copy a WAV with one of these names directly into the folder shown under **Custom achievement sounds folder**. On Windows standalone this is `data/sounds/` beside the executable. On Android, use the path shown in Hollycast for your configured home directory.

Each cue plays when its corresponding popup appears. Turning off achievement popups also silences their cues.

| Filename | Event |
| --- | --- |
| `login.wav` | Successful sign-in |
| `unlock.wav` | Achievement unlocked |
| `leaderboard.wav` | RetroAchievements returns a scoreboard for the submitted result |
| `game-complete.wav` | Achievement set completed or mastered |
| `leaderboard-cancel.wav` | Active leaderboard attempt canceled |
| `game-set.wav` | A game with a RetroAchievements set loads |

Use 44.1 kHz, 16-bit PCM WAV files, mono or stereo, up to 512 KiB each. Restart Hollycast after changing your files. Hollycast uses the included sound when the replacement is missing or unreadable.

When running the libretro core, use your frontend's RetroAchievements sound settings.
