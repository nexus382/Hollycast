<!-- Portions Copyright 2026 The Hollycast Authors -->
# Hollycast

[Meet the people behind Hollycast â€” contributors, sources, and special thanks.](CREDITS.md)

![Hollycast](banner.png)

<sub>Logo credit: [@ruva](https://artistree.io/ruva)</sub>

[![Latest release](https://img.shields.io/github/v/release/nexus382/Hollycast?label=release)](https://github.com/nexus382/Hollycast/releases/latest)
[![License: GPL v2](https://img.shields.io/badge/license-GPLv2-blue.svg)](LICENSE)
[![Discord](https://img.shields.io/badge/Discord-join-5865F2?logo=discord&logoColor=white)](https://discord.gg/8s8Ecc2BxR)
[![Website](https://img.shields.io/badge/web-hollycast.org-orange)](https://hollycast.org)

**Hollycast is a multi-platform Sega Dreamcast, Naomi, Naomi 2, and Atomiswave emulator.** It follows the upstream [Flycast](https://www.flyca.st) emulation core and adds a modern interface, more front-end features, and controls for power users.

- [Download](#download)
- [User guides](#user-guides)
- [What Hollycast adds](#what-hollycast-adds)
- [Why a fork?](#why-a-fork)
- [Contributing](#contributing)
- [Building from source](#building-from-source)
- [Debugging](#debugging)
- [Support the project](#support-the-project)
- [License and credits](#license-and-credits)

## Download

Prebuilt binaries for every platform are on the **[latest release page](https://github.com/nexus382/Hollycast/releases/latest)**. Each release includes a `SHA256SUMS.txt` file so you can check your download.

| Platform | Release file |
| --- | --- |
| Windows (x64) | `Hollycast-<version>-windows-x64.zip`, or the MSVC builds `windows-msvc-x64.zip` / `windows-msvc-x86.zip` |
| macOS (Intel and Apple Silicon) | `Hollycast-<version>-macos-universal.zip` |
| Linux (x64) | `Hollycast-<version>-linux-x64.AppImage` |
| Android | `Hollycast-<version>-android.apk` |
| Xbox / UWP | `Hollycast-<version>-uwp-x64.appx` (also `x86` and `arm64`). Install steps are in `UWP-INSTALL.txt` on the release page. |
| Nintendo Switch | `Hollycast-<version>-switch.nro` |
| RetroArch (libretro core) | `windows-libretro-x64.zip`, `linux-libretro-x64.zip`, `linux-libretro-arm64.zip`, `switch-libretro.zip` |

Grab [Master 1.4.7](https://github.com/nexus382/Hollycast/releases/latest) for everyday play or [Dev](https://github.com/nexus382/Hollycast/releases/tag/latest-dev) for the newest changes. You’ll find both on the [downloads page](https://nexus382.github.io/Hollycast/).

## User guides

**On Master and Dev** you can host a private GGPO game, use Vulkan for browser Remote Play, move VMUs and save states between devices, pair your phone and customize RetroAchievements. See [what changed in 1.4.7](https://github.com/nexus382/Hollycast/blob/master/docs/release-notes/1.4.7.md).

**On Dev** try [CHD Convert](docs/CHD%20Convert.md), [VMU Save Manager](docs/VMU-Save-Manager.md), [Frame Step](docs/Frame%20Step.md), [Frame Generation](docs/Frame%20generation.md), [Fast Edge and HUD Enhancement](docs/Graphics%20comparison.md#vulkan-rendering-options), [AMD FSR 1](docs/AMD%20FSR.md) and [Compare Graphics](docs/Graphics%20comparison.md).

- **Start here** — [Setup, updates and performance overlay](docs/Getting%20started.md) · [Library, artwork, DCnet and saves](docs/Library%20and%20saves.md) · [Controls and hotkeys](docs/Controls%20and%20Hotkeys.md)
- **Play together** — [Choose a network mode](docs/Network%20modes.md) · [GGPO](docs/Playing%20together.md) · [Browser Remote Play](docs/remote-play.md) · [RetroAchievements](docs/RetroAchievements.md) · [Achievement sounds](docs/retroachievements-sounds.md) · [Discord presence](docs/Discord%20presence.md)
- **Accessories and saves** — [Transfer Saves](docs/Transfer%20Saves.md) · [Phone wheel, rod and VMU](docs/Phone%20Accessories.md) · [Phone VMU mini-games and linking](docs/Phone%20VMU.md) · [DreamLink](docs/DreamLink.md) · [DreamPotato](docs/DreamPotato%20Integrated%20Mode.md) · [Save-state backups](docs/Save-state%20backups.md) · [Rewind](docs/Rewind.md)
- **Video and performance** — [Picture, speed and audio](docs/Video%20and%20audio.md) · [60 FPS and widescreen cheats](docs/Game%20cheats.md) · [Frame pacing and VRR](docs/Frame%20pacing.md) · [Shaders](docs/Shaders.md) · [Side-by-side 3D](docs/Side-by-Side%203D.md) · [MetalFX](docs/MetalFX.md) · [Native Metal](docs/Native%20Metal%20renderer.md)
- **Artwork and themes** — [ScreenScraper](docs/screenscraper.md) · [LaunchBox](docs/launchbox-artwork.md) · [TheGamesDB](docs/thegamesdb.md) · [Library themes](docs/Themes.md) · [Custom UI themes](docs/Custom%20UI%20themes.md)
- **Arcade and tools** — [Hikaru](docs/Hikaru.md) · [Texture replacement](docs/texture-sheet-replacements.md) · [Assembly debugger](docs/assembly-debugger.md)

[Community wiki](https://www.reddit.com/r/Hollycast/wiki/index/) · [Guides and videos](https://www.reddit.com/r/Hollycast/wiki/index/guides/) · [Feature walkthroughs](https://hollycast.org/documents.html?category=features)

## What Hollycast adds

- **Modern interface.** A redesigned UI with a game library that shows box art and VMU icons.
- **Continue Playing and favourites.** Continue Playing lists every game with a save state, newest first, and Resume loads that title's newest manual state or autosave. Start Fresh boots without loading a state. Use the star on a game to keep it in Favourites. These choices do not change your automatic save-state settings.
- **Save-state backups.** Overwriting a numbered manual slot keeps its previous state in the load menu. See [how to load a backup](docs/Save-state%20backups.md).
- **Rewind.** Hold a button to roll gameplay back through recent in-memory snapshots and release to keep playing from there. See [the rewind guide](docs/Rewind.md).
- **Frame Step (Dev).** Map **Frame Step** and **Pause** under **Settings > Controls**. Tap Frame Step to advance one emulated frame and stay paused, or hold it for about three frames per second. Press Pause to resume. Frame Step is unavailable during online play, linked cabinet sessions and RetroAchievements Hardcore mode.
- **Playing together.** Experimental GGPO supports two-player sessions across Android and desktop. See the [GGPO setup guide](docs/Playing%20together.md).
- **Discord presence.** Share the current game and, when signed in to RetroAchievements, supported live activity. See the [Discord presence guide](docs/Discord%20presence.md).
- **Display shaders.** Stack supported effects and adjust them alongside a running game. See the [shader guide](docs/Shaders.md).
- **Side-by-Side 3D.** Set up experimental stereoscopic Dreamcast output for a 3D display or headset. See the [Side-by-Side 3D guide](docs/Side-by-Side%203D.md).
- **Game cheats and frame pacing.** See [60 FPS and widescreen game cheats](docs/Game%20cheats.md), [VRR and smooth frame pacing](docs/Frame%20pacing.md), and [MetalFX upscaling](docs/MetalFX.md).
- **Vulkan graphics (Dev).** Try [Fast Edge](docs/Graphics%20comparison.md#vulkan-rendering-options), [AMD FSR 1](docs/AMD%20FSR.md) and [portable frame generation](docs/Frame%20generation.md).
- **Compare graphics (Dev).** [Tune video settings, shaders and texture filtering](docs/Graphics%20comparison.md) with a split view, a full-frame switch or paired magnifiers.
- **Library theme packages.** Install themes with custom palettes and library layouts, including Art Book Next, Iconic and Linear ports. See the [theme author guide](docs/Themes.md).
- **Ready to play.** Sensible defaults let new players start a game straight away, and the advanced settings are still there for power users.
- **Performance overlay.** A configurable on-screen display with frame timing plus RAM and texture VRAM usage.
- **Real hardware and VMU support.** [DreamLink](docs/DreamLink.md) connects Hollycast to DreamConn and DreamPicoPort controllers and to the [DreamPotato](docs/DreamPotato%20Integrated%20Mode.md) VMU emulator.
- **Remote Play.** Host a game on a supported device and invite browser players on your local network or over the internet. See the [Remote Play guide](docs/remote-play.md).
- **Phone VMU.** Use **Connect Phone** in the on-screen display settings to mirror the VMU LCD or play standalone VMU mini-games with touch buttons in your phone's browser. See the [phone VMU guide](docs/Phone%20VMU.md).
- **Editable virtual controller.** [Move and resize the touch controls](docs/Controls%20and%20Hotkeys.md#move-and-resize-the-touch-controls) separately for Dreamcast and arcade games.
- **Frequent quality-of-life updates.** Old components are kept up to date, and new features come from requests by people who play every day.

Everything Flycast offers is still included: the full Dreamcast, Naomi, Naomi 2 and Atomiswave core, RetroAchievements, upscaling and widescreen options, and the libretro core.

Standalone Hollycast includes [customizable RetroAchievements sounds](docs/retroachievements-sounds.md).

Experimental **Sega Hikaru** support is enabled by default in eligible
standalone builds for Windows, Android, Linux and macOS. Building with Hikaru
requires OpenGL 3.2 or OpenGL ES 3.0 support. At runtime, Hikaru can use OpenGL,
OpenGL ES, Vulkan, Metal or Direct3D 11, depending on the platform. See
[Hikaru setup and compatibility](docs/Hikaru.md) for known graphics and audio limitations.

## Why a fork?

Hollycast follows the Flycast core and is a home for features and experiments that are outside Flycast's scope:

- **More features.** It includes features the community asked for and experimental changes that Flycast chose not to merge.
- **Room to experiment.** It gives developers a stable place to build features they care about and to modernize the emulator.

Its technical standards are the same as Flycast's:

- **Performance parity.** The aim is to match or beat the speed of the current Flycast core.
- **Verified accuracy.** Flycast's own test suite runs alongside a growing set of Hollycast tests to catch regressions.
- **Core integrity.** New features are built so that they don't make the core less stable.

Hollycast aims to support every platform and release that Flycast supports. Merging Flycast updates gets harder as the two projects drift apart, so changes from upstream are brought in when they fit Hollycast and don't cause regressions.

## Contributing

Hollycast is under active development. If you'd like to contribute, please [join our Discord](https://discord.gg/8s8Ecc2BxR) and open a feature request to discuss your plans **before** you write code.

Bugs can be reported with the [bug report template](https://github.com/nexus382/Hollycast/issues/new?template=bug_report.md).

## Building from source

### 1. Install prerequisites

<details>
<summary><b>Windows</b></summary>

1. Install Visual Studio with MSVC and the C++ CMake tools. They are in the `Desktop development with C++` workload of the installer.
2. Add the folder that contains `cmake.exe` to your `PATH`, for example `C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\`.
3. *Android builds only:* turn on `Developer Mode` under **System > Advanced** in Windows Settings so that symlinks can be created without administrator rights. **Warning:** this setting is generally considered a [vulnerability on Windows](https://learn.microsoft.com/en-us/previous-versions/windows/it-pro/windows-10/security/threat-protection/security-policy-settings/create-symbolic-links#vulnerability).

</details>

<details>
<summary><b>Linux (Debian / Ubuntu)</b></summary>

```bash
sudo apt-get update
sudo apt-get -y install git cmake gcc g++
sudo apt-get -y install ccache libao-dev libasound2-dev libevdev-dev libgl1-mesa-dev liblua5.3-dev libminiupnpc-dev libpulse-dev libsdl2-dev libudev-dev libzip-dev ninja-build libcurl4-openssl-dev libcdio-dev libfuse2 locales
sudo apt-get -y install libwayland-dev libdecor-0-dev libaudio-dev libjack-dev libsndio-dev libsamplerate0-dev libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxfixes-dev libxi-dev libxss-dev libxkbcommon-dev libdrm-dev libgbm-dev libgles2-mesa-dev libegl1-mesa-dev libdbus-1-dev libibus-1.0-dev fcitx-libs-dev
```

</details>

<details>
<summary><b>macOS</b></summary>

1. Install Xcode from the App Store, accept its license, and run its first-launch setup:
   ```bash
   sudo xcodebuild -runFirstLaunch
   ```
2. Download the Metal toolchain:
   ```bash
   xcodebuild -downloadComponent MetalToolchain
   ```
3. Install [Homebrew](https://brew.sh), then install CMake and MoltenVK:
   ```bash
   brew install cmake molten-vk
   ```

</details>

### 2. Get the source

```bash
git clone https://github.com/nexus382/Hollycast.git
cd Hollycast

# Symlinks must be enabled for this project
git config core.symlinks true

# Fetch the submodules. Run this again whenever submodule versions change.
git submodule update --init --recursive --force
```

`master` is the stable branch. New work lands on `dev` first (`git checkout dev`).

### 3. Build for Windows, Linux or macOS

Run these commands from the `Hollycast` folder:

```bash
# List the presets available on this platform
cmake --list-presets

# Configure. You usually only need to rerun this when files such as CMakeLists.txt change.
cmake --preset <PRESET>

# Build, using the same preset name
cmake --build --preset <PRESET>
```

| Preset | Builds |
| --- | --- |
| `windows`, `linux`, `darwin` | Optimized build |
| `windows-debug`, `linux-debug`, `darwin-debug` | Debug build |
| `windows-unit-tests-debug`, `linux-unit-tests-debug` | Debug build with the unit tests. Running the resulting `Hollycast` executable runs the tests. |
| `darwin-unit-tests-debug` | macOS Debug unit-test build. Configure with `-DCMAKE_OSX_ARCHITECTURES="$(uname -m)"` to use Homebrew's host-architecture libraries. Run `build-unit-tests-debug/Debug/Hollycast.app/Contents/MacOS/Hollycast`; native Metal GPU checks require `HOLLYCAST_SHADER_METAL_TESTS=1` on a Metal-capable Mac. |

> **Apple Silicon:** the `darwin` preset looks for MoltenVK in `/usr/local/lib`, but Homebrew on Apple Silicon installs it under `/opt/homebrew`. Pass the path when you configure:
> ```bash
> cmake --preset darwin -DMOLTENVK_DYLIB="$(brew --prefix molten-vk)/lib/libMoltenVK.dylib"
> ```

### Native Metal renderer on macOS

Standalone macOS builds include the experimental native Metal backend by default:

```bash
cmake --preset darwin -DMOLTENVK_DYLIB="$(brew --prefix molten-vk)/lib/libMoltenVK.dylib"
cmake --build --preset darwin
```

Then select **Settings > Video > Graphics API > Metal (Experimental)** and choose per-triangle, per-strip or per-pixel sorting. Metal is offered only when its runtime device/pipeline check succeeds; per-pixel support is checked separately. Existing renderer preferences are preserved. `-DUSE_METAL=OFF` remains available for builds that explicitly exclude it. See [the Metal renderer notes](docs/Native%20Metal%20renderer.md) for supported features, limitations and verification.

### Android

**Develop in Android Studio**

1. Install [Android Studio](https://developer.android.com/studio/install).
2. Open the `shell/android-studio` folder in Android Studio. The Hollycast project loads automatically, with the "Android" sidebar on the left and the devices and run configurations at the top right.
3. The `debug` build variant is used by default. For a faster release build, open **View > Tool Windows > Build Variants** and set the active build variant to `developerRelease`.
   - The `release` variant does production code signing and is only meant for store publishing.

**Build from the command line**

```bash
# You must build from shell/android-studio
cd shell/android-studio

# Debug build
./gradlew assembleDebug bundleDebug --parallel
```

If the build hangs or fails, run these commands and then try again:

```bash
# Stop all background Gradle daemons
./gradlew --stop

# Remove all output from previous builds
./gradlew clean
```

### Numbered master releases

When dispatching **Full build batch** from `master` for a numbered release, enter
the planned version (for example, `1.4.6`) in `release_version`. This embeds the
number in About and the updater even when the batch builds a PR candidate before
the release tag exists. Leave it blank for ordinary builds. A rebuild from an
exact `v1.4.6` tag also picks up the number. Tagging an existing binary cannot
change its embedded label.

## Debugging

### Segmentation faults (SIGSEGV) and access violations

When you debug Hollycast, the debugger will often stop on memory access violations while a game is running. This is normal and expected. The emulator's dynamic recompiler causes these on purpose, and they don't mean there is a memory safety bug. See [Dynarec Architecture](docs/Dynarec%20Architecture.md) for details.

Set your debugger to pass these signals through so they don't interrupt you:

- **LLDB:** use the startup command `process handle -s false -n false -p true SIGSEGV`
- **Android:** if the debugger stops at the `art_sigsegv_fault` breakpoint in the disassembly, delete that breakpoint and resume.
- **VS Code C/C++ on Windows:** use the filter string `!0xC0000005` on the "All Exceptions" breakpoint.

## Support the project

If you enjoy Hollycast, you can support its development on [Ko-fi](https://ko-fi.com/romrevival) or [PayPal](https://paypal.me/AnthonyScordino).

## License and credits

Hollycast is licensed under the [GNU General Public License v2.0](LICENSE).

The optional Hikaru backend includes GPL-3.0-or-later Valkyrie code. Builds
including it must respect those terms; its original notices and license are
retained in `core/hw/hikaru/valkyrie`.

Hollycast exists because of [flyinghead](https://github.com/flyinghead) and the [Flycast](https://github.com/flyinghead/flycast) contributors, whose work on the core makes this project possible. Thanks as well to the authors of the libraries in [`core/deps`](core/deps) and to everyone who translates Hollycast on Crowdin.
