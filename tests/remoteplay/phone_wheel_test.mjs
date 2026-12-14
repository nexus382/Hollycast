// Portions Copyright 2026 The Hollycast Authors
import assert from 'node:assert/strict';
import {pageScripts} from './embedded_page.mjs';
import vm from 'node:vm';

const scripts = pageScripts('remote_play_page', true);

function element(dataset = {}) {
  const handlers = new Map();
  const classes = new Set();
  const attributes = new Set();
  return {
    dataset, value:'', open:false, offsetWidth:56, offsetHeight:56,
    focus() {},
    replaceChildren(...children) { this.children = children; },
    appendChild(child) { this.children.push(child); },
    style:{
      setProperty(name, value) { this[name] = value; },
      removeProperty(name) { delete this[name]; }
    },
    classList:{
      add:name => classes.add(name), remove:name => classes.delete(name),
      contains:name => classes.has(name),
      toggle(name, active) { if (active) classes.add(name); else classes.delete(name); }
    },
    addEventListener(type, handler) {
      if (!handlers.has(type)) handlers.set(type, new Set());
      handlers.get(type).add(handler);
    },
    removeEventListener(type, handler) { handlers.get(type)?.delete(handler); },
    async fire(type, event = {}) {
      for (const handler of handlers.get(type) ?? []) await handler(event);
    },
    setPointerCapture() {},
    toggleAttribute(name, active) { if (active) attributes.add(name); else attributes.delete(name); },
    hasAttribute:name => attributes.has(name),
    setAttribute() {}, removeAttribute() {}, pause() {},
    showModal() { this.open = true; },
    close() { this.open = false; },
    getBoundingClientRect:() => ({left:0, top:0, width:800, height:400})
  };
}

async function browser(storage, {permission = "granted"} = {}) {
  const elements = new Map();
  const get = id => {
    if (!elements.has(id)) elements.set(id, element());
    return elements.get(id);
  };
  const face = ['A','B','X','Y'].map(btn => element({btn}));
  get('#wheelToolbar').getBoundingClientRect = () => ({bottom:84});
  const start = element({btn:'START'});
  const triggers = ['LT','RT'].map(trig => element({trig}));
  const allButtons = [...face, start];
  for (const button of allButtons) button.getAttribute = () => button.dataset.btn;
  const sent = [], direct = [];
  const timers = new Map(), timeouts = new Map();
  let now = 1000, timerSequence = 0, socket, peer, login, cleanedUrl;
  const orientation = element();
  class RTCPeerConnection {
    constructor() { peer = this; }
    close() {}
  }
  class WebSocket {
    static OPEN = 1;
    constructor(url) { socket = this; this.url = url; this.readyState = 1; this.bufferedAmount = 0; }
    send(message) { sent.push(JSON.parse(message)); }
    close() { this.readyState = 3; this.onclose?.(); }
  }
  const window = Object.assign(element(), {
    isSecureContext:true, screen:{orientation}, RTCPeerConnection,
    localStorage:{getItem:key => storage.get(key) ?? null, setItem:(key,value) => storage.set(key,value)},
    DeviceMotionEvent:{async requestPermission() { return permission; }}
  });
  for (const button of triggers) button.getAttribute = () => button.dataset.trig;
  const document = Object.assign(element(), {
    documentElement:element(), hidden:false, hasFocus:() => true,
    querySelector:get, createElement:() => element(),
    querySelectorAll:selector => selector === '[data-wheel-face]' ? face : selector === '[data-btn]' ? allButtons : selector === '[data-trig]' ? triggers : selector === '[data-btn], [data-trig]' ? [...allButtons, ...triggers] : []
  });
  const sandbox = vm.createContext({
    window, document, AbortController, WebSocket, RTCPeerConnection, URLSearchParams, MediaStream:class {}, Event:class {preventDefault() {}},
    location:{pathname:'/wheel', search:'?player=1', hash:'#pin=012345', protocol:'https:', host:'wheel.test'},
    history:{replaceState(_state, _title, url) { cleanedUrl = url; }},
    navigator:{}, innerWidth:800, innerHeight:400, performance:{now:() => now},
    async fetch(path, options) {
      login = {path, data:JSON.parse(options.body)};
      return {ok:true, async json() { return {player:1}; }};
    },
    localStorage:window.localStorage,
    setInterval(callback, period) { const id = ++timerSequence; timers.set(id, {callback, period}); return id; },
    clearInterval:id => timers.delete(id),
    setTimeout(callback, period) { const id = ++timerSequence; timeouts.set(id, {callback, period}); return id; },
    clearTimeout:id => timeouts.delete(id)
  });
  for (const script of scripts) vm.runInContext(script, sandbox);
  await new Promise(setImmediate);
  assert.deepEqual(login, {path:'/api/login', data:{pin:'012345', player:1}});
  assert.equal(cleanedUrl, '/wheel?player=1');
  assert.equal(socket.url, 'wss://wheel.test/ws');
  socket.onopen();
  return {get, sent, direct, face, triggers, start, window, timers, timeouts, socket, document, orientation,
    beginDirect() {
      socket.onmessage({data:'{"t":"rtc-ready"}'});
      const channel = {
        label:"input", readyState:"open", bufferedAmount:0,
        send(message) { direct.push(JSON.parse(message)); }
      };
      peer.ondatachannel({channel});
      channel.onopen();
      return channel;
    },
    runInterval(period) {
      for (const timer of [...timers.values()]) if (timer.period === period) timer.callback();
    },
    runTimeout(period) {
      const timer = [...timeouts].find(([, timer]) => timer.period === period);
      assert.ok(timer, `Missing ${period} ms timeout`);
      timeouts.delete(timer[0]);
      timer[1].callback();
    },
    motion(degrees) {
      now += 100;
      const radians = degrees * Math.PI / 180;
      return window.fire('devicemotion', {accelerationIncludingGravity:{x:9.8*Math.sin(radians), y:-9.8*Math.cos(radians)}});
    },
    advance(ms) { now += ms; }
  };
}

const storage = new Map();
const wheel = await browser(storage);
const get = id => wheel.get('#' + id);
const pointer = (pointerId, clientX, clientY = 200) => ({
  pointerId, clientX, clientY, button:0, preventDefault() {}, stopImmediatePropagation() {}
});
const axes = key => wheel.sent.filter(message => message.t === 'axis' && message.k === key).map(message => message.v);
const steer = () => wheel.sent.filter(message => message.t === 'stick').at(-1)?.x ?? 0;
const buttons = () => wheel.sent.filter(message => message.t === 'btn');
assert.equal(get('wheelToolbar').hidden, false);
const pedals = get('wheelPedals');
await pedals.fire('pointerdown', pointer(1,750));
await pedals.fire('pointerdown', pointer(2,30,50));
assert.deepEqual(axes('RT'), [0]);
assert.deepEqual(axes('LT'), [0]);
await pedals.fire('pointermove', pointer(1,30));
assert.deepEqual(axes('RT'), [0]);
await pedals.fire('pointermove', pointer(1,30,100));
await pedals.fire('pointermove', pointer(2,630,250));
assert.deepEqual(axes('RT'), [0,0.5]);
assert.deepEqual(axes('LT'), [0,1]);
await pedals.fire('pointermove', pointer(1,750,150));
assert.deepEqual(axes('RT'), [0,0.5,0.25]);
await pedals.fire('pointercancel', pointer(1,750,125));
await pedals.fire('lostpointercapture', pointer(2,630,350));
assert.deepEqual(axes('RT'), [0,0.5,0.25,0]);
assert.deepEqual(axes('LT'), [0,1,0]);
await wheel.triggers[1].fire('pointerdown', pointer(13,750));
await pedals.fire('pointerdown', pointer(12,750,300));
assert.equal(axes('RT').at(-1), 1, 'Touching the pedal preserves a held trigger');
await pedals.fire('pointermove', pointer(12,750,200));
assert.equal(axes('RT').at(-1), 1);
await wheel.triggers[1].fire('pointerup', pointer(13,750));
assert.equal(axes('RT').at(-1), 0.5);
await pedals.fire('pointerup', pointer(12,750,200));


await get('wheelMotion').fire('click');
await wheel.motion(90);
assert.equal(get('wheelCenter').disabled, false);
await wheel.motion(93);
assert.equal(steer(), 0);
for (let i = 0; i < 4; ++i) await wheel.motion(130);
assert.equal(steer(), 1);
for (let i = 0; i < 4; ++i) await wheel.motion(50);
assert.equal(steer(), -1);
await get('wheelCenter').fire('click');
assert.equal(steer(), 0);
await get('wheelTune').fire('click');
assert.equal(get('wheelTravel').value, 50);
await get('wheelTravel').fire('input', {target:{value:'75'}});
const beforePreview = wheel.sent.length;
await wheel.motion(70);
assert.match(get('wheelPreview').textContent, /20° right · 43% steering/);
await get('wheelLock').fire('input', {target:{value:'25'}});
assert.match(get('wheelPreview').textContent, /20° right · 75% steering/);
await pedals.fire('pointerdown', pointer(3,700));
await pedals.fire('pointermove', pointer(3,700,385));
assert.equal(wheel.sent.length, beforePreview);
await get('wheelDone').fire('click');
for (let i = 0; i < 4; ++i) await wheel.motion(75);
assert.equal(steer(), 1);
wheel.advance(400);
for (const {callback, period} of wheel.timers.values()) if (period === 100) callback();
assert.equal(steer(), 0, 'Stale motion neutralizes steering');

await get('wheelLayout').fire('click');
const beforeEdit = buttons().length;
await wheel.face[0].fire('pointerdown', pointer(7,400,200));
await wheel.face[0].fire('pointermove', pointer(7,520,160));
await wheel.face[0].fire('pointerup', pointer(7,520,160));
assert.equal(wheel.face[0].style.left, '520px');
assert.equal(wheel.face[1].style.left, undefined);
await wheel.face[1].fire('pointerdown', pointer(10,400,200));
await wheel.face[1].fire('pointermove', pointer(10,410,7));
await wheel.face[1].fire('pointerup', pointer(10,410,7));
assert.ok(Math.abs(parseFloat(wheel.face[1].style.top) - 112) < 0.001, 'Face buttons stay below the toolbar');
assert.equal(buttons().length, beforeEdit);
await get('wheelLayout').fire('click');
await wheel.face[0].fire('pointerdown', pointer(8,520,160));
await wheel.face[0].fire('lostpointercapture', pointer(8,520,160));
assert.deepEqual(buttons().slice(-2), [{t:'btn',k:'A',p:1}, {t:'btn',k:'A',p:0}]);
await wheel.start.fire('pointerdown', pointer(9,400));
await get('wheelVisibility').fire('click');
assert.equal(get('game').classList.contains('wheel-select'), true);
assert.equal(wheel.sent.at(-1).t, 'release');
await wheel.face[0].fire('pointerdown', pointer(10,520,160));
await get('wheelVisibility').fire('click');
assert.equal(get('game').classList.contains('wheel-select'), false);
assert.equal(wheel.face[0].hasAttribute('data-wheel-hidden'), true);
assert.equal(wheel.face[1].hasAttribute('data-wheel-hidden'), false);
await get('wheelTune').fire('click');
get('profile-name').value = ' City route ';
await get('profile-save').fire('click');
assert.equal(get('profile-list').value, 'City route');
const reopened = await browser(storage);
assert.equal(reopened.face[0].hasAttribute('data-wheel-hidden'), true);
await reopened.get('#wheelVisibility').fire('click');
assert.equal(reopened.get('#game').classList.contains('wheel-select'), true);
await reopened.face[0].fire('pointerdown', pointer(11,520,160));
await reopened.get('#wheelVisibility').fire('click');
assert.equal(reopened.face[0].hasAttribute('data-wheel-hidden'), false);
assert.equal(reopened.face[0].style.left, '520px');
await reopened.get('#wheelTune').fire('click');
assert.equal(reopened.get('#wheelLockValue').textContent, '25°');
await reopened.get('#wheelReset').fire('click');
await reopened.get('#wheelResetLayout').fire('click');
const profiles = reopened.get('#profile-list');
assert.deepEqual(profiles.children.map(option => option.value), ['', 'City route']);
profiles.value = 'City route';
await profiles.fire('change');
await reopened.get('#profile-load').fire('click');
assert.equal(reopened.get('#wheelLockValue').textContent, '25°');
assert.equal(reopened.get('#wheelTravel').value, 75);
assert.equal(reopened.face[0].style.left, '520px');
assert.equal(reopened.face[0].hasAttribute('data-wheel-hidden'), true);
await reopened.get('#profile-remove').fire('click');
assert.deepEqual(JSON.parse(storage.get('hollycast.wheel.profiles')), []);
assert.equal(reopened.get('#profile-load').disabled, true);
assert.equal(reopened.get('#wheelTravelValue').textContent, '75% of screen height');
const modes = await browser(new Map());
const control = id => modes.get('#' + id);
await control('wheelTune').fire('click');
await control('wheelProfile').fire('change', {target:{value:'simulation'}});
assert.equal(control('wheelLockValue').textContent, '65°');
assert.equal(control('wheelSmoothingValue').textContent, '55 ms');
await control('wheelSmoothing').fire('input', {target:{value:'0'}});
assert.equal(control('wheelProfile').value, 'custom');
await control('wheelInvert').fire('change', {target:{checked:true}});
await control('wheelPedalMode').fire('change', {target:{value:'fixed'}});
await control('wheelDone').fire('click');
await control('wheelPedals').fire('pointerdown', pointer(21, 750, 350));
assert.deepEqual(modes.sent.at(-1), {t:'axis', k:'RT', v:0.25});
await control('wheelPedals').fire('pointercancel', pointer(21, 750, 350));
assert.deepEqual(modes.sent.at(-1), {t:'axis', k:'RT', v:0});
await control('wheelMotion').fire('click');
await modes.motion(90);
await modes.motion(155);
assert.deepEqual(modes.sent.at(-1), {t:'stick', x:-1, y:0});
await modes.orientation.fire('change');
assert.equal(modes.sent.at(-1).t, 'release');
const afterRotation = modes.sent.length;
await modes.motion(10);
assert.equal(modes.sent.length, afterRotation, 'First motion after display rotation becomes the new center');

await control('wheelTune').fire('click');
await control('wheelPedalMode').fire('change', {target:{value:'digital'}});
assert.equal(control('wheelTravel').disabled, true);
await control('wheelDone').fire('click');
await control('wheelPedals').fire('pointerdown', pointer(22, 10, 380));
assert.deepEqual(modes.sent.at(-1), {t:'axis', k:'LT', v:1});
modes.document.hidden = true;
await modes.document.fire('visibilitychange');
assert.equal(modes.sent.at(-1).t, 'release');
assert.equal(control('wheelBrake').textContent, '0%');
modes.document.hidden = false;
await modes.document.fire('visibilitychange');
await control('wheelTune').fire('click');
await control('wheelReset').fire('click');
assert.equal(control('wheelSmoothingValue').textContent, '35 ms');
assert.equal(control('wheelPedalMode').value, 'drag');
assert.equal(control('wheelInvert').checked, false);

const denied = await browser(new Map(), {permission:'denied'});
await denied.get('#wheelMotion').fire('click');
assert.match(denied.get('#wheelStatus').textContent, /denied/);
await denied.get('#stick').fire('pointerdown', pointer(23, 800, 400));
assert.deepEqual(denied.sent.at(-1), {t:'stick', x:1, y:0});
await denied.get('#stick').fire('lostpointercapture', pointer(23, 800, 400));
assert.deepEqual(denied.sent.at(-1), {t:'stick', x:0, y:0});

const routing = await browser(new Map());
const routePedals = routing.get('#wheelPedals');
const channel = routing.beginDirect();
assert.equal(routing.sent.at(-1).t, 'wheel-route-fence');
await routePedals.fire('pointerdown', pointer(25, 750, 300));
await routePedals.fire('pointermove', pointer(25, 750, 250));
await routePedals.fire('pointermove', pointer(25, 750, 200));
routing.runInterval(100);
assert.deepEqual(routing.direct, [{t:'keepalive'}]);
routing.socket.onmessage({data:'{"t":"wheel-route-ready"}'});
assert.deepEqual(routing.direct.slice(1), [{t:'axis', k:'RT', v:0}, {t:'axis', k:'RT', v:0.5}, {t:'keepalive'}]);
channel.bufferedAmount = 1200;
await routePedals.fire('pointermove', pointer(25, 750, 175));
await routePedals.fire('pointermove', pointer(25, 750, 150));
assert.equal(routing.direct.at(-1).t, 'keepalive');
channel.bufferedAmount = 0;
routing.runTimeout(32);
assert.deepEqual(routing.direct.at(-1), {t:'axis', k:'RT', v:0.75});
channel.bufferedAmount = 1200;
await routePedals.fire('pointermove', pointer(25, 750, 125));
await routePedals.fire('lostpointercapture', pointer(25, 750, 125));
assert.deepEqual(routing.direct.at(-1), {t:'axis', k:'RT', v:0});
channel.bufferedAmount = 0;
routing.runTimeout(32);
assert.deepEqual(routing.direct.at(-1), {t:'axis', k:'RT', v:0}, 'Deferred pressure cannot replay after release');
channel.readyState = 'closed';
channel.onclose();
assert.deepEqual(routing.sent.slice(-2), [{t:'wheel-route-fallback'}, {t:'release'}]);
routing.runInterval(100);
assert.equal(routing.sent.at(-1).t, 'keepalive');

const stalled = await browser(new Map());
stalled.beginDirect();
await stalled.start.fire('pointerdown', pointer(26, 400));
stalled.runTimeout(250);
assert.deepEqual(stalled.sent.slice(-2), [{t:'wheel-route-fallback'}, {t:'release'}]);
stalled.socket.onmessage({data:'{"t":"wheel-route-ready"}'});
assert.equal(stalled.direct.length, 0, 'Late fence reply cannot switch the transport');
await stalled.start.fire('pointerdown', pointer(27, 400));
assert.deepEqual(stalled.sent.at(-1), {t:'btn', k:'START', p:1});

const silent = await browser(new Map());
silent.beginDirect();
silent.socket.onmessage({data:'{"t":"wheel-route-ready"}'});
silent.socket.onmessage({data:'{"t":"phone-neutral"}'});
assert.deepEqual(silent.sent.slice(-2), [{t:'phone-resume'}, {t:'release'}]);
silent.runInterval(100);
assert.equal(silent.sent.at(-1).t, 'keepalive');

console.log('PASS: wheel pairing, calibration, pedal modes, layout, input safety, and route recovery');
