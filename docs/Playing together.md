<!-- Portions Copyright 2026 The Hollycast Authors -->
# Playing together with GGPO

GGPO is an experimental way to play supported local multiplayer games with
another player, including between Android and desktop. It is separate from
games' own online modes and DCnet Buddy. Connections and synchronization can
still fail. Use matching game files and update both devices before playing.
The Dreamcast input format changed to carry analog trigger pressure.

A room code joins a game. To move your own VMUs or states between devices,
stop the game and use [Transfer Saves](Transfer%20Saves.md). To stream one
copy to a browser, use [Remote Play](remote-play.md) and its separate PIN.

## Play Online from the library

Enable **Settings > Network > GGPO rollback**, return to the library and
select a Dreamcast disc game. **Play Online** opens before the game starts.
On WebRTC builds, **Private Room** opens automatically. Choose **Host Game**
to create an eight-digit code or **Join Game** to enter it. Both players
should use the same game revision, BIOS and cable setting.

### Builds without WebRTC

1. For LAN play, select **Nearby** on both devices.
2. Player 1 chooses **Host Game**. Player 2 chooses **Join Game**. Player 2 tells Player 1
   their local address and keeps the screen open. Player 1 selects **Host for**
   next to that address. Only approve someone you trust.
3. Once Player 1 is waiting, Player 2 selects **Join** next to the host's
   address. If nobody appears, use **Enter address manually** on each device.
   The host enters Player 2's address without a port. Player 2 enters the
   address and port on Player 1's waiting screen.
4. For internet play, select **Internet** before choosing a role. Use
   **Check public IPv4** and follow the internet instructions below.

Nearby searches use local UDP broadcasts on port 19715. They carry no game
title or save data. Guest Wi-Fi or networks that block broadcasts may require
manual entry. Addresses identify devices on the network and do not verify a
player's identity.

### During a match

Play Online temporarily uses two standard controllers, full left-stick
input and a single A1 VMU. For partial throttle and braking, map the Dreamcast
triggers to analog controls on each device. Trigger pressure is independent
of the stick axes. Widescreen game hacks are disabled for the match
because they change game memory. **Player 1 shares their console flash and the
entire A1 card** with Player 2. Player 2 uses temporary copies. The connection
test automatically sets delay. The small overlay shows ping in milliseconds
and delay in frames. Turn off **Network Statistics** to hide it.

Use **System > Pause** or return to the library to hold a match. Choose
**Resume Game** before the timer runs out. Both players wait for the return
countdown. **End Session** closes the match. After a Play Online session,
**Play Again** reopens setup for a fresh match using the host's current saves.
Each player must choose to connect again.

## Private rooms over the internet

On WebRTC builds, start the same game on both devices with GGPO enabled.
HollyCast opens **Private Room** automatically.

### Join using a short code

1. Use the default room service on both devices. If you configured a custom
   server, both players need the same address.
2. Player 1 chooses **Host Game** and **Create Room Code**. Share all eight
   digits privately, including any leading zeroes. The code expires after
   three minutes. **Copy Room Code** and **Show QR Code** are also available.
3. Player 2 chooses **Join Game**, enters the digits and selects **Connect**.
   No reply to copy is needed. A full invite still works when pasted here.
4. Read the separate verification code to each other by voice. If both screens
   match, both players choose **Codes Match — Start Game**. If they differ,
   cancel. Use a new room for every match.

The eight digits locate the room. Each device generates a fresh X25519 key
pair and exchanges its public key through the server. Only the two devices
derive the room key. Comparing the verification codes helps detect substituted
keys. The server holds public keys and encrypted offers and replies for three
minutes per message. It sees IP addresses and timing. Gameplay and starting saves travel over
encrypted WebRTC data channels. Player 2 still receives Player 1's console
flash and A1 card, so only approve someone you trust. These protections
apply to **Private Room**. Direct IP and Nearby play keep their original
network protocol.

### Invite a friend without a room server

1. To use manual invites, set `NetplayRoomServer` to an empty value in the
   `[network]` section of both configuration files before starting HollyCast.
   Player 1 chooses **Create Invite**, then **Copy Invite** or **Show QR Code**. Share it privately.
2. Player 2 pastes the invite and chooses **Connect**. To use a QR code,
   scan it with your phone's camera or a QR reader, copy the decoded text,
   then choose **Paste** in HollyCast. There is no in-app camera permission.
3. Player 2 sends the **Copy Reply** text or its QR code back. Player 1
   pastes it into **Player 2's reply** and selects **Check Reply**.
4. Compare the verification codes with each other over a trusted channel.
   If they match, both players choose **Codes Match — Start Game**.
   If they differ, go back and start again with a new invite.

Full invites contain connection details and a secret. Treat them like a
password. Do not post them publicly or include them in bug reports. The
clipboard can retain a copy after the room closes. If a QR code is too large
to display, use Copy instead. Room setup expires after about three minutes.

### Connections and recovery

Private rooms try a direct route using ICE and Google's STUN service. When
configured, HollyCast also offers a TURN relay as a fallback. It uses the
existing Remote Play settings `RemotePlayTurnUrl`, `RemotePlayTurnUsername`
and `RemotePlayTurnPassword` in the `remoteplay` section of `emu.cfg`.
Use your own relay credentials. The verification screen shows whether
the selected connection is direct or relayed. A room server is not a relay.

Brief interruptions use the normal reconnection countdown. Rooms with
a server can negotiate a replacement route if a network change breaks
the original one. Keep both games open while reconnecting. If time runs
out, or a server-free session loses its route entirely, create a new invite.

### Running a room server

Both server options use the same short codes and work with the same builds.
Choose one service for both players. To preconfigure the address, set
`NetplayRoomServer` in the `network` section of `emu.cfg`. Builds can set
`-DHOLLYCAST_PLAY_SERVER=https://play.example.org` to preconfigure both
Netplay and [Remote Play](remote-play.md) for a deployed Worker. Use the
actual public origin. The default build uses the HollyCast room service and includes no TURN credentials.

#### Self-hosted

Administrators can run `node tools/netplay/rooms.mjs` with a current Node.js
installation. The service listens on `127.0.0.1:19718`. Set
`HOLLYCAST_ROOMS_PORT` to change the port. Use a dedicated HTTPS origin
with a trusted certificate and reverse proxy `/v1/` to this listener. Preserve
GET and POST bodies and status codes, disable caching and request logging,
and apply appropriate access and rate limits. The service uses bounded
in-memory storage. Restarting it clears pending invites.

#### Cloudflare Workers

The [Netplay Worker](../tools/netplay/cloudflare/worker.mjs) can run in the
same Cloudflare account as other services. It has its own name, SQLite-backed
Durable Objects and rate limits. It stores one encrypted message per mailbox.
Reads expire after three minutes even if cleanup runs late. Cloudflare
account limits can still affect other services. Each host waiting for a
reply polls about once a second for ten seconds, then every three seconds.
Gameplay does not poll the service unless
the connection needs repair.

Under **Observability > Events**, filter by `service` for `netplay` or `remote_play`.
Creation, successful reads and conflicts count signaling messages. A match uses
several messages and gameplay runs between peers. Remote Play also reports
unavailable codes. Logging runs inside the mailbox with a fixed URL to keep
codes and addresses out of messages. Automatic invocation logs are off.

To try it locally, run `npx wrangler@4.173.1 dev --local --ip 127.0.0.1 --port 19718`
from `tools/netplay/cloudflare`. With either local server, set NetplayRoomServer in the network configuration to
`http://127.0.0.1:19718` on two clients on the same computer. Run
`node --test tools/netplay/rooms.test.mjs tools/netplay/cloudflare/worker.test.mjs`
from the repository root to check both services.

Before deploying, verify that the Worker name and both rate limit namespace
IDs in [wrangler.jsonc](../tools/netplay/cloudflare/wrangler.jsonc) are
unused by other services. Review the account limits and use a dedicated
HTTPS origin. Only the server operator needs Cloudflare access. Players
use the public origin without a trailing slash, such as `https://play.example.org`.
Never put an account token in HollyCast or in the room address.

## Manual setup for Dreamcast and arcade

1. On both devices, open **Settings > Network** and select **GGPO rollback**.
   On WebRTC builds, expand **Manual connection for arcade games** for arcade play.
   Dreamcast disc games use the private room lobby on these builds.
2. On the same network, enter each other's Wi-Fi or Ethernet address from
   **Your local address**. For internet play, use **Check public IPv4** and
   follow the steps below.
3. Enable **Play as Player 1** on one device only. Player 1 can enable **Test
   Connection and Set Delay** to measure the connection and adjust delay.
4. For Dreamcast, match the **Left Thumbstick** setting, controller types and
   VMU slots on both devices. Use **Full** if the game needs both stick axes.
5. Start the same game on Player 1 first. If the waiting screen shows an
   alternate port, Player 2 should include it in **Other player's address**
   (for example, `192.168.1.20:19716`) before starting the game.

Dreamcast sessions share Player 1's console flash and all attached VMU images
with Player 2. Play with someone you trust. Player 2 uses temporary copies
in memory and keeps their own saves.

## Playing over the internet

Player 2 shares their public IPv4 address with Player 1. Player 1 enters it,
starts the game and shares the **Internet address to share** from the waiting
screen. Player 2 enters that address, including the port, and starts the game.

For Dreamcast, Player 1 needs incoming UDP for gameplay and the next TCP port
for the starting saves. The default pair is UDP 19713 and TCP 19714. The
alternate pair is UDP 19716 and TCP 19717. Use the pair on the waiting screen.
Player 1 learns Player 2's UDP port during setup.

Arcade sessions skip the Dreamcast save transfer. Both players need reachable
UDP ports. If either waiting screen shows an alternate port, share it with
the other player. They should cancel, update **Other player's address** to
include that port and restart the game.

Finding a public address does not guarantee that someone can connect to it.
Some mobile networks block incoming connections. Try hosting on the other
device if necessary.

## If setup fails

- **Different game or settings** — Check the game revision, BIOS and Dreamcast
  cable setting. For a missing VMU, match the slot shown in the error under
  **Settings > Controls**. If Player 1 is still waiting, Player 2 can retry.
- **Starting saves** — Check that Player 1 entered Player 2's current address
  and that Player 1's TCP and UDP ports are reachable.
- **Synchronization timed out** — Restart the game on both devices after
  checking the gameplay UDP port. A host can wait for a player before
  synchronization begins. Once underway, a minute without progress ends setup.

If connecting or rejoining fails, record the Hollycast version, platforms,
game and connection type when reporting the issue. Avoid exposing public IP
addresses in public reports. Keep independent backups of important saves.
