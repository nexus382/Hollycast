// Portions Copyright 2026 The Hollycast Authors

import assert from 'node:assert/strict';
import { once } from 'node:events';
import { request } from 'node:http';
import test from 'node:test';
import { createRoomServer } from './rooms.mjs';

const first = `/v1/${'a'.repeat(64)}`;
const second = `/v1/${'b'.repeat(64)}`;

async function start(t, options) {
    const server = createRoomServer(options).listen(0, '127.0.0.1');
    t.after(() => new Promise((resolve) => server.close(resolve)));
    await once(server, 'listening');
    return (method, path, chunks = [], headers = {}) => new Promise((resolve, reject) => {
        const outgoing = request({
            host: '127.0.0.1', port: server.address().port, method, path, headers, agent: false,
        }, (incoming) => {
            incoming.setEncoding('utf8');
            let body = '';
            incoming.on('data', (chunk) => { body += chunk; });
            incoming.on('error', reject);
            incoming.on('end', () => {
                resolve({ status: incoming.statusCode, body, headers: incoming.headers });
            });
        });
        outgoing.on('error', reject);
        for (const chunk of chunks)
            outgoing.write(chunk);
        outgoing.end();
    });
}

test('creates a mailbox once and returns only its stored body until expiration', async (t) => {
    let time = 0;
    const send = await start(t, { now: () => time });

    assert.equal((await send('GET', first)).status, 404);
    assert.equal((await send('POST', first, ['abcd_EF-09'])).status, 201);
    time = 179_999;
    const retry = await send('POST', first, ['abcd_EF-09']);
    assert.equal(retry.status, 204);
    assert.equal(retry.body, '');
    assert.equal((await send('POST', first, ['replacement'])).status, 409);
    const result = await send('GET', first);
    assert.equal(result.status, 200);
    assert.equal(result.body, 'abcd_EF-09');
    assert.equal(result.headers['content-type'], 'application/octet-stream');
    assert.equal(result.headers['cache-control'], 'no-store');
    assert.equal((await send('GET', second)).status, 404);
    time = 180_000;
    assert.equal((await send('GET', first)).status, 404);
    assert.equal((await send('POST', first, ['replacement'])).status, 201);
});

test('rejects invalid routes, methods, and bodies and enforces the payload limit', async (t) => {
    const send = await start(t);
    assert.equal((await send('GET', '/v1')).status, 404);
    assert.equal((await send('GET', `/v1/${'A'.repeat(64)}`)).status, 404);
    assert.equal((await send('GET', `${first}?list=1`)).status, 404);
    const method = await send('PUT', first);
    assert.equal(method.status, 405);
    assert.equal(method.headers.allow, 'GET, POST');
    for (const body of ['', 'abc=', 'abc\n', 'é'])
        assert.equal((await send('POST', first, body ? [body] : [])).status, 400);
    const payload = 'a'.repeat(16_384);
    assert.equal((await send('POST', first, [], { 'Content-Length': 16_385 })).status, 413);
    assert.equal((await send('POST', first, [payload, 'a'])).status, 413);
    assert.equal((await send('POST', first, [payload])).status, 201);
    assert.equal((await send('GET', first)).body, payload);
});

test('bounds live entries and aggregate requests', async (t) => {
    let time = 0;
    const send = await start(t, { ttlMs: 1000, maxEntries: 1, requestsPerMinute: 4, now: () => time });
    assert.equal((await send('POST', first, ['one'])).status, 201);
    assert.equal((await send('POST', second, ['two'])).status, 503);
    assert.equal((await send('POST', first, ['one'])).status, 204);
    time = 1000;
    assert.equal((await send('POST', second, ['two'])).status, 201);
    const limited = await send('GET', second);
    assert.equal(limited.status, 429);
    assert.equal(limited.headers['retry-after'], '59');
    time = 60_000;
    assert.equal((await send('GET', second)).status, 404);
});
