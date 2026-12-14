// Portions Copyright 2026 The Hollycast Authors
// Run with node tests/remoteplay/fishing_rod_test.mjs.
import assert from 'node:assert/strict';
import {pageScripts} from './embedded_page.mjs';
import vm from 'node:vm';

const script = pageScripts('fishing_rod_page', true).join('\n');

function target(properties = {}) {
  const events = new Map();
  return {
    dataset: {}, style:{setProperty() {}}, value: '', disabled: false,
    focus() {},
    replaceChildren(...children) { this.children = children; },
    appendChild(child) { this.children.push(child); },
    addEventListener(type, handler) {
      if (!events.has(type)) events.set(type, new Set());
      events.get(type).add(handler);
    },
    removeEventListener(type, handler) { events.get(type)?.delete(handler); },
    async fire(type, event = {}) {
      await Promise.all([...events.get(type) ?? []].map(handler => handler(event)));
    },
    ...properties
  };
}

function browser({secure = true, permission = 'granted', android = false, angle = 0, storage = new Map()} = {}) {
  let now = 0;
  let timer, login, changedUrl, permissions = 0;
  const sockets = [];
  const vibrations = [];
  const elements = new Map([
    ['controls', target({disabled:true})],
    ['swing-dialog', target({open:false, showModal() { this.open = true; }, close() { this.open = false; }})],
    ['reel', target({getBoundingClientRect:() => ({left:0, top:0, width:200, height:200}),
      setPointerCapture() {}})],
    ['reel-hold', target({setPointerCapture() {}})],
    ['up', target({dataset:{key:'UP'}, setPointerCapture() {}})]
  ]);
  const getElementById = id => {
    if (!elements.has(id)) elements.set(id, target());
    return elements.get(id);
  };
  const document = target({getElementById, createElement:() => target(), querySelectorAll:() => [elements.get('up'), elements.get('reel-hold')],
    hidden:false, hasFocus:() => true});
  const window = target({
    localStorage:{getItem:key => storage.get(key) ?? null, setItem:(key, value) => storage.set(key, value)},
    isSecureContext:secure, DeviceMotionEvent:android ? {} : {async requestPermission() { ++permissions; return permission; }}
  });
  class WebSocket {
    static OPEN = 1;
    constructor(url) {
      this.url = url;
      this.readyState = WebSocket.OPEN;
      this.sent = [];
      this.bufferedAmount = 0;
      Object.assign(this, target());
      sockets.push(this);
    }
    send(message) { this.sent.push(JSON.parse(message)); }
    close() { this.readyState = 3; return this.fire('close'); }
  }
  const context = vm.createContext({
    document, window, AbortController, WebSocket, URLSearchParams, screen:{orientation:{angle}},
    navigator:{vibrate:duration => vibrations.push(duration)},
    location:{protocol:secure ? 'https:' : 'http:', host:'hollycast.test',
      pathname:'/rod', search:'?player=2', hash:'#pin=012345'},
    history:{replaceState(_state, _title, path) { changedUrl = path; }},
    async fetch(path, options) {
      login = {path, body:JSON.parse(options.body)};
      return {ok:true, async json() { return {player:2}; }};
    },
    performance:{now:() => now}, setTimeout() {}, clearTimeout() {},
    setInterval(callback) { timer = callback; return 1; },
    clearInterval() { timer = undefined; }
  });
  vm.runInContext(script, context);
  return {
    async finishPairing() {
      // Let login and response.json() settle across the two VM contexts.
      await new Promise(setImmediate);
      await sockets[0].fire('open');
      return sockets[0];
    },
    get login() { return login; }, get changedUrl() { return changedUrl; },
    get permissions() { return permissions; }, get timer() { return timer; },
    getElementById, window, document, vibrations,
    tick(ms) { now += ms; timer(); }
  };
}

const profileStorage = new Map();
const profilePhone = browser({storage:profileStorage});
const profileControl = profilePhone.getElementById;
await profileControl('dead-threshold').fire('input', {target:{value:'25'}});
await profileControl('sensitivity').fire('input', {target:{value:'145'}});
profileControl('profile-name').value = 'Lake';
await profileControl('profile-save').fire('click');
await profileControl('dead-threshold').fire('input', {target:{value:'30'}});
assert.deepEqual(JSON.parse(profileStorage.get('hollycast.rod.profiles')), [
  {name:'Lake', settings:{thresholds:[25,45,75], steering:[145,20]}}
], 'Adjusting live settings cannot mutate a saved profile');

const profileReload = browser({storage:profileStorage}).getElementById;
assert.deepEqual(profileReload('profile-list').children.map(option => option.value), ['', 'Lake']);
profileReload('profile-list').value = 'Lake';
await profileReload('profile-list').fire('change');
await profileReload('profile-load').fire('click');
assert.equal(profileReload('dead-threshold').value, 25);
assert.equal(profileReload('sensitivity').value, 145);
assert.deepEqual(JSON.parse(profileStorage.get('hollycast.rod.steering')), [145,20]);
profileReload('profile-name').value = 'Lake';
await profileReload('sensitivity').fire('input', {target:{value:'120'}});
await profileReload('profile-save').fire('click');
assert.deepEqual(JSON.parse(profileStorage.get('hollycast.rod.profiles')), [
  {name:'Lake', settings:{thresholds:[25,45,75], steering:[120,20]}}
]);
await profileReload('profile-remove').fire('click');
assert.deepEqual(JSON.parse(profileStorage.get('hollycast.rod.profiles')), []);
assert.equal(profileReload('profile-load').disabled, true);

const phone = browser();
const socket = await phone.finishPairing();
const messages = type => socket.sent.filter(message => message.t === type);
const rod = () => messages('rod').at(-1);
assert.deepEqual(phone.login, {path:'/api/login', body:{pin:'012345', player:2}});
assert.equal(phone.changedUrl, '/rod?player=2');
assert.equal(socket.url, 'wss://hollycast.test/ws');
assert.equal(phone.permissions, 0);
await phone.getElementById('motion').fire('click');
assert.equal(phone.permissions, 1);
assert.equal(phone.getElementById('center').hidden, false);
assert.match(phone.getElementById('motion-status').textContent, /screen facing you/);
const calibration = async bias => {
  for (let count = 0; count < 3; ++count) {
    phone.tick(80);
    await phone.window.fire('devicemotion', {acceleration:{x:bias,y:0,z:0}});
  }
};
await calibration(2);
await phone.window.fire('devicemotion', {acceleration:{x:0, y:0, z:null}, accelerationIncludingGravity:{x:0,y:0,z:16}});
phone.tick(34);
assert.equal(rod().z, 0);
await phone.window.fire('devicemotion', {acceleration:{x:10, y:4, z:-16}});
phone.tick(34);
assert.deepEqual(rod(), {t:'rod', x:0.5, y:0, z:0, reel:0});
phone.tick(120);
assert.deepEqual(rod(), {t:'rod', x:0, y:0, z:0, reel:0});
await phone.getElementById('center').fire('click');
await calibration(4);
await phone.window.fire('devicemotion', {acceleration:{x:4,y:0,z:0}});
phone.tick(34);
assert.equal(rod().x, 0);
await phone.getElementById('cast').fire('click');
assert.deepEqual(messages('cast'), [{t:'cast', power:0.75}]);
phone.tick(550);
assert.deepEqual(rod(), {t:'rod', x:0, y:0, z:0, reel:0});
await phone.getElementById('hook').fire('click');
assert.equal(rod().y, -1);
assert.equal(rod().z, -1);
phone.tick(120);
assert.equal(rod().z, 0);

const ring = phone.getElementById('reel');
const pointer = (clientX, clientY) => ({button:0, pointerId:9, clientX, clientY});
await ring.fire('pointerdown', pointer(3, 95));
phone.tick(25);
await ring.fire('pointermove', pointer(3, 105));
phone.tick(34);
assert.ok(rod().reel > 0.2 && rod().reel < 0.5, 'Reel speed follows a short arc across the angle seam');
await ring.fire('pointercancel', pointer(3, 105));
assert.equal(rod().reel, 0);
await phone.getElementById('up').fire('pointerdown', pointer(0, 0));
assert.deepEqual(messages('stick').at(-1), {t:'stick', x:0, y:-1});
await socket.fire('message', {data:'{"t":"rumble","duration":250}'});
assert.equal(phone.vibrations.at(-1), 250);
assert.equal(phone.getElementById('bite').textContent, 'Rod vibrating');
await phone.window.fire('blur');
assert.equal(phone.vibrations.at(-1), 0);
assert.equal(socket.sent.at(-1).t, 'release');
phone.tick(1000);
assert.deepEqual(rod(), {t:'rod', x:0, y:0, z:0, reel:0});
assert.equal(socket.sent.at(-1).t, 'rod');
await socket.close();
assert.equal(phone.timer, undefined);
assert.equal(phone.getElementById('controls').disabled, true);
assert.match(phone.getElementById('status').textContent, /Reconnecting/);

const touch = browser();
const touchSocket = await touch.finishPairing();
touch.getElementById('cast-power').value = 'long';
await touch.getElementById('cast').fire('click');
assert.deepEqual(touchSocket.sent.at(-1), {t:'cast', power:1});
assert.equal(touch.getElementById('cast-feedback').textContent, 'Long cast');
await touch.getElementById('reel-hold').fire('pointerdown', pointer(0, 0));
assert.equal(touchSocket.sent.at(-1).reel, 0.65);
touch.document.hidden = true;
await touch.document.fire('visibilitychange');
assert.equal(touchSocket.sent.at(-1).t, 'release');
await touch.getElementById('cast').fire('click');
touch.tick(120);
assert.deepEqual(touchSocket.sent.at(-1), {t:'rod', x:0, y:0, z:0, reel:0});
touch.document.hidden = false;
await touch.document.fire('visibilitychange');
const beforeCongestion = touchSocket.sent.length;
touchSocket.bufferedAmount = 32;
touch.tick(110);
touch.tick(110);
assert.equal(touchSocket.sent.length, beforeCongestion, 'Congestion skips queued analog samples');
touchSocket.bufferedAmount = 0;
touch.tick(34);
assert.equal(touchSocket.sent.length, beforeCongestion + 1, 'Latest state retries when the queue drains');
touchSocket.bufferedAmount = 32;
touch.tick(34);
touch.tick(250);
assert.equal(touchSocket.readyState, 3);
assert.match(touch.getElementById('status').textContent, /Reconnecting/);

const noSensor = browser();
await noSensor.finishPairing();
await noSensor.getElementById('motion').fire('click');
noSensor.tick(3001);
assert.match(noSensor.getElementById('motion-status').textContent, /No usable motion data/);

for (const options of [{secure:false}, {permission:'denied'}]) {
  const fallback = browser(options);
  const connection = await fallback.finishPairing();
  if (options.secure === false) {
    assert.equal(fallback.getElementById('motion').hidden, true);
    assert.match(fallback.getElementById('motion-status').textContent, /Motion via Cloudflare/);
  } else {
    await fallback.getElementById('motion').fire('click');
    assert.match(fallback.getElementById('motion-status').textContent, /Allow motion sensors/);
  }
  await fallback.getElementById('hook').fire('click');
  assert.equal(connection.sent.at(-1).z, -1);
}

const partial = browser();
const partialSocket = await partial.finishPairing();
await partial.getElementById('motion').fire('click');
for (let i = 0; i < 3; ++i) {
  partial.tick(80);
  await partial.window.fire('devicemotion', {rotationRate:{alpha:90, beta:0}});
}
assert.match(partial.getElementById('motion-status').textContent, /Keep still/);
for (let i = 0; i < 3; ++i) {
  partial.tick(80);
  await partial.window.fire('devicemotion', {rotationRate:{alpha:15, beta:0}});
}
assert.match(partial.getElementById('motion-status').textContent, /Motion ready.*arrows to steer/);
partial.tick(2100);
assert.match(partial.getElementById('motion-status').textContent, /No usable motion data/);
assert.deepEqual(partialSocket.sent.at(-1), {t:'rod', x:0, y:0, z:0, reel:0});

for (const angle of [0, 90, 180, 270]) {
  const storage = new Map();
  const chrome = browser({android:true, angle, storage});
  const connection = await chrome.finishPairing();
  await chrome.getElementById('motion').fire('click');
  assert.equal(chrome.permissions, 0);
  const still = {acceleration:{x:0, y:0, z:0}};
  for (let i = 0; i < 3; ++i) {
    chrome.tick(60);
    await chrome.window.fire('devicemotion', still);
  }
  assert.match(chrome.getElementById('motion-status').textContent, /Motion ready/);
  const radians = angle * Math.PI / 180;
  const flick = (speed, sample = still) => chrome.window.fire('devicemotion', {...sample,
    rotationRate:{alpha:-speed * Math.cos(radians), beta:-speed * Math.sin(radians), gamma:0}});
  const casts = () => connection.sent.filter(message => message.t === 'cast');
  // Even large fore/aft acceleration during a windup must not reach Maple.
  const windup = {acceleration:{x:-16 * Math.sin(radians), y:16 * Math.cos(radians), z:-16}};
  for (const speed of [-130, 130]) {
    await flick(speed, windup);
    chrome.tick(34);
    assert.deepEqual(connection.sent.at(-1), {t:'rod', x:0, y:0, z:0, reel:0});
  }
  assert.equal(casts().length, 0);
  await flick(2100);
  chrome.tick(16);
  await flick(0);
  assert.equal(casts().length, 0, 'A single gyroscope spike must not cast');

  async function sweep(peak, interval, duration = 128) {
    chrome.tick(600);
    const first = connection.sent.length;
    await flick(-350, windup);
    chrome.tick(32);
    for (let t = 0; t <= duration; t += interval) {
      await flick(peak * Math.sin(Math.PI * t / duration));
      chrome.tick(interval);
    }
    const sent = connection.sent.slice(first);
    assert.ok(sent.filter(m => m.t === 'rod').every(m => m.y === 0 && m.z === 0),
      'The pullback must not send a hook ahead of the cast');
    const gestures = sent.filter(m => m.t === 'cast');
    assert.ok(gestures.length <= 1);
    return gestures[0]?.power;
  }
  for (const interval of [8, 16, 32]) {
    assert.equal(await sweep(300, interval), undefined, 'A small forward motion stays in the dead zone');
    assert.equal(await sweep(430, interval), 0.4);
    assert.equal(await sweep(760, interval), 0.75);
    assert.equal(await sweep(1900, interval), 1);
  }
  assert.equal(await sweep(760, 16, 64), 0.4, 'A smaller arc at the same peak is a shorter cast');

  if (angle === 0) {
    const byId = chrome.getElementById;
    assert.equal(byId('swing-settings').hidden, false);
    await byId('swing-settings').fire('click');
    const beforePractice = connection.sent.length;
    assert.equal(byId('dead-output').textContent, '20%');
    assert.equal(await sweep(300, 16), undefined);
    assert.match(byId('swing-result').textContent, /[0-9.]+% · Below cast threshold/);
    assert.equal(await sweep(430, 16), undefined);
    assert.match(byId('swing-result').textContent, /[0-9.]+% · Short cast/);
    assert.ok(byId('swing-meter').value > 20);
    await byId('sensitivity').fire('input', {target:{value:'150'}});
    await byId('sensitivity').fire('change');
    assert.equal(byId('sensitivity-output').textContent, '150%');
    await byId('dead-threshold').fire('input', {target:{value:'40'}});
    assert.match(byId('swing-result').textContent, /Below cast threshold/);
    await byId('dead-threshold').fire('input', {target:{value:'20'}});
    await byId('medium-threshold').fire('input', {target:{value:'25'}});
    assert.match(byId('swing-result').textContent, /Medium cast/);
    const sliderState = name => {
      const {min, max, value} = byId(name + '-threshold');
      return {min, max, value};
    };
    const deadBefore = sliderState('dead');
    const longBefore = sliderState('long');
    await byId('medium-threshold').fire('input', {target:{value:'0'}});
    assert.equal(byId('medium-output').textContent, '21%');
    await byId('medium-threshold').fire('input', {target:{value:'100'}});
    assert.equal(byId('medium-output').textContent, '74%');
    assert.deepEqual(sliderState('dead'), deadBefore);
    assert.deepEqual(sliderState('long'), longBefore);
    await byId('medium-threshold').fire('input', {target:{value:'25'}});
    assert.ok(connection.sent.slice(beforePractice).every(message =>
      message.t === 'rod' && [message.x, message.y, message.z, message.reel].every(value => value === 0)));
    chrome.tick(34);
    await flick(760);
    chrome.tick(16);
    await flick(760);
    const beforeClose = casts().length;
    await byId('swing-done').fire('click');
    chrome.tick(16);
    await flick(760);
    chrome.tick(16);
    await flick(0);
    assert.equal(casts().length, beforeClose, 'Closing mid-swing must not send a cast');
    assert.equal(await sweep(430, 16), 0.75, 'The practice thresholds apply to the next live cast');

    const reopened = browser({android:true, storage});
    await reopened.finishPairing();
    await reopened.getElementById('motion').fire('click');
    await reopened.getElementById('swing-settings').fire('click');
    assert.equal(reopened.getElementById('medium-output').textContent, '25%');
    assert.equal(reopened.getElementById('sensitivity-output').textContent, '150%');
    await byId('swing-settings').fire('click');
    await byId('swing-defaults').fire('click');
    assert.equal(byId('medium-output').textContent, '45%');
    assert.equal(byId('sensitivity-output').textContent, '100%');
    await byId('swing-done').fire('click');
  }

  chrome.tick(600);
  const beforeWindup = connection.sent.length;
  for (let i = 0; i < 12; ++i) {
    await flick(-320, {acceleration:{x:16, y:16, z:-16}});
    chrome.tick(34);
  }
  await flick(0);
  chrome.tick(400);
  const windupPackets = connection.sent.slice(beforeWindup);
  assert.ok(windupPackets.length > 0);
  for (const packet of windupPackets)
    assert.deepEqual(packet, {t:'rod', x:0, y:0, z:0, reel:0}, 'Winding up and pausing stays quiet');

  chrome.tick(600);
  const count = casts().length;
  for (let i = 0; i < 70; ++i) {
    await flick(700);
    chrome.tick(16);
  }
  assert.equal(casts().length, count + 1, 'A sustained stroke must not retrigger');
  await flick(0);
  chrome.tick(600);
  await flick(500);
  chrome.tick(16);
  await flick(700);
  await chrome.window.fire('blur');
  chrome.tick(16);
  await flick(0);
  assert.equal(casts().length, count + 1, 'Losing focus discards the unfinished stroke');
}

console.log('PASS: fishing rod pairing, permission, touch, reel, gesture strength, orientation, sample timing and release');

// Exercise the same ordered handoff as a real input-only peer. Neither a
// delayed fence response nor a closed channel may replay a cast.
const directPhone = browser();
const link = await directPhone.finishPairing();
let peer;
directPhone.window.RTCPeerConnection = class {
  constructor(options) { assert.equal(options.iceServers.length, 0); peer = this; }
  close() { this.closed = true; }
};
const received = t => link.fire('message', {data:JSON.stringify({t})});
await received('rtc-ready');
const channel = {label:'input', readyState:'open', sent:[], send(text) { this.sent.push(JSON.parse(text)); }};
peer.ondatachannel({channel});
assert.equal(link.sent.at(-1).t, 'rod-route-fence');
await directPhone.getElementById('cast').fire('click');
assert.equal(channel.sent.length, 0);
await received('rod-route-ready');
await received('rod-route-ready');
assert.equal(channel.sent.filter(m => m.t === 'cast').length, 1);
directPhone.tick(140);
assert.equal(channel.sent.at(-1).t, 'rod');
await received('phone-neutral');
assert.equal(peer.closed, true);
assert.deepEqual(link.sent.slice(-2), [{t:'phone-resume'}, {t:'release'}]);
const sentDirect = channel.sent.length;
channel.onclose();
await received('rod-route-ready');
directPhone.tick(110);
assert.equal(channel.sent.length, sentDirect);
assert.equal(link.sent.at(-1).t, 'rod');
await directPhone.getElementById('disconnect').fire('click');
assert.doesNotMatch(directPhone.getElementById('status').textContent, /Reconnecting/);
