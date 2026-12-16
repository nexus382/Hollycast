<!-- Portions Copyright 2026 The Hollycast Authors -->
# Hollycast save relay

## Send saves

1. On the sending device, open **Transfer Saves → Send / Export → Internet**. Select VMUs, save states, or both. Choose **Create Internet code**.
2. Share the eight digits privately. On the receiving device, open **Transfer Saves → Receive / Import → Internet**, type or paste the digits and choose **Connect to sender** within five minutes.
3. Compare the six-digit number on both screens with the other person by voice or another trusted channel. If it differs, cancel. If it matches, confirm on both devices. Keep both apps open until the download finishes.
4. Review the incoming files. Existing names are skipped by default. Choose **Keep both** to make the incoming save active. The previous VMU gets a dated copy in the VMU manager. The previous state goes to a free manual slot. **Replace** uses the slot’s rotating backup instead. Replacing an existing save requires separate confirmation. Use save states only from people you trust and with a compatible game and emulator version.

Players need no Cloudflare account, URL, port forwarding, or background helper. Both devices must support the same relay protocol. Older Quick Tunnel links cannot join. File and local network transfers still work independently.

The relay records structured connection events in Workers Logs, including accepted or rejected connection attempts, transfer direction, byte and message totals, and disconnects. Invocation logs are disabled. Relay logs exclude pairing codes, client IP addresses, request headers, and save contents. Remote Play connection events are written to the host's Hollycast network log.

## Operate the relay

The Worker uses a SQLite-backed Durable Object per pairing code. Wrangler manages the binding and migration in [wrangler.jsonc](wrangler.jsonc). Deploy from this directory with Node 22.19+ and npm. Check **Compute → Workers plans → Free** in the target account before deploying. Verify the account and existing Worker name with the owner before updating a deployment.

```sh
npm ci
npm test
npm run deploy -- --dry-run
npx wrangler login --use-keyring --scopes account:read user:read workers_scripts:write
npx wrangler whoami
npm run deploy
```

On Windows, Wrangler may prompt to install its native keyring provider. For a browser on another device add `--device` to the login command. Keep credentials out of the source tree. A production deployment uses the account's existing free workers.dev subdomain. Check that `GET /health` returns `hollycast-save-relay/1`, then test pairing and a disposable transfer. A health check alone does not exercise the Durable Object or WebSocket upgrade.

The public host is set by `HOLLYCAST_SAVE_RELAY_HOST` in [core/ui/CMakeLists.txt](../../core/ui/CMakeLists.txt). A different deployment needs a matching bare workers.dev host on both builds. Rebuild both apps when changing the host. Android builds use the same OpenSSL directory as Remote Play via `-PremotePlayAndroidOpenSslDir=<output>/openssl` from [prepare-remote-play.sh](../../shell/android-studio/prepare-remote-play.sh).

## Limits and privacy

- A valid code accepts one receiver. Session alarms expire unused codes after five minutes and paired sessions after 30 minutes. Reconnecting needs a new code.
- Both connections use WSS. Inside those connections the two apps establish a separate TLS 1.3 session with an ephemeral certificate. The comparison number comes from that session's key exporter with committed random contributions from both peers. The eight digits only locate a session. The second comparison authenticates it.
- The Worker can see connection metadata, the code, timing, and sizes. It forwards opaque frames. Save contents and names are never written to Durable Object storage. Socket attachments hold only session state and counters. In Workers Logs, count download_acknowledged for receiver acknowledgements. A closed socket alone does not establish delivery. Import decisions stay local.
- One 1 MiB chunk is outstanding at a time. The sender waits for the receiver to flush and close its temporary file before reporting delivery. Local bundle validation and the user's import decision follow separately.
- The Worker limits connection attempts per IP and Cloudflare location, session lifetime, frames, and bytes. The free plan still has shared daily limits. Exhaustion can interrupt transfers. Use local network or file transfer until service recovers. No automatic paid fallback is configured.

See [Workers pricing](https://developers.cloudflare.com/workers/platform/pricing/), [Durable Objects pricing](https://developers.cloudflare.com/durable-objects/platform/pricing/), and [WebSocket hibernation](https://developers.cloudflare.com/durable-objects/best-practices/websockets/).
