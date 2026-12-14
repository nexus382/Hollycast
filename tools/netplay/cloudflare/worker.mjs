// Portions Copyright 2026 The Hollycast Authors

const maxBytes = 16_384;
const ttlMs = 180_000;

function reply(status, body = null, headers = {}) {
    return new Response(body, { status, headers: { 'Cache-Control': 'no-store', ...headers } });
}

function remotePage(status, title, content) {
    return reply(status, `<!doctype html>
<html lang="en">
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>${title} · HollyCast</title>
<style>
    :root { color-scheme: dark; font: 100% system-ui, sans-serif; background: #10121d; color: #f5f4fc; }
    body { margin: 0; min-height: 100vh; display: grid; place-items: center; }
    main { box-sizing: border-box; width: min(28rem, calc(100% - 2rem)); padding: clamp(1.25rem, 6vw, 2.5rem);
        border: 1px solid #3d415b; border-radius: 1.25rem; background: #1a1e2e; }
    h1 { margin: .25rem 0 1rem; line-height: 1.15; }
    p { line-height: 1.5; }
    .brand, a { color: #c2b4ff; }
    .brand { font-weight: 700; }
    input, button, .connect { box-sizing: border-box; display: block; width: 100%; margin-top: .5rem;
        padding: .75rem; border: 1px solid #8589a5; border-radius: .5rem; font: inherit; }
    button, .connect { border-color: #c2b4ff; background: #c2b4ff; color: #171329; font-weight: 700;
        text-align: center; text-decoration: none; cursor: pointer; }
    code { overflow-wrap: anywhere; }
</style>
<main>
    <span class="brand">HollyCast</span>
    <h1>${title}</h1>
    ${content}
</main>
</html>`, {
        'Content-Type': 'text/html; charset=utf-8',
        'Content-Security-Policy': "default-src 'none'; style-src 'unsafe-inline'; form-action 'self'; base-uri 'none'; frame-ancestors 'none'",
        'X-Frame-Options': 'DENY',
        'X-Content-Type-Options': 'nosniff',
        'Referrer-Policy': 'no-referrer',
    });
}

function joinPage(invalid = false) {
    return remotePage(invalid ? 400 : 200, 'Join Remote Play', `
    ${invalid ? '<p>Enter an eight-digit join code.</p>' : ''}
    <form action="/" method="get">
        <label for="code">Join code</label>
        <input id="code" name="code" type="text" inputmode="numeric" autocomplete="off"
            pattern="[0-9]{4} ?[0-9]{4}" maxlength="9" placeholder="0000 0000" required>
        <button type="submit">Find host</button>
    </form>`);
}

function validTunnelLabel(label) {
    return /^[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?$/.test(label) && !/[^a-z0-9-]/.test(label);
}

export default {
    async fetch(request, env) {
        const url = new URL(request.url);
        let remoteCode = /^\/r\/([0-9]{8})$/.exec(url.pathname)?.[1];
        const netplayId = /^\/v1\/([0-9a-f]{64})$/.exec(url.pathname)?.[1];
        if (url.pathname === '/') {
            if (request.method !== 'GET')
                return reply(405, null, { Allow: 'GET' });
            if (!url.searchParams.has('code'))
                return joinPage();
            const codes = url.searchParams.getAll('code');
            if (codes.length !== 1 || !/^[0-9]{4} ?[0-9]{4}$/.test(codes[0]) || /[^0-9 ]/.test(codes[0]))
                return joinPage(true);
            remoteCode = codes[0].replace(' ', '');
        } else if ((!remoteCode && !netplayId) || url.search) {
            return reply(404);
        }
        if (request.method !== 'GET' && request.method !== 'POST')
            return reply(405, null, { Allow: 'GET, POST' });

        // A waiting host polls about once a second. Limit creation separately.
        const limiter = request.method === 'GET' ? env.READS : env.WRITES;
        const key = request.headers.get('CF-Connecting-IP') || 'unknown';
        if (!(await limiter.limit({ key })).success)
            return reply(429, null, { 'Retry-After': '60' });

        // Bound streamed uploads too, before allocating a Durable Object.
        let body = null;
        if (request.method === 'POST') {
            if (Number(request.headers.get('Content-Length')) > maxBytes)
                return reply(413);
            if (!request.body)
                return reply(400);
            body = '';
            for await (const chunk of request.body) {
                if (body.length + chunk.length > maxBytes)
                    return reply(413);
                const part = String.fromCharCode(...chunk);
                if (/[^A-Za-z0-9_-]/.test(part))
                    return reply(400);
                body += part;
            }
            if (!body || (remoteCode && !validTunnelLabel(body)))
                return reply(400);
        }
        const id = remoteCode ? `remote:${remoteCode}` : netplayId;
        // Cloudflare includes the request URL in custom events. Log only inside
        // the mailbox, using fixed URLs that contain no room identifiers.
        const endpoint = remoteCode ? 'https://mailbox.invalid/remote' : 'https://mailbox.invalid/netplay';
        const response = await env.MAILBOXES.getByName(id).fetch(endpoint, {
            method: request.method, body,
        });
        if (!remoteCode || request.method === 'POST')
            return response;
        if (response.ok) {
            const label = await response.text();
            // Treat stored labels as untrusted before placing a link in the HTML.
            if (validTunnelLabel(label)) {
                const host = `${label}.trycloudflare.com`;
                return remotePage(200, 'Connect to your host', `
    <p>Only continue if you trust the person hosting this session. Enter the host’s PIN on the next page.</p>
    <p><code>${host}</code></p>
    <a class="connect" href="https://${host}/" rel="noreferrer noopener">Continue to host</a>`);
            }
        } else if (response.status !== 404) {
            return response;
        }
        return remotePage(404, 'Join code unavailable',
            '<p>This join code may have expired. Ask your host for a current code.</p><a href="/">Enter another code</a>');
    },
};

export class RoomMailbox {
    constructor(ctx) {
        this.storage = ctx.storage;
    }

    async fetch(request) {
        const remote = new URL(request.url).pathname === '/remote';
        const service = remote ? 'remote_play' : 'netplay';
        const body = request.method === 'POST' ? await request.text() : null;
        // Keep the check and first write synchronous so concurrent answers cannot
        // overwrite each other. A retry never extends the original expiry.
        const now = Date.now();
        const entry = this.storage.kv.get('signal');
        const live = entry && entry.expiresAt > now;
        if (body === null) {
            // Empty GGPO polls are normal while waiting for the other player.
            if (live || remote) {
                const event = live ? 'signal_read' : 'code_unavailable';
                console.log({ message: service + ' ' + event, service, event });
            }
            return live ? reply(200, entry.body, { 'Content-Type': 'application/octet-stream' }) : reply(404);
        }
        if (live) {
            if (entry.body === body)
                return reply(204);
            console.log({ message: service + ' signal_conflict', service, event: 'signal_conflict' });
            return reply(409);
        }

        const expiresAt = now + ttlMs;
        this.storage.kv.put('signal', { body, expiresAt });
        await this.storage.setAlarm(expiresAt);
        console.log({ message: service + ' signal_created', service, event: 'signal_created' });
        return reply(201);
    }

    async alarm() {
        // A delayed alarm may arrive after a new message has replaced an expired one.
        const entry = this.storage.kv.get('signal');
        if (entry && entry.expiresAt > Date.now())
            await this.storage.setAlarm(entry.expiresAt);
        else
            await this.storage.deleteAll();
    }
}
