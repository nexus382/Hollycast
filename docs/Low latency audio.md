<!-- Portions Copyright 2026 The Hollycast Authors -->
# Low Latency Audio

If you play to the beat and sound feels late, try Low Latency Audio. It asks SDL2 for sound more often and keeps less audio waiting to play. It starts off so existing audio setups keep their normal buffering.

1. Open **Settings → Audio**. Look under **Audio Latency**.
2. Enable **Low Latency Audio**. The new **Low Latency Buffer** starts at 17 ms, about 768 stereo frames at 44.1 kHz.
3. Resume or start the game. The change applies when HollyCast opens the audio stream. If needed, restart the game.
4. Try a section you know well. If sound crackles or breaks up, increase **Low Latency Buffer** to 24 or 36 ms, choose **Apply**, and try the same section again. The range is 17–64 ms.

The normal buffer and the low latency buffer are saved separately. Turn the option off to return to your original **Audio Latency** value. You can use a game-specific configuration to keep the setting for one title. Changing the setting leaves your audio driver, volume, DSP and game speed alone.

## Input delay

Enabling Low Latency Audio also turns off **Multi-threading** when that setting is editable. Leave it off for lower input delay if the game runs smoothly. If the game slows down or stutters, turn **Multi-threading** back on. The smaller audio buffer stays active. Disabling Low Latency Audio restores your normal audio buffer and leaves your current threading choice in place.

In **Settings → OSD**, set **Performance Overlay** to **Full** and enable **Show Input Timing**. Tap player one's A button during local play. The last reading stays visible until the next press. Both numbers start when HollyCast receives the mapped press. **Maple** ends at controller sampling and **Present** ends at the call to present a frame. These times overlap, so do not add them. They exclude controller hardware and display delay and cannot tell you when the game responds. Compare several presses in the same scene.

## If the option is missing

The setting appears when **Audio Driver** is SDL2 or Auto selects SDL2. Other audio drivers and Hikaru use their existing buffering. If the device cannot open the smaller SDL2 callback, HollyCast retries with the normal buffer for that stream.

## What the number means

The slider sets the size of HollyCast’s audio queue. The operating system, Bluetooth devices and displays can add their own delay. A wired output is useful for comparing results. If the timing gets progressively worse over a song, record the stage, song section, audio driver and buffer setting when reporting it. A smaller buffer may help a fixed delay but cannot correct a drifting game clock.
