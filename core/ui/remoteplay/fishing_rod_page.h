/*
	Portions Copyright 2026 The Hollycast Authors
	SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once

namespace remoteplay {

inline constexpr char fishingRodPage[] = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1, viewport-fit=cover">
<meta name="referrer" content="same-origin">
<meta name="theme-color" content="#0d2224">
<title>Hollycast Fishing Rod</title>
<style>
:root{color-scheme:dark;font:1rem system-ui,sans-serif;background:#0d2224;color:#f2fbf8;--panel:#153437;--control:#20464a;--line:#4c7778;--mint:#a9e3bb;--gold:#ffdb86;--muted:#bad6d2}
*{box-sizing:border-box}
body{margin:0;background:radial-gradient(ellipse at top,#224a46,#0d2224 72%)}
main{max-width:48rem;margin:auto;padding:max(.9rem,env(safe-area-inset-top)) max(.9rem,env(safe-area-inset-right)) max(.9rem,env(safe-area-inset-bottom)) max(.9rem,env(safe-area-inset-left))}
header{margin:0 0 .8rem;padding-bottom:.6rem;border-bottom:1px solid var(--line)}
h1{font-size:clamp(1.35rem,5vw,2rem);margin:0;letter-spacing:-.035em}
p{margin:.45rem 0}
#status,#motion-status{color:var(--muted);font-size:.9rem}
button,select,input{font:inherit;color:inherit;background:var(--control);border:1px solid var(--line);border-radius:.65rem;min-height:2.8rem;padding:.35rem .7rem}
button{font-weight:650;-webkit-tap-highlight-color:transparent}
[hidden]{display:none!important}
#connect,#cast{background:var(--mint);border-color:var(--mint);color:#112822}
#hook{color:var(--gold);border-color:#957e4d}
button:enabled{cursor:pointer}
button:disabled{opacity:.5}
button:focus-visible,input:focus-visible,select:focus-visible{outline:3px solid #e9c871;outline-offset:2px}
button:active,[data-down="true"]{background:#a7d7ac;color:#112822}
form,.row{display:flex;flex-wrap:wrap;align-items:end;gap:.5rem;margin:.55rem 0}
form[hidden]{display:none}
label{display:grid;gap:.25rem}
#pin{width:7rem}
fieldset{border:0;margin:0;padding:0;min-width:0}
.toolbar{display:flex;flex-wrap:wrap;gap:.4rem;align-items:center}
.toolbar button{font-size:.86rem}
#disconnect{margin-left:auto}
#motion-status{min-height:1.3em}
.deck{display:grid;gap:.6rem;grid-template-columns:minmax(0,1fr) minmax(0,1fr)}
.panel{min-width:0;padding:.5rem;background:var(--panel);border:1px solid var(--line);border-radius:1rem}
.cast-panel{grid-column:1 / -1}
.cast-panel .row{margin:0}
.cast-panel label{font-size:.78rem;color:var(--muted);flex:1}
.cast-panel button{flex:1}
#cast-power{width:100%;padding-inline:.35rem}
#cast-feedback,#bite{min-height:1.25em;text-align:center;font-size:.82rem;color:var(--gold);font-weight:650}
#cast-feedback{margin:.35rem 0 0}
#bite{margin:.25rem 0 0}
#reel{display:grid;position:relative;place-content:center;text-align:center;width:min(100%,10rem);margin:auto;aspect-ratio:1;border:.6rem solid transparent;border-radius:50%;background:linear-gradient(#0e282b,#0e282b) padding-box,conic-gradient(var(--mint) var(--winding,0%),#527f79 0) border-box;touch-action:none;user-select:none}
#reel::before{content:"";position:absolute;inset:.23rem;border:2px dashed #7ba9a1;border-radius:50%;pointer-events:none}
#reel[data-down="true"]{box-shadow:0 0 0 2px var(--mint)}
#reel small{display:block;color:var(--muted);font-size:.75rem}
#reel-hold{display:block;width:100%;margin-top:.35rem;font-size:.83rem}
.game-panel{display:grid;align-content:center;gap:.4rem}
.pad{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:.24rem}
.pad button,.key,#cast,#hook{touch-action:manipulation;user-select:none}
.pad button,.key{touch-action:none;padding-inline:.25rem}
.pad button{font-size:1.15rem}
.up,.down{grid-column:2}
.left{grid-column:1;grid-row:2}
.down{grid-row:2}
.right{grid-column:3;grid-row:2}
.game-keys{display:grid;grid-template-columns:repeat(4,minmax(0,1fr));gap:.24rem}
.game-keys button{min-height:2.25rem;font-size:.84rem}
.game-keys button:last-child{grid-column:1 / -1}
@media(orientation:landscape) and (min-width:32rem){
  .deck{grid-template-columns:minmax(0,1fr) minmax(0,1fr) minmax(0,1fr)}
  .cast-panel{grid-column:auto;align-content:center}
  .cast-panel label{flex-basis:100%}
  #reel{width:min(24vh,8.5rem)}
}
@media(orientation:landscape) and (max-height:30rem){
  main{padding-block:max(.4rem,env(safe-area-inset-top)) max(.4rem,env(safe-area-inset-bottom))}
  header{display:flex;gap:.6rem;align-items:center;justify-content:space-between;margin-bottom:.4rem;padding-bottom:.35rem}
  h1{font-size:1.15rem}
  #status{margin:0;font-size:.8rem}
  #motion-status{margin:.3rem 0;font-size:.8rem}
  #reel{width:min(30vh,8rem)}
  .cast-panel button{padding-inline:.35rem}
}
@media(orientation:landscape) and (max-height:22rem){
  .panel{padding:.32rem}
  .deck{gap:.35rem}
  .toolbar button,.pad button,.key{min-height:2.2rem;font-size:.8rem}
  .toolbar button{padding-inline:.4rem}
  #reel{width:5.1rem;border-width:.35rem}
  #reel small{font-size:.64rem}
  .game-panel{gap:.2rem}
  .game-keys button{min-height:2rem}
}
@media(max-width:22rem){
  .panel{padding:.3rem}
  .toolbar button{padding-inline:.4rem}
}
dialog{width:min(26rem,calc(100% - 2rem));max-height:calc(100% - 2rem);padding:1rem;border:1px solid #729b89;border-radius:.8rem;background:#18362d;color:inherit}
dialog::backdrop{background:#081a15bb}
dialog h2{margin:0;font-size:1.25rem}
.swing-threshold{margin:.8rem 0;grid-template-columns:1fr auto}
.swing-threshold input{grid-column:1 / -1;width:100%;margin:0;padding:0;accent-color:#a7d7ac}
#swing-result{min-height:1.5em;font-weight:bold;color:var(--gold)}
#swing-meter{width:100%;accent-color:var(--mint)}
</style>
</head>
<body>
<main>
<header>
<h1>Hollycast Fishing Rod</h1>
<p id="status" role="status">Enter the PIN shown in Hollycast.</p>
</header>
<form id="pair">
<label>PIN <input id="pin" inputmode="numeric" autocomplete="off" type="password" required></label>
<label>Player <select id="player"><option value="">Auto</option><option value="0">1</option><option value="1">2</option><option value="2">3</option><option value="3">4</option></select></label>
<button id="connect">Connect</button>
</form>
<fieldset id="controls" aria-label="Fishing rod controls" disabled hidden>
<div class="toolbar">
<button type="button" id="motion">Enable motion</button>
<button type="button" id="center" hidden>Recenter</button>
<button type="button" id="swing-settings" hidden>Motion settings</button>
<button type="button" id="disconnect">Disconnect</button>
</div>
<p id="motion-status" role="status">Tap Cast or Hook for touch controls.</p>
<div class="deck">
<section class="panel cast-panel" aria-label="Cast and hook">
<div class="row">
<label>Cast power <select id="cast-power"><option value="short">Short</option><option value="medium" selected>Medium</option><option value="long">Long</option></select></label>
<button type="button" id="cast">Cast</button>
<button type="button" id="hook">Hook</button>
</div>
<p id="cast-feedback" role="status"></p>
</section>
<section class="panel" aria-label="Reel">
<div id="reel" aria-hidden="true">Reel<small>Draw circles</small></div>
<button type="button" id="reel-hold" class="key">Hold to reel</button>
<p id="bite" role="status"></p>
</section>
<section class="panel game-panel" aria-label="Game controls">
<div class="pad" aria-label="Directions">
<button type="button" class="up" data-key="UP" aria-label="Up">↑</button>
<button type="button" class="left" data-key="LEFT" aria-label="Left">←</button>
<button type="button" class="down" data-key="DOWN" aria-label="Down">↓</button>
<button type="button" class="right" data-key="RIGHT" aria-label="Right">→</button>
</div>
<div class="game-keys" aria-label="Rod buttons">
<button type="button" class="key" data-key="A">A</button>
<button type="button" class="key" data-key="B">B</button>
<button type="button" class="key" data-key="X">X</button>
<button type="button" class="key" data-key="Y">Y</button>
<button type="button" class="key" data-key="START">Start</button>
</div>
</section>
</div>
</fieldset>
<dialog id="swing-dialog" aria-labelledby="swing-title">
<h2 id="swing-title">Motion settings</h2>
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
<p>Swing forward to see your score. Practice swings stay here.</p>
<p id="swing-result" role="status">Waiting for a swing.</p>
<progress id="swing-meter" max="100" value="0" aria-label="Practice swing score"></progress>
<label class="swing-threshold">Dead zone <output id="dead-output" for="dead-threshold"></output>
<input id="dead-threshold" type="range" min="0" max="100" step="1"></label>
<label class="swing-threshold">Medium starts at <output id="medium-output" for="medium-threshold"></output>
<input id="medium-threshold" type="range" min="0" max="100" step="1"></label>
<label class="swing-threshold">Long starts at <output id="long-output" for="long-threshold"></output>
<input id="long-threshold" type="range" min="0" max="100" step="1"></label>
<label class="swing-threshold">Steering sensitivity <output id="sensitivity-output" for="sensitivity"></output>
<input id="sensitivity" type="range" min="50" max="200" step="5"></label>
<label class="swing-threshold">Steering dead zone <output id="steering-dead-zone-output" for="steering-dead-zone"></output>
<input id="steering-dead-zone" type="range" min="0" max="50" step="1"></label>
<div class="row">
<button type="button" id="swing-defaults">Reset defaults</button>
<button type="button" id="swing-done">Done</button>
</div>
</dialog>
</main>
<script>
"use strict";
)HTML"
R"HTML(const byId = id => document.getElementById(id);
const controls = byId("controls");
const motionButton = byId("motion");
const motionStatus = byId("motion-status");
const canUseMotion = window.isSecureContext && !!window.DeviceMotionEvent;
const center = byId("center");
const swingButton = byId("swing-settings");
const swingDialog = byId("swing-dialog");
const swingResult = byId("swing-result");
const thresholdNames = ["dead", "medium", "long"];
const defaultThresholds = [20, 45, 75];
const thresholdKey = "hollycast.rod.swingThresholds";
const validThresholds = values => Array.isArray(values) && values.length === 3 &&
  values.every(Number.isInteger) && values[0] >= 0 && values[0] < values[1] &&
  values[1] < values[2] && values[2] <= 100;
let thresholds = defaultThresholds.slice();
try {
  const saved = JSON.parse(window.localStorage.getItem(thresholdKey));
  if (validThresholds(saved)) thresholds = saved;
} catch {
  // Private browsing or storage policy can make persistence unavailable.
}
const steeringKey = "hollycast.rod.steering";
const steeringDefaults = [100, 20];
const steeringIds = ["sensitivity", "steering-dead-zone"];
const validSteering = values => Array.isArray(values) && values.length === 2 &&
  values.every(Number.isInteger) && values[0] >= 50 && values[0] <= 200 &&
  values[1] >= 0 && values[1] <= 50;
let steeringSettings = steeringDefaults.slice();
try {
  const saved = JSON.parse(window.localStorage.getItem(steeringKey));
  if (validSteering(saved)) steeringSettings = saved;
} catch {
  // Storage is optional for live controls.
}
let practiceScore = null;
let waitForNeutral = false;
const bite = byId("bite");
const reel = byId("reel");
const reelHold = byId("reel-hold");
const holdButtons = [...document.querySelectorAll("[data-key], #reel-hold")];
const directions = ["UP", "DOWN", "LEFT", "RIGHT"];
const held = new Map();
const minCastSpeed = 130; // Degrees per second. Ignore drift and slow repositioning.
const minCastTravel = 5; // Degrees swept forward before a flick counts as a cast.
const castDuration = 510;
const clamp = (value, limit) => Math.max(-limit, Math.min(limit, value));
let socket, tickTimer, rodRoute;
let suspended = false, blockedSince;
let lastMotionTime = -Infinity;
let motionAngle, motionCos = 1, motionSin = 0;
let canSteer = false, canSwing = false;
let pitchZero = 0;
let motionEnabled = false;
let motionRequest = 0;
let lateralMotion = 0, sensorTime = -Infinity;
let motionZero = {x:0, y:0}, calibration, biteTimer;
// Keep every selected stroke above the game's minimum casting threshold.
const castPower = {short:0.4, medium:0.75, long:1};
let gesture, gestureStart = -Infinity;
let stroke, previousPitchTime = -Infinity, previousSpeed = 0;
let motionArmed = true;
let reelPointer = null, reelAngle = null, reelTime = -Infinity, reelSpeed = 0;
let lastRod = "", lastRodTime = -Infinity, displayedSpeed = 0;
let reelBounds;
const available = () => !controls.disabled && !suspended && !document.hidden;

function transportReady() {
  if (socket?.readyState !== WebSocket.OPEN) return false;
  const buffered = rodRoute.transport().bufferedAmount;
  if (buffered > 0) {
    const now = performance.now();
    blockedSince ??= now;
    if (buffered >= 1024 || now - blockedSince >= 250) {
      if (rodRoute.direct()) rodRoute.fallback();
      else pairing.lost("Connection stalled. Reconnect to Hollycast.");
      return false;
    }
  } else blockedSince = undefined;
  return true;
}

function send(message, encoded = JSON.stringify(message)) {
  if ((swingDialog.open || !available()) && message.t !== "rod" && message.t !== "release") return false;
  if (!transportReady()) return false;
  return rodRoute.send(message.t, encoded);
}

function castStrength(score) {
  if (score <= thresholds[0]) return "";
  if (score < thresholds[1]) return "short";
  if (score < thresholds[2]) return "medium";
  return "long";
}

function showPracticeScore() {
  byId("swing-meter").value = practiceScore ?? 0;
  if (practiceScore === null) {
    swingResult.textContent = "Waiting for a swing.";
    return;
  }
  const strength = castStrength(practiceScore);
  swingResult.textContent = practiceScore.toFixed(1) +
    "% · " + (strength ? strength[0].toUpperCase() + strength.slice(1) + " cast" : "Below cast threshold");
}

function updateThresholds() {
  for (const [index, name] of thresholdNames.entries()) {
    const slider = byId(name + "-threshold");
    slider.value = thresholds[index];
    byId(name + "-output").textContent = thresholds[index] + "%";
  }
  for (const [index, id] of steeringIds.entries()) {
    byId(id).value = steeringSettings[index];
    byId(id + "-output").textContent = steeringSettings[index] + "%";
  }
  showPracticeScore();
}

function saveThresholds() {
  updateThresholds();
  try { window.localStorage.setItem(thresholdKey, JSON.stringify(thresholds)); } catch {}
}

for (const [index, name] of thresholdNames.entries()) {
  byId(name + "-threshold").addEventListener("input", event => {
    // Keep the scale fixed so moving one threshold cannot shift another thumb.
    const lower = index === 0 ? 0 : thresholds[index - 1] + 1;
    const upper = index === 2 ? 100 : thresholds[index + 1] - 1;
    thresholds[index] = Math.max(lower, Math.min(upper, Number(event.target.value)));
    saveThresholds();
  });
}

for (const [index, id] of steeringIds.entries()) {
  byId(id).addEventListener("input", event => {
    steeringSettings[index] = Number(event.target.value);
    updateThresholds();
  });
  byId(id).addEventListener("change", saveSteeringSettings);
}
function saveSteeringSettings() {
  try { window.localStorage.setItem(steeringKey, JSON.stringify(steeringSettings)); } catch {}
}

phoneProfiles(byId, "hollycast.rod.profiles",
  () => ({thresholds:thresholds.slice(), steering:steeringSettings.slice()}), saved => {
    if (!validThresholds(saved.thresholds) || !validSteering(saved.steering)) return false;
    thresholds = saved.thresholds.slice();
    steeringSettings = saved.steering.slice();
    saveThresholds();
    saveSteeringSettings();
  });
swingButton.addEventListener("click", () => {
  if (controls.disabled || !motionEnabled || swingDialog.open) return;
  releaseInputs();
  practiceScore = null;
  updateThresholds();
  swingDialog.showModal();
});
byId("swing-defaults").addEventListener("click", () => {
  thresholds = defaultThresholds.slice();
  steeringSettings = steeringDefaults.slice();
  saveThresholds();
  saveSteeringSettings();
});
function closeSwingSettings() {
  resetStroke();
  waitForNeutral = true;
  lateralMotion = 0;
  sensorTime = -Infinity;
  swingDialog.close();
}
byId("swing-done").addEventListener("click", closeSwingSettings);
swingDialog.addEventListener("cancel", event => {
  event.preventDefault();
  closeSwingSettings();
});

function resetStroke() {
  stroke = undefined;
  previousPitchTime = -Infinity;
  previousSpeed = 0;
  motionArmed = true;
}

function startCast(strength, now) {
  if (!send({t:"cast", power:castPower[strength]})) return;
  gesture = "cast";
  gestureStart = now;
  byId("cast-feedback").textContent = strength[0].toUpperCase() + strength.slice(1) + " cast";
}

function publish() {
  const now = performance.now();
  if (!transportReady()) return;
  if (available() && motionEnabled && (calibration ? now - calibration.start > 3000 : now - lastMotionTime > 2000)) {
    stopMotion();
    motionStatus.textContent = "No usable motion data. Use the touch controls or enable motion to retry.";
  }
  const elapsed = now - gestureStart;
  const playing = available() && !swingDialog.open;
  const hook = playing && gesture === "hook" && elapsed < 110 ? -1 : 0;
  const coast = Math.max(0, 1 - Math.max(0, now - reelTime - 40) / 80);
  const speed = !playing ? 0 : held.has(reelHold) ? 0.65 : Math.round(reelSpeed * coast * 100) / 100;
  if (displayedSpeed !== speed) {
    displayedSpeed = speed;
    reel.style.setProperty("--winding", Math.round(speed * 100) + "%");
  }
  const steering = playing && elapsed >= castDuration && !stroke && now - sensorTime < 120;
  const rod = {t:"rod", x:steering ? lateralMotion : 0, y:hook, z:hook, reel:speed};
  const encoded = JSON.stringify(rod);
  if ((encoded !== lastRod || now - lastRodTime >= 100) && send(rod, encoded)) {
    lastRod = encoded;
    lastRodTime = now;
  }
}

function trackPitch(pitch, sampleTime, now) {
  const speed = -pitch;
  const dt = sampleTime - previousPitchTime;
  const prior = previousSpeed;
  previousSpeed = speed;
  previousPitchTime = sampleTime;
  if (dt <= 0 || dt > 80) stroke = undefined;
  if (Math.abs(pitch) <= 35) {
    motionArmed = true;
    waitForNeutral = false;
  }
  if (waitForNeutral || !motionArmed || (gesture === "cast" && now - gestureStart < castDuration)) return;

  if (speed > minCastSpeed) {
    if (!stroke) stroke = {degrees:0, ms:0, samples:0};
    ++stroke.samples;
  }
  if (stroke && dt > 0 && dt <= 80) {
    // Integrate angular velocity over the part of the sample interval above
    // the dead zone. This gives the same wrist travel at different sensor rates.
    const high = Math.max(prior, speed);
    const low = Math.min(prior, speed);
    if (high > minCastSpeed) {
      const ms = low >= minCastSpeed ? dt : dt * (high - minCastSpeed) / (high - low);
      stroke.degrees += (high + Math.max(low, minCastSpeed)) * 0.5 * ms / 1000;
      stroke.ms += ms;
    }
  }
  if (stroke && (speed <= minCastSpeed || stroke.ms >= 220)) {
    const completed = stroke;
    stroke = undefined;
    let score = 0;
    if (completed.samples >= 2 && completed.degrees >= minCastTravel) {
      // Score the whole forward stroke. A single fast sample during a small
      // wrist movement should not send the same cast as a full swing.
      const travel = Math.min(1, (completed.degrees - minCastTravel) / (90 - minCastTravel));
      const meanSpeed = 1000 * completed.degrees / completed.ms;
      const pace = Math.min(1, Math.max(0, (meanSpeed - minCastSpeed) / (1200 - minCastSpeed)));
      score = 100 * (0.6 * travel + 0.4 * pace);
      motionArmed = Math.abs(pitch) <= 35;
    }
    if (swingDialog.open) {
      practiceScore = score;
      showPracticeScore();
    } else {
      const strength = castStrength(score);
      if (strength) startCast(strength, now);
    }
  }
}

)HTML"
R"HTML(function onMotion(event) {
  if (!available()) return;
  const acceleration = event.acceleration;
  const rate = event.rotationRate;
  const hasAcceleration = Number.isFinite(acceleration?.x) && Number.isFinite(acceleration?.y);
  const hasRotation = Number.isFinite(rate?.alpha) && Number.isFinite(rate?.beta);
  if (!hasAcceleration && !hasRotation) return;

  // DeviceMotion supplies gravity-free acceleration in screen coordinates at
  // the natural orientation. Rotate the in-plane axes with the UI.
  const angle = (screen.orientation?.angle ?? window.orientation ?? 0) * Math.PI / 180;
  const now = performance.now();
  if (angle !== motionAngle) {
    if (motionAngle !== undefined) recenter();
    motionAngle = angle;
    motionCos = Math.cos(angle);
    motionSin = Math.sin(angle);
  }
  lastMotionTime = now;
  // Chromium and iOS WebKit expose gyroscope X/Y as rotationRate.alpha/beta.
  const measuredPitch = hasRotation ? rate.alpha * motionCos + rate.beta * motionSin : 0;
  if (calibration) {
    if ((hasAcceleration && Math.hypot(acceleration.x, acceleration.y) > 6) ||
        (hasRotation && Math.hypot(rate.alpha, rate.beta) > 35)) {
      calibration.stillSince = now;
      calibration.samples = calibration.accelerationSamples = calibration.rotationSamples = 0;
      calibration.x = calibration.y = calibration.pitch = 0;
      return;
    }
    if (hasAcceleration) {
      calibration.x += acceleration.x;
      calibration.y += acceleration.y;
      ++calibration.accelerationSamples;
    }
    if (hasRotation) {
      calibration.pitch += measuredPitch;
      ++calibration.rotationSamples;
    }
    ++calibration.samples;
    if (now - calibration.stillSince < 150 || calibration.samples < 3) return;
    const count = calibration.accelerationSamples;
    motionZero = {x:count ? calibration.x / count : 0, y:count ? calibration.y / count : 0};
    canSteer = count > 0;
    canSwing = calibration.rotationSamples > 0;
    pitchZero = canSwing ? calibration.pitch / calibration.rotationSamples : 0;
    calibration = undefined;
    showMotionReady();
    return;
  }
  if (hasAcceleration) {
    const x = acceleration.x - motionZero.x;
    const y = acceleration.y - motionZero.y;
    const lateral = clamp((x * motionCos + y * motionSin) * steeringSettings[0] / 1600, 1);
    lateralMotion = Math.abs(lateral) <= steeringSettings[1] / 100 ? 0 : Math.round(lateral * 100) / 100;
    sensorTime = now;
  }
  if (hasRotation) {
    const pitch = measuredPitch - pitchZero;
    // A backswing can include sideways acceleration. Keep the rod still
    // during windup, including when the player pauses before casting.
    if (pitch >= minCastSpeed) lateralMotion = 0;
    trackPitch(pitch, Number.isFinite(event.timeStamp) ? event.timeStamp : now, now);
  }
  if ((hasAcceleration && !canSteer) || (hasRotation && !canSwing)) {
    canSteer ||= hasAcceleration;
    canSwing ||= hasRotation;
    showMotionReady();
  }
}

function showMotionReady() {
  motionStatus.textContent = canSwing
    ? "Motion ready. Swing forward to cast." + (canSteer ? "" : " Use the arrows to steer.")
    : "Motion ready for steering. Use Cast and Hook for touch input.";
}

function recenter() {
  resetStroke();
  lateralMotion = 0;
  sensorTime = -Infinity;
  const now = performance.now();
  calibration = {start:now, stillSince:now, x:0, y:0, pitch:0, samples:0, accelerationSamples:0, rotationSamples:0};
  motionStatus.textContent = "Hold the phone upright, screen facing you. Keep still to center motion.";
}

center.addEventListener("click", recenter);

function stopMotion() {
  ++motionRequest;
  window.removeEventListener("devicemotion", onMotion);
  motionEnabled = false;
  motionAngle = undefined;
  motionButton.disabled = false;
  lateralMotion = 0;
  sensorTime = -Infinity;
  calibration = undefined;
  resetStroke();
  gestureStart = -Infinity;
  center.hidden = true;
  swingButton.hidden = true;
  if (swingDialog.open) closeSwingSettings();
  motionButton.textContent = "Enable motion";
}

motionButton.addEventListener("click", async () => {
  if (motionEnabled) {
    stopMotion();
    publish();
    motionStatus.textContent = "Tap Cast or Hook for touch controls.";
    return;
  }
  if (!canUseMotion || !available() || motionButton.disabled) return;
  motionButton.disabled = true;
  const motion = window.DeviceMotionEvent;
  const request = ++motionRequest;
  motionStatus.textContent = "Starting motion sensors…";
  try {
    if (typeof motion.requestPermission === "function" && await motion.requestPermission() !== "granted")
      throw new Error("Motion permission denied");
  } catch {
    if (request === motionRequest) motionStatus.textContent = "Allow motion sensors for this site and tap Enable motion again, or use Cast and Hook.";
    return;
  } finally {
    if (request === motionRequest) motionButton.disabled = false;
  }
  if (request !== motionRequest || controls.disabled || document.hidden) return;
  motionEnabled = true;
  swingButton.hidden = false;
  motionButton.textContent = "Disable motion";
  center.hidden = false;
  recenter();
  window.addEventListener("devicemotion", onMotion);
});

for (const id of ["cast", "hook"]) {
  byId(id).addEventListener("click", () => {
    if (!available() || swingDialog.open || !transportReady()) return;
    resetStroke();
    waitForNeutral = true;
    const now = performance.now();
    if (id === "cast") {
      const selected = byId("cast-power").value;
      startCast(Object.hasOwn(castPower, selected) ? selected : "medium", now);
    } else {
      gesture = "hook";
      gestureStart = now;
      byId("cast-feedback").textContent = "Hook set";
    }
    publish();
  });
}

)HTML"
R"HTML(function updateReel(event) {
  const box = reelBounds;
  const x = event.clientX - box.left - box.width / 2;
  const y = event.clientY - box.top - box.height / 2;
  const now = performance.now();
  if (Math.hypot(x, y) < Math.min(box.width, box.height) * 0.18) {
    reelAngle = null;
    reelSpeed = 0;
  } else {
    const angle = Math.atan2(y, x);
    const elapsed = now - reelTime;
    if (reelAngle !== null && elapsed > 0 && elapsed < 120) {
      const delta = angle - reelAngle;
      // Wrap through the atan2 seam before calculating speed.
      const radians = Math.abs(Math.atan2(Math.sin(delta), Math.cos(delta)));
      const speed = Math.min(1, radians * 1000 / elapsed / (4 * Math.PI));
      // Dampen fast position changes without slowing the first useful stroke.
      reelSpeed = reelSpeed === 0 ? speed : reelSpeed + (speed - reelSpeed) * (1 - Math.exp(-elapsed / 32));
    } else reelSpeed = 0;
    reelAngle = angle;
  }
  reelTime = now;
}

function resetReel() {
  displayedSpeed = 0;
  reel.style.setProperty("--winding", "0%");
  reelPointer = null;
  reelBounds = undefined;
  reelAngle = null;
  reelTime = -Infinity;
  reelSpeed = 0;
  delete reel.dataset.down;
}

reel.addEventListener("pointerdown", event => {
  if (!available() || swingDialog.open || reelPointer !== null || event.button !== 0) return;
  reel.setPointerCapture(event.pointerId);
  reelPointer = event.pointerId;
  reelBounds = reel.getBoundingClientRect();
  reel.dataset.down = "true";
  updateReel(event);
});
reel.addEventListener("pointermove", event => {
  if (event.pointerId === reelPointer) updateReel(event);
});
for (const type of ["pointerup", "pointercancel", "lostpointercapture"]) {
  reel.addEventListener(type, event => {
    if (event.pointerId !== reelPointer) return;
    resetReel();
    publish();
  });
}

function updateButton(button, pressed) {
  button.dataset.down = String(pressed);
  const key = button.dataset.key;
  if (!key) {
    publish();
    return;
  }
  send({t:"btn", k:key, p:Number(pressed)});
  if (directions.includes(key)) {
    const active = name => Number(holdButtons.some(item => item.dataset.key === name && held.has(item)));
    send({t:"stick", x:active("RIGHT") - active("LEFT"), y:active("DOWN") - active("UP")});
  }
}

for (const button of holdButtons) {
  const press = source => {
    if (!available() || swingDialog.open || held.has(button) || !transportReady()) return;
    held.set(button, source);
    updateButton(button, true);
  };
  const release = source => {
    if (held.get(button) !== source) return;
    held.delete(button);
    updateButton(button, false);
  };
  button.addEventListener("pointerdown", event => {
    if (event.button !== 0 || !available() || held.has(button)) return;
    button.setPointerCapture(event.pointerId);
    press(event.pointerId);
  });
  for (const type of ["pointerup", "pointercancel", "lostpointercapture"])
    button.addEventListener(type, event => release(event.pointerId));
  button.addEventListener("keydown", event => {
    if (event.key !== " " && event.key !== "Enter") return;
    event.preventDefault();
    if (!event.repeat) press(event.key);
  });
  button.addEventListener("keyup", event => release(event.key));
  button.addEventListener("blur", () => {
    if (typeof held.get(button) === "string") release(held.get(button));
  });
  // Assistive technology can activate a button without any pointer or key events.
  button.addEventListener("click", event => {
    if (event.detail !== 0 || held.has(button)) return;
    const activation = Symbol();
    press(activation);
    setTimeout(() => release(activation), 110);
  });
}

function releaseInputs() {
  for (const button of held.keys()) delete button.dataset.down;
  held.clear();
  resetReel();
  lateralMotion = 0;
  sensorTime = -Infinity;
  gestureStart = -Infinity;
  resetStroke();
  waitForNeutral = true;
  if (calibration) recenter();
  byId("cast-feedback").textContent = "";
  clearTimeout(biteTimer);
  bite.textContent = "";
  lastRod = "";
  navigator.vibrate?.(0);
  send({t:"release"});
}

function disconnect() {
  releaseInputs();
  pairing.lost("Disconnected. Enter the PIN to reconnect.", false);
}

function resetConnection() {
  clearInterval(tickTimer);
  const old = socket;
  socket = undefined;
  rodRoute?.close();
  rodRoute = undefined;
  old?.close();
  blockedSince = undefined;
  releaseInputs();
  stopMotion();
  controls.disabled = true;
  controls.hidden = true;
  byId("pair").hidden = false;
  byId("connect").disabled = false;
}

function suspendInputs() {
  if (suspended) return;
  suspended = true;
  releaseInputs();
}
function resumeInputs() {
  if (document.hidden || !document.hasFocus() || !suspended) return;
  suspended = false;
  if (motionEnabled) recenter();
  publish();
}
window.addEventListener("blur", suspendInputs);
window.addEventListener("focus", resumeInputs);
window.addEventListener("pagehide", disconnect);
window.addEventListener("resize", () => {
  if (reelPointer !== null) {
    resetReel();
    publish();
  }
});
document.addEventListener("visibilitychange", () => {
  if (document.hidden) suspendInputs();
  else resumeInputs();
});
byId("disconnect").addEventListener("click", disconnect);

)HTML"
R"HTML(// Use the existing socket for signaling and rumble. A fence orders the
// last socket input before the first reliable, ordered data-channel input.
function createRodRoute(connection, player) {
  let peer, channel, pending = false, direct = false, fenceTimer;
  let signaling = Promise.resolve();
  const candidates = [], queued = [];
  const active = () => socket === connection && connection.readyState === WebSocket.OPEN;
  const signal = obj => { if (active()) connection.send(JSON.stringify(obj)); };
  const transport = () => direct ? channel : connection;
  function showRoute() {
    const label = direct ? "Direct Wi-Fi" : location.protocol === "https:" ? "Cloudflare fallback" : "Local Wi-Fi";
    byId("status").textContent = "Player " + (player + 1) + " · " + label;
  }
  function close() {
    clearTimeout(fenceTimer);
    queued.length = candidates.length = 0;
    pending = direct = false;
    const old = peer;
    channel = peer = undefined;
    old?.close();
  }
  function fallback(resume = false) {
    const switched = pending || direct;
    close();
    if (!active()) return;
    blockedSince = undefined;
    if (resume || switched) {
      signal({t:resume ? "phone-resume" : "rod-route-fallback"});
      releaseInputs();
    }
    showRoute();
  }
  function send(type, encoded) {
    if (pending) {
      if (type === "release") queued.length = 0;
      if (type === "rod" && queued.at(-1)?.type === type) queued.pop();
      if (queued.length >= 24) { fallback(); return false; }
      queued.push({type, encoded});
      return true;
    }
    if (direct && channel.readyState !== "open") { fallback(); return false; }
    const target = transport();
    if (type === "rod" && target.bufferedAmount > 0) return false;
    try { target.send(encoded); return true; }
    catch {
      if (direct) fallback();
      else pairing.lost("Connection interrupted. Reconnect to Hollycast.");
      return false;
    }
  }
  async function negotiate(pc, message) {
    if (pc !== peer) return;
    if (message.kind === "offer") {
      await pc.setRemoteDescription({type:"offer", sdp:message.sdp});
      if (pc !== peer) return;
      for (const candidate of candidates.splice(0)) await pc.addIceCandidate(candidate);
      await pc.setLocalDescription(await pc.createAnswer());
      if (pc === peer) signal({t:"rtc", kind:"answer", sdp:pc.localDescription.sdp});
    } else if (message.kind === "candidate" && message.candidate) {
      const ice = {candidate:message.candidate, sdpMid:message.mid};
      if (pc.remoteDescription) await pc.addIceCandidate(ice);
      else if (candidates.length < 64) candidates.push(ice);
    }
  }
  function handle(message) {
    if (message?.t === "phone-neutral") fallback(true);
    else if (message?.t === "rtc-ready" && !peer && window.RTCPeerConnection) {
      try { peer = new window.RTCPeerConnection({iceServers:[]}); } catch { return true; }
      const pc = peer;
      pc.onicecandidate = ({candidate}) => {
        if (pc === peer && candidate) signal({t:"rtc", kind:"candidate", candidate:candidate.candidate, mid:candidate.sdpMid});
      };
      pc.oniceconnectionstatechange = () => {
        if (pc === peer && ["failed","closed"].includes(pc.iceConnectionState)) fallback();
      };
      pc.ondatachannel = event => {
        if (pc !== peer || channel || event.channel.label !== "input") return;
        channel = event.channel;
        const start = () => {
          if (pc !== peer || !active() || pending || direct) return;
          pending = true;
          signal({t:"rod-route-fence"});
          fenceTimer = setTimeout(fallback, 250);
        };
        channel.onopen = start;
        channel.onclose = () => { if (pc === peer) fallback(); };
        if (channel.readyState === "open") start();
      };
    } else if (message?.t === "rtc" && peer) {
      const pc = peer;
      signaling = signaling.then(() => negotiate(pc, message)).catch(() => { if (pc === peer) fallback(); });
    } else if (message?.t === "rod-route-ready" && pending && channel?.readyState === "open") {
      clearTimeout(fenceTimer);
      pending = false;
      direct = true;
      showRoute();
      for (const input of queued.splice(0)) {
        if (!direct) break;
        send(input.type, input.encoded);
      }
      lastRod = "";
      publish();
    } else return false;
    return true;
  }
  showRoute();
  return {transport, direct:() => direct, fallback, close, send, handle};
}

const pairing = phonePairing(byId("status"), (result, opened) => {
  const protocol = location.protocol === "https:" ? "wss:" : "ws:";
  const connection = new WebSocket(protocol + "//" + location.host + "/ws");
  socket = connection;
  connection.addEventListener("open", () => {
    if (socket !== connection || !opened()) return;
    rodRoute = createRodRoute(connection, result.player);
    suspended = document.hidden;
    byId("pin").value = "";
    byId("pair").hidden = true;
    motionButton.hidden = !canUseMotion;
    motionStatus.textContent = !window.isSecureContext
      ? "Touch controls only. For motion, turn off the phone rod in Hollycast, select Motion via Cloudflare, turn it back on and scan the new QR code."
      : canUseMotion ? "Tap Enable motion for a wrist cast, or use Cast and Hook."
      : "This browser does not provide motion sensors. Use Cast and Hook.";
    controls.hidden = false;
    controls.disabled = false;
    publish();
    tickTimer = setInterval(publish, 34);
  });
  connection.addEventListener("message", event => {
    if (socket !== connection || !rodRoute) return;
    if (typeof event.data !== "string") return;
    let message;
    try { message = JSON.parse(event.data); } catch { return; }
    if (rodRoute.handle(message) || !available() || !document.hasFocus()) return;
    if (message?.t !== "rumble" || !Number.isFinite(message.duration)) return;
    const duration = Math.max(0, Math.min(1000, message.duration));
    navigator.vibrate?.(duration);
    if (duration === 0) return;
    clearTimeout(biteTimer);
    bite.textContent = "Rod vibrating";
    biteTimer = setTimeout(() => { bite.textContent = ""; }, Math.max(600, duration));
  });
  connection.addEventListener("close", () => {
    if (socket === connection) pairing.lost("Disconnected from Hollycast. Rescan the QR code or enter the PIN to reconnect.");
  });
}, resetConnection);

function pair() {
  if (byId("connect").disabled) return;
  byId("connect").disabled = true;
  const body = {pin:byId("pin").value.trim()};
  if (byId("player").value !== "") body.player = Number(byId("player").value);
  pairing.connect(body);
}

byId("pair").addEventListener("submit", event => {
  event.preventDefault();
  pair();
});

const player = new URLSearchParams(location.search).get("player");
if (/^[0-3]$/.test(player)) byId("player").value = player;
const pin = new URLSearchParams(location.hash.slice(1)).get("pin");
if (pin) {
  history.replaceState(null, "", location.pathname + location.search);
  byId("pin").value = pin;
  pair();
}
</script>
</body>
</html>)HTML";

} // namespace remoteplay
