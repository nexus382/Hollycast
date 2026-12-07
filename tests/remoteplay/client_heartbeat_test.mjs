// Portions Copyright 2026 The Hollycast Authors
// Run with node tests/remoteplay/client_heartbeat_test.mjs.
// Exercise the actual served client with deterministic browser/timer substitutes.
import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';

const source = fs.readFileSync(new URL('../../core/ui/remoteplay/remote_play_page.h', import.meta.url), 'utf8');
const script = source.split('<script>')[1].split('</script>')[0];
const timers = new Map();
let timerId = 0;
const elements = new Map();
const element = key => {
  if (!elements.has(key)) elements.set(key, {
    style: {}, classList: { add() {}, remove() {} }, addEventListener() {},
    removeAttribute(name) { delete this[name]; }, setAttribute() {}, pause() {}, play() { return Promise.resolve(); }
  });
  return elements.get(key);
};
const sockets = [];
class WebSocket {
  static OPEN = 1;
  constructor() { this.readyState = 1; this.sent = []; sockets.push(this); }
  send(message) { this.sent.push(JSON.parse(message)); }
}
class RTCPeerConnection {
  close() {}
}
class MediaStream {
  tracks = [];
  addTrack(track) { this.tracks.push(track); }
  getAudioTracks() { return this.tracks.filter(track => track.kind === 'audio'); }
}
const context = vm.createContext({
  document: { querySelector: element, querySelectorAll: () => [], addEventListener() {} },
  window: { RTCPeerConnection, addEventListener() {} }, navigator: {}, location: { protocol: 'https:', host: 'remote.test' },
  WebSocket, RTCPeerConnection, MediaStream, Date, console, requestAnimationFrame() {},
  setTimeout: (callback, delay) => { timers.set(++timerId, { callback, delay, repeat: false }); return timerId; },
  setInterval: callback => { timers.set(++timerId, { callback, repeat: true }); return timerId; },
  clearTimeout: id => timers.delete(id), clearInterval: id => timers.delete(id),
});
vm.runInContext(script, context);
vm.runInContext('connectWs(); ws.onopen(); inputChannel = { readyState: "open", sent: [], send(message) { this.sent.push(JSON.parse(message)); } };', context);
// Transition from the initial tunnel ping to direct WebRTC latency probes.
sockets[0].onmessage({ data: '{"t":"pong"}' });
sockets[0].sent.length = 0;
for (const [id, { callback, repeat }] of [...timers]) {
  if (!repeat) timers.delete(id);
  callback();
}
assert.ok(vm.runInContext('inputChannel.sent.some(message => message.t === "ping")', context),
  'Latency probes must follow the direct controller connection');
assert.ok(sockets[0].sent.length > 0,
  'The tunnel signaling socket needs traffic while controller input uses WebRTC');
sockets[0].onclose();
assert.equal(timers.size, 0, 'Disconnect must cancel timers before another login');

function fireTimeout(delay) {
  const entry = [...timers].find(([, timer]) => timer.delay === delay);
  assert.ok(entry, `Expected an active ${delay} ms video timeout`);
  timers.delete(entry[0]);
  entry[1].callback();
}

vm.runInContext('startGame()', context);
const socket = sockets.at(-1);
const message = data => socket.onmessage({ currentTarget: socket, data: JSON.stringify(data) });
message({ t: 'rtc-ready' });
fireTimeout(3000);
assert.match(element('#stream').src, /^\/stream\.mjpg/, 'A ready notice without an offer must fall back');
vm.runInContext('send({t:"btn", k:"A", p:1})', context);
assert.equal(socket.sent.at(-1).t, 'btn', 'Fallback must keep the WebSocket controller usable');

// A delayed offer can still succeed after the guest starts watching MJPEG.
const peer = vm.runInContext('rtcPc', context);
let finishDescription;
peer.setRemoteDescription = () => new Promise(resolve => { finishDescription = resolve; });
peer.createAnswer = async () => ({ type: 'answer', sdp: 'local answer' });
peer.setLocalDescription = async answer => { peer.localDescription = answer; };
message({ t: 'rtc', kind: 'offer', sdp: 'late offer' });
await Promise.resolve();
fireTimeout(8000);
finishDescription();
await vm.runInContext('rtcSignaling', context);
assert.equal(socket.sent.at(-1).kind, 'answer');
peer.ontrack({ track: { kind: 'audio' } });
assert.equal(element('#sound').hidden, true, 'Late audio must stay hidden while MJPEG is active');
peer.ontrack({ track: { kind: 'video' } });
const video = element('#rtcVideo');
video.videoWidth = 640;
video.onloadeddata();
assert.equal(element('#stream').src, undefined, 'The first RTC frame must release the fallback stream');
assert.equal(video.style.display, '');
assert.equal(element('#sound').hidden, false, 'The audio control returns with the RTC video');
socket.onclose();
assert.equal(timers.size, 0);
console.log('PASS: direct input probes, tunnel heartbeat, MJPEG fallback, late offer and disconnect cleanup');
