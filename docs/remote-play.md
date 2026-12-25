<!-- Portions Copyright 2026 The Hollycast Authors -->
# Remote Play

The host runs Hollycast and shares the game with up to four browser guests,
one per controller port. The browser acts as a controller. For GGPO rollback
netplay, each player runs the same compatible game in Hollycast.

For phone controls, see [Phone accessories](Phone%20Accessories.md). If both players have the game, see [Playing together](Playing%20together.md).

## Quick start

1. Use OpenGL or Vulkan in Hollycast's Video settings.
2. Open **Settings → Network → Remote Play (browser)**. Choose **Local (this PC or home network)**
   and start the session on a trusted local network. This mode uses HTTP.
3. To invite someone on another network, choose **Internet via Cloudflare (experimental)**.
   Windows and Android release builds include the tunnel helper. Windows places
   it in Hollycast's existing data folder the first time you start Internet
   Remote Play. Android uses the copy installed with the app. Local Remote Play
   leaves the helper unused. On macOS and Linux, install `cloudflared` separately
   and make it available on your PATH. Internet mode creates a temporary HTTPS
   link using a [Quick Tunnel](https://developers.cloudflare.com/tunnel/get-started/quick-tunnels/),
   which Cloudflare provides for testing without an uptime guarantee.
4. Open the address shown in Hollycast on the guest's browser. Enter the
   session PIN and pick a controller (or "First
   available").

Start a game on the host device first (or after connecting — the stream follows
whatever Hollycast is showing). The host can be an Android phone or a supported
desktop computer. Guests can join in a browser on a phone or computer. Select
an available player slot; for a two-player game, a guest can choose Player 2.
Touch controls include a D-pad, analog stick, A/B/X/Y, L/R triggers and Start.
A controller paired to the guest device can also work in a compatible browser.
When a guest connects, Hollycast automatically adds a Sega Controller to that
player's port if it was set to "None" (the default for Players 2–4), so games
can detect every guest.

## Join with a short link or code

On builds with WebRTC and GGPO, the [HollyCast Worker](Playing%20together.md#cloudflare-workers) is configured by default.
Internet Remote Play shows an eight-digit join code and a temporary short link.
Choose **Copy short link** or open **Short link QR code**. Guests can also
open [Join Remote Play](https://hollycast-netplay-rooms.tnt-studios-607.workers.dev/), enter all eight digits and choose **Find host**.

Check that the invitation came from someone you trust. Choose **Continue to
host** to open the temporary Cloudflare address. Enter the host's separate
PIN there and select a controller. Never enter the PIN on the code lookup page.

The link lasts about three minutes. Use **Create short link** for another
guest after it expires. The direct address remains available if the short link
expires or the service is down. Expiration does not disconnect players.
Choose **Stop Remote Play** to end the session.

The Worker receives the tunnel's public hostname. The PIN stays out of the
link and QR code. Only the host needs the service configured. To override
the build's default, set `RemotePlayJoinServer` in the `remoteplay` section
of `emu.cfg` to a trusted HTTPS origin without a trailing slash. Leave it
empty to use only the direct link. Local play and phone controllers keep
their own connection flows.

## Phone Accessories

Open **Settings → Phone Accessories** to pair a VMU, steering wheel or fishing
rod. Choose the Dreamcast device in **Controls** first. Existing shortcuts
under Controls and On-screen display still work.

In wheel **Settings** or rod **Motion settings**, name and save up to 20
profiles per controller. Choosing the same name updates a profile. Wheel
profiles include steering, pedals, button visibility and placement. Rod
profiles store cast thresholds and steering adjustments. Profiles stay in
this browser for the current address. A new temporary Cloudflare address
uses separate storage, so use a stable local address for repeat touch play.

## Use a phone as a Dreamcast fishing rod

In **Settings → Controls**, select **Fishing Controller** on the Dreamcast port the game uses.
Enable **Use Phone As Fishing Rod Controller** and scan the QR code with an iPhone or Android phone.
The code pairs the browser to that port. Keep it private.

For motion controls, choose the temporary HTTPS connection via Cloudflare.
Tap **Enable motion** on the phone and allow motion access when prompted.
Hold the phone upright with the screen facing you and use **Recenter** to reset its resting position.
Keep still during calibration. Open **Motion settings** to practice a swing, tune
the cast thresholds, and adjust lateral sensitivity and dead zone. Return to rest
before the next swing. If your browser lacks usable rotation data, select a cast
power and tap **Cast**. Circle the reel to vary the winding speed or hold the
reel button for steady input.
Local Wi-Fi mode works with the **Cast**, **Hook** and reel controls on the page.
The phone displays game vibration feedback and vibrates when the browser supports it.

One phone rod session can run at a time. Stop ordinary Remote Play before using the rod.
Turning off the fishing rod toggle disconnects the phone and closes the pairing link.

## Use a phone as a Dreamcast steering wheel

In **Settings → Controls**, select **Controller** on the port the game uses.
Choose **Motion via Cloudflare**, enable **Use Phone as Steering Wheel**, and
scan the private QR code. Use **Racing Controller** for games that support the
Dreamcast wheel's input layout. Watch the game on the host display.

Hold the phone upright in landscape, tap **Enable tilt**, and tap **Center
wheel** whenever you want to set a new neutral position. **Wheel settings**
shows your steering input while you adjust the dead zone and full-lock angle.
Use the on-screen stick if motion access is unavailable or you pair over local HTTP.

Touch the left half for brake (LT) or the right half for gas (RT). Pressure
starts at zero where you touch. Drag up or down by 50% of the screen height to
apply full pressure, slide back to reduce it, and lift to release. Both pedals
can be held together. **Move buttons** lets you place A, B, X and Y, and
**Hide buttons** enters selection mode. Tap individual buttons to highlight them,
then tap **Hide buttons** again to hide the selections. Reopen selection mode
to reveal hidden buttons and change the selection. LT and RT buttons are also available.
Adjust **Pedal travel** in **Wheel settings** from 10% to 90% of screen height.

Choose **Arcade** for quicker turns, **Standard** for the original steering
response or **Simulation** for a wider range. Adjusting the steering settings
creates a custom profile. You can also invert steering, tune smoothing, or
switch from drag pedals to fixed or digital pedals. After rotating the phone,
hold it steady and check the center before driving again.

## Phone controller connection and recovery

Both controllers try a direct, ordered WebRTC input channel using local
network candidates. **Direct Wi-Fi** means input is using that channel.
**Local Wi-Fi** or **Cloudflare fallback** means input uses the original
WebSocket. The socket stays connected for setup and rod vibration feedback.
Neither controller requires a TURN relay or streams video.

Leaving the page releases the controls. If input stops for 350 ms during
play, Hollycast neutralizes the controller and requests a reset. Release
and press again after an interruption. If the socket drops, the open page
tries to reconnect to the same port up to four times. The pairing PIN stays
in page memory only. Closing the tab or choosing **Disconnect** on the rod
ends automatic recovery. If another page already controls the port, close
it before connecting again. If you restart pairing in Hollycast, scan the
new QR code.

## Stream settings and connection quality

Open **Stream settings** in the Remote Play panel. Frame rate, stream width,
WebRTC video bitrate and JPEG fallback quality can be changed while hosting;
release the slider to apply a change. Stream height follows the game's aspect
ratio. Higher width and frame rate require more work from the host, and a
higher bitrate needs more upload bandwidth. If video skips, try lowering the
bitrate, width or frame rate and compare again. The default video bitrate is
1,500 kbps (1.5 Mbps); audio and network overhead use additional bandwidth,
so the host needs some headroom. A speed test alone cannot guarantee smooth
play: changes in cellular signal, latency and packet loss also matter.

On builds with WebRTC, **Send game audio to guests** can be switched off and
back on during a session. This controls audio sent by the host; the guest's
sound button controls its own playback. JPEG fallback has no game audio.

## Notes and limits

- Hosting starts only when you press Start. Each session generates a fresh
  PIN. Share the address and PIN with the people you want to invite.
- Android, macOS and supported Windows builds with WebRTC stream H.264 video, stereo Opus game audio
  at 48 kHz and controller input over a direct connection. The latency badge
  shows the controller round-trip
  time and whether input uses WebRTC or the tunnel. This is network latency;
  video capture, decoding and the game's own processing add further delay.
- If WebRTC is unavailable, video falls back to motion JPEG and input uses
  WebSocket. This fallback has more delay and no phone audio.
- Keep the renderer that runs the game best on your device. Android WebRTC hosting
  can send OpenGL ES or Vulkan frames directly to the H.264 encoder when the device
  supports it. If the encoder surface is unavailable or a guest needs JPEG, Hollycast
  captures pixels from the selected renderer. Vulkan, desktop OpenGL 3.2+ and
  OpenGL ES 3+ support asynchronous readback.
- Direct WebRTC may require a TURN relay on restrictive networks. Configure
  the TURN URL and credentials below if the connection repeatedly falls back.
- The guest's sound button mutes or enables its game audio. If its browser
  blocks audible autoplay, tap **Enable sound**. The host keeps its own
  volume control; turning host volume down does not mute the guest.
- The host's Remote Play settings list all four players and their controller
  ports (A–D). Each row shows **Joining...**, **Connected**, or **Available**;
  the connected count updates as phone pages connect and close.
- Closing the phone page frees its controller slot. Stopping Remote Play (or
  quitting Hollycast) closes the tunnel. The tunnel process is supervised:
  if Hollycast crashes or is force-quit, `cloudflared` is killed with it
  instead of being left running.
- Remote Play hosting is available in standalone Windows desktop, Android, macOS and
  Linux builds with OpenGL or Vulkan. The Windows release builds enable WebRTC for
  both renderers. Linux uses the video-only fallback. The guest's browser may restrict gamepad
  access over local HTTP. Touch controls remain available.

## Settings (`[remoteplay]` in the config file)

| Key | Default | Meaning |
|---|---|---|
| `RemotePlayPort` | 8765 | Local server port |
| `RemotePlayFps` | 30 | Stream frame rate (5–60) |
| `RemotePlayWidth` | 640 | Stream width in pixels (160–1920) |
| `RemotePlayJpegQuality` | 70 | JPEG quality (30–95) |
| `RemotePlayCloudflaredPath` | (auto) | Explicit path to the `cloudflared` binary |
| `RemotePlayBitrateKbps` | 1500 | H.264 target bitrate in kilobits per second (200–16000) |
| `RemotePlaySendAudio` | true | Send game audio to WebRTC guests |
| `RemotePlayTurnUrl` | (empty) | Optional TURN relay URL |
| `RemotePlayTurnUsername` | (empty) | TURN username |
| `RemotePlayTurnPassword` | (empty) | TURN password |

## Developer checks

For a Windows desktop MSVC or MinGW-w64 build with WebRTC, initialize the submodules
recursively and configure with `-DHOLLYCAST_REMOTEPLAY_WINDOWS_WEBRTC=ON`.
CMake must be able to find OpenSSL for the target architecture. The Windows
encoder uses Media Foundation, and game video capture uses OpenGL or Vulkan.
To embed the Internet hosting helper, pass `-DHOLLYCAST_CLOUDFLARED=<path-to-cloudflared.exe>`
with `cloudflared-LICENSE.txt` beside the build input. The HTTPS invite carries the
join page and WebRTC signaling. Once connected, WebRTC carries game video, audio
and controller input over the negotiated peer connection.

`RemotePlayCaptureTest.*` opens a hidden OpenGL context and verifies that
repeated captures preserve rendering state and return the expected pixels.
`RemotePlayTest.*` covers input, controller slots, authentication helpers,
and real WebRTC negotiation, video, audio and direct controller messages.
`RemotePlayAudioTest.*` decodes encoded stereo test tones and checks sample
rate and channel order across capture block boundaries.
`node tests/remoteplay/client_heartbeat_test.mjs` verifies that signaling
stays active while input uses WebRTC, and timers are cleared on disconnect.
`node tests/remoteplay/client_audio_test.mjs` checks combined media tracks,
audible autoplay recovery and the sound control.

For independent H.264 and Opus decoding and a direct-input round-trip measurement, run
`tests/remoteplay/webrtc_smoke.py` with `aiortc` and `websockets` installed,
`REMOTEPLAY_PIN` set to the host's PIN, and `--url` set to the Remote Play
address. Start a game first. The script releases its controller when done
and does not print authentication tokens or signaling credentials. The check
requires non-silent stereo game audio, so leave the game running.
Enter gameplay if the attract sequence is silent.
