<!-- Portions Copyright 2026 The Hollycast Authors -->
# Playing together with GGPO

GGPO is an experimental way to play supported local multiplayer games with
another player, including between Android and desktop. It is separate from
games' own online modes and DCnet Buddy. Connections and synchronization can
still fail; use compatible builds and matching game files on both devices.

1. On both devices, open **Settings > Network** and select **GGPO rollback** as the
   network type.
2. Exchange the addresses under **Your local address** for LAN play. Enter the
   address in **Other player's address** on each device. Use the shared network’s
   Wi-Fi or Ethernet address. If Player 1’s waiting screen shows a port, Player 2 must include it as shown.
3. Enable **Play as Player 1** on one device only. Player 1 can enable **Test
   Connection and Set Delay** to measure the connection and adjust delay.
4. Start the same game on both devices. Player 1 supplies the initial console
   state and memory card for the session. The guest's local saves are protected.

For different networks, exchange reachable public IPv4 addresses. Both devices
need UDP port 19713 reachable; for Dreamcast, Player 1 also needs TCP port
19714 for the initial save transfer. If Player 1’s waiting screen shows the
alternate port, use UDP 19716 and, for Dreamcast, TCP 19717 on the host.
Router forwarding or firewall changes may
be needed. Some networks, including carrier networks, cannot accept direct
connections even with local settings changed. The address shown for a local
network is not necessarily reachable over the internet.

If connecting or rejoining fails, record the Hollycast version, platforms,
game and connection type when reporting the issue. Avoid exposing public IP
addresses in public reports. Keep independent backups of important saves.
