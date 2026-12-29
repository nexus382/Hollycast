// Portions Copyright 2026 The Hollycast Authors
import assert from "node:assert/strict";
import { on } from "node:events";
import { after, before, test } from "node:test";
import { fileURLToPath } from "node:url";
import { unstable_dev } from "wrangler";
import WebSocket from "ws";

let worker;

before(async () => {
  worker = await unstable_dev(fileURLToPath(new URL("../src/relay.js", import.meta.url)), {
    config: fileURLToPath(new URL("../wrangler.jsonc", import.meta.url)),
    local: true,
    persist: false,
    logLevel: "error",
    experimental: { disableDevRegistry: true, disableExperimentalWarning: true }
  });
});

after(async () => {
  await worker?.stop();
});

function connect(t, role, code, { ip = "203.0.113.1", ...headers } = {}) {
  return new Promise((resolve, reject) => {
    const ws = new WebSocket(`ws://127.0.0.1:${worker.port}/v1/${role}`, {
      handshakeTimeout: 15_000,
      perMessageDeflate: false,
      headers: { "CF-Connecting-IP": ip, "X-Hollycast-Code": code, ...headers }
    });
    t.after(() => ws.terminate());
    ws.on("error", reject);
    ws.once("unexpected-response", (request, response) => {
      response.resume();
      resolve({ status: response.statusCode });
      request.destroy();
    });
    ws.once("open", () => {
      const messages = on(ws, "message", { close: ["close"] });
      const closed = new Promise(resolveClose => ws.once("close", resolveClose));
      resolve({ status: 101, ws, messages, closed });
    });
  });
}

async function take(peer, expectsBinary = false) {
  const { value, done } = await peer.messages.next();
  assert.equal(done, false, "socket closed before its expected message");
  const [data, binary] = value;
  assert.equal(binary, expectsBinary);
  return binary ? data : data.toString();
}

async function senderReady(t, code) {
  const sender = await connect(t, "send", code);
  assert.equal(sender.status, 101);
  assert.equal(await take(sender), "ready");
  return sender;
}

async function pair(t, code, sender) {
  sender ??= await senderReady(t, code);
  const receiver = await connect(t, "receive", code);
  assert.equal(receiver.status, 101);
  assert.equal(await take(sender), "paired");
  assert.equal(await take(receiver), "paired");
  return { sender, receiver };
}

test("health and upgrade validation", { timeout: 45_000 }, async t => {
  const health = await worker.fetch("/health");
  assert.equal(health.status, 200);
  assert.equal(await health.text(), "hollycast-save-relay/1\n");
  assert.equal(health.headers.get("Cache-Control"), "no-store");
  assert.equal((await worker.fetch("/")).status, 404);
  assert.equal((await worker.fetch("/v1/send?code=12345678")).status, 404);
  assert.equal((await worker.fetch("/v1/send", { method: "POST" })).status, 405);
  assert.equal((await worker.fetch("/v1/send")).status, 426);
  assert.equal((await connect(t, "send", "")).status, 400);
  assert.equal((await connect(t, "send", "1234567a")).status, 400);
  assert.equal((await connect(t, "send", "12345678", { Origin: "https://example.test" })).status, 403);
  assert.equal((await connect(t, "receive", "12345678")).status, 404);
});

test("single-use pairing forwards binary messages both ways and completes", { timeout: 45_000 }, async t => {
  const code = "00000001";
  const sender = await senderReady(t, code);
  assert.equal((await connect(t, "send", code)).status, 409);
  const { receiver } = await pair(t, code, sender);
  assert.equal((await connect(t, "receive", code)).status, 409);

  const payload = Buffer.from([0, 0xff, 0x80, 10, 0]);
  sender.ws.send(payload);
  assert.deepEqual(await take(receiver, true), payload);

  const encryptedAck = Buffer.from([3, 0, 0xf0, 1]);
  receiver.ws.send(encryptedAck);
  receiver.ws.send("done");
  assert.deepEqual(await take(sender, true), encryptedAck);
  assert.deepEqual(await Promise.all([sender.closed, receiver.closed]), [1000, 1000]);

  assert.equal((await connect(t, "receive", code)).status, 404);
  assert.equal((await connect(t, "send", code)).status, 409);
});

test("concurrent receiver upgrades admit only one socket", { timeout: 45_000 }, async t => {
  const code = "00000002";
  const sender = await senderReady(t, code);
  const receivers = await Promise.all([connect(t, "receive", code), connect(t, "receive", code)]);
  assert.deepEqual(receivers.map(receiver => receiver.status).sort(), [101, 409]);
  const receiver = receivers.find(result => result.status === 101);
  assert.equal(await take(sender), "paired");
  assert.equal(await take(receiver), "paired");

  receiver.ws.close();
  assert.equal(await take(sender), "disconnected");
  assert.equal(await sender.closed, 1001);
  assert.equal((await connect(t, "receive", code)).status, 404);
});

test("sender loss disconnects the receiver", { timeout: 45_000 }, async t => {
  const { sender, receiver } = await pair(t, "00000003");
  sender.ws.terminate();
  assert.equal(await take(receiver), "disconnected");
  assert.equal(await receiver.closed, 1001);
});

test("sender binary before pairing and sender text during pairing are rejected", { timeout: 45_000 }, async t => {
  const earlySender = await senderReady(t, "00000004");
  earlySender.ws.send(Buffer.of(1));
  assert.equal(await earlySender.closed, 1002);

  const { sender, receiver } = await pair(t, "00000005");
  sender.ws.send("done");
  assert.equal(await take(receiver), "disconnected");
  assert.deepEqual(await Promise.all([sender.closed, receiver.closed]), [1002, 1002]);
});

test("binary message size is bounded independently of transfer size", { timeout: 45_000 }, async t => {
  const { sender, receiver } = await pair(t, "00000006");
  const payload = Buffer.alloc(1_114_112, 0x89);
  sender.ws.send(payload);
  assert.deepEqual(await take(receiver, true), payload);
  sender.ws.send(Buffer.alloc(payload.length + 1));
  assert.equal(await take(receiver), "disconnected");
  assert.deepEqual(await Promise.all([sender.closed, receiver.closed]), [1009, 1009]);
});

test("a stalled receiver cannot accumulate unlimited sender traffic", { timeout: 45_000 }, async t => {
  const { sender, receiver } = await pair(t, "00000009");
  const payload = Buffer.alloc(1024 * 1024, 0x42);
  for (let i = 0; i < 2; ++i) {
    sender.ws.send(payload);
    assert.deepEqual(await take(receiver, true), payload);
  }
  sender.ws.send(Buffer.of(1));
  assert.equal(await take(receiver), "disconnected");
  assert.equal(await sender.closed, 1009);
});

test("receiver traffic has a cumulative byte limit", { timeout: 45_000 }, async t => {
  const { sender, receiver } = await pair(t, "00000007");
  const payload = Buffer.alloc(1024 * 1024, 0x42);
  for (let i = 0; i < 4; i += 1) {
    receiver.ws.send(payload);
    assert.deepEqual(await take(sender, true), payload);
  }
  receiver.ws.send(Buffer.of(0x42));
  assert.equal(await take(sender), "disconnected");
  assert.deepEqual(await Promise.all([sender.closed, receiver.closed]), [1009, 1009]);
});

test("binary message count is bounded independently of cumulative bytes", { timeout: 90_000 }, async t => {
  const { sender, receiver } = await pair(t, "00000008");
  const payload = Buffer.of(0x42);
  for (let i = 0; i < 10_000; i += 1)
    sender.ws.send(payload);
  sender.ws.send(payload);

  for (let i = 0; i < 10_000; i += 1)
    assert.deepEqual(await take(receiver, true), payload);
  assert.equal(await take(receiver), "disconnected");
  assert.deepEqual(await Promise.all([sender.closed, receiver.closed]), [1009, 1009]);
});

test("unmatched code guesses consume the IP rate limit", { timeout: 60_000 }, async t => {
  // Miniflare aligns its counters to the wall clock. A batch straddling
  // a minute boundary has two budgets, so retry once using a fresh address.
  const minute = () => Math.floor(Date.now() / 60_000);
  let blocked = false;
  for (const ip of ["203.0.113.12", "203.0.113.14"]) {
    const start = minute();
    const attempts = await Promise.all(Array.from({ length: 31 },
      () => connect(t, "receive", "99999999", { ip })));
    if (start !== minute())
      continue;
    assert.equal(attempts.filter(result => result.status === 404).length, 30);
    assert.equal(attempts.filter(result => result.status === 429).length, 1);
    blocked = true;
    break;
  }
  assert.ok(blocked);
  assert.equal((await connect(t, "receive", "99999999", { ip: "203.0.113.13" })).status, 404);
});
