// Portions Copyright 2026 The Hollycast Authors
import { DurableObject } from "cloudflare:workers";

const PAIR_TIMEOUT = 5 * 60_000;
const TRANSFER_TIMEOUT = 30 * 60_000;
const MAX_MESSAGE_BYTES = 1_114_112;
const MAX_SEND_BYTES = 2_170_000_000;
const MAX_RECEIVE_BYTES = 4 * 1024 * 1024;
const MAX_MESSAGES = 10_000;
const MAX_PENDING_BYTES = 2 * 1024 * 1024;

function reply(status, body) {
  return new Response(body, {
    status,
    headers: { "Cache-Control": "no-store", "Content-Type": "text/plain; charset=utf-8" }
  });
}

// Use a readable dashboard message without logging request headers or codes.
function logConnection(event, direction, reason, counters) {
  const message = [direction, event, reason].filter(Boolean).join(" ");
  console.log({ message, event, direction, reason, ...counters });
}

export default {
  async fetch(request, env) {
    const { pathname, search } = new URL(request.url);
    if (search || !["/health", "/v1/send", "/v1/receive"].includes(pathname))
      return reply(404, "Not found");
    if (request.method !== "GET")
      return reply(405, "Method not allowed");
    if (pathname === "/health")
      return reply(200, "hollycast-save-relay/1\n");
    if (request.headers.has("Origin"))
      return reply(403, "Origin forbidden");
    if (request.headers.get("Upgrade")?.toLowerCase() !== "websocket")
      return reply(426, "WebSocket upgrade required");

    const direction = pathname === "/v1/send" ? "send" : "receive";
    const code = request.headers.get("X-Hollycast-Code") ?? "";
    if (code.length !== 8 || !/^[0-9]{8}$/.test(code)) {
      logConnection("connection_rejected", direction, "invalid_code");
      return reply(400, "Invalid code");
    }

    try {
      const ip = request.headers.get("CF-Connecting-IP");
      if (!ip)
        return reply(503, "Relay unavailable");
      const { success } = await env.CONNECTION_LIMIT.limit({ key: ip });
      if (!success) {
        logConnection("connection_rejected", direction, "rate_limited");
        return reply(429, "Too many connection attempts");
      }
      return await env.SESSIONS.getByName(code).fetch(request);
    } catch {
      return reply(503, "Relay unavailable");
    }
  }
};

export class SaveRelay extends DurableObject {
  fetch(request) {
    return this.ctx.blockConcurrencyWhile(async () => {
      const role = new URL(request.url).pathname === "/v1/send" ? "send" : "receive";
      const reservation = (await this.ctx.storage.getAlarm()) ?? 0;
      const now = Date.now();
      this.expireSockets(now);

      if (role === "send" && reservation > now) {
        logConnection("connection_rejected", role, "code_in_use");
        return reply(409, "Code in use");
      }

      const sender = this.ctx.getWebSockets("send").find(ws => ws.readyState === WebSocket.OPEN);
      const senderState = sender?.deserializeAttachment();
      if (role === "receive") {
        if (!senderState || reservation <= now) {
          logConnection("connection_rejected", role, "code_unavailable");
          return reply(404, "Code unavailable");
        }
        if (senderState.paired) {
          logConnection("connection_rejected", role, "already_paired");
          return reply(409, "Code in use");
        }
      }

      const deadline = now + (role === "send" ? PAIR_TIMEOUT : TRANSFER_TIMEOUT);
      const session = senderState?.session ?? deadline;
      // The alarm also reserves the code after either socket closes. It clears once it fires.
      await this.ctx.storage.setAlarm(deadline);

      const { 0: client, 1: server } = new WebSocketPair();
      this.ctx.acceptWebSocket(server, [role]);
      server.serializeAttachment({ role, session, deadline, paired: role === "receive", bytes: 0, messages: 0 });

      try {
        if (role === "send") {
          server.send("ready");
        } else {
          sender.serializeAttachment({ ...senderState, deadline, paired: true });
          sender.send("paired");
          server.send("paired");
        }
      } catch {
        this.closeSession(session, 1011, "Relay unavailable");
        return reply(503, "Relay unavailable");
      }

      logConnection("connection_opened", role);

      return new Response(null, { status: 101, webSocket: client });
    });
  }

  webSocketMessage(ws, message) {
    if (ws.readyState !== WebSocket.OPEN)
      return;

    const state = ws.deserializeAttachment();
    if (Date.now() >= state.deadline) {
      this.closeSession(state.session, 1001, "expired", "expired");
      return;
    }

    if (state.paired && state.role === "receive" && message === "done") {
      logConnection("download_acknowledged", state.role);
      this.closeSession(state.session, 1000, "done");
      return;
    }

    if (!state.paired || !(message instanceof ArrayBuffer) || !message.byteLength) {
      this.closeSession(state.session, 1002, "Invalid message", "disconnected", ws);
      return;
    }

    const limit = state.role === "send" ? MAX_SEND_BYTES : MAX_RECEIVE_BYTES;
    state.bytes += message.byteLength;
    state.messages += 1;
    if (message.byteLength > MAX_MESSAGE_BYTES || state.bytes > limit || state.messages > MAX_MESSAGES) {
      this.closeSession(state.session, 1009, "Transfer limit reached", "disconnected", ws);
      return;
    }

    const peerRole = state.role === "send" ? "receive" : "send";
    const peer = this.ctx.getWebSockets(peerRole).find(other =>
      other.readyState === WebSocket.OPEN && other.deserializeAttachment().session === state.session);
    if (!peer) {
      this.closeSocket(ws, 1001, "disconnected", "disconnected");
      return;
    }

    // The native sender waits for an encrypted acknowledgement after each
    // 1 MiB chunk. Also bound a stalled peer on runtimes without bufferedAmount.
    const peerState = peer.deserializeAttachment();
    if (state.role === "send") {
      if (state.lastResponse !== peerState.messages) {
        state.lastResponse = peerState.messages;
        state.pending = 0;
      }
      state.pending += message.byteLength;
    }
    if (state.pending > MAX_PENDING_BYTES || peer.bufferedAmount + message.byteLength > MAX_PENDING_BYTES) {
      this.closeSession(state.session, 1009, "Transfer queue limit reached", "disconnected", ws);
      return;
    }

    try {
      // The attachment preserves only counters and session metadata across hibernation.
      ws.serializeAttachment(state);
      peer.send(message);
    } catch {
      this.closeSession(state.session, 1011, "Relay unavailable", "disconnected");
    }
  }

  webSocketClose(ws) {
    const state = ws.deserializeAttachment();
    if (state) {
      logConnection("connection_closed", state.role, undefined, { bytes: state.bytes, messages: state.messages });
      this.closeSession(state.session, 1001, "disconnected", "disconnected", ws);
    }
  }

  webSocketError(ws) {
    this.webSocketClose(ws);
  }

  alarm() {
    this.expireSockets(Date.now());
  }

  expireSockets(now) {
    for (const ws of this.ctx.getWebSockets()) {
      if (ws.deserializeAttachment()?.deadline <= now)
        this.closeSocket(ws, 1001, "expired", "expired");
    }
  }

  closeSession(session, code, reason, message, source) {
    for (const ws of this.ctx.getWebSockets()) {
      if (ws.deserializeAttachment()?.session === session)
        this.closeSocket(ws, code, reason, ws === source ? undefined : message);
    }
  }

  closeSocket(ws, code, reason, message) {
    if (ws.readyState !== WebSocket.OPEN)
      return;
    try {
      if (message)
        ws.send(message);
    } catch {
      // The peer can disconnect while the close notification is being sent.
    }
    try {
      ws.close(code, reason);
    } catch {
      // The runtime may have already closed it.
    }
  }
}
