<!-- Portions Copyright 2026 The Hollycast Authors -->
# Playing together with GGPO

GGPO is an experimental way to play supported local multiplayer games with
another player, including between Android and desktop. It is separate from
games' own online modes and DCnet Buddy. Connections and synchronization can
still fail; use compatible builds and matching game files on both devices.

1. On both devices, open **Settings > Network** and select **GGPO** as the
   network type.
2. Exchange the addresses shown under **Your address to share**. Enter the
   other player's address on each device. On the same network, use the local
   Wi-Fi or Ethernet address.
3. Enable **Play as Player 1** on one device only. Player 1 can enable **Test
   Connection and Set Delay** to measure the connection and adjust delay.
4. Start the same game on both devices. Player 1 supplies the initial console
   state and memory card for the session. The guest's local saves are protected.

For different networks, exchange reachable public IPv4 addresses. Both devices
need UDP port 19713 reachable; for Dreamcast, Player 1 also needs TCP port
19714 for the initial save transfer. Router forwarding or firewall changes may
be needed. Some networks, including carrier networks, cannot accept direct
connections even with local settings changed. The address shown for a local
network is not necessarily reachable over the internet.

If connecting or rejoining fails, record the Hollycast version, platforms,
game and connection type when reporting the issue. Avoid exposing public IP
addresses in public reports. Keep independent backups of important saves.
