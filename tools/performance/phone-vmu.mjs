// Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
import assert from 'node:assert/strict';
import {webcrypto} from 'node:crypto';
import {readFileSync} from 'node:fs';
import vm from 'node:vm';
import {engine, inputProgram} from '../../tests/phone_vmu/mini_game.mjs';

const source = readFileSync(process.argv[2] || new URL('../../core/network/phone_vmu_sync.h', import.meta.url), 'utf8');
const script = [...source.matchAll(/R"VMUSYNC\(([\s\S]*?)\)VMUSYNC"/g)].map(match => match[1]).join('');
const count = 100;
let bytes = 0, uploads = 0, writes = 0, storageBytes = 0, record;
let card, previous;
const storage = {
 setItem(key, value) {
  ++writes;
  storageBytes += Buffer.byteLength(value);
  record = value;
 },
 getItem() { return record; }
};
// Synchronous acknowledgements isolate the checkpoint code from device and network latency.
async function fetch(path, {headers, body}) {
 if (path === 'sync/0') {
  if (headers['X-VMU-Base']) {
   assert.equal(headers['X-VMU-Base'], previous);
   assert.equal(body[0], 1);
   for (let i=1; i<body.length;) {
    const start = body[i] | (body[i+1]<<8) | (body[i+2]<<16);
    const size = body[i+3]+1;
    i += 4;
    card.set(body.subarray(i, i+size), start);
    i += size;
   }
  } else card = new Uint8Array(body);
  previous = headers['X-VMU-Operation'];
  ++uploads;
  bytes += body.length;
 }
 return {ok:true, status:200, headers:{get: key => key === 'X-VMU-Delta' ? '1' : null}};
}
const context = vm.createContext({Uint8Array, crypto:webcrypto, btoa, atob, AbortController, setTimeout, clearTimeout, fetch});
const {core} = engine(context);
core.load(inputProgram(), 'INPUT.VMS');
core.reset(core.dateNow());
const Sync = vm.runInContext(script + '\nPhoneVmuSync', context);
const sync = new Sync(core, message => {
 if (!message.startsWith('Progress sync') && !message.startsWith('Progress saved')) throw new Error(message);
}, storage, 'progress');
await sync.checkout('0','"1"',Sync.token());
for (let i=0; i<6; i++) {
 core.key(4, i%2 === 1);
 core.run(3);
 assert.ok(await sync.checkpoint());
}
assert.deepEqual(card, new Uint8Array(core.flash));
for (const changed of [true, false]) {
 bytes = uploads = writes = storageBytes = 0;
 let wall = 0, cpu = 0;
 for (let i=0; i<count; i++) {
  if (changed) core.key(4, i%2 === 1);
  core.run(3);
  const usage = process.cpuUsage(), start = performance.now();
  const ok = await sync.checkpoint();
  wall += performance.now() - start;
  const cost = process.cpuUsage(usage);
  cpu += cost.user + cost.system;
  assert.ok(ok);
  assert.deepEqual(card, new Uint8Array(core.flash));
 }
 assert.equal(uploads, changed ? count : 0);
 const reload = new Sync(core, () => {}, storage, 'progress');
 assert.deepEqual(reload.restore(), card);
 console.log(JSON.stringify({changed,count,uploads,bodyBytes:bytes,writes,storageBytes,recordBytes:Buffer.byteLength(record),wallMs:wall,cpuMs:cpu/1000}));
}
