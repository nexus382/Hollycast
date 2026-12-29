// Portions Copyright 2026 The Hollycast Authors

import assert from 'node:assert/strict';
import test from 'node:test';
import worker, { RoomMailbox } from './worker.mjs';

const path = '/v1/' + 'a'.repeat(64);
const remotePath = '/r/01234567';

function fixture() {
    const boxes = new Map();
    const env = {
        READS: { limit: () => ({ success: true }) },
        WRITES: { limit: () => ({ success: true }) },
        MAILBOXES: {
            getByName(id) {
                if (!boxes.has(id)) {
                    const storage = {
                        kv: { get: () => storage.value, put: (_, value) => { storage.value = value; } },
                        setAlarm: time => { storage.alarm = time; },
                        deleteAll: () => { delete storage.value; },
                    };
                    const mailbox = new RoomMailbox({ storage });
                    boxes.set(id, {
                        mailbox, storage,
                        fetch: (url, options) => mailbox.fetch(new Request(url, options)),
                    });
                }
                return boxes.get(id);
            },
        },
    };
    const send = (method, body, route = path) =>
        worker.fetch(new Request('https://rooms.example' + route, { method, body }), env);
    return { env, boxes, send };
}

test('room events use fixed internal URLs and skip empty GGPO polls', async t => {
    const { send, env } = fixture();
    const logged = t.mock.method(console, 'log', () => {});
    const urls = [];
    const getByName = env.MAILBOXES.getByName;
    env.MAILBOXES.getByName = id => ({
        fetch(url, options) {
            urls.push(url);
            return getByName(id).fetch(url, options);
        },
    });
    await send('GET');
    await send('POST', 'privateSignal');
    await send('GET');
    await send('GET', undefined, '/?code=01234567');
    assert.deepEqual([...new Set(urls)], ['https://mailbox.invalid/netplay', 'https://mailbox.invalid/remote']);
    const events = logged.mock.calls.map(call => call.arguments[0]);
    assert.deepEqual(events.map(e => e.message),
        ['netplay signal_created', 'netplay signal_read', 'remote_play code_unavailable']);
    assert.doesNotMatch(JSON.stringify(events), /privateSignal|01234567|[a-f0-9]{64}/);
});

test('only one answer wins, with idempotent retries and isolated mailboxes', async () => {
    const { send } = fixture();
    assert.equal((await send('GET')).status, 404);
    const attempts = await Promise.all([send('POST', 'A_0'), send('POST', 'B-1')]);
    assert.deepEqual(attempts.map(r => r.status).sort(), [201, 409]);
    const answer = await send('GET');
    assert.equal(answer.status, 200);
    assert.equal(answer.headers.get('Content-Type'), 'application/octet-stream');
    assert.equal(answer.headers.get('Cache-Control'), 'no-store');
    const winner = attempts[0].status === 201 ? 'A_0' : 'B-1';
    assert.equal(await answer.text(), winner);
    assert.equal((await send('POST', winner)).status, 204);
    assert.equal((await send('GET', undefined, '/v1/' + 'b'.repeat(64))).status, 404);
});

test('expiry is enforced even when alarms are late or retried', async t => {
    t.mock.timers.enable({ apis: ['Date'], now: 1_000 });
    const { send, boxes } = fixture();
    assert.equal((await send('POST', 'old')).status, 201);
    const { mailbox, storage } = boxes.get('a'.repeat(64));
    t.mock.timers.tick(179_999);
    assert.equal((await send('POST', 'old')).status, 204);
    assert.equal(storage.alarm, 181_000);
    t.mock.timers.tick(1);
    assert.equal((await send('GET')).status, 404);
    assert.equal((await send('POST', 'new')).status, 201);
    await mailbox.alarm();
    assert.equal(await (await send('GET')).text(), 'new');
    t.mock.timers.tick(180_000);
    await mailbox.alarm();
    assert.equal(storage.value, undefined);
});

test('invalid and rate-limited requests never reach storage', async () => {
    const { env, boxes, send } = fixture();
    for (const route of ['/v1/', path + '?list', path.toUpperCase(), path + '/more'])
        assert.equal((await send('GET', undefined, route)).status, 404);
    assert.equal((await send('DELETE')).status, 405);
    for (const body of ['', 'ABC=', 'abc\n', '♥'])
        assert.equal((await send('POST', body)).status, 400);
    const payload = 'a'.repeat(16_384);
    assert.equal((await send('POST', payload + 'x')).status, 413);
    env.READS.limit = () => ({ success: false });
    assert.equal((await send('GET')).status, 429);
    assert.equal(boxes.size, 0);
    assert.equal((await send('POST', payload)).status, 201);
    env.WRITES.limit = () => ({ success: false });
    assert.equal((await send('POST', payload)).status, 429);
});

test('Remote Play confirms the registered host and keeps codes isolated', async t => {
    t.mock.timers.enable({ apis: ['Date'], now: 1_000 });
    const { boxes, send } = fixture();
    assert.equal((await send('POST', 'abc', path)).status, 201);
    assert.equal((await send('POST', 'some-random-words', remotePath)).status, 201);
    assert.equal((await send('POST', 'other-host', remotePath)).status, 409);
    assert.equal((await send('POST', 'other-host', '/r/01234568')).status, 201);
    assert.ok(boxes.has('remote:01234567'));
    assert.equal(await (await send('GET')).text(), 'abc');

    const response = await send('GET', undefined, remotePath);
    assert.equal(response.status, 200);
    assert.equal(response.headers.get('Location'), null);
    assert.equal(response.headers.get('Cache-Control'), 'no-store');
    assert.equal(response.headers.get('Content-Type'), 'text/html; charset=utf-8');
    for (const directive of ["default-src 'none'", "form-action 'self'", "frame-ancestors 'none'"])
        assert.ok(response.headers.get('Content-Security-Policy').includes(directive));
    assert.equal(response.headers.get('Referrer-Policy'), 'no-referrer');
    assert.equal(response.headers.get('X-Content-Type-Options'), 'nosniff');
    assert.equal(response.headers.get('X-Frame-Options'), 'DENY');
    const html = await response.text();
    assert.match(html, /href="https:\/\/some-random-words\.trycloudflare\.com\/" rel="noreferrer noopener"/);
    assert.match(html, /PIN on the next page/);
    assert.doesNotMatch(html, /other-host|<script|http-equiv/i);
    assert.match(await (await send('GET', undefined, '/r/01234568')).text(), /other-host\.trycloudflare\.com/);
    assert.equal(await (await send('GET', undefined, '/?code=0123+4567')).text(), html);
    assert.equal(await (await send('GET', undefined, '/?code=01234567')).text(), html);

    t.mock.timers.tick(179_999);
    assert.equal((await send('POST', 'some-random-words', remotePath)).status, 204);
    t.mock.timers.tick(1);
    const expired = await send('GET', undefined, remotePath);
    assert.equal(expired.status, 404);
    assert.match(await expired.text(), /href="\/"[^>]*>Enter another code/);
    assert.equal((await send('POST', 'new-host', remotePath)).status, 201);
});

test('Remote Play validates inputs and rejects tampered stored labels', async () => {
    const { boxes, send } = fixture();
    const home = await send('GET', undefined, '/');
    assert.equal(home.status, 200);
    assert.match(await home.text(), /<form action="\/" method="get">[\s\S]+inputmode="numeric"/);
    for (const route of ['/?code=1234567', '/?code=1234++5678', '/?code=12345678%0a',
        '/?code=12345678&code=12345679'])
        assert.equal((await send('GET', undefined, route)).status, 400);
    for (const route of ['/r/1234567', '/r/123456789', '/r/1234%205678', '/r/１２３４５６７８', remotePath + '?code=1234'])
        assert.equal((await send('GET', undefined, route)).status, 404);
    assert.equal((await send('POST', 'a', '/?code=01234567')).status, 405);
    for (const label of ['', 'A', 'a_b', '-a', 'a-', 'a.othersite', 'a/path', 'https://a.trycloudflare.com/',
        'a?pin=1234', 'a\n', 'a'.repeat(64)])
        assert.equal((await send('POST', label, remotePath)).status, 400);
    assert.equal(boxes.size, 0);
    assert.equal((await send('POST', 'a'.repeat(63), remotePath)).status, 201);
    const { storage } = boxes.get('remote:01234567');
    for (const label of ['a\n', 'evil.com', 'host" onclick="alert(1)', 'a'.repeat(64)]) {
        storage.value.body = label;
        const response = await send('GET', undefined, remotePath);
        assert.equal(response.status, 404);
        assert.doesNotMatch(await response.text(), /trycloudflare\.com|evil\.com|onclick/);
    }
});

test('Remote Play applies the read and write limits before touching storage', async () => {
    const { env, boxes, send } = fixture();
    env.READS.limit = () => ({ success: false });
    assert.equal((await send('GET', undefined, '/')).status, 200);
    for (const route of [remotePath, '/?code=01234567']) {
        const response = await send('GET', undefined, route);
        assert.equal(response.status, 429);
        assert.equal(response.headers.get('Retry-After'), '60');
    }
    env.WRITES.limit = () => ({ success: false });
    assert.equal((await send('POST', 'host', remotePath)).status, 429);
    assert.equal(boxes.size, 0);
});
