/*
	Portions Copyright 2026 The Hollycast Authors

	This file is part of Flycast.

    Flycast is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    Flycast is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Flycast.  If not, see <https://www.gnu.org/licenses/>.
*/
#pragma once
// The phone web client, served by the Remote Play server at GET /.
// PIN login, WebRTC with MJPEG fallback, touch and Bluetooth gamepads.
namespace remoteplay {

inline const char *remotePlayPage()
{
	return R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1, maximum-scale=1, user-scalable=no, viewport-fit=cover">
<meta name="theme-color" content="#101214">
<title>Hollycast Remote Play</title>
<style>
  :root { --bg:#101214; --panel:#1b1e21; --line:#33383d; --text:#f2f2ef; --muted:#a7adb2; --accent:#e8562a; }
  * { box-sizing:border-box; -webkit-tap-highlight-color:transparent; }
  html, body { margin:0; padding:0; background:var(--bg); color:var(--text); height:100%; overflow:hidden;
    font-family: ui-rounded, "SF Pro Rounded", system-ui, -apple-system, "Segoe UI", sans-serif; touch-action:none; }
  button { font:inherit; color:inherit; }
  #login { min-height:100%; display:flex; align-items:center; justify-content:center; padding:24px; }
  .card { width:min(420px, 100%); background:var(--panel); border:1px solid var(--line); border-radius:18px; padding:28px 24px; }
  .card h1 { font-size:22px; margin:0 0 6px; letter-spacing:.2px; }
  .card p { color:var(--muted); font-size:14px; line-height:1.45; margin:0 0 20px; }
  label { display:block; font-size:13px; font-weight:600; margin:16px 0 8px; }
  input, select { width:100%; background:#121417; border:1px solid var(--line); border-radius:10px; color:var(--text);
    font-size:20px; padding:12px 14px; letter-spacing:4px; }
  select { letter-spacing:0; font-size:16px; }
  #connect { width:100%; margin-top:22px; background:var(--accent); border:0; border-radius:10px; padding:14px;
    font-size:16px; font-weight:700; cursor:pointer; }
  #connect:active { filter:brightness(.85); }
  #loginError { color:#ff8f70; font-size:14px; min-height:20px; margin-top:12px; }
  #game { display:none; position:fixed; inset:0; background:#000; }
  #streamWrap { position:absolute; inset:0; display:flex; align-items:center; justify-content:center; }
  #stream { max-width:100%; max-height:100%; width:100%; height:100%; object-fit:contain; }
  #hud { position:absolute; top:0; left:0; right:0; display:flex; justify-content:space-between; align-items:center;
    padding:calc(8px + env(safe-area-inset-top)) 12px 8px; font-size:13px; color:var(--muted); pointer-events:none; }
  #hud .badge { background:rgba(20,22,24,.82); border:1px solid var(--line); padding:5px 10px; border-radius:999px; }
  #hud .dot { color:#7ee787; }
  #sound { pointer-events:auto; cursor:pointer; font:inherit; color:var(--text); }
  .cluster { position:absolute; bottom:calc(14px + env(safe-area-inset-bottom)); display:flex; flex-direction:column; gap:14px; }
  #leftCluster { left:calc(12px + env(safe-area-inset-left)); align-items:flex-start; }
  #rightCluster { right:calc(12px + env(safe-area-inset-right)); align-items:flex-end; }
  .padbtn { width:58px; height:58px; border-radius:50%; border:1px solid var(--line); background:rgba(27,30,33,.78);
    font-weight:700; font-size:15px; display:flex; align-items:center; justify-content:center; user-select:none; }
  .padbtn.on { background:var(--accent); border-color:var(--accent); }
  .dpad { display:grid; grid-template-columns:repeat(3, 46px); grid-template-rows:repeat(3, 46px); }
  .dpad .padbtn { width:46px; height:46px; border-radius:12px; font-size:13px; }
  .diamond { display:grid; grid-template-columns:repeat(3, 56px); grid-template-rows:repeat(3, 56px); }
  .trigrow { display:flex; gap:10px; }
  .trig { width:64px; height:40px; border-radius:10px; font-size:13px; }
  #stick { width:124px; height:124px; border-radius:50%; border:1px solid var(--line); background:rgba(27,30,33,.6); position:relative; }
  #knob { width:54px; height:54px; border-radius:50%; background:rgba(242,242,239,.9); position:absolute; left:35px; top:35px; }
  #startBtn { position:absolute; left:50%; transform:translateX(-50%); bottom:calc(16px + env(safe-area-inset-bottom));
    width:auto; padding:0 18px; height:38px; border-radius:999px; font-size:12px; letter-spacing:1px; }
  @media (max-height:420px) { .padbtn{width:50px;height:50px} .diamond{grid-template-columns:repeat(3,50px);grid-template-rows:repeat(3,50px)} #stick{width:104px;height:104px} #knob{left:25px;top:25px} }
  #wheelToolbar[hidden], #wheelPedals[hidden] { display:none; }
  .wheel-login, .wheel-login body { touch-action:pan-y; }
  .wheel-mode #login { height:100%; overflow:auto; align-items:flex-start; }
  .wheel-mode #login .card { margin-block:auto; }
  .wheel-mode { color-scheme:dark; }
  .wheel-mode #game { background:#11171d; }
  .wheel-mode #streamWrap, .wheel-mode #hud { display:none; }
  #wheelToolbar { position:absolute; z-index:3; inset:0 0 auto; display:grid; gap:6px; padding:calc(6px + env(safe-area-inset-top)) max(10px,env(safe-area-inset-right)) 10px max(10px,env(safe-area-inset-left)); background:linear-gradient(#141b22 85%, #141b2200); pointer-events:none; }
  .wheel-heading, .wheel-actions { display:flex; flex-wrap:wrap; align-items:center; gap:6px; }
  .wheel-heading { justify-content:space-between; }
  .wheel-heading h1 { margin:0; font-size:clamp(14px,3vw,20px); font-weight:750; }
)HTML" R"HTML(  #wheelConnection { color:#bbd3e4; padding:4px 8px; border:1px solid #456075; border-radius:12px; background:#20303c; font-size:12px; }
  #wheelToolbar button, #wheelSettings button { pointer-events:auto; padding:6px 10px; min-height:40px; border:1px solid #536271; border-radius:8px; background:#263441; font-size:13px; font-weight:650; }
  #wheelToolbar #wheelMotion, #wheelSettings #wheelDone { background:#d1f0ff; color:#142333; border-color:#d1f0ff; }
  #wheelToolbar button:active, #wheelSettings button:active { filter:brightness(.8); }
  #wheelToolbar button:focus-visible, #wheelSettings :focus-visible { outline:2px solid #ffe0ad; outline-offset:2px; }
  #wheelToolbar button:disabled, #wheelSettings :disabled { opacity:.55; }
  #wheelStatus { margin:0; color:#c3d1dc; font-size:12px; line-height:1.3; }
  #wheelPedals { position:absolute; inset:0; display:grid; grid-template-columns:1fr 1fr; gap:2px; touch-action:none; }
  .pedal { --pedal:#ff9a83; position:relative; overflow:hidden; background:#1e2028; color:var(--pedal); pointer-events:none; }
  .pedal + .pedal { --pedal:#7de8cc; background:#162829; }
  .pedal::before { content:""; position:absolute; inset:var(--wheel-toolbar-bottom,100px) 0 0; background:radial-gradient(ellipse at top, color-mix(in srgb,var(--pedal) 12%,transparent), transparent 70%); }
  .pedal::after { content:""; position:absolute; width:5px; inset:calc(var(--wheel-toolbar-bottom,100px) + 10px) 8px 70px auto; background:repeating-linear-gradient(var(--pedal) 0 2px,transparent 2px 10px); opacity:.42; }
  .pedal + .pedal::after { left:8px; right:auto; }
  .pedal .fill { position:absolute; inset:0; transform:scaleY(0); transform-origin:bottom; background:linear-gradient(to top,var(--pedal),transparent); opacity:.46; }
  .pedal .reading { position:absolute; inset:var(--wheel-toolbar-bottom, 100px) 0 auto; padding-top:clamp(6px,2vh,18px); text-align:center; font-size:clamp(13px,2vw,19px); font-weight:650; font-variant-numeric:tabular-nums; }
  .pedal .reading span { display:block; color:#f2f7fa; font-size:clamp(24px,5vh,44px); line-height:1.1; }
  .wheel-mode .cluster, .wheel-mode .diamond, .wheel-mode .dpad { pointer-events:none; }
  .wheel-mode #stick, .wheel-mode [data-btn], .wheel-mode [data-trig] { pointer-events:auto; }
  .wheel-mode .diamond > span { display:none; }
  .wheel-mode .diamond [data-btn="Y"] { grid-area:1 / 2; }
  .wheel-mode .diamond [data-btn="X"] { grid-area:2 / 1; }
  .wheel-mode .diamond [data-btn="B"] { grid-area:2 / 3; }
  .wheel-mode .diamond [data-btn="A"] { grid-area:3 / 2; }
  .wheel-mode #leftCluster { flex-direction:row; align-items:flex-end; gap:8px; }
  .wheel-mode .dpad { grid-template-columns:repeat(3,36px); grid-template-rows:repeat(3,36px); }
  .wheel-mode .dpad .padbtn { width:36px; height:36px; }
  .wheel-mode #stick { width:88px; height:88px; }
  .wheel-mode #knob { width:40px; height:40px; left:23px; top:23px; }
  .wheel-mode .padbtn { border-color:#637482; background:#202d39; box-shadow:0 2px 7px #0005; }
  .wheel-mode .padbtn.on { border-color:#f9d2aa; background:#f9d2aa; color:#182530; }
  .wheel-mode #stick { border-color:#6d8597; background:#14212c; }
  .wheel-mode #knob { background:#d1e8f5; pointer-events:none; }
  .wheel-mode [data-wheel-move] { position:fixed; z-index:2; transform:translate(-50%,-50%); }
  #game.wheel-edit [data-btn]:not([data-wheel-face]), #game.wheel-edit #stick { pointer-events:none; opacity:.35; }
  #game.wheel-edit [data-wheel-face] { outline:2px dashed #ffc88f; }
  .wheel-mode [data-wheel-hidden] { visibility:hidden; }
  .wheel-mode .wheel-select [data-wheel-hidden] { visibility:visible; outline:3px solid #f78a54; opacity:.5; }
  .wheel-mode .wheel-select [data-btn], .wheel-mode .wheel-select [data-trig] { cursor:pointer; }
  #wheelSettings { width:min(28rem,calc(100% - 24px)); max-height:calc(100% - 24px); overflow:auto; overscroll-behavior:contain; padding:18px; color:var(--text); background:#1b2732; border:1px solid #536271; border-radius:14px; }
  .wheel-settings-open, .wheel-settings-open body, #wheelSettings { touch-action:pan-y; }
  #wheelSettings::backdrop { background:#0a0d10d9; }
  #wheelSettings h2 { margin:0; font-size:20px; }
  #wheelSettings p { margin:8px 0; color:#c3d1dc; font-size:13px; }
  #wheelSettings input { padding:0; min-height:32px; accent-color:#9edaf6; }
  #wheelSettings select { padding:8px 10px; background:#14202a; }
  #wheelSettings output { float:right; font-variant-numeric:tabular-nums; }
  #wheelSettings .wheel-check { display:flex; align-items:center; gap:8px; }
  #wheelSettings .wheel-check input { width:20px; }
  #wheelSettings .actions { display:flex; flex-wrap:wrap; gap:8px; margin-top:12px; }
  .steer-meter { position:relative; height:6px; margin:10px 8px 16px; border-radius:6px; background:linear-gradient(90deg,#46647b 49.5%,#b5cee0 49.5%,#b5cee0 50.5%,#46647b 50.5%); }
  .steer-meter span { position:absolute; top:50%; left:50%; width:13px; height:13px; border-radius:50%; transform:translate(-50%,-50%); background:#d1f0ff; }
  @media (max-height:400px) and (orientation:landscape) {
    #wheelToolbar { gap:4px; }
    #wheelToolbar button { min-height:36px; padding:4px 8px; }
    .wheel-mode .diamond { grid-template-columns:repeat(3,42px); grid-template-rows:repeat(3,42px); }
    .wheel-mode .diamond .padbtn { width:42px; height:42px; }
  }
  @media (max-width:680px) and (orientation:landscape) {
    #wheelToolbar button { font-size:12px; padding-inline:5px; }
    .wheel-actions { gap:4px; }
    .wheel-mode #rightCluster { gap:6px; }
    .wheel-mode .trig { height:38px; }
    .pedal .reading { padding-top:2px; }
  }
  @media (max-width:520px) and (orientation:portrait) {
    .wheel-mode #leftCluster { flex-direction:column; align-items:flex-start; }
  }
</style>
</head>
<body>
<div id="login">
  <form class="card" id="loginForm">
    <h1 id="loginTitle">Hollycast Remote Play</h1>
    <p>Enter the PIN shown on the host computer. Up to four phones can play at once, one per Dreamcast controller port.</p>
    <label for="pin">PIN</label>
    <input id="pin" inputmode="numeric" autocomplete="one-time-code" maxlength="6" placeholder="6-digit PIN" required>
    <label for="player">Controller</label>
    <select id="player">
      <option value="-1">First available</option>
      <option value="0">Player 1</option>
      <option value="1">Player 2</option>
      <option value="2">Player 3</option>
      <option value="3">Player 4</option>
    </select>
    <button id="connect" type="submit">Connect</button>
    <div id="loginError" role="alert"></div>
  </form>
</div>
<div id="game">
  <div id="streamWrap"><img id="stream" alt="Game stream"><video id="rtcVideo" autoplay playsinline muted style="display:none;max-width:100%;max-height:100%;width:100%;height:100%;object-fit:contain"></video></div>
  <div id="hud"><span class="badge"><span class="dot">&#9679;</span> <span id="hudPlayer">Player ?</span></span><button class="badge" id="sound" type="button" hidden>Enable sound</button><span class="badge" id="hudPing">-- ms</span></div>
  <div id="wheelPedals" hidden>
    <div class="pedal"><span class="fill" id="wheelBrakeFill"></span><span class="reading">Brake <span id="wheelBrake">0%</span></span></div>
    <div class="pedal"><span class="fill" id="wheelGasFill"></span><span class="reading">Gas <span id="wheelGas">0%</span></span></div>
  </div>
  <div id="wheelToolbar" hidden>
    <div class="wheel-heading">
      <h1>Phone Steering Wheel</h1>
      <span id="wheelConnection" role="status">Cloudflare fallback</span>
    </div>
    <div class="wheel-actions">
      <button type="button" id="wheelMotion" aria-pressed="false">Enable tilt</button>
      <button type="button" id="wheelCenter" disabled>Center wheel</button>
      <button type="button" id="wheelTune">Settings</button>
      <button type="button" id="wheelLayout" aria-pressed="false">Move buttons</button>
      <button type="button" id="wheelVisibility" aria-pressed="false">Hide buttons</button>
      <button type="button" id="wheelFullscreen">Fullscreen</button>
    </div>
    <p id="wheelStatus" role="status">Drag up or down to use the pedals. Lift to release.</p>
  </div>
  <div class="cluster" id="leftCluster">
    <div class="dpad">
      <span></span><div class="padbtn" data-btn="UP">&#9650;</div><span></span>
      <div class="padbtn" data-btn="LEFT">&#9664;</div><span></span><div class="padbtn" data-btn="RIGHT">&#9654;</div>
      <span></span><div class="padbtn" data-btn="DOWN">&#9660;</div><span></span>
    </div>
    <div id="stick"><div id="knob"></div></div>
  </div>
  <div class="cluster" id="rightCluster">
    <div class="trigrow"><div class="padbtn trig" data-trig="LT">LT</div><div class="padbtn trig" data-trig="RT">RT</div></div>
    <div class="diamond">
      <span></span><div class="padbtn" data-btn="Y" data-wheel-face>Y</div><span></span>
      <div class="padbtn" data-btn="X" data-wheel-face>X</div><span></span><div class="padbtn" data-btn="B" data-wheel-face>B</div>
      <span></span><div class="padbtn" data-btn="A" data-wheel-face>A</div><span></span>
    </div>
  </div>
  <div class="padbtn" id="startBtn" data-btn="START">START</div>
</div>
<dialog id="wheelSettings" aria-labelledby="wheelSettingsTitle">
  <h2 id="wheelSettingsTitle">Wheel settings</h2>
<fieldset class="phone-profiles">
  <legend>Saved profiles</legend>
  <div class="profile-row">
    <label>Profile name <input id="profile-name" type="text" maxlength="40" autocomplete="off"></label>
    <button type="button" id="profile-save">Save settings</button>
  </div>
  <div class="profile-row">
    <label>Saved profile <select id="profile-list"></select></label>
    <button type="button" id="profile-load" disabled>Load</button>
  </div>
  <button type="button" id="profile-remove" disabled>Remove profile</button>
  <p id="profile-status" role="status">Saving with an existing name updates that profile.</p>
</fieldset>
  <p id="wheelPreview">Enable tilt to preview steering.</p>
  <div class="steer-meter" aria-hidden="true"><span id="wheelSteerPreview"></span></div>
  <label for="wheelProfile">Steering profile</label>
  <select id="wheelProfile">
    <option value="arcade">Arcade</option>
    <option value="standard">Standard</option>
    <option value="simulation">Simulation</option>
    <option value="custom">Custom</option>
  </select>
  <label for="wheelDead">Dead zone <output id="wheelDeadValue"></output></label>
  <input type="range" id="wheelDead" min="0" max="25" step="1">
  <label for="wheelLock">Turn for full lock <output id="wheelLockValue"></output></label>
  <input type="range" id="wheelLock" min="15" max="90" step="1">
  <label for="wheelSmoothing">Smoothing <output id="wheelSmoothingValue"></output></label>
  <input type="range" id="wheelSmoothing" min="0" max="100" step="5">
  <label class="wheel-check"><input id="wheelInvert" type="checkbox"> Reverse tilt direction</label>
  <label for="wheelPedalMode">Pedal input</label>
  <select id="wheelPedalMode">
    <option value="drag">Drag from touch point</option>
    <option value="fixed">Pressure by position</option>
    <option value="digital">Full press on touch</option>
  </select>
  <p id="wheelPedalHelp"></p>
  <label for="wheelTravel">Pedal travel <output id="wheelTravelValue"></output></label>
  <input type="range" id="wheelTravel" min="10" max="90" step="5">
  <div class="actions">
    <button type="button" id="wheelSettingsCenter">Center wheel</button>
    <button type="button" id="wheelReset">Restore defaults</button>
    <button type="button" id="wheelResetLayout">Reset buttons</button>
    <button type="button" id="wheelDone">Done</button>
  </div>
</dialog>
)HTML" R"HTML(<script>
"use strict";
const $ = s => document.querySelector(s);
const wheelMode = location.pathname === "/wheel";
let wheel = null;
let ws = null, player = -1, pingStart = 0;
let pingTimer = null, keepaliveTimer = null;

function stopConnectionTimers() {
  clearTimeout(pingTimer);
  clearInterval(keepaliveTimer);
  pingTimer = keepaliveTimer = null;
}

const wheelPairing = wheelMode ? phonePairing($("#loginError"), (result, opened) => {
  player = result.player;
  startGame(opened);
}, resetConnection) : null;

async function login(ev) {
  ev.preventDefault();
  if (wheelMode) {
    wheelPairing.connect({pin:$("#pin").value.trim(), player:parseInt($("#player").value, 10)});
    return;
  }
  $("#loginError").textContent = "";
  try {
    const res = await fetch("/api/login", { method:"POST", headers:{"Content-Type":"application/json"},
      body: JSON.stringify({ pin: $("#pin").value.trim(), player: parseInt($("#player").value, 10) }) });
    const data = await res.json().catch(() => ({}));
    if (!res.ok) throw new Error(data.error || ("HTTP " + res.status));
    player = data.player;
    startGame();
  } catch (e) { $("#loginError").textContent = e.message || "Could not connect."; }
}
$("#loginForm").addEventListener("submit", login);
if (wheelMode) {
  document.documentElement.classList.add("wheel-mode", "wheel-login");
  document.title = "Hollycast Phone Steering Wheel";
  $("#loginTitle").textContent = document.title;
  $("#login h1").textContent = document.title;
  $("#login p").textContent = "Enter the PIN shown in Hollycast. Watch the game on the host display.";
  const query = new URLSearchParams(location.search);
  const port = query.get("player");
  if (/^[0-3]$/.test(port)) $("#player").value = port;
}

let inputChannel = null;
let wheelRoutePending = false, wheelDirectReady = false, wheelFenceTimer = null;
let wheelQueuedInput = [];
const wheelDeferred = new Map();
let wheelFlushTimer = null;

function clearWheelRoute() {
  clearTimeout(wheelFenceTimer);
  clearTimeout(wheelFlushTimer);
  wheelFenceTimer = wheelFlushTimer = null;
  wheelRoutePending = wheelDirectReady = false;
  wheelQueuedInput = [];
  wheelDeferred.clear();
}
const socketLabel = location.protocol === "https:" ? "Cloudflare fallback" : "Local Wi-Fi";
function wheelFallback() {
  clearWheelRoute();
  if (ws?.readyState === WebSocket.OPEN) ws.send(JSON.stringify({t:"wheel-route-fallback"}));
  $("#wheelConnection").textContent = socketLabel;
  wheel?.reset();
}
function flushWheelInput() {
  wheelFlushTimer = null;
  const pending = [...wheelDeferred.values()];
  wheelDeferred.clear();
  for (const event of pending) send(event, true);
}
function send(obj, continuous = false) {
  if (!wheelMode || obj.t === "rtc") {
    if (!wheelMode && inputChannel?.readyState === "open" && obj.t !== "rtc")
      inputChannel.send(JSON.stringify(obj));
    else if (ws?.readyState === WebSocket.OPEN) ws.send(JSON.stringify(obj));
    return;
  }
  if (ws?.readyState !== WebSocket.OPEN) return;
  if (wheelDirectReady && inputChannel?.readyState !== "open") { wheelFallback(); return; }
  const key = obj.t === "axis" ? obj.k : obj.t === "stick" ? "stick" : null;
  if (obj.t === "release") {
    wheelQueuedInput = [];
    wheelDeferred.clear();
  } else if (key) wheelDeferred.delete(key);

  if (wheelRoutePending) {
    if (obj.t === "ping") { pingTimer = setTimeout(() => { pingStart = Date.now(); send({t:"ping"}); }, 500); return; }
    if (obj.t === "keepalive") {
      // The host may already have crossed the fence.
      if (inputChannel?.readyState === "open" && (inputChannel.bufferedAmount || 0) < 1024) {
        try { inputChannel.send(JSON.stringify(obj)); } catch { wheelFallback(); }
      }
      return;
    }
    if (continuous) {
      // Keep the most recent analog sample in each run between discrete inputs.
      for (let i = wheelQueuedInput.length - 1; i >= 0 && wheelQueuedInput[i].continuous; --i) {
        if (wheelQueuedInput[i].key !== key) continue;
        wheelQueuedInput.splice(i, 1);
        break;
      }
    }
    if (wheelQueuedInput.length >= 32) { wheelFallback(); return; }
    wheelQueuedInput.push({obj, continuous, key});
    return;
  }

  const transport = wheelDirectReady ? inputChannel : ws;
  const buffered = transport.bufferedAmount || 0;
  // Limit queued reliable input. Motion samples are replaced while congested,
  // and button edges and neutralization take priority over analog updates.
  if (buffered >= 8192) {
    if (wheelDirectReady) wheelFallback();
    else ws.close(4000, "Input transport stalled");
    return;
  }
  if (buffered >= 1024) {
    if (continuous) {
      wheelDeferred.set(key, obj);
      if (wheelFlushTimer === null) wheelFlushTimer = setTimeout(flushWheelInput, 32);
      return;
    }
    if (obj.t === "ping" || obj.t === "keepalive") return;
  }
  try { transport.send(JSON.stringify(obj)); }
  catch {
    if (wheelDirectReady) wheelFallback();
    else ws.close();
  }
}
function receivedPong() {
  const direct = wheelMode ? wheelDirectReady : inputChannel?.readyState === "open";
  const elapsed = Date.now() - pingStart;
  if (wheelMode) $("#wheelConnection").textContent = (direct ? "Direct Wi-Fi" : socketLabel) + " · " + elapsed + " ms";
  else $("#hudPing").textContent = elapsed + " ms · " + (direct ? "WebRTC" : "Tunnel");
  clearTimeout(pingTimer);
  pingTimer = setTimeout(() => { pingStart = Date.now(); send({t:"ping"}); }, 2000);
}

let rtcPc = null, rtcTimer = null, rtcLive = false;
let soundMuted = false;

function updateSoundButton() {
  const video = $("#rtcVideo");
  $("#sound").textContent = video.muted ? "Enable sound" : "Mute sound";
  $("#sound").setAttribute("aria-pressed", String(!video.muted));
}
function playRemoteVideo() {
  const video = $("#rtcVideo");
  return video.play().then(updateSoundButton).catch(() => {
    // Mobile browsers may require another tap before audible playback.
    // Keep the video running and make that action visible.
    video.muted = true;
    updateSoundButton();
    return video.play().catch(() => {});
  });
}
$("#sound").addEventListener("click", () => {
  const video = $("#rtcVideo");
  soundMuted = !video.muted;
  video.muted = soundMuted;
  playRemoteVideo();
});

function useMjpeg() {
  if (wheelMode) return;
  if (rtcLive) return;
  if (rtcTimer) { clearTimeout(rtcTimer); rtcTimer = null; }
  $("#rtcVideo").style.display = "none";
  $("#rtcVideo").muted = true;
  $("#sound").hidden = true;
  $("#stream").style.display = "";
  if (!$("#stream").src) $("#stream").src = "/stream.mjpg?t=" + Date.now();
}

let rtcPendingCandidates = [], rtcSignaling = Promise.resolve();

function startRtc() {
  if (!window.RTCPeerConnection) { if (!wheelMode) useMjpeg(); return; }
  if (rtcPc) return;
  // The host sends the offer; this phone answers.
  rtcPc = new RTCPeerConnection({ iceServers: wheelMode ? [] : [{ urls: "stun:stun.l.google.com:19302" }] });
  const pc = rtcPc;
  const stream = new MediaStream();
  const video = $("#rtcVideo");
  video.srcObject = stream;
  video.muted = soundMuted;
  pc.ondatachannel = e => {
    if (rtcPc !== pc || e.channel.label !== "input") return;
    inputChannel = e.channel;
    const startInput = () => {
      if (!wheelMode) return;
      // Drain the WebSocket before moving input to a faster transport, so a
      // delayed button press cannot overtake its direct-channel release.
      if (inputChannel !== e.channel || rtcPc !== pc || ws?.readyState !== WebSocket.OPEN || wheelRoutePending || wheelDirectReady) return;
      wheelRoutePending = true;
      // A stalled fence must not hold touch edges or disable tunnel input.
      wheelFenceTimer = setTimeout(wheelFallback, 250);
      ws.send(JSON.stringify({t:"wheel-route-fence"}));
    };
    e.channel.onopen = startInput;
    if (e.channel.readyState === "open") startInput();
    e.channel.onmessage = event => {
      try { if (inputChannel === e.channel && JSON.parse(event.data).t === "pong") receivedPong(); } catch (e) {}
    };
    e.channel.onclose = () => {
      if (inputChannel === e.channel) {
        inputChannel = null;
        if (wheelMode && (wheelRoutePending || wheelDirectReady)) wheelFallback();
      }
    };
  };
  rtcPc.ontrack = e => {
    if (rtcPc !== pc) return;
    if (e.receiver && "jitterBufferTarget" in e.receiver) {
      // Request low buffering on both tracks because synchronized audio can hold back video.
      try { e.receiver.jitterBufferTarget = 0; } catch (error) {}
    }
    stream.addTrack(e.track);
    if (e.track.kind === "audio" && !$("#stream").src) $("#sound").hidden = false;
    const showVideo = () => {
      if (rtcPc !== pc || !video.videoWidth) return;
      if (!rtcLive && $("#stream").src) {
        // A late first frame can take over from the video-only fallback.
        video.muted = soundMuted;
        $("#sound").hidden = stream.getAudioTracks().length === 0;
        playRemoteVideo();
      }
      rtcLive = true;
      if (rtcTimer) { clearTimeout(rtcTimer); rtcTimer = null; }
      video.style.display = "";
      $("#stream").style.display = "none";
      $("#stream").removeAttribute("src");
    };
    video.onloadeddata = showVideo;
    video.onresize = showVideo;
    playRemoteVideo();
  };
  rtcPc.onicecandidate = e => {
    if (rtcPc === pc && e.candidate) send({ t:"rtc", kind:"candidate", candidate: e.candidate.candidate, mid: e.candidate.sdpMid || "video" });
  };
  rtcPc.oniceconnectionstatechange = () => {
    if (rtcPc !== pc || !["failed","closed"].includes(pc.iceConnectionState)) return;
    if (wheelMode && (wheelRoutePending || wheelDirectReady)) wheelFallback();
    else { rtcLive = false; useMjpeg(); }
  };
}

async function handleRtc(m) {
  if (!rtcPc) startRtc();
  const pc = rtcPc;
  if (!pc) return;
  try {
    if (m.kind === "offer") {
      // Bound negotiation as well as the wait for the first video frame.
      clearTimeout(rtcTimer);
      if (!wheelMode) rtcTimer = setTimeout(useMjpeg, 8000);
      const candidates = rtcPendingCandidates;
      rtcPendingCandidates = [];
      await pc.setRemoteDescription({ type: "offer", sdp: m.sdp });
      if (rtcPc !== pc) return;
      for (const c of candidates) await pc.addIceCandidate(c);
      const answer = await pc.createAnswer();
      await pc.setLocalDescription(answer);
      if (rtcPc === pc) send({ t:"rtc", kind:"answer", sdp: pc.localDescription.sdp });
    }
    else if (m.kind === "candidate" && m.candidate) {
      const cand = { candidate: m.candidate, sdpMid: m.mid || "video" };
      if (pc.remoteDescription) await pc.addIceCandidate(cand);
      else rtcPendingCandidates.push(cand);
    }
  } catch (e) { if (rtcPc === pc) useMjpeg(); }
}

)HTML" R"HTML(function startGame(opened) {
  $("#login").style.display = "none";
  $("#game").style.display = "block";
  if (wheel) {
    document.documentElement.classList.remove("wheel-login");
    wheel.applyPositions();
  }
  $("#hudPlayer").textContent = "Player " + (player + 1);
  // Start with MJPEG hidden until WebRTC proves itself; useMjpeg shows it.
  $("#stream").style.display = "none";
  // A ready announcement alone does not guarantee the host can send an offer.
  if (!wheelMode) rtcTimer = setTimeout(useMjpeg, 3000);
  connectWs(opened);
  if (!wheelMode && navigator.wakeLock) navigator.wakeLock.request("screen").catch(() => {});
}

function connectWs(opened) {
  const proto = location.protocol === "https:" ? "wss://" : "ws://";
  const connection = new WebSocket(proto + location.host + "/ws");
  ws = connection;
  ws.onopen = () => {
    if (ws !== connection || (opened && !opened())) return;
    if (wheelMode) $("#pin").value = "";
    stopConnectionTimers();
    if (wheel) {
      $("#wheelConnection").textContent = socketLabel;
      wheel.reset();
    }
    pingStart = Date.now();
    send({t:"ping"});
    // Renew the input lease on the active transport, including Direct Wi-Fi.
    keepaliveTimer = setInterval(() => {
      if (wheelMode) send({t:"keepalive"});
      else if (ws?.readyState === WebSocket.OPEN) ws.send(JSON.stringify({t:"keepalive"}));
    }, wheelMode ? 100 : 15000);
  };
  ws.onmessage = ev => {
    if (ws !== connection) return;
    try { const m = JSON.parse(ev.data);
      if (m.t === "pong") receivedPong();
      else if (wheelMode && m.t === "phone-neutral") {
        clearWheelRoute();
        ws.send(JSON.stringify({t:"phone-resume"}));
        $("#wheelConnection").textContent = socketLabel;
        wheel.reset();
      }
      else if (wheelMode && m.t === "wheel-route-ready" && wheelRoutePending && inputChannel?.readyState === "open") {
        clearTimeout(wheelFenceTimer);
        wheelFenceTimer = null;
        wheelRoutePending = false;
        wheelDirectReady = true;
        $("#wheelConnection").textContent = "Direct Wi-Fi";
        const queued = wheelQueuedInput;
        wheelQueuedInput = [];
        // Carry any deferred tunnel state onto the ordered direct route.
        clearTimeout(wheelFlushTimer);
        flushWheelInput();
        for (const {obj, continuous} of queued) {
          if (!wheelDirectReady) break;
          send(obj, continuous);
        }
        send({t:"keepalive"});
      }
      else if (m.t === "rtc-ready") startRtc();
      else if (m.t === "rtc") {
        const socket = ev.currentTarget;
        rtcSignaling = rtcSignaling.then(() => {
          if (ws === socket && socket.readyState === WebSocket.OPEN) return handleRtc(m);
        });
      }
    } catch (e) {}
  };
  ws.onclose = () => {
    if (ws !== connection) return;
    if (wheelMode) wheelPairing.lost("Disconnected from Hollycast. Connect again to rejoin.");
    else resetConnection();
  };
}

function resetConnection() {
  const old = ws;
  ws = null;
  if (old && old.readyState < 2) old.close();
  clearWheelRoute();
  if (wheelMode) $("#wheelConnection").textContent = "Disconnected";
  stopConnectionTimers();
  if (wheel) {
    document.documentElement.classList.add("wheel-login");
    wheel.disconnect();
  }
  if (rtcTimer) clearTimeout(rtcTimer);
  rtcTimer = null;
  const pc = rtcPc;
  rtcPc = null;
  inputChannel = null;
  rtcLive = false;
  rtcPendingCandidates = [];
  rtcSignaling = Promise.resolve();
  if (pc) pc.close();
  $("#rtcVideo").pause();
  $("#rtcVideo").srcObject = null;
  $("#sound").hidden = true;
  $("#stream").removeAttribute("src");
  $("#game").style.display = "none";
  $("#login").style.display = "flex";
  $("#loginError").textContent = "Disconnected from Hollycast. Connect again to rejoin.";
}

const releaseTouchControls = [];
function bindButton(el, down, up) {
  let active = null;
  const reset = () => { active = null; el.classList.remove("on"); };
  releaseTouchControls.push(reset);
  el.addEventListener("pointerdown", e => {
    if (active !== null || (wheel && (e.button !== 0 || wheel.blocked()))) return;
    e.preventDefault();
    el.setPointerCapture(e.pointerId);
    active = e.pointerId;
    el.classList.add("on");
    down();
  });
  const end = e => { if (e.pointerId === active) { reset(); up(); } };
  el.addEventListener("pointerup", end);
  el.addEventListener("pointercancel", end);
  el.addEventListener("lostpointercapture", end);
}
document.querySelectorAll("[data-btn]").forEach(el => {
  const name = el.getAttribute("data-btn");
  bindButton(el, () => send({t:"btn", k:name, p:1}), () => send({t:"btn", k:name, p:0}));
});
document.querySelectorAll("[data-trig]").forEach(el => {
  const name = el.getAttribute("data-trig");
  bindButton(el, () => wheel ? wheel.trigger(name, true) : send({t:"axis", k:name, v:1}),
    () => wheel ? wheel.trigger(name, false) : send({t:"axis", k:name, v:0}));
});

// Analog stick
(function () {
  const stick = $("#stick"), knob = $("#knob");
  let active = null, lastSent = 0;
  const reset = () => { active = null; knob.style.transform = ""; };
  releaseTouchControls.push(reset);
  function move(e, immediate = false) {
    const r = stick.getBoundingClientRect();
    if (!r.width || !r.height) return;
    let dx = (e.clientX - (r.left + r.width / 2)) / (r.width / 2);
    let dy = (e.clientY - (r.top + r.height / 2)) / (r.height / 2);
    if (wheel) {
      dx = Math.max(-1, Math.min(1, dx));
      dy = 0;
      knob.style.transform = "translateX(" + (dx * 20) + "px)";
      send({t:"stick", x:+dx.toFixed(3), y:0}, !immediate && dx !== 0);
      return;
    }
    const len = Math.hypot(dx, dy);
    if (len > 1) { dx /= len; dy /= len; }
    knob.style.transform = "translate(" + (dx * 32) + "px," + (dy * 32) + "px)";
    const now = Date.now();
    if (now - lastSent > 16) { lastSent = now; send({t:"stick", x:+dx.toFixed(3), y:+dy.toFixed(3)}); }
  }
  stick.addEventListener("pointerdown", e => {
    if (active !== null || (wheel && (e.button !== 0 || wheel.blocked()))) return;
    if (wheel) e.preventDefault();
    stick.setPointerCapture(e.pointerId);
    active = e.pointerId;
    if (wheel) wheel.touchSteering(true);
    move(e, true);
  });
  stick.addEventListener("pointermove", e => { if (e.pointerId === active) move(e); });
  const end = e => {
    if (e.pointerId !== active) return;
    reset();
    send({t:"stick", x:0, y:0});
    if (wheel) wheel.touchSteering(false);
  };
  stick.addEventListener("pointerup", end);
  stick.addEventListener("pointercancel", end);
  stick.addEventListener("lostpointercapture", end);
})();

// Bluetooth / USB gamepad paired to the phone (standard mapping)
if (!wheelMode) (function () {
  const prev = [];
  const names = ["A","B","X","Y",null,null,"LT","RT",null,"START",null,null,"UP","DOWN","LEFT","RIGHT"];
  function poll() {
    const gps = navigator.getGamepads ? navigator.getGamepads() : [];
    for (const gp of gps) {
      if (!gp) continue;
      gp.buttons.forEach((b, i) => {
        const name = names[i]; if (!name) return;
        const key = gp.index + ":" + i, was = !!prev[key], now = b.pressed;
        if (now !== was) { prev[key] = now;
          if (name === "LT" || name === "RT") send({t:"axis", k:name, v: now ? b.value : 0});
          else send({t:"btn", k:name, p: now ? 1 : 0});
        } else if ((name === "LT" || name === "RT") && now) send({t:"axis", k:name, v:b.value});
      });
      const x = gp.axes[0] || 0, y = gp.axes[1] || 0;
      const key = gp.index + ":stick", last = prev[key] || [0,0];
      if (Math.abs(x - last[0]) > 0.02 || Math.abs(y - last[1]) > 0.02) {
        prev[key] = [x, y];
        send({t:"stick", x:+x.toFixed(3), y:+y.toFixed(3)});
      }
    }
    requestAnimationFrame(poll);
  }
  requestAnimationFrame(poll);
})();

window.addEventListener("pagehide", () => {
  if (!wheel) { send({t:"release"}); return; }
  wheelPairing.cancel();
  wheel.reset();
  resetConnection();
});
document.addEventListener("contextmenu", e => e.preventDefault());
</script>
)HTML" R"HTML(<script>
if (wheelMode) {
  const game = $("#game"), pedalArea = $("#wheelPedals"), toolbar = $("#wheelToolbar");
  const motionButton = $("#wheelMotion"), centerButton = $("#wheelCenter"), status = $("#wheelStatus");
  const settings = $("#wheelSettings"), preview = $("#wheelPreview");
  const editButton = $("#wheelLayout"), visibilityButton = $("#wheelVisibility");
  const fullscreenButton = $("#wheelFullscreen");
  fullscreenButton.addEventListener("click", async () => {
    try {
      if (document.fullscreenElement) await document.exitFullscreen();
      else await document.documentElement.requestFullscreen();
    } catch {
      status.textContent = "Fullscreen is unavailable in this browser.";
    }
  });
  document.addEventListener("fullscreenchange", () => {
    fullscreenButton.textContent = document.fullscreenElement ? "Exit fullscreen" : "Fullscreen";
  });
  const faceButtons = [...document.querySelectorAll("[data-wheel-face]")];
  const visibilityButtons = [...document.querySelectorAll("[data-btn], [data-trig]")];
  let selectingHidden = false;
  const hiddenButtons = new Set();
  const buttonKey = button => button.dataset.btn || button.dataset.trig;
  const settingsKey = "hollycast.wheel.settings";
  const profiles = {
    arcade:{dead:7, lock:28, smoothing:20},
    standard:{dead:5, lock:40, smoothing:35},
    simulation:{dead:3, lock:65, smoothing:55}
  };
  const defaults = {...profiles.standard, profile:"standard", invert:false, pedalMode:"drag", travel:50};
  const pedalHelp = {
    drag:"Drag up or down to use the pedals. Lift to release.",
    fixed:"Touch near the top for more pressure. Lift to release.",
    digital:"Touch either pedal for full pressure. Lift to release."
  };
  const motionTimeout = 250;
  const previewMarker = $("#wheelSteerPreview"), settingsCenter = $("#wheelSettingsCenter");
  const pedals = [
    {key:"LT", value:0, label:$("#wheelBrake"), fill:$("#wheelBrakeFill")},
    {key:"RT", value:0, label:$("#wheelGas"), fill:$("#wheelGasFill")}
  ];
  let tuning = {...defaults};
  let positions = {}, editing = false, drag = null;
  let enabled = false, touchStick = false, angle = null, center = null;
  let flatSample = -Infinity;
  let lastSample = -Infinity, lastSteeringSend = -Infinity, lastPreview = -Infinity;
  let sentSteering = 0, filteredSteering = 0;
  let viewportPortrait = innerHeight > innerWidth;
  const clamp = (value, min, max) => Math.max(min, Math.min(max, value));
  const wrappedAngle = degrees => ((degrees + 540) % 360) - 180;
  const connected = () => ws?.readyState === WebSocket.OPEN;
  const motionReady = () => angle !== null && performance.now() - lastSample < motionTimeout;
  const blocked = () => !connected() || document.hidden || !document.hasFocus() || editing || selectingHidden || settings.open;
  function restore(saved) {
    tuning = {...defaults};
    positions = {};
    hiddenButtons.clear();
    if (Number.isInteger(saved?.dead) && Number.isInteger(saved.lock) &&
        saved.dead >= 0 && saved.dead <= 25 && saved.lock > saved.dead && saved.lock >= 15 && saved.lock <= 90) {
      tuning.dead = saved.dead;
      tuning.lock = saved.lock;
      if (Number.isInteger(saved.smoothing) && saved.smoothing >= 0 && saved.smoothing <= 100)
        tuning.smoothing = saved.smoothing;
      tuning.profile = Object.keys(profiles).find(key =>
        ["dead", "lock", "smoothing"].every(field => tuning[field] === profiles[key][field])) ?? "custom";
      if (saved.profile === "custom") tuning.profile = "custom";
    }
    tuning.invert = saved?.invert === true;
    if (Object.hasOwn(pedalHelp, saved?.pedalMode)) tuning.pedalMode = saved.pedalMode;
    if (Number.isInteger(saved?.travel) && saved.travel >= 10 && saved.travel <= 90)
      tuning.travel = saved.travel;
    if (saved?.positions) {
      for (const button of faceButtons) {
        const point = saved.positions[button.dataset.btn];
        if (Array.isArray(point) && point.length === 2 && point.every(n => Number.isFinite(n) && n >= 0 && n <= 1))
          positions[button.dataset.btn] = point;
      }
    }
    for (const button of visibilityButtons)
      if (saved?.hidden === true || (Array.isArray(saved?.hiddenButtons) && saved.hiddenButtons.includes(buttonKey(button))))
        hiddenButtons.add(buttonKey(button));
  }
  try { restore(JSON.parse(localStorage.getItem(settingsKey))); } catch {}
  function snapshot() {
    return {...tuning, positions:{...positions}, hiddenButtons:[...hiddenButtons]};
  }
  function save() {
    try { localStorage.setItem(settingsKey, JSON.stringify(snapshot())); } catch {}
  }
  function updatePedal(pedal, immediate = false, silent = false) {
    const value = pedal.buttonHeld ? 1 : pedal.value;
    if (value === pedal.sent && !immediate) return;
    pedal.sent = value;
    const label = Math.round(value * 100) + "%";
    if (pedal.label.textContent !== label) pedal.label.textContent = label;
    pedal.fill.style.transform = "scaleY(" + value + ")";
    if (!silent) send({t:"axis", k:pedal.key, v:value}, !immediate);
  }
  function sendSteering(value, immediate = false) {
    const rounded = +value.toFixed(3);
    const now = performance.now();
    if (rounded === sentSteering || (!immediate && rounded !== 0 && now - lastSteeringSend < 16)) return;
    sentSteering = rounded;
    lastSteeringSend = now;
    send({t:"stick", x:rounded, y:0}, !immediate && rounded !== 0);
  }
  function reset() {
    releaseTouchControls.forEach(callback => callback());
    drag = null;
    for (const pedal of pedals) {
      pedal.pointer = null;
      pedal.buttonHeld = false;
      pedal.value = 0;
      updatePedal(pedal, false, true);
    }
    touchStick = false;
    filteredSteering = sentSteering = 0;
    send({t:"release"});
  }
)HTML" R"HTML(  function steering() {
    if (angle === null || center === null) return 0;
    const degrees = wrappedAngle(angle - center) * (tuning.invert ? -1 : 1);
    return Math.sign(degrees) * clamp((Math.abs(degrees) - tuning.dead) / (tuning.lock - tuning.dead), 0, 1);
  }
  function refreshPreview(value = steering()) {
    const waiting = angle === null || center === null;
    const degrees = waiting ? 0 : wrappedAngle(angle - center) * (tuning.invert ? -1 : 1);
    const turn = Math.abs(degrees) < 0.5 ? "Centered" : Math.round(Math.abs(degrees)) + "° " + (degrees < 0 ? "left" : "right");
    preview.textContent = waiting ? "Hold the phone upright and enable tilt to preview steering."
      : turn + " · " + Math.round(Math.abs(value) * 100) + "% steering";
    previewMarker.style.left = (50 + value * 50) + "%";
    settingsCenter.disabled = waiting;
  }
  function clearCalibration() {
    center = angle = null;
    centerButton.disabled = true;
    filteredSteering = 0;
    if (!touchStick) sendSteering(0, true);
    refreshPreview();
  }
  function onMotion(event) {
    if (document.hidden || !document.hasFocus()) return;
    const gravity = event.accelerationIncludingGravity;
    if (!Number.isFinite(gravity?.x) || !Number.isFinite(gravity?.y)) return;
    if (Math.hypot(gravity.x, gravity.y) < 3) {
      flatSample = performance.now();
      return;
    }
    const now = performance.now();
    const elapsed = now - lastSample;
    lastSample = now;
    // Measure roll relative to the centered pose. Using gravity avoids the drift
    // that comes from integrating gyroscope rotation rates.
    angle = Math.atan2(gravity.x, -gravity.y) * 180 / Math.PI;
    if (center === null) {
      center = angle;
      centerButton.disabled = false;
      status.textContent = "Tilt ready. " + pedalHelp[tuning.pedalMode];
    }
    const target = steering();
    if (settings.open && now - lastPreview >= 50) {
      lastPreview = now;
      refreshPreview(target);
    }
    if (blocked() || touchStick) return;
    // Apply the same time constant at different sensor sample rates.
    const weight = tuning.smoothing ? 1 - Math.exp(-Math.min(elapsed, 100) / tuning.smoothing) : 1;
    filteredSteering += (target - filteredSteering) * weight;
    if (Math.abs(target - filteredSteering) < 0.005) filteredSteering = target;
    sendSteering(filteredSteering);
  }
  function stopMotion() {
    window.removeEventListener("devicemotion", onMotion);
    enabled = false;
    lastSample = -Infinity;
    motionButton.textContent = "Enable tilt";
    motionButton.setAttribute("aria-pressed", "false");
    clearCalibration();
  }
  motionButton.addEventListener("click", async () => {
    if (enabled) {
      stopMotion();
      status.textContent = "Tilt is off. Use the on-screen stick.";
      return;
    }
    if (!connected()) return;
    const motion = window.DeviceMotionEvent;
    if (!window.isSecureContext || !motion) {
      status.textContent = window.isSecureContext ? "Motion sensors are unavailable. Use the on-screen stick."
        : "Open the HTTPS pairing link for tilt, or use the on-screen stick.";
      return;
    }
    motionButton.disabled = true;
    const connection = ws;
    try {
      if (typeof motion.requestPermission === "function" && await motion.requestPermission() !== "granted")
        throw Error("Motion disabled");
      if (ws !== connection || !connected() || document.hidden) return;
      enabled = true;
      lastSample = performance.now();
      window.addEventListener("devicemotion", onMotion);
      motionButton.textContent = "Disable tilt";
      motionButton.setAttribute("aria-pressed", "true");
      status.textContent = "Hold the phone upright in your starting position.";
    } catch {
      status.textContent = "Motion access was denied. Check browser settings or use the on-screen stick.";
    } finally {
      motionButton.disabled = false;
    }
  });
  function recenter() {
    if (!motionReady()) return;
    center = angle;
    filteredSteering = 0;
    if (!touchStick) sendSteering(0, true);
    refreshPreview();
  }
  centerButton.addEventListener("click", recenter);
  settingsCenter.addEventListener("click", recenter);
  setInterval(() => {
    if (!enabled) return;
    const silence = performance.now() - lastSample;
    if (silence >= motionTimeout && angle !== null) {
      clearCalibration();
      status.textContent = "Tilt paused. Hold the phone upright to recenter.";
    }
    if (silence >= 3000 && !document.hidden && document.hasFocus()) {
      stopMotion();
      status.textContent = performance.now() - flatSample < motionTimeout
        ? "Tilt needs an upright phone. Raise the screen toward you and tap Enable tilt."
        : "No motion data. Check motion access and tap Enable tilt again.";
    }
  }, 100);

  pedalArea.addEventListener("pointerdown", event => {
    if (event.button !== 0 || blocked()) return;
    const bounds = pedalArea.getBoundingClientRect();
    const pedal = pedals[Number(event.clientX >= bounds.left + bounds.width / 2)];
    if (pedal.pointer != null || bounds.height <= 0) return;
    event.preventDefault();
    pedalArea.setPointerCapture(event.pointerId);
    pedal.pointer = event.pointerId;
    pedal.origin = event.clientY;
    pedal.bottom = bounds.top + bounds.height;
    pedal.travel = bounds.height * tuning.travel / 100;
    pedal.direction = 0;
    movePedal(pedal, event.clientY, true);
  });
  pedalArea.addEventListener("pointermove", event => {
    const pedal = pedals.find(item => item.pointer === event.pointerId);
    if (!pedal || blocked()) return;
    movePedal(pedal, event.clientY);
  });
  function movePedal(pedal, y, immediate = false) {
    let pressure = 1;
    if (tuning.pedalMode === "fixed") pressure = (pedal.bottom - y) / pedal.travel;
    if (tuning.pedalMode === "drag") {
      const delta = y - pedal.origin;
      if (!pedal.direction && Math.abs(delta) >= 2) pedal.direction = Math.sign(delta);
      pressure = delta * pedal.direction / pedal.travel;
    }
    pedal.value = +clamp(pressure, 0, 1).toFixed(3);
    updatePedal(pedal, immediate);
  }
  for (const type of ["pointerup", "pointercancel", "lostpointercapture"]) {
    pedalArea.addEventListener(type, event => {
      const pedal = pedals.find(item => item.pointer === event.pointerId);
      if (!pedal) return;
      pedal.pointer = null;
      pedal.value = 0;
      updatePedal(pedal, true);
    });
  }

  function buttonCenter(button, x, y) {
    const halfWidth = button.offsetWidth / 2;
    const halfHeight = button.offsetHeight / 2;
    const maxY = innerHeight - halfHeight;
    const minY = Math.min(maxY, toolbar.getBoundingClientRect().bottom + halfHeight);
    return [clamp(x, halfWidth, innerWidth - halfWidth), clamp(y, minY, maxY)];
  }
  function applyPositions() {
    game.style.setProperty("--wheel-toolbar-bottom", toolbar.getBoundingClientRect().bottom + "px");
    for (const button of faceButtons) {
      const point = positions[button.dataset.btn];
      button.toggleAttribute("data-wheel-move", !!point);
      if (point) {
        const [x, y] = buttonCenter(button, point[0] * innerWidth, point[1] * innerHeight);
        button.style.left = x + "px";
        button.style.top = y + "px";
      } else {
        button.style.removeProperty("left");
        button.style.removeProperty("top");
      }
    }
  }
  function setEditing(value) {
    reset();
    editing = value;
    game.classList.toggle("wheel-edit", editing);
    editButton.textContent = editing ? "Done moving" : "Move buttons";
    editButton.setAttribute("aria-pressed", String(editing));
    if (editing) status.textContent = "Drag A, B, X or Y, then tap Done moving.";
  }
  function refreshVisibility() {
    game.classList.toggle("wheel-select", selectingHidden);
    for (const button of visibilityButtons)
      button.toggleAttribute("data-wheel-hidden", hiddenButtons.has(buttonKey(button)));
    visibilityButton.setAttribute("aria-pressed", String(selectingHidden));
    editButton.disabled = selectingHidden;
    visibilityButton.textContent = selectingHidden ? "Done hiding" : "Hide buttons";
    if (game.style.display === "block") applyPositions();
  }
  editButton.addEventListener("click", () => {
    setEditing(!editing);
    if (!editing) status.textContent = pedalHelp[tuning.pedalMode];
  });
  visibilityButton.addEventListener("click", () => {
    setEditing(false);
    selectingHidden = !selectingHidden;
    refreshVisibility();
    save();
    status.textContent = selectingHidden ? "Tap each button to show or hide it." : pedalHelp[tuning.pedalMode];
  });
  for (const button of visibilityButtons) {
    button.addEventListener("pointerdown", event => {
      if (!selectingHidden) return;
      event.preventDefault();
      event.stopImmediatePropagation();
      const key = buttonKey(button);
      if (!hiddenButtons.delete(key)) hiddenButtons.add(key);
      refreshVisibility();
    }, true);
  }
  for (const button of faceButtons) {
    button.addEventListener("pointerdown", event => {
      if (!editing || drag || event.button !== 0) return;
      event.stopImmediatePropagation();
      event.preventDefault();
      const bounds = button.getBoundingClientRect();
      drag = {button, pointer:event.pointerId, offsetX:event.clientX - bounds.left - bounds.width / 2,
        offsetY:event.clientY - bounds.top - bounds.height / 2};
      button.setPointerCapture(event.pointerId);
    }, true);
    button.addEventListener("pointermove", event => {
      if (drag?.button !== button || drag.pointer !== event.pointerId) return;
      const [x, y] = buttonCenter(button, event.clientX - drag.offsetX, event.clientY - drag.offsetY);
      positions[button.dataset.btn] = [x / innerWidth, y / innerHeight];
      applyPositions();
    });
    for (const type of ["pointerup", "pointercancel", "lostpointercapture"]) {
      button.addEventListener(type, event => {
        if (drag?.button === button && drag.pointer === event.pointerId) { drag = null; save(); }
      });
    }
  }
  function refreshSettings() {
    $("#wheelProfile").value = tuning.profile;
    $("#wheelSmoothing").value = tuning.smoothing;
    $("#wheelSmoothingValue").textContent = tuning.smoothing + " ms";
    $("#wheelInvert").checked = tuning.invert;
    $("#wheelPedalMode").value = tuning.pedalMode;
    $("#wheelPedalHelp").textContent = pedalHelp[tuning.pedalMode];
    $("#wheelTravel").disabled = tuning.pedalMode === "digital";
    $("#wheelDead").value = tuning.dead;
    $("#wheelLock").value = tuning.lock;
    $("#wheelDeadValue").textContent = tuning.dead + "°";
    $("#wheelLockValue").textContent = tuning.lock + "°";
    $("#wheelTravel").value = tuning.travel;
    $("#wheelTravelValue").textContent = tuning.travel + "% of screen height";
    refreshPreview();
  }
  phoneProfiles(id => $("#" + id), "hollycast.wheel.profiles", snapshot, saved => {
    restore(saved);
    reset();
    applyPositions();
    refreshVisibility();
    refreshSettings();
    save();
  });
  $("#wheelTune").addEventListener("click", () => {
    setEditing(false);
    settings.showModal();
    document.documentElement.classList.add("wheel-settings-open");
    refreshSettings();
  });
  $("#wheelDone").addEventListener("click", () => settings.close());
  settings.addEventListener("close", () => {
    document.documentElement.classList.remove("wheel-settings-open");
    status.textContent = pedalHelp[tuning.pedalMode];
  });
  $("#wheelProfile").addEventListener("change", event => {
    const profile = event.target.value;
    if (profile !== "custom" && !Object.hasOwn(profiles, profile)) return;
    Object.assign(tuning, profiles[profile], {profile});
    refreshSettings();
    save();
  });
  $("#wheelSmoothing").addEventListener("input", event => {
    tuning.smoothing = Number(event.target.value);
    tuning.profile = "custom";
    refreshSettings();
    save();
  });
  $("#wheelInvert").addEventListener("change", event => {
    tuning.invert = event.target.checked;
    refreshSettings();
    save();
  });
  $("#wheelPedalMode").addEventListener("change", event => {
    const mode = event.target.value;
    if (!Object.hasOwn(pedalHelp, mode)) return;
    tuning.pedalMode = mode;
    refreshSettings();
    save();
  });
  $("#wheelDead").addEventListener("input", event => {
    tuning.profile = "custom";
    tuning.dead = Math.min(Number(event.target.value), tuning.lock - 1);
    refreshSettings();
    save();
  });
  $("#wheelLock").addEventListener("input", event => {
    tuning.profile = "custom";
    tuning.lock = Math.max(Number(event.target.value), tuning.dead + 1);
    refreshSettings();
    save();
  });
  $("#wheelTravel").addEventListener("input", event => {
    tuning.travel = clamp(Number(event.target.value), 10, 90);
    refreshSettings();
    save();
  });
  $("#wheelReset").addEventListener("click", () => { tuning = {...defaults}; refreshSettings(); save(); });
  $("#wheelResetLayout").addEventListener("click", () => {
    positions = {};
    hiddenButtons.clear();
    refreshVisibility();
    save();
  });

  wheel = {
    applyPositions,
    blocked,
    reset,
    trigger(key, pressed) {
      const pedal = pedals.find(item => item.key === key);
      pedal.buttonHeld = pressed;
      updatePedal(pedal, true);
    },
    disconnect() {
      stopMotion();
      if (settings.open) settings.close();
      selectingHidden = false;
      refreshVisibility();
      setEditing(false);
      status.textContent = pedalHelp[tuning.pedalMode];
    },
    touchSteering(active) {
      touchStick = active;
      filteredSteering = sentSteering = 0;
    }
  };
  function suspend() {
    reset();
    clearCalibration();
    if (enabled) {
      lastSample = performance.now();
      status.textContent = "Hold the phone upright to recenter.";
    }
  }
  window.addEventListener("blur", suspend);
  window.addEventListener("focus", () => { if (enabled) lastSample = performance.now(); });
  window.addEventListener("pagehide", clearCalibration);
  window.addEventListener("resize", () => {
    const portrait = innerHeight > innerWidth;
    if (portrait !== viewportPortrait) {
      viewportPortrait = portrait;
      suspend();
    }
    applyPositions();
  });
  window.screen?.orientation?.addEventListener("change", suspend);
  document.addEventListener("visibilitychange", () => {
    if (document.hidden) suspend();
    else if (enabled) lastSample = performance.now();
  });
  toolbar.hidden = pedalArea.hidden = false;
  status.textContent = pedalHelp[tuning.pedalMode];
  refreshVisibility();
  const pin = new URLSearchParams(location.hash.slice(1)).get("pin");
  if (pin) {
    history.replaceState(null, "", location.pathname + location.search);
    $("#pin").value = pin;
    login(new Event("submit"));
  }
}
</script>
</body>
</html>
)HTML";
}

} // namespace remoteplay
