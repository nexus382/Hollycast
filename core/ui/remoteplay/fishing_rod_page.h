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
<meta name="theme-color" content="#112822">
<title>Hollycast Fishing Rod</title>
<style>
:root{color-scheme:dark;font:1rem system-ui,sans-serif;background:#112822;color:#f4fff8}
*{box-sizing:border-box}
body{margin:0}
main{max-width:36rem;margin:auto;padding:max(1rem,env(safe-area-inset-top)) max(1rem,env(safe-area-inset-right)) max(1rem,env(safe-area-inset-bottom)) max(1rem,env(safe-area-inset-left))}
h1{font-size:1.65rem;margin:0 0 .5rem}
p{margin:.55rem 0}
button,select,input{font:inherit;color:inherit;background:#24473d;border:1px solid #729b89;border-radius:.65rem;min-height:3rem;padding:.35rem .7rem}
button:enabled{cursor:pointer}
button:disabled{opacity:.5}
button:focus-visible,input:focus-visible,select:focus-visible{outline:3px solid #e9c871;outline-offset:2px}
button:active,[data-down="true"]{background:#a7d7ac;color:#112822}
form,.row{display:flex;flex-wrap:wrap;align-items:end;gap:.5rem;margin:.75rem 0}
form[hidden]{display:none}
label{display:grid;gap:.25rem}
#pin{width:7rem}
fieldset{border:0;margin:0;padding:0;min-width:0}
#reel{display:grid;place-content:center;text-align:center;width:min(55vw,12rem);aspect-ratio:1;margin:.75rem auto;border:.7rem dashed #a7d7ac;border-radius:50%;background:#18362d;touch-action:none;user-select:none}
#reel[data-down="true"]{border-color:#e9c871}
#bite{min-height:1.5em;text-align:center;font-weight:bold;color:#e9c871}
@media(max-height:740px){
  #reel{width:min(43vw,9.5rem);margin:.45rem auto}
  .row{margin:.4rem 0}
}
#reel small{display:block;color:#b9d0c4}
.pad{display:grid;grid-template-columns:repeat(3,minmax(3rem,1fr));gap:.35rem;max-width:17rem;margin:auto}
.pad button,.key{touch-action:none;user-select:none}
.up{grid-column:2}
.left{grid-column:1;grid-row:2}
.down{grid-column:2;grid-row:3}
.right{grid-column:3;grid-row:2}
.keys{justify-content:center}
dialog{width:min(26rem,calc(100% - 2rem));max-height:calc(100% - 2rem);padding:1rem;border:1px solid #729b89;border-radius:.8rem;background:#18362d;color:inherit}
dialog::backdrop{background:#081a15bb}
dialog h2{margin:0;font-size:1.25rem}
.swing-threshold{margin:.8rem 0;grid-template-columns:1fr auto}
.swing-threshold input{grid-column:1 / -1;width:100%;margin:0;padding:0;accent-color:#a7d7ac}
#swing-result{min-height:1.5em;font-weight:bold;color:#e9c871}
</style>
</head>
<body>
<main>
<h1>Hollycast Fishing Rod</h1>
<p id="status" role="status">Enter the PIN shown in Hollycast.</p>
<form id="pair">
<label>PIN <input id="pin" inputmode="numeric" autocomplete="off" type="password" required></label>
<label>Player <select id="player"><option value="">Auto</option><option value="0">1</option><option value="1">2</option><option value="2">3</option><option value="3">4</option></select></label>
<button id="connect">Connect</button>
</form>
<fieldset id="controls" aria-label="Fishing rod controls" disabled hidden>
<div class="row keys">
<button type="button" id="motion">Enable motion</button>
<button type="button" id="center" hidden>Recenter</button>
<button type="button" id="swing-settings" hidden>Swing settings</button>
<button type="button" id="disconnect">Disconnect</button>
</div>
<p id="motion-status" role="status">Tap Cast or Hook for touch controls.</p>
<div class="row keys">
<button type="button" id="cast">Cast</button>
<button type="button" id="hook">Hook</button>
</div>
<p id="bite" role="status"></p>
<div id="reel" aria-hidden="true">Reel<small>Draw circles here</small></div>
<div class="row keys"><button type="button" id="reel-hold" class="key">Hold to reel</button></div>
<div class="pad" aria-label="Directions">
<button type="button" class="up" data-key="UP" aria-label="Up">↑</button>
<button type="button" class="left" data-key="LEFT" aria-label="Left">←</button>
<button type="button" class="down" data-key="DOWN" aria-label="Down">↓</button>
<button type="button" class="right" data-key="RIGHT" aria-label="Right">→</button>
</div>
<div class="row keys" aria-label="Rod buttons">
<button type="button" class="key" data-key="A">A</button>
<button type="button" class="key" data-key="B">B</button>
<button type="button" class="key" data-key="X">X</button>
<button type="button" class="key" data-key="Y">Y</button>
<button type="button" class="key" data-key="START">Start</button>
</div>
</fieldset>
<dialog id="swing-dialog" aria-labelledby="swing-title">
<h2 id="swing-title">Swing settings</h2>
<p>Swing forward to see your score. Practice swings stay here.</p>
<p id="swing-result" role="status">Waiting for a swing.</p>
<label class="swing-threshold">Dead zone <output id="dead-output" for="dead-threshold"></output>
<input id="dead-threshold" type="range" min="0" max="100" step="1"></label>
<label class="swing-threshold">Medium starts at <output id="medium-output" for="medium-threshold"></output>
<input id="medium-threshold" type="range" min="0" max="100" step="1"></label>
<label class="swing-threshold">Long starts at <output id="long-output" for="long-threshold"></output>
<input id="long-threshold" type="range" min="0" max="100" step="1"></label>
<p>Short starts just above the dead zone.</p>
<div class="row">
<button type="button" id="swing-defaults">Reset defaults</button>
<button type="button" id="swing-done">Done</button>
</div>
</dialog>
</main>
<script>
"use strict";
const byId = id => document.getElementById(id);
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
let thresholds = defaultThresholds.slice();
try {
  const saved = JSON.parse(window.localStorage.getItem(thresholdKey));
  if (Array.isArray(saved) && saved.length === 3 && saved.every(Number.isInteger) &&
      saved[0] >= 0 && saved[0] < saved[1] && saved[1] < saved[2] && saved[2] <= 100)
    thresholds = saved;
} catch {
  // Private browsing or storage policy can make persistence unavailable.
}
let practiceScore = null;
let waitForNeutral = false;
const bite = byId("bite");
const reel = byId("reel");
const holdButtons = [...document.querySelectorAll("[data-key], #reel-hold")];
const directions = ["UP", "DOWN", "LEFT", "RIGHT"];
const held = new Map();
const motionDeadZone = 0.2;
const minCastSpeed = 130; // Degrees per second. Ignore drift and slow repositioning.
const minCastTravel = 5; // Degrees swept forward before a flick counts as a cast.
const castDuration = 510;
const clamp = (value, limit) => Math.max(-limit, Math.min(limit, value));
let socket, tickTimer;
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
let lastRod = "", lastRodTime = -Infinity;

function send(message) {
  if (swingDialog.open && message.t !== "rod" && message.t !== "release") return;
  if (socket?.readyState === WebSocket.OPEN) socket.send(JSON.stringify(message));
}

function castStrength(score) {
  if (score <= thresholds[0]) return "";
  if (score < thresholds[1]) return "short";
  if (score < thresholds[2]) return "medium";
  return "long";
}

function showPracticeScore() {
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

swingButton.addEventListener("click", () => {
  if (controls.disabled || !motionEnabled || swingDialog.open) return;
  releaseInputs();
  practiceScore = null;
  updateThresholds();
  swingDialog.showModal();
});
byId("swing-defaults").addEventListener("click", () => {
  thresholds = defaultThresholds.slice();
  saveThresholds();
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
  gesture = "cast";
  gestureStart = now;
  send({t:"cast", power:castPower[strength]});
  if (motionEnabled) motionStatus.textContent = "Last cast: " + strength + ".";
}

function publish() {
  const now = performance.now();
  if (calibration && now - calibration.start > 3000) {
    stopMotion();
    motionStatus.textContent = "No usable motion data. Use Cast and Hook, or enable motion to try again.";
  }
  const elapsed = now - gestureStart;
  const playing = !swingDialog.open;
  const hook = playing && gesture === "hook" && elapsed < 110 ? -1 : 0;
  const speed = !playing ? 0 : held.has(byId("reel-hold")) ? 0.65 : now - reelTime < 120 ? reelSpeed : 0;
  const steering = playing && elapsed >= castDuration && !stroke && now - sensorTime < 120;
  const rod = {t:"rod", x:steering ? lateralMotion : 0, y:hook, z:hook, reel:speed};
  const encoded = JSON.stringify(rod);
  if (encoded !== lastRod || now - lastRodTime >= 200) {
    send(rod);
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
  if (Math.abs(pitch) < minCastSpeed) {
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
      motionArmed = speed <= minCastSpeed;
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
  if (controls.disabled || document.hidden) return;
  const acceleration = event.acceleration;
  if (![acceleration?.x, acceleration?.y].every(Number.isFinite)) return;

  // DeviceMotion supplies gravity-free acceleration in screen coordinates at
  // the natural orientation. Rotate the in-plane axes with the UI.
  const angle = (screen.orientation?.angle ?? window.orientation ?? 0) * Math.PI / 180;
  const now = performance.now();
  if (calibration) {
    calibration.sum.x += acceleration.x;
    calibration.sum.y += acceleration.y;
    ++calibration.samples;
    if (now - calibration.start < 150 || calibration.samples < 3) return;
    motionZero = {
      x:calibration.sum.x / calibration.samples,
      y:calibration.sum.y / calibration.samples
    };
    calibration = undefined;
    motionStatus.textContent = "Motion ready. Swing forward for a short, medium or long cast. Tap Hook to set the hook.";
    return;
  }
  const x = acceleration.x - motionZero.x;
  const y = acceleration.y - motionZero.y;
  const lateral = clamp((x * Math.cos(angle) + y * Math.sin(angle)) / 16, 1);
  lateralMotion = Math.abs(lateral) <= motionDeadZone ? 0 : Math.round(lateral * 100) / 100;
  sensorTime = now;
  const rate = event.rotationRate;
  // Chromium and iOS WebKit expose gyroscope X/Y as rotationRate.alpha/beta.
  if (Number.isFinite(rate?.alpha) && Number.isFinite(rate?.beta)) {
    const pitch = rate.alpha * Math.cos(angle) + rate.beta * Math.sin(angle);
    // A backswing can include sideways acceleration. Keep the rod still
    // during windup, including when the player pauses before casting.
    if (pitch >= minCastSpeed) lateralMotion = 0;
    trackPitch(pitch, Number.isFinite(event.timeStamp) ? event.timeStamp : now, now);
  }
}

function recenter() {
  resetStroke();
  lateralMotion = 0;
  sensorTime = -Infinity;
  calibration = {start:performance.now(), sum:{x:0, y:0}, samples:0};
  motionStatus.textContent = "Hold the phone upright, screen facing you. Keep still to center motion.";
}

center.addEventListener("click", recenter);

function stopMotion() {
  ++motionRequest;
  window.removeEventListener("devicemotion", onMotion);
  motionEnabled = false;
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
  if (!canUseMotion) return;
  const motion = window.DeviceMotionEvent;
  const request = ++motionRequest;
  motionStatus.textContent = "Starting motion sensors…";
  try {
    if (typeof motion.requestPermission === "function" && await motion.requestPermission() !== "granted")
      throw new Error("Motion permission denied");
  } catch {
    if (request === motionRequest) motionStatus.textContent = "Allow motion sensors for this site and tap Enable motion again, or use Cast and Hook.";
    return;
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
    if (controls.disabled) return;
    resetStroke();
    const now = performance.now();
    if (id === "cast") startCast("medium", now);
    else {
      gesture = "hook";
      gestureStart = now;
    }
    publish();
  });
}

function updateReel(event) {
  const box = reel.getBoundingClientRect();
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
      reelSpeed = Math.round(Math.min(1, radians * 1000 / elapsed / (4 * Math.PI)) * 100) / 100;
    } else reelSpeed = 0;
    reelAngle = angle;
  }
  reelTime = now;
}

function resetReel() {
  reelPointer = null;
  reelAngle = null;
  reelTime = -Infinity;
  reelSpeed = 0;
  delete reel.dataset.down;
}

reel.addEventListener("pointerdown", event => {
  if (controls.disabled || reelPointer !== null || event.button !== 0) return;
  reel.setPointerCapture(event.pointerId);
  reelPointer = event.pointerId;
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
    if (controls.disabled || held.has(button)) return;
    held.set(button, source);
    updateButton(button, true);
  };
  const release = source => {
    if (held.get(button) !== source) return;
    held.delete(button);
    updateButton(button, false);
  };
  button.addEventListener("pointerdown", event => {
    if (event.button !== 0 || controls.disabled) return;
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
  if (calibration) recenter();
  clearTimeout(biteTimer);
  bite.textContent = "";
  lastRod = "";
  navigator.vibrate?.(0);
  send({t:"release"});
}

function disconnect() {
  releaseInputs();
  socket?.close();
}

function resetConnection(message) {
  clearInterval(tickTimer);
  socket = undefined;
  releaseInputs();
  stopMotion();
  controls.disabled = true;
  controls.hidden = true;
  byId("pair").hidden = false;
  byId("connect").disabled = false;
  byId("status").textContent = message;
}

window.addEventListener("blur", releaseInputs);
window.addEventListener("pagehide", disconnect);
document.addEventListener("visibilitychange", () => {
  if (document.hidden) releaseInputs();
});
byId("disconnect").addEventListener("click", disconnect);

async function pair() {
  if (byId("connect").disabled) return;
  byId("connect").disabled = true;
  byId("status").textContent = "Connecting to Hollycast…";
  const body = {pin:byId("pin").value.trim()};
  if (byId("player").value !== "") body.player = Number(byId("player").value);
  try {
    const response = await fetch("/api/login", {method:"POST", headers:{"Content-Type":"application/json"},
      body:JSON.stringify(body)});
    const result = await response.json();
    if (!response.ok) throw new Error(result.error || "Could not connect to Hollycast.");
    const protocol = location.protocol === "https:" ? "wss:" : "ws:";
    const connection = new WebSocket(protocol + "//" + location.host + "/ws");
    socket = connection;
    connection.addEventListener("open", () => {
      if (socket !== connection) return;
      byId("pin").value = "";
      byId("pair").hidden = true;
      byId("status").textContent = "Connected as Player " + (result.player + 1) + ".";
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
      if (socket !== connection || controls.disabled || document.hidden || !document.hasFocus()) return;
      if (typeof event.data !== "string") return;
      let message;
      try { message = JSON.parse(event.data); } catch { return; }
      if (message?.t !== "rumble" || !Number.isFinite(message.duration)) return;
      const duration = Math.max(0, Math.min(1000, message.duration));
      navigator.vibrate?.(duration);
      if (duration === 0) return;
      clearTimeout(biteTimer);
      bite.textContent = "Rod vibrating";
      biteTimer = setTimeout(() => { bite.textContent = ""; }, Math.max(600, duration));
    });
    connection.addEventListener("close", () => {
      if (socket === connection) resetConnection("Disconnected from Hollycast. Rescan the QR code or enter the PIN to reconnect.");
    });
  } catch (error) {
    resetConnection(error.message || "Could not connect to Hollycast.");
  }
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
