// Portions Copyright 2026 The Hollycast Authors
import assert from 'node:assert/strict';
import vm from 'node:vm';
import {pageScripts} from './embedded_page.mjs';

const [source] = pageScripts('fishing_rod_page', true);
const timers = new Map(), logins = [];
let sequence = 0, response = 200, joins = 0;
const status = {};
const phonePairing = vm.runInNewContext(source + '\nphonePairing', {
  AbortController, document:{addEventListener() {}}, navigator:{},
  setTimeout(callback, delay) { timers.set(++sequence, {callback, delay}); return sequence; },
  clearTimeout(id) { timers.delete(id); },
  async fetch(url, options) {
    logins.push(JSON.parse(options.body));
    return {status:response, ok:response === 200, async json() { return {player:2}; }};
  }
});
const pairing = phonePairing(status, (result, opened) => {
  assert.ok(opened());
  joins++;
}, () => {});
async function runRetry() {
  assert.equal(timers.size, 1);
  const [[id, timer]] = timers;
  timers.delete(id);
  timer.callback();
  await new Promise(setImmediate);
}
await pairing.connect({pin:'012345'});
assert.equal(joins, 1);
for (let i = 0; i < 100; i++) {
  pairing.lost('Dropped');
  await runRetry();
  assert.deepEqual(logins.at(-1), {pin:'012345', player:2});
  assert.equal(timers.size, 0);
}
assert.equal(joins, 101);
pairing.lost('Dropped');
response = 409;
for (let i = 0; i < 3; ++i) await runRetry();
assert.ok([...timers.values()][0].delay > 10000, 'Allow a pending login to expire');
await runRetry();
assert.equal(timers.size, 0);
response = 200;
await pairing.connect({pin:'123456', player:2});
pairing.lost('Dropped');
response = 403;
await runRetry();
assert.equal(timers.size, 0, 'Rejected PIN must stop retries');
pairing.cancel();
pairing.lost('Disconnected');
assert.equal(timers.size, 0);
console.log('PASS: bounded phone reconnection, port retention and cancellation');
