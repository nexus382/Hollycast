// Portions Copyright 2026 The Hollycast Authors

import { createServer } from 'node:http';
import { performance } from 'node:perf_hooks';
import { pathToFileURL } from 'node:url';

const host = '127.0.0.1';
const maxBodyBytes = 16_384;
const mailboxPath = /^\/v1\/([0-9a-f]{64})$/;
const invalidBodyByte = /[^A-Za-z0-9_-]/;
const rateWindowMs = 60_000;

export function createRoomServer({
    ttlMs = 180_000,
    maxEntries = 1024,
    requestsPerMinute = 3600,
    now = () => performance.now(),
} = {}) {
    const entries = new Map();
    let windowStart = now();
    let requestCount = 0;

    function pruneExpired(time) {
        // Every entry has the same TTL, so insertion order is expiration order.
        for (const [id, entry] of entries) {
            if (entry.expiresAt > time)
                break;
            entries.delete(id);
        }
    }

    const server = createServer({
        connectionsCheckingInterval: 1000,
        headersTimeout: 5000,
        keepAliveTimeout: 3000,
        maxHeaderSize: 4096,
        requestTimeout: 10_000,
    }, (request, response) => {
        response.setHeader('Cache-Control', 'no-store');
        response.setHeader('Content-Length', '0');

        // Aggregate limits keep the broker bounded without trusting proxy headers.
        const time = now();
        if (time - windowStart >= rateWindowMs) {
            windowStart = time;
            requestCount = 0;
        }
        if (requestCount >= requestsPerMinute) {
            response.setHeader('Retry-After', Math.ceil((rateWindowMs - (time - windowStart)) / 1000));
            return reject(response, 429);
        }
        requestCount++;

        const id = mailboxPath.exec(request.url)?.[1];
        if (!id)
            return reject(response, 404);
        if (request.method === 'GET') {
            if (request.headers['transfer-encoding'] || Number(request.headers['content-length'] || 0) !== 0)
                return reject(response, 400);
            pruneExpired(time);
            const entry = entries.get(id);
            if (entry) {
                response.writeHead(200, {
                    'Content-Type': 'application/octet-stream',
                    'Content-Length': entry.body.length,
                });
                return response.end(entry.body);
            }
            response.writeHead(404);
            return response.end();
        }
        if (request.method !== 'POST') {
            response.setHeader('Allow', 'GET, POST');
            return reject(response, 405);
        }
        if (Number(request.headers['content-length']) > maxBodyBytes)
            return reject(response, 413);

        // Reserve at most one payload buffer per active request, including chunked uploads.
        const buffer = Buffer.allocUnsafe(maxBodyBytes);
        let size = 0;
        request.on('error', () => {});
        request.on('data', (chunk) => {
            if (response.writableEnded)
                return;
            if (size + chunk.length > maxBodyBytes)
                return reject(response, 413);
            chunk.copy(buffer, size);
            size += chunk.length;
        });
        request.on('end', () => {
            if (response.writableEnded)
                return;
            const body = buffer.subarray(0, size);
            if (size === 0 || invalidBodyByte.test(body.toString('latin1')))
                return reject(response, 400);

            const receivedAt = now();
            pruneExpired(receivedAt);
            const existing = entries.get(id);
            if (existing) {
                if (existing.body.equals(body)) {
                    response.removeHeader('Content-Length');
                    response.writeHead(204);
                } else {
                    response.writeHead(409);
                }
            } else if (entries.size >= maxEntries) {
                response.writeHead(503);
            } else {
                entries.set(id, { body: Buffer.from(body), expiresAt: receivedAt + ttlMs });
                response.writeHead(201);
            }
            response.end();
        });
    });

    server.maxConnections = 128;
    server.maxRequestsPerSocket = 128;
    server.setTimeout(10_000, (socket) => socket.destroy());
    server.on('checkContinue', (_request, response) => reject(response, 417));
    server.on('checkExpectation', (_request, response) => reject(response, 417));
    const cleanup = setInterval(() => pruneExpired(now()), ttlMs);
    cleanup.unref();
    server.once('close', () => clearInterval(cleanup));
    return server;
}

function reject(response, status) {
    response.writeHead(status, {
        'Cache-Control': 'no-store',
        'Content-Length': '0',
        Connection: 'close',
    });
    response.end();
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
    const port = Number(process.env.HOLLYCAST_ROOMS_PORT ?? 19718);
    if (!Number.isInteger(port) || port < 1 || port > 65_535)
        throw new Error('HOLLYCAST_ROOMS_PORT must be an integer from 1 to 65535');
    createRoomServer().listen(port, host, () => {
        console.log(`HollyCast rooms listening on ${host}:${port}`);
    });
}
