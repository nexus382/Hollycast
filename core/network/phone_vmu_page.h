// Copyright 2026 The Hollycast Authors
// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
namespace phone_vmu {
// Adjacent literals keep each chunk below MSVC's 16,380-byte limit.
inline constexpr char page[] = R"HTML(<!doctype html>
<html lang="en"><head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,viewport-fit=cover">
<meta name="theme-color" content="#e4e7dc"><meta name="referrer" content="no-referrer">
<title>Hollycast VMU</title>
<style>
:root {
  color-scheme: light;
  font-family: Arial, Helvetica, sans-serif;
  color: #46534c;
  background: #b1b3ae;
  --shell: #e2e0d4;
  --shell-light: #fbf8ed;
  --shell-edge: #b8b8ad;
  --seam: #8e8f82;
  --print: #555850;
  --logo: #b85938;
  --lcd: #9eb3a5;
  --key-light: #d1d9d9;
  --key-dark: #8e9d9f;
}
body[data-shell="smoke"] {
  --shell: #353a42; --shell-light: #616975; --shell-edge: #23262c;
  --seam: #12171c; --print: #edf0eb; --logo: #ff9568;
  --key-light: #808b94; --key-dark: #49545b;
}
body[data-shell="blue"] {
  --shell: #3585bc; --shell-light: #79c4e9; --shell-edge: #246291;
  --seam: #164568; --print: #112e45; --logo: #153c5c;
  --key-light: #d5ecf0; --key-dark: #86a9b8;
}
body[data-shell="lavender"] {
  --shell: #c6badb; --shell-light: #eee6f6; --shell-edge: #9f91ba;
  --seam: #766787; --print: #493d60; --logo: #775393;
  --key-light: #e2dae9; --key-dark: #a398b1;
}
* { box-sizing: border-box; -webkit-tap-highlight-color: transparent; }
/* Suppress double-tap zoom on the casing and overlays. */
html, body { margin: 0; width: 100%; height: 100%; overflow: hidden; overscroll-behavior: none; touch-action: manipulation; }
body { user-select: none; -webkit-user-select: none; }

/* The casing spans the safe viewport and leaves room for the status overlay. */
.device {
  position: fixed;
  inset: 0;
  display: grid;
  grid-template: var(--case-layout, "brand" auto "lcd" minmax(0, 1fr) "keys" clamp(178px, 29dvh, 254px) / minmax(0, 1fr));
  gap: clamp(8px, 1.8dvh, 16px);
  padding: max(8px, env(safe-area-inset-top)) max(clamp(13px, 4vw, 32px), env(safe-area-inset-right))
    max(var(--case-bottom, 29px), env(safe-area-inset-bottom)) max(clamp(13px, 4vw, 32px), env(safe-area-inset-left));
  border: 1px solid var(--seam);
  border-radius: 15px 15px 54px 54px / 15px 15px 28px 28px;
  background: var(--case-grain, none), linear-gradient(112deg, var(--shell-light), var(--shell) 28% 78%, var(--shell-edge));
  box-shadow: inset 3px 2px 4px #fff7, inset -4px -5px 7px #131b2744;
}
body[data-shell="blue"] .device {
  --case-grain: repeating-linear-gradient(90deg, #164d720b 0 11px, #b5e5fd19 12px 13px),
    radial-gradient(ellipse at 22% 0, #ddf7ff91, transparent 54%);
}
.device::before {
  content: '';
  position: absolute;
  pointer-events: none;
  inset: 60px 7px 6px;
  border: solid var(--seam);
  border-width: 0 1px 1px;
  border-radius: 3px 3px 47px 47px / 3px 3px 23px 23px;
  box-shadow: 0 1px 1px #fff7;
  opacity: .55;
}
.brand {
  grid-area: brand;
  display: flex;
  align-items: center;
  justify-content: center;
  gap: 5px;
  padding: 3px 0 9px;
  border-bottom: 1px solid var(--shell-edge);
  box-shadow: 0 1px 0 #fff5;
  color: var(--print);
  font-size: var(--brand-size, clamp(26px, 7vw, 39px));
  font-weight: 500;
  letter-spacing: -1.5px;
  line-height: 1;
}
.brand svg { width: 1.12em; height: 1.12em; flex: none; color: var(--logo); }
.screen {
  grid-area: lcd;
  display: grid;
  place-items: center;
  min-width: 0;
  min-height: 0;
  container-type: size;
}
.screen-bezel {
  width: min(100%, 545px);
  aspect-ratio: 1.17;
  display: grid;
  align-items: center;
  padding: clamp(7px, 1.8vw, 13px);
  border: 1px solid var(--seam);
  border-radius: 12px;
  background: linear-gradient(142deg, var(--shell-light), var(--shell-edge));
  box-shadow: 0 2px 1px #fff7, inset 2px 2px 1px #fff7, inset -1px -2px 3px #132a3431;
}
@supports (width: 1cqh) {
  .screen-bezel { width: min(100%, 117cqh, 545px); }
}
.lcd-glass {
  position: relative;
  aspect-ratio: 6 / 5;
  overflow: hidden;
  border: 1px solid #475c4f;
  border-radius: 6px;
  background: var(--lcd);
  box-shadow: 0 0 0 2px #43564860, 0 2px 1px #fff8;
  filter: contrast(var(--lcd-contrast, 1)) brightness(var(--lcd-brightness, 1));
}
.lcd-glass::after, body.lcd-grid .lcd-glass::before {
  content: '';
  position: absolute;
  inset: 0;
  border-radius: inherit;
  pointer-events: none;
}
.lcd-glass::after {
  background: linear-gradient(145deg, #fffff517, transparent 42%);
  box-shadow: inset 3px 4px 9px #253d3050, inset -1px -1px 2px #e0e9d45a;
}
body.lcd-grid .lcd-glass::before {
  z-index: 1;
  height: var(--lcd-grid-height, 80%);
  background-image: linear-gradient(90deg, #273d3340 1px, transparent 1px), linear-gradient(#273d3340 1px, transparent 1px);
  background-size: calc(100% / 48) calc(100% / var(--lcd-rows, 32));
}
.lcd-glass:has(canvas[height="40"]) { --lcd-grid-height: 100%; --lcd-rows: 40; }
canvas {
  display: block;
  width: 100%;
  height: 80%;
  background: var(--lcd);
  image-rendering: pixelated;
  image-rendering: crisp-edges;
  touch-action: manipulation;
}
canvas[height="40"] { height: 100%; }
canvas.rotated { transform: rotate(180deg); }
.lcd-icons {
  height: 20%;
  display: flex;
  align-items: center;
  justify-content: space-around;
  padding: 0 6%;
  color: #52705c;
  opacity: .25;
  pointer-events: none;
}
.lcd-icons svg { width: 13%; height: 64%; }
canvas[height="40"] + .lcd-icons { display: none; }

.hardware {
  grid-area: keys;
  display: grid;
  place-items: center;
  min-height: 0;
  container-type: size;
}
.pad {
  position: relative;
  width: min(100%, 510px);
  height: min(100%, 285px);
  display: grid;
  grid-template: "dpad system" minmax(58px, .8fr) "dpad actions" minmax(83px, 1fr)
    / minmax(132px, 1fr) minmax(132px, .92fr);
  align-items: center;
  gap: 6px 9px;
  padding-bottom: 12px;
}
/* The button layout stacks when a landscape casing is forced on a narrow screen. */
@container (max-width: 274px) {
  .pad {
    grid-template: "system system" 58px "dpad actions" minmax(132px, 1fr)
      / minmax(132px, 1fr) minmax(88px, .7fr);
    height: min(100%, 216px);
    padding-bottom: 0;
  }
  .system { justify-self: center; width: min(100%, 200px); }
  .pad::after { display: none; }
}
@container (max-width: 228px) {
  .pad {
    grid-template: "system" 58px "dpad" minmax(132px, 1fr) "actions" 76px / minmax(0, 1fr);
    height: min(100%, 340px);
  }
}
.pad::after {
  content: '';
  pointer-events: none;
  position: absolute;
  bottom: 1px;
  left: calc(50% - 21px);
  width: 42px;
  height: 8px;
  background: radial-gradient(circle, var(--seam) 1px, #fff4 1.2px 1.8px, transparent 2px) 0 0 / 6px 4px;
}
.system, .actions { display: flex; justify-content: space-between; gap: 3px; }
.system { grid-area: system; }
.actions { grid-area: actions; }
.system button, .actions button {
  position: relative;
  flex: 1;
  min-width: 44px;
  padding: 0;
  border: 0;
  border-radius: 8px;
  background: none;
  box-shadow: none;
  color: var(--print);
  touch-action: none;
}
.system button { height: 58px; }
.actions button { height: 72px; }
.key-label {
  position: absolute;
  left: 0; right: 0;
  pointer-events: none;
  font-weight: 700;
  line-height: 1;
}
.system .key-label {
  top: 2px;
  font-size: clamp(10px, 2.8vw, 14px);
  letter-spacing: -.25px;
  text-transform: uppercase;
}
.actions .key-label { bottom: 0; font-size: 19px; }
.system button::before, .actions button::before {
  content: '';
  position: absolute;
  left: 50%;
  transform: translateX(-50%);
  border-radius: 50%;
  border: 1px solid #536366;
  background: linear-gradient(150deg, var(--key-light), var(--key-dark));
  box-shadow: 0 0 0 3px var(--shell-edge), 0 3px 1px 1px #12232380,
    inset 1px 2px 2px #fff8, inset -1px -2px 3px #45595f65;
}
.system button::before { top: 21px; width: 26px; height: 26px; }
.actions button::before { top: 2px; width: clamp(42px, 12cqw, 50px); height: clamp(42px, 12cqw, 50px); }
.actions button[data-key="4"] { transform: translateY(5px); }
.actions button[data-key="5"] { transform: translateY(-5px); }
.hardware button:disabled { opacity: .55; }
.hardware button:is(.pressed, :active):not(:disabled)::before {
  margin-top: 2px;
  background: var(--key-dark);
  box-shadow: 0 0 0 3px var(--shell-edge), inset 1px 2px 3px #22343e80;
}
.dpad {
  grid-area: dpad;
  justify-self: center;
  position: relative;
  width: min(100%, clamp(132px, 38cqw, 179px));
  aspect-ratio: 1;
}
.dpad::before {
  content: '';
  position: absolute;
  inset: 0;
  border-radius: 50%;
  background: linear-gradient(143deg, var(--seam), var(--shell-edge) 85%);
  border: 1px solid var(--seam);
  box-shadow: 0 0 0 3px var(--shell-edge), 0 1px 1px 3px #fff7, inset 2px 3px 5px #13222766;
}
.dpad-face {
  position: absolute;
  inset: 0;
  width: 100%; height: 100%;
  filter: drop-shadow(0 3px 1px #1e323c99);
  pointer-events: none;
}
.dpad-face stop:first-child { stop-color: var(--key-light); }
.dpad-face stop:last-child { stop-color: var(--key-dark); }
.dpad button {
  position: absolute;
  z-index: 1;
  width: calc(100% / 3); height: calc(100% / 3);
  min-height: 0;
  padding: 0;
  border: 0;
  border-radius: 7px;
  background: none;
  color: transparent;
  touch-action: none;
}
.dpad button[data-key="0"] { top: 0; left: calc(100% / 3); }
.dpad button[data-key="1"] { bottom: 0; left: calc(100% / 3); }
.dpad button[data-key="2"] { top: calc(100% / 3); left: 0; }
.dpad button[data-key="3"] { top: calc(100% / 3); right: 0; }
.dpad button:is(.pressed, :active) { background: #142d3120; box-shadow: inset 0 2px 3px #12283233; }
.dpad:has(button:is(.pressed, :active)) .dpad-face {
  transform: translateY(1px);
  filter: brightness(.94) drop-shadow(0 1px 1px #1e323c99);
}

body[data-style="modern"] .device { border-radius: 12px; background: var(--shell); }
body[data-style="modern"] .device::before,
body[data-style="modern"] .pad::after { display: none; }
body[data-style="modern"] .brand { border: 0; box-shadow: none; }
body[data-style="modern"] .screen-bezel { background: var(--shell-edge); box-shadow: none; }
body[data-style="modern"] .hardware button::before { background: var(--key-light); box-shadow: 0 2px 0 var(--seam); }
body[data-style="modern"] .hardware button:is(.pressed, :active):not(:disabled)::before { background: var(--key-dark); box-shadow: none; }

#menu {
  position: fixed;
  top: max(8px, env(safe-area-inset-top)); right: max(8px, env(safe-area-inset-right));
  z-index: 2;
  font-size: 13px;
  color: #52614e;
  background: #f2f6e9e8;
}
#controls {
  position: fixed;
  z-index: 3;
  inset: calc(52px + max(8px, env(safe-area-inset-top))) max(12px, env(safe-area-inset-right)) auto max(12px, env(safe-area-inset-left));
  max-height: calc(100% - 60px - max(8px, env(safe-area-inset-top)) - max(12px, env(safe-area-inset-bottom)));
  overflow: auto;
  margin-left: auto;
  width: min(440px, calc(100% - max(12px, env(safe-area-inset-left)) - max(12px, env(safe-area-inset-right))));
  padding: 16px;
  display: flex;
  flex-wrap: wrap;
  align-items: center;
  gap: 10px;
  color: #263a34;
  overscroll-behavior: contain;
  background: #f5f7f2;
  border: 1px solid #b5c2ab;
  border-radius: 14px;
  box-shadow: 0 6px 24px #42553c38;
}
#controls[hidden], button[hidden], label[hidden] { display: none; }
#controls p, #controls details { margin: 0; width: 100%; font-size: 14px; line-height: 1.5; }
#controls details > :is(button, .file) { margin-right: 6px; }
#controls > details { background:#fff; border:1px solid #d1dad3; border-radius:12px; padding:0 12px; }
#controls summary { cursor:pointer; padding:12px 0; font-size:16px; font-weight:600; }
#controls details > :not(summary) { margin-bottom:10px; }
#controls label:not(.file) { flex-wrap:wrap; justify-content:space-between; }
#controls select, #controls input { max-width:100%; accent-color:#276353; }
#controls .file { display:inline-flex; }
#controls [hidden], #sync-status:empty { display:none; }
#controls #play, #controls #mirror { background:#235849; color:white; border-color:#235849; }
#controls a { color:#216151; }
#controls input[type=checkbox] { width:20px; height:20px; }
#controls label:has(input[type=checkbox]) { justify-content:flex-start; min-height:40px; }
#vmu-invite-label { width: 100%; }
#vmu-invite { display: block; width: 100%; }
#vmu-invite-qr { width: min(100%, 220px, 42dvh); height: auto; background: white; }
#vmu-invite-qr[hidden] { display: none; }
#status {
  position: fixed;
  z-index: 1;
  bottom: max(12px, env(safe-area-inset-bottom)); left: 16px; right: 16px;
  width: fit-content;
  max-width: calc(100% - 32px);
  margin: 0 auto;
  padding: 10px 14px;
  border-radius: 12px;
  background: #f2f5ecee;
  font-size: 14px;
  line-height: 1.5;
  text-align: center;
  pointer-events: none;
}
body.controls-hidden #menu { opacity: 0; pointer-events: none; }
body.controls-hidden #menu:focus-visible { opacity: 1; pointer-events: auto; }
body.connected.controls-hidden #status { display: none; }
label { display: flex; align-items: center; gap: 8px; font-size: 16px; }
select, button, .file {
  font: inherit;
  font-size: 16px;
  min-height: 44px;
  border: 1px solid #bac5b2;
  border-radius: 8px;
  padding: 8px 14px;
  color: inherit;
  background: #f9fbf4;
  touch-action: manipulation;
}
button, .file { cursor: pointer; }
button:disabled { opacity: .5; cursor: default; }
select:focus-visible, button:focus-visible, .file:focus-within { outline: 3px solid #607da7; outline-offset: 3px; }
.file input { position: absolute; opacity: 0; width: 1px; height: 1px; }
#controls button[aria-pressed="true"] { background: #526657; color: #fff; }

body[data-layout="landscape"] {
  --case-layout: "brand keys" auto "lcd keys" minmax(0, 1fr) / minmax(0, 1fr) minmax(min(47%, 316px), .88fr);
  --brand-size: 24px;
  --case-bottom: 12px;
}
@media (orientation: landscape) {
  body:not([data-layout="portrait"]) {
    --case-layout: "brand keys" auto "lcd keys" minmax(0, 1fr) / minmax(0, 1fr) minmax(min(47%, 316px), .88fr);
    --brand-size: 24px;
    --case-bottom: 12px;
  }
}
@media (max-height: 410px) {
  body[data-layout="portrait"] .device {
    --case-layout: "brand" auto "lcd" minmax(0, 1fr) "keys" 158px / minmax(0, 1fr);
    --brand-size: 21px;
    --case-bottom: 16px;
  }
  /* On short displays the D-pad otherwise scales with the long screen edge. */
  body[data-layout="portrait"] .pad {
    grid-template-rows: 58px 83px;
    padding-bottom: 0;
    align-content: center;
  }
  body[data-layout="portrait"] .pad::after { display: none; }
  body[data-layout="portrait"] .dpad { width: 132px; }
}
body.lcd-only .device { display: block; padding: 0; border: 0; border-radius: 0; background: var(--lcd); box-shadow: none; }
body.lcd-only .device::before, body.lcd-only .brand, body.lcd-only .hardware { display: none; }
body.lcd-only .screen { height: 100%; container-type: normal; }
body.lcd-only .screen-bezel, body.lcd-only .lcd-glass {
  position: fixed; inset: 0; width: 100%; height: 100%; aspect-ratio: auto;
  padding: 0; border: 0; border-radius: 0; box-shadow: none; background: var(--lcd);
}
body.lcd-only .lcd-glass { --lcd-grid-height: 100%; }
body.lcd-only .lcd-glass::after, body.lcd-only .lcd-icons { display: none; }
body.lcd-only canvas { width: 100%; height: 100%; }

</style></head><body>
<main class="device" aria-label="Virtual Memory Unit">
<div class="brand" aria-hidden="true">
)HTML"
R"HTML(<svg viewBox="0 0 64 64" fill="none"><path d="M32.00,30.80 L32.13,30.63 L32.30,30.48 L32.49,30.35 L32.71,30.25 L32.96,30.17 L33.22,30.12 L33.51,30.11 L33.80,30.14 L34.10,30.21 L34.41,30.33 L34.71,30.48 L35.00,30.68 L35.28,30.92 L35.54,31.20 L35.77,31.52 L35.97,31.88 L36.14,32.28 L36.26,32.70 L36.34,33.15 L36.37,33.63 L36.35,34.12 L36.28,34.61 L36.14,35.12 L35.95,35.62 L35.70,36.11 L35.39,36.59 L35.02,37.04 L34.60,37.47 L34.12,37.85 L33.59,38.20 L33.01,38.49 L32.40,38.74 L31.74,38.92 L31.05,39.03 L30.34,39.07 L29.61,39.05 L28.87,38.94 L28.13,38.76 L27.40,38.50 L26.69,38.16 L25.99,37.74 L25.33,37.24 L24.71,36.67 L24.14,36.02 L23.63,35.31 L23.19,34.54 L22.81,33.71 L22.52,32.84 L22.31,31.92 L22.19,30.97 L22.16,29.99 L22.24,29.01 L22.41,28.02 L22.68,27.03 L23.06,26.06 L23.54,25.12 L24.12,24.21 L24.79,23.36 L25.56,22.56 L26.41,21.83 L27.35,21.19 L28.36,20.62 L29.43,20.16 L30.56,19.79 L31.74,19.54 L32.95,19.40 L34.19,19.38 L35.44,19.48 L36.69,19.70 L37.93,20.06 L39.14,20.54 L40.32,21.14 L41.44,21.86 L42.50,22.70 L43.49,23.65 L44.39,24.71 L45.19,25.86 L45.88,27.10 L46.46,28.42 L46.91,29.80 L47.22,31.23 L47.40,32.71 L47.43,34.21 L47.31,35.73 L47.05,37.24 L46.63,38.74 L46.06,40.20 L45.35,41.62 L44.49,42.97 L43.50,44.25 L42.37,45.43 L41.13,46.52 L39.77,47.48 L38.30,48.32 L36.75,49.02 L35.12,49.56 L33.43,49.96 L31.70,50.18 L29.93,50.24 L28.15,50.13 L26.37,49.84 L24.61,49.37 L22.89,48.73 L21.23,47.92 L19.63,46.95 L18.13,45.81 L16.73,44.52 L15.45,43.09 L14.31,41.53 L13.32,39.85 L12.48,38.07 L11.82,36.20 L11.34,34.26 L11.04,32.26 L10.94,30.23 L11.04,28.18 L11.34,26.14 L11.83,24.11 L12.53,22.13 L13.42,20.21 L14.51,18.37 L15.77,16.63 L17.21,15.01 L18.82,13.53 L20.57,12.20 L22.45,11.03 L24.46,10.05 L26.56,9.25 L28.75,8.66 L31.01,8.29 L33.30,8.13 L35.62,8.19 L37.93,8.48 L40.23,9.00 L42.47,9.74 L44.66,10.70 L46.75,11.88 L48.73,13.26 L50.58,14.84 L52.28,16.60 L53.82,18.53 L55.17,20.62 L56.32,22.84 L57.25,25.18 L57.96,27.61 L58.44,30.11 L58.67,32.67 L58.66,35.25 L58.39,37.84 L57.87,40.41" stroke="currentColor" stroke-width="4.2" stroke-linecap="round" stroke-linejoin="round"/></svg>
<span>Dreamcast</span>
</div>
<div class="screen"><div class="screen-bezel"><div class="lcd-glass">
<canvas id="lcd" width="48" height="32" role="img" aria-label="Live VMU LCD. Tap to show controls."></canvas>
<div class="lcd-icons" aria-hidden="true">
<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M6 3h9l3 3v15H6zM9 10h6M9 14h6M9 18h4"/></svg>
<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M7 7h10l4 10-3 2-4-4h-4l-4 4-3-2zM6 12h6M9 9v6M16 11h1M18 14h1"/></svg>
<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><circle cx="12" cy="12" r="9"/><path d="M12 6v7h5"/></svg>
<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M9 15l6-6M8 10l-3 3a4 4 0 0 0 6 6l3-3M10 8l3-3a4 4 0 0 1 6 6l-3 3"/></svg>
</div></div></div></div>
<div class="hardware"><div class="pad">
<div class="system" role="group" aria-label="VMU system buttons">
<button type="button" data-key="7" aria-label="Sleep or wake VMU"><span class="key-label">Sleep</span></button>
<button type="button" data-key="6" aria-label="VMU Mode"><span class="key-label">Mode</span></button>
<button id="ff" type="button" aria-label="Toggle selected mini-game speed" aria-pressed="false" disabled><span class="key-label">FF</span></button>
</div>
<div class="dpad" role="group" aria-label="Directional pad">
<svg class="dpad-face" viewBox="0 0 100 100" aria-hidden="true">
<defs><linearGradient id="dpad-surface" x1="0" y1="0" x2="1" y2="1"><stop stop-color="#c9d2d1"/><stop offset=".45" stop-color="#aebdbf"/><stop offset="1" stop-color="#8d9fa4"/></linearGradient></defs>
<path d="M36 8H64Q69 8 69 13V31H87Q92 31 92 36V64Q92 69 87 69H69V87Q69 92 64 92H36Q31 92 31 87V69H13Q8 69 8 64V36Q8 31 13 31H31V13Q31 8 36 8Z" fill="url(#dpad-surface)" stroke="#d7e0d9" stroke-width="1.2"/>
<path d="M46 22l4-5 4 5M46 78l4 5 4-5M22 46l-5 4 5 4M78 46l5 4-5 4" fill="none" stroke="#4e5d6666" stroke-width="1.5"/>
<circle cx="50" cy="50" r="1.7" fill="#9eafb0" stroke="#d4ded5" stroke-width=".8"/>
</svg>
<button type="button" data-key="0" aria-label="Up">▲</button><button type="button" data-key="2" aria-label="Left">◀</button>
<button type="button" data-key="3" aria-label="Right">▶</button><button type="button" data-key="1" aria-label="Down">▼</button>
</div>
<div class="actions" role="group" aria-label="VMU action buttons">
<button type="button" data-key="4" aria-label="VMU A"><span class="key-label">A</span></button>
<button type="button" data-key="5" aria-label="VMU B"><span class="key-label">B</span></button>
</div></div></div>
</main>
<p id="status" role="status" aria-live="polite">Connecting to Hollycast…</p>
<button id="menu" type="button" aria-controls="controls" aria-expanded="true">Controls</button>
<aside id="controls" aria-label="VMU controls">
<label for="slot">VMU <select id="slot"><option value="0">A1</option><option value="1">A2</option><option value="2">B1</option><option value="3">B2</option><option value="4">C1</option><option value="5">C2</option><option value="6">D1</option><option value="7">D2</option></select></label>
<button id="play" type="button">Play mini-game on this card</button><button id="mirror" type="button" hidden>Return to Dreamcast</button>
<p id="storage-warning" role="alert" hidden></p>
<p id="sync-status" role="status" aria-live="polite"></p>
<div id="link-review" hidden><p>Link ended unexpectedly. Automatic saves are paused. Check both cards before keeping this transfer. You can download a copy under Memory card.</p>
<button id="accept-link" type="button">Keep changes and resume</button>
<button id="discard-link" type="button">Use Hollycast copy</button></div>
<div id="conflict" hidden><p id="conflict-text"></p><button id="keep-phone" type="button">Keep my phone copy</button> <button id="use-desktop" type="button">Use Hollycast copy</button></div>
<details id="display-group"><summary>Display</summary>
<label>Shell<select id="display-shell"><option value="white">Pearl white</option><option value="smoke">Smoke</option><option value="blue">Clear blue</option><option value="lavender">Lavender</option></select></label>
<label>Style<select id="display-style"><option value="classic">Classic</option><option value="modern">Modern</option></select></label>
<label>Layout<select id="display-layout"><option value="auto">Automatic</option><option value="portrait">Portrait</option><option value="landscape">Landscape</option></select></label>
<label>Contrast<input id="display-contrast" type="range" min="60" max="160"></label>
<label>Brightness<input id="display-brightness" type="range" min="60" max="160"></label>
<label><input id="display-grid" type="checkbox">LCD pixel grid</label>
<label id="haptics-label"><input id="display-haptics" type="checkbox">Button vibration</label>
<button id="layout" type="button">LCD only</button><button id="rotate" type="button" aria-pressed="false">Rotate LCD</button><button id="fullscreen" type="button" hidden>Fullscreen</button>
<button id="awake" type="button" aria-pressed="true">Keep awake: On</button>
<p id="awake-status" role="status">Tap the VMU to keep this screen awake.</p>
</details>
<details id="games-group"><summary>Mini-games</summary>
<label class="file">Open VMU game<input id="game-file" type="file" accept=".vms,.bin,.vmu"></label><button id="restart" type="button" hidden>Restart mini-game</button>
<button id="sound" type="button" aria-pressed="false">Sound off</button>
<label for="speed">FF speed <select id="speed"><option value="0.25">0.25×</option><option value="0.5">0.5×</option><option value="1" selected>1× (Normal)</option><option value="2">2×</option><option value="3">3×</option><option value="4">4×</option><option value="5">5×</option><option value="6">6×</option><option value="7">7×</option><option value="8">8×</option><option value="9">9×</option><option value="10">10×</option></select></label>
<p>FF toggles between the selected mini-game speed and normal speed.</p>
<label class="file">Load VMU BIOS<input id="bios-file" type="file" accept=".bin"></label>
<p>Game files: .vms, .bin or .vmu. Optional BIOS: your own 64 KiB VMU firmware dump.</p>
</details>
<details id="memory-group"><summary>Memory card</summary>
<button id="download" type="button" hidden>Download VMU copy</button><details id="card-manager"><summary>Card files</summary><p id="card-summary">Open a mini-game to manage its card.</p><div id="card-files"></div><label>Import as <select id="card-import-type"><option value="data" selected>Save data</option><option value="game">Mini-game</option></select></label><label class="file">Import file<input id="card-import" type="file" accept=".vms,.bin"></label></details>
</details>
<details id="link-group"><summary>VMU Link</summary>
<p>Open two different cards. Start both games and reach their link screens. Create an invite on one VMU and join on the other. Keep both visible until both games say to disconnect.</p>
<p id="vmu-link-status" role="status" hidden></p>
<svg id="vmu-invite-qr" role="img" aria-label="Scan to join the VMU link" shape-rendering="crispEdges" hidden><path id="vmu-invite-path" fill="black"/></svg>
<label id="vmu-invite-label" hidden>Copy invite <input id="vmu-invite" type="url" readonly></label>
<button id="close-vmu-link" type="button" hidden>Disconnect VMU link</button>
<button id="create-vmu-link" type="button" hidden>Create VMU link</button>
<button id="join-vmu-link" type="button" hidden>Join VMU link</button>
<p><a id="open-a1" target="_blank" rel="noopener">Open A1</a> · <a id="open-a2" target="_blank" rel="noopener">Open A2</a></p>
</details>
<details><summary>Credits and license</summary>VMU core: Bucanero's JavaScript port of Marcus Comstedt's SoftVMS 1.10. <a href="vmu-core.js">Source</a> · <a href="vmu-core.LICENSE">GPLv3 license</a>. Not cycle exact; some games may need the original VMU BIOS. Keep-awake media: Rich Tibbett's <a href="wake-media.js">NoSleep.js assets and MIT license</a>.</details>
<button id="hide" type="button">Hide controls</button></aside>
<script src="vmu-core.js"></script><script src="vmu-player.js"></script><script src="vmu-display.js"></script><script src="vmu-sync.js"></script><script src="vmu-link.js"></script><script src="wake-media.js"></script>
<script>
'use strict';
const $ = id => document.getElementById(id);
const lcd=$('lcd'),ctx=lcd.getContext('2d'),slot=$('slot'),status=$('status'),controls=$('controls'),menu=$('menu');
let controlsTimeout,bios=null,mirrorSleeping=false,loading=false,audio,oscillator,gain,muted=true;
const frameEtags=new Map();
function hideControls(){clearTimeout(controlsTimeout);controls.hidden=true;menu.setAttribute('aria-expanded','false');document.body.classList.add('controls-hidden');}
function keepControlsOpen(){
 clearTimeout(controlsTimeout);
 if(cardSync.blocked||cardSync.returning||reviewLink()||controls.querySelector?.('#display-group[open],#memory-group[open],#games-group[open]'))return;
 controlsTimeout=setTimeout(hideControls,$('vmu-invite-label').hidden?4000:10000);
}
function showControls(){
 const reopening=controls.hidden;
 controls.hidden=false;menu.setAttribute('aria-expanded','true');document.body.classList.remove('controls-hidden');
 if(reopening)controls.scrollTop=0;
 keepControlsOpen();
}
function notice(message,connected=false){status.textContent=message;document.body.classList.toggle('connected',connected);}
let blankRevision=0;
const mirrorPixels=new Uint8Array(48*32),lcdImages=new Map();
function blank(height=32){++blankRevision;frameEtags.delete(slot.value);if(lcd.height!==height)lcd.height=height;ctx.fillStyle='#9eb3a5';ctx.fillRect(0,0,48,height);}
function draw(pixels,height){
 if(lcd.height!==height)lcd.height=height;
 let image=lcdImages.get(height);
 if(!image){
  image=ctx.createImageData(48,height);
  lcdImages.set(height,image);
  for(let i=3;i<image.data.length;i+=4)image.data[i]=255;
 }
 const data=image.data;
 for(let i=0,j=0;j<data.length;++i,j+=4){
  const dark=pixels[i];
  data[j]=dark?35:158;data[j+1]=dark?57:179;data[j+2]=dark?46:165;
 }
 ctx.putImageData(image,0,0);
}
function tone(frequency){
 if(!gain)return;
 if(frequency>0&&!muted&&!document.hidden){oscillator.frequency.setValueAtTime(frequency/2,audio.currentTime);gain.gain.setValueAtTime(.06,audio.currentTime);}
 else gain.gain.setValueAtTime(0,audio.currentTime);
}
function startAudio(){
 if(muted)return;
 try{
  if(audio){audio.resume().catch(()=>{});return;}
  const Audio=window.AudioContext||window.webkitAudioContext;if(!Audio)return;
  audio=new Audio();oscillator=audio.createOscillator();gain=audio.createGain();oscillator.type='square';gain.gain.value=0;
  oscillator.connect(gain).connect(audio.destination);oscillator.start();
 }catch(_){audio=oscillator=gain=null;}
}
const player=new PhoneVmuPlayer(VMS,pixels=>draw(pixels,40),message=>notice(message,player.active&&!player.sleeping&&!VMS.halted),tone);
let selectedSpeed=1,speedEnabled=false,currentGame='',checkoutRevision='',cardEdited=false,resolvingConflict=false;
// Per-game setup (speed, sound, FF) and the BIOS persist in browser storage,
// keyed by the VMU game entry or by the imported file name.
let localStore=null;try{localStore=window.localStorage;}catch(_){}
function storeGet(key){try{return localStore?.getItem(key);}catch(_){return null;}}
function storeSet(key,value){try{localStore?.setItem(key,value);}catch(_){}}
function encode64(bytes){let text='';for(const b of bytes)text+=String.fromCharCode(b);return btoa(text);}
function decode64(text){return Uint8Array.from(atob(text),c=>c.charCodeAt(0));}
function gameSettingsKey(bytes,name){
 if(bytes.length===131072){
  const game=PhoneVmuPlayer.listFiles(bytes)?.files.find(file=>file.game&&file.first===0);
  if(game){
   const contents=PhoneVmuPlayer.extractFile(bytes,game);
   if(contents?.length>=0x240){let hash=2166136261;for(const byte of contents.subarray(0x230,0x240))hash=Math.imul(hash^byte,16777619);return 'card:'+game.name+':'+contents.length+':'+(hash>>>0).toString(16);}
  }
 }
 return 'file:'+name.toLowerCase();
}
function saveGameSettings(){
 if(!currentGame)return;
 storeSet('hollycast-vmu-game:'+currentGame,JSON.stringify({speed:selectedSpeed,sound:!muted,ff:speedEnabled}));
}
function applyGameSettings(key){
 selectedSpeed=1;speedEnabled=false;muted=true;$('speed').value='1';$('sound').textContent='Sound off';$('sound').setAttribute('aria-pressed','false');tone(-1);setSpeedEnabled(false);
 try{
  const saved=JSON.parse(storeGet('hollycast-vmu-game:'+key)||'null');if(!saved)return;
  if([0.25,0.5,1,2,3,4,5,6,7,8,9,10].includes(saved.speed)){selectedSpeed=saved.speed;$('speed').value=String(saved.speed);}
  muted=!saved.sound;$('sound').textContent=muted?'Sound off':'Sound on';$('sound').setAttribute('aria-pressed',String(!muted));
  setSpeedEnabled(!!saved.ff&&saved.speed!==1);
 }catch(_){}
}
try{const savedBios=storeGet('hollycast-vmu-bios');if(savedBios){const stored=decode64(savedBios);if(stored.length===65536)bios=stored;}}catch(_){bios=null;}
function setSpeedEnabled(enabled){
 speedEnabled=enabled&&selectedSpeed!==1;player.setSpeed(speedEnabled?selectedSpeed:1);
 $('ff').setAttribute('aria-pressed',String(speedEnabled));$('ff').classList.toggle('pressed',speedEnabled);
}
let progressStorage=null;try{progressStorage=window.sessionStorage;}catch(_){}
)HTML"
R"HTML(
const displayPrefs=setupDisplay();
const readInviteRoom=()=>window.location?.hash?.match(/^#vmu-link=([0-9a-f]{32})$/)?.[1];
const readPairedSlot=()=>window.location?.hash?.match(/^#([A-D][12])$/)?.[1];
let inviteRoom=readInviteRoom(),pendingA1;
const pairingUrl=window.location?.href?.split('#')[0];
let pairedSlot=readPairedSlot()||(inviteRoom&&window.history?.state?.vmuRecoverySlot);
const slotUrl=()=>pairingUrl+(pairedSlot?'#'+pairedSlot:'');
const slotIndex=name=>String((name.charCodeAt(0)-65)*2+Number(name[1])-1);
if(pairedSlot)slot.value=slotIndex(pairedSlot);
$('open-a1').href=pairingUrl+'#A1';
$('open-a2').href=pairingUrl+'#A2';
const progressKey='hollycast-vmu-progress:'+pairingUrl;
// New invite tabs can inherit sessionStorage from the host. Keep their cards
// separate and retain the owning tab's recovery key across same-page invites.
let recoveryRoom=window.history?.state?.vmuRecoveryRoom??inviteRoom;
const recoveryKey=()=>pairedSlot?progressKey+'#'+pairedSlot:progressKey+(recoveryRoom?'#vmu-link='+recoveryRoom:'');
const cardSync=new PhoneVmuSync(VMS,message=>{$('sync-status').textContent=message;updateMode();if(cardSync.blocked)showConflict();},progressStorage,recoveryKey());
cardSync.storageWarning=()=>{
 $('storage-warning').hidden=false;
 $('storage-warning').textContent='Recovery after closing this tab is unavailable. Keep it open until Return to Dreamcast finishes or download a VMU copy.';
};
let journalReady;
try{
 if(window.indexedDB){
  const journal=new PhoneVmuJournal(window.indexedDB,progressKey);
  journalReady=journal.ready.then(()=>{cardSync.journal=journal;},cardSync.storageWarning);
 }else cardSync.storageWarning();
}catch(_){cardSync.storageWarning();}
window.addEventListener('online',()=>{if(!loading&&cardSync.owner)cardSync.checkpoint();});
function changeInvite(room,consumed=false){
 inviteRoom=room;
 if(!cardSync.owner&&!loading&&!consumed){recoveryRoom=room;cardSync.key=recoveryKey();}
 rememberRecoveryScope(consumed?slotUrl():window.location.href);
}
function rememberRecoveryScope(url){
 window.history?.replaceState({...window.history.state,vmuRecoveryRoom:recoveryRoom||'',vmuRecoverySlot:pairedSlot||''},'',url);
}
let linkTimer=null;
function reviewLink(){return cardSync.linkPending&&vmuLink.state==='closed';}
const vmuLink=new PhoneVmuLink(VMS,(message,info={})=>{
 $('vmu-link-status').textContent=message;
 if(info.kind==='quality')return;
 $('link-group').open=true;
 if(info.kind==='linked'&&cardSync.owner){
  cardSync.linkPending=true;
  cardSync.remember();
  $('sync-status').textContent='Linked changes stay on this phone until you disconnect.';
 }
 if(info.kind==='paused'||reviewLink()){releaseAll();tone(-1);}
 if(reviewLink()){
  cardSync.remember();
  $('sync-status').textContent='Check this transfer before syncing.';
 }
 $('vmu-link-status').hidden=false;
 if(vmuLink.state!=='waiting'){
  $('vmu-invite-label').hidden=true;
  $('vmu-invite').value='';
  $('vmu-invite-qr').setAttribute('hidden','');
  $('vmu-invite-path').removeAttribute('d');
 }
 if(vmuLink.state==='linked'){
  setSpeedEnabled(false);
  if(inviteRoom)changeInvite(undefined,true);
 }
 controls.scrollTop=0;
 updateLinkTimer();updateMode();showControls();
 if(!reviewLink())$('vmu-link-status').scrollIntoView?.({block:'nearest'});
},()=>player.applyInput());
function linkAvailable(){
 return player.active&&!player.sleeping&&!VMS.halted&&!cardOpening()&&!cardSync.returning
  &&!cardSync.blocked&&!cardSync.resolution&&!cardEdited&&!resolvingConflict;
}
function finishLink(){
 cardSync.linkPending=false;
 closeVmuLink();
 if(cardSync.owner){
  cardSync.remember();
  $('sync-status').textContent='Link closed. Checking progress…';
  cardSync.checkpoint().then(ok=>{
   if(ok&&cardSync.owner&&!cardSync.linkPending&&!cardSync.pending&&cardSync.saved?.every((b,i)=>b===VMS.flash[i]))
    $('sync-status').textContent='Progress saved to Hollycast. Choose Return to Dreamcast when you finish.';
  });
 }
 updateMode();
}
function closeVmuLink(){if(vmuLink.state!=='closed')vmuLink.close('VMU link disconnected.');}
function cardEditsAllowed(){return !reviewLink()&&vmuLink.state==='closed'&&player.active&&!cardOpening()&&!cardSync.returning&&!cardSync.blocked&&!cardSync.resolution&&!resolvingConflict;}
function miniGamePaused(){
 return reviewLink()||(document.hidden&&vmuLink.state!=='linked')||cardOpening()||cardSync.returning||cardEdited
  ||cardSync.resolution||resolvingConflict;
}
function updateLinkTimer(){
 // A second tab on the same device can be hidden. Animation frames stop
 // there, so use a timer while that tab is actively participating in a link.
 if(document.hidden&&vmuLink.state==='linked'){
  if(linkTimer===null)linkTimer=setInterval(()=>tickMiniGame(performance.now()),50);
 }else if(linkTimer!==null){clearInterval(linkTimer);linkTimer=null;}
}
let keepAwake=true,wakeLock=null,wakeVideo=null,wakePending=false,wakeGeneration=0,wakeInteracted=false,pageVisible=true;
const awakeStatus=$('awake-status');
function wantsWakeLock(){return keepAwake&&pageVisible&&!document.hidden&&!mirrorSleeping&&!(player.active&&player.sleeping);}
function releaseWakeLock(){
 ++wakeGeneration;
 const lock=wakeLock;wakeLock=null;if(lock)lock.release().catch(()=>{});
 if(wakeVideo)wakeVideo.pause();
}
async function keepScreenAwake(){
 if(!wantsWakeLock()){
  releaseWakeLock();awakeStatus.textContent=keepAwake?'Keep awake paused.':'Automatic screen sleep allowed.';return;
 }
 if(wakeLock||wakePending||(wakeVideo&&!wakeVideo.paused))return;
 const native=!!navigator.wakeLock;
 if(!native&&!wakeInteracted)return;
 const generation=wakeGeneration;wakePending=true;
 try{
  if(native){
   const lock=await navigator.wakeLock.request('screen');
   if(generation!==wakeGeneration||!wantsWakeLock()){await lock.release();return;}
   wakeLock=lock;
   lock.addEventListener('release',()=>{if(wakeLock===lock){wakeLock=null;awakeStatus.textContent='Keep awake released. Tap the VMU to retry.';}});
  }else{
   // Local HTTP cannot use the native API. Play NoSleep's silent inline video
   // from a user gesture instead; never use the old page-reload workaround.
   if(!wakeVideo){
    wakeVideo=document.createElement('video');wakeVideo.setAttribute('playsinline','');wakeVideo.setAttribute('aria-hidden','true');
    wakeVideo.addEventListener('pause',()=>{if(wantsWakeLock())awakeStatus.textContent='Keep awake paused. Tap the VMU to retry.';});
    for(const type of ['webm','mp4']){const source=document.createElement('source');source.type='video/'+type;source.src=PhoneVmuWakeMedia[type];wakeVideo.appendChild(source);}
    wakeVideo.addEventListener('loadedmetadata',()=>{
     if(wakeVideo.duration<=1)wakeVideo.loop=true;
     else wakeVideo.addEventListener('timeupdate',()=>{if(wakeVideo.currentTime>.5)wakeVideo.currentTime=Math.random();});
    });
   }
   await wakeVideo.play();
   if(generation!==wakeGeneration||!wantsWakeLock()){wakeVideo.pause();return;}
  }
  awakeStatus.textContent='Keeping this screen awake.';
 }catch(_){
  if(generation===wakeGeneration)awakeStatus.textContent='Keep awake unavailable. Tap to retry, or adjust your phone’s Auto-Lock setting.';
 }finally{
  wakePending=false;
  if(generation!==wakeGeneration&&wantsWakeLock())keepScreenAwake();
 }
}
function wakeInteraction(){wakeInteracted=true;keepScreenAwake();}
document.addEventListener('pointerdown',wakeInteraction);
document.addEventListener('click',event=>{
 if(event.detail===0||event.target.closest('#controls, #menu'))return;
 // Wait for the click to resolve its target before changing what is under the pointer.
 if(!controls.hidden)hideControls();else if(event.target===lcd)showControls();
});
$('awake').addEventListener('click',()=>{keepAwake=!keepAwake;$('awake').textContent=keepAwake?'Keep awake: On':'Keep awake: Off';$('awake').setAttribute('aria-pressed',String(keepAwake));wakeInteracted=true;keepScreenAwake();showControls();});
const hardware=Array.from(document.querySelectorAll('[data-key]')),held=new Map();
function releaseAll(){held.clear();player.releaseAll();hardware.forEach(button=>button.classList.remove('pressed'));}
)HTML"
R"HTML(
function updateMode(){
 const review=reviewLink();
 $('link-review').hidden=!review;
 $('discard-link').disabled=$('accept-link').disabled=resolvingConflict;
 const resolving=!!cardSync.resolution||resolvingConflict||review;
 const busy=cardOpening()||cardSync.returning||resolving;
 slot.disabled=player.active||loading;
 $('game-file').disabled=!!cardSync.owner||loading||cardEdited;
 $('mirror').disabled=cardSync.linkPending||busy;
 $('restart').disabled=cardSync.linkPending||busy||cardEdited;
 $('ff').disabled=vmuLink.state==='linked'||!player.active||busy||cardEdited||selectedSpeed===1;
 $('bios-file').disabled=cardSync.linkPending||busy||cardSync.blocked||cardEdited;
 $('card-import').disabled=$('card-import-type').disabled=!cardEditsAllowed();
 $('keep-phone').disabled=$('use-desktop').disabled=!cardSync.blocked||resolving;
 if(!player.active&&speedEnabled)setSpeedEnabled(false);
 for(const id of ['mirror','restart','download'])$(id).hidden=!player.active;
 $('play').hidden=player.active;
 for(const button of hardware){
  const key=+button.dataset.key;
  button.disabled=(cardSync.linkPending&&key===7)||cardEdited||busy||(key<6&&!player.active);
 }
 document.querySelectorAll('[data-card-edit]').forEach(button=>{button.disabled=!cardEditsAllowed();});
 const ready=!review&&linkAvailable()&&vmuLink.state==='closed';
 $('mirror').textContent=cardSync.owner||loading?'Return to Dreamcast':'Close local game';
 if(inviteRoom||pendingA1)$('link-group').open=true;
 const joinA1=slot.value==='1'&&(pairedSlot==='A2'||!!pendingA1);
 $('create-vmu-link').hidden=!ready||!!inviteRoom||joinA1;
 $('join-vmu-link').hidden=!ready||(!inviteRoom&&!joinA1);
 $('join-vmu-link').disabled=!inviteRoom&&!pendingA1;
 $('join-vmu-link').textContent=inviteRoom?'Join VMU link':'Join A1';
 $('close-vmu-link').hidden=vmuLink.state==='closed';
}
function openGame(bytes,name,settingsKey=gameSettingsKey(bytes,name)){closeVmuLink();cardEdited=false;releaseAll();player.load(bytes,name,bios);currentGame=settingsKey;applyGameSettings(settingsKey);mirrorSleeping=false;updateMode();renderCardFiles();showControls();startAudio();keepScreenAwake();}
function returnToDisplay(){closeVmuLink();cardSync.returned=false;releaseAll();player.stop();cardEdited=false;mirrorSleeping=false;updateMode();blank();notice('Connecting to Hollycast…');showControls();keepScreenAwake();}
function cardOpening(){return loading||cardSync.needsRecoveryLease||!!(cardSync.owner&&!cardSync.owner.ready);}
async function playCard(){
)HTML"
R"HTML( if(loading||player.active)return;loading=true;updateMode();$('play').disabled=true;notice('Opening the VMU mini-game…');
 const controller=new AbortController(),timeout=setTimeout(()=>controller.abort(),5000);
 try{
  // A new tab has no sessionStorage. Offer the saved slot before fetching
  // a fresh card, and still run the live-tab probe and lease rotation.
  if(journalReady)await journalReady;
  if(cardSync.journal){
   await cardSync.writes;
   let entry;
   try{entry=await cardSync.journal.access(slot.value);}
   catch(_){cardSync.storageWarning();throw new Error('Cannot check this card for pending progress. Retry before opening.');}
   if(entry){
    loading=false;
    await recoverCard(entry.text);
    return;
   }
  }
  const response=await fetch('card/'+slot.value,{cache:'no-store',signal:controller.signal});
  if(!response.ok)throw new Error('No VMU card is available in this slot. Start a game or open a VMU game file.');
  const revision=response.headers.get('ETag');if(!revision)throw new Error('Update Hollycast to enable automatic VMU progress sync.');
  checkoutRevision=revision;
  openGame(new Uint8Array(await response.arrayBuffer()),'hollycast-'+slot.selectedOptions[0].text+'.bin');
  await cardSync.checkout(slot.value,revision,PhoneVmuSync.token());
 }catch(error){
  // A checkout conflict before ownership starts closes the fresh copy; the
  // resolution panel is only for mid-session conflicts with phone progress.
  if(player.active&&!cardSync.owner){returnToDisplay();$('sync-status').textContent='The VMU mini-game did not start. '+error.message;}
  notice(error.name==='AbortError'?'Hollycast did not respond. Check the connection and try again.':error.message);showControls();
 }
 finally{clearTimeout(timeout);loading=false;$('play').disabled=false;updateMode();}
}
function key(index,pressed,source){
 if(reviewLink()||cardOpening()||cardSync.returning||cardEdited||cardSync.resolution||resolvingConflict)return;
 let sources=held.get(index);if(!sources){sources=new Set();held.set(index,sources);}
 const was=sources.size>0;if(pressed)sources.add(source);else sources.delete(source);
 const down=sources.size>0;if(was===down)return;
 const button=hardware.find(button=>+button.dataset.key===index);if(button)button.classList.toggle('pressed',down);
 if(pressed){startAudio();if(displayPrefs.haptics&&typeof source==='number')navigator.vibrate?.(12);}
 if(index===7){if(pressed&&!cardSync.linkPending){if(player.active){closeVmuLink();player.sleep();cardSync.checkpoint();updateMode();}else{mirrorSleeping=!mirrorSleeping;blank();notice(mirrorSleeping?'Sleeping. Press Sleep to wake the VMU.':'VMU waking…');}keepScreenAwake();}}
 else if(index===6&&!player.active){if(pressed)playCard();}
 else player.key(index,down);
}
hardware.forEach(button=>{
 const index=+button.dataset.key;
 button.addEventListener('pointerdown',event=>{event.preventDefault();button.setPointerCapture(event.pointerId);key(index,true,event.pointerId);});
 for(const event of ['pointerup','pointercancel','lostpointercapture'])button.addEventListener(event,e=>{e.preventDefault();key(index,false,e.pointerId);});
 for(const event of ['keydown','keyup'])button.addEventListener(event,e=>{
  if(e.key==='Enter'||e.key===' '){e.preventDefault();e.stopPropagation();if(!e.repeat)key(index,event==='keydown','button:'+e.code);}
 });
});
const keys={ArrowUp:0,ArrowDown:1,ArrowLeft:2,ArrowRight:3,a:4,z:4,b:5,x:5,m:6,Enter:6,s:7,' ':7};
document.addEventListener('keydown',event=>{
 wakeInteraction();
 if(event.defaultPrevented)return;
 if(event.key==='Escape'){hideControls();return;}if(event.key==='Tab'){showControls();return;}
 if(event.target.closest?.('#controls, #menu, #ff'))return;
 const index=keys[event.key.length===1?event.key.toLowerCase():event.key];
 if(index!==undefined){event.preventDefault();if(!event.repeat)key(index,true,'key:'+event.code);}
});
document.addEventListener('keyup',event=>{
 const index=keys[event.key.length===1?event.key.toLowerCase():event.key],source='key:'+event.code;
 if(!event.defaultPrevented&&held.get(index)?.has(source)){event.preventDefault();key(index,false,source);}
});
window.addEventListener('hashchange',()=>{
 const nextSlot=readPairedSlot(),nextRoom=readInviteRoom();
 if(nextSlot&&nextSlot!==pairedSlot){
  if(player.active||loading||cardSync.owner){
   const currentUrl=inviteRoom?pairingUrl+'#vmu-link='+inviteRoom:slotUrl();
   rememberRecoveryScope(currentUrl);
   return;
  }
  pairedSlot=nextSlot;
  slot.value=slotIndex(pairedSlot);
  pendingA1=undefined;
  changeInvite(undefined);
  displaySelectedSlot();
  recoverCard();
  updateMode();
  return;
 }
 if(nextRoom===inviteRoom)return;
 closeVmuLink();changeInvite(nextRoom);updateMode();
});
window.addEventListener('blur',()=>{releaseAll();tone(-1);});window.addEventListener('pagehide',()=>{pageVisible=false;closeVmuLink();releaseAll();tone(-1);cardSync.rememberChanges();keepScreenAwake();});
window.addEventListener('pageshow',()=>{pageVisible=true;frameEtags.delete(slot.value);keepScreenAwake();});
document.addEventListener('visibilitychange',()=>{if(document.hidden){releaseAll();tone(-1);if(!loading){cardSync.rememberChanges();cardSync.autoCheckpoint();}}else frameEtags.delete(slot.value);updateLinkTimer();keepScreenAwake();});
menu.addEventListener('click',showControls);menu.addEventListener('focus',showControls);
// Renew the idle deadline on interaction even when a field keeps focus.
for(const event of ['pointerdown','focusin','keydown','scroll'])
 controls.addEventListener(event,()=>{if(!controls.hidden)keepControlsOpen();});
$('hide').addEventListener('click',hideControls);$('play').addEventListener('click',playCard);
$('mirror').addEventListener('click',async()=>{
 if(!player.active||cardSync.linkPending||cardOpening()||cardSync.returning||cardSync.resolution||resolvingConflict)return;
 if(!cardSync.owner&&!confirm('Close this local game? To keep your progress, cancel and choose Download VMU copy first.'))return;
 closeVmuLink();releaseAll();$('mirror').disabled=true;
 try{if(await cardSync.checkpoint(true))returnToDisplay();else showControls();}
 finally{$('mirror').disabled=false;}
});
$('restart').addEventListener('click',()=>{if(cardOpening()||cardSync.returning||cardEdited||cardSync.resolution||resolvingConflict)return;closeVmuLink();releaseAll();player.reset();updateMode();showControls();keepScreenAwake();});
$('create-vmu-link').addEventListener('click',async()=>{
 if($('create-vmu-link').hidden||!linkAvailable()||vmuLink.state!=='closed')return;
 const room=PhoneVmuSync.token();
 vmuLink.start(room,true,slot.value);
 const session=vmuLink.session;
 if(!session||vmuLink.state!=='waiting')return;
 $('vmu-invite').value=window.location.href.split('#')[0]+'#vmu-link='+room;
 $('vmu-invite-label').hidden=false;
 keepControlsOpen();
 try{
  const response=await fetch('link/qr/'+room);
  if(!response.ok)return;
  const {url,size,path}=await response.json();
  if(vmuLink.session!==session||vmuLink.state!=='waiting')return;
  const invite=$('vmu-invite');
  if(typeof url==='string'&&url&&invite.value!==url)invite.value=url;
  if(!Number.isInteger(size)||size<=0||typeof path!=='string'||!path)return;
  const qr=$('vmu-invite-qr');
  qr.setAttribute('viewBox',`-4 -4 ${size+8} ${size+8}`);
  $('vmu-invite-path').setAttribute('d',path);
  qr.removeAttribute('hidden');
 }catch(_){/* Keep the copyable LAN invite if the QR is unavailable. */}
});
$('vmu-invite').addEventListener('focus',()=>$('vmu-invite').select());
$('join-vmu-link').addEventListener('click',()=>{
 const room=inviteRoom||(slot.value==='1'?pendingA1:undefined);
 if(room&&linkAvailable()&&vmuLink.state==='closed')vmuLink.start(room,false);
});
$('close-vmu-link').addEventListener('click',()=>cardSync.linkPending&&vmuLink.canFinish()?finishLink():closeVmuLink());
$('accept-link').addEventListener('click',()=>{if(reviewLink()&&!resolvingConflict)finishLink();});
$('discard-link').addEventListener('click',()=>{
 if(reviewLink()&&confirm('Discard ALL unsynced changes on this phone, including progress from before the link, and use the Hollycast card?'))discardPhoneCopy();
});
$('sound').addEventListener('click',()=>{muted=!muted;$('sound').textContent=muted?'Sound off':'Sound on';$('sound').setAttribute('aria-pressed',String(!muted));if(muted)tone(-1);else startAudio();saveGameSettings();showControls();});
$('speed').addEventListener('change',()=>{selectedSpeed=Number($('speed').value);setSpeedEnabled(speedEnabled);updateMode();saveGameSettings();showControls();});
$('ff').addEventListener('click',()=>{if($('ff').disabled)return;setSpeedEnabled(!speedEnabled);saveGameSettings();});
function displaySelectedSlot(){releaseAll();blank();notice('Connecting to VMU '+slot.selectedOptions[0].text+'…');showControls();}
slot.addEventListener('change',displaySelectedSlot);
$('game-file').addEventListener('change',async event=>{
 if(cardSync.owner||cardEdited||cardSync.blocked||cardSync.resolution||resolvingConflict){event.target.value='';return;}
 const file=event.target.files[0];if(!file)return;
 loading=true;updateMode();
 try{if(!/\.(vms|bin|vmu)$/i.test(file.name)||file.size>131072)throw new Error('Choose a .vms game or a 128 KiB .bin/.vmu card.');openGame(new Uint8Array(await file.arrayBuffer()),file.name);}
 catch(error){notice(error.message);showControls();}
 finally{event.target.value='';loading=false;updateMode();}
});
$('bios-file').addEventListener('change',async event=>{
 if(cardOpening()||cardSync.returning||cardSync.blocked||cardSync.resolution||cardEdited||resolvingConflict){event.target.value='';return;}
 const file=event.target.files[0];event.target.value='';if(!file)return;
 try{
  if(file.size!==65536)throw new Error('A VMU BIOS must be exactly 64 KiB.');
  const nextBios=new Uint8Array(await file.arrayBuffer());
  if(cardOpening()||cardSync.returning||cardSync.blocked||cardSync.resolution||cardEdited||resolvingConflict)return;
  closeVmuLink();bios=nextBios;storeSet('hollycast-vmu-bios',encode64(bios));notice('VMU BIOS loaded and remembered on this device. Open a mini-game to use it.');showControls();if(player.active){player.core.setBios(bios);player.reset();updateMode();keepScreenAwake();}
 }
 catch(error){notice(error.message);showControls();}
});
$('download').addEventListener('click',()=>{const url=URL.createObjectURL(new Blob([player.core.flash],{type:'application/octet-stream'}));const link=document.createElement('a');link.href=url;link.download='hollycast-vmu-copy.bin';link.click();setTimeout(()=>URL.revokeObjectURL(url),1000);showControls();});
if(document.documentElement.requestFullscreen){
 $('fullscreen').hidden=false;
 $('fullscreen').addEventListener('click',async()=>{try{if(document.fullscreenElement)await document.exitFullscreen();else await document.documentElement.requestFullscreen();}catch(_){notice('Fullscreen is unavailable in this browser.');}showControls();});
 document.addEventListener('fullscreenchange',()=>{$('fullscreen').textContent=document.fullscreenElement?'Exit fullscreen':'Fullscreen';});
}
)HTML"
R"HTML(function showConflict(){
 closeVmuLink();
 let when='on this phone';
 try{const saved=JSON.parse(progressStorage?.getItem(cardSync.key)||'null');if(saved?.savedAt)when='saved '+new Date(saved.savedAt).toLocaleTimeString();}catch(_){}
 $('conflict-text').textContent='This VMU changed in Hollycast and on this phone. Phone copy: 128 KiB, '+when+'. Hollycast copy changed since checkout revision '+(checkoutRevision||'unknown')+'. Keeping the phone copy replaces the Hollycast card (a backup snapshot is kept first).';
 $('conflict').hidden=false;showControls();
}
$('keep-phone').addEventListener('click',async()=>{
 if(resolvingConflict||!cardSync.blocked)return;
 resolvingConflict=true;updateMode();
 try{if(!await cardSync.forceTakeover())throw new Error('The phone copy was not saved.');$('conflict').hidden=true;$('sync-status').textContent='Phone copy kept and synced to Hollycast.';}
 catch(error){$('sync-status').textContent='Could not keep the phone copy. '+error.message;}
 finally{resolvingConflict=false;updateMode();showControls();}
});
$('use-desktop').addEventListener('click',()=>{if(cardSync.blocked)return discardPhoneCopy();});
async function discardPhoneCopy(){
 if(resolvingConflict)return;
 resolvingConflict=true;updateMode();
 try{
  if(!await cardSync.discard())throw new Error('The phone copy was not discarded.');$('conflict').hidden=true;returnToDisplay();
  $('sync-status').textContent='Phone copy discarded. Reopen the mini-game to use the Hollycast card.';
 }catch(error){$('sync-status').textContent='Could not discard the phone copy. '+error.message;}
 finally{resolvingConflict=false;updateMode();showControls();}
}
function renderCardFiles(){
 const summary=$('card-summary'),list=$('card-files');list.textContent='';
 if(!player.active){summary.textContent='Open a mini-game to manage its card.';return;}
 const result=PhoneVmuPlayer.listFiles(player.core.flash);
 if(!result){summary.textContent='This card has no readable VMU file system.';return;}
 summary.textContent=result.files.length+' file(s), '+result.freeBlocks+' free blocks (of 200). Changes sync like game progress.';
 if(cardEdited)summary.textContent+=' Card changed. Return to Dreamcast and reopen the mini-game before playing.';
 for(const file of result.files){
  const row=document.createElement('p');
  const label=document.createElement('span');
  label.textContent=file.name+' — '+(file.game?'Game':'Data')+', '+file.blocks+' block(s)  ';
  const get=document.createElement('button');get.type='button';get.textContent='Export';
  get.addEventListener('click',()=>{
   const data=PhoneVmuPlayer.extractFile(player.core.flash,file);
   if(!data){$('card-summary').textContent='This file has an invalid block chain and cannot be exported.';return;}
   const url=URL.createObjectURL(new Blob([data],{type:'application/octet-stream'}));
   const link=document.createElement('a');link.href=url;link.download=file.name+'.vms';link.click();setTimeout(()=>URL.revokeObjectURL(url),1000);
  });
  const del=document.createElement('button');del.type='button';del.textContent='Delete';del.dataset.cardEdit='';del.disabled=!cardEditsAllowed();
  del.addEventListener('click',async()=>{
   if(!cardEditsAllowed()||!confirm('Delete '+file.name+' from this VMU card?')||!cardEditsAllowed())return;
   if(PhoneVmuPlayer.deleteFile(player.core.flash,file)){cardEdited=true;releaseAll();tone(-1);updateMode();renderCardFiles();try{await cardSync.checkpoint();}catch(error){$('sync-status').textContent='Card changed on phone, but sync failed. '+error.message;}}
   else $('card-summary').textContent='That file changed before it could be deleted. Reopen the card manager.';
  });
  row.append(label,get,document.createTextNode(' '),del);list.append(row);
 }
}
$('card-import').addEventListener('change',async event=>{
 const file=event.target.files[0];event.target.value='';if(!file||!player.active)return;
 if(!cardEditsAllowed())return;
 try{
  const data=new Uint8Array(await file.arrayBuffer());
  if(data.length===0||data.length>200*512)throw new Error('Choose a non-empty .vms or .bin file up to 100 KiB.');
  if(!cardEditsAllowed())return;
  const name=file.name.replace(/\.(vms|bin)$/i,'');
  if(!PhoneVmuPlayer.importFile(player.core.flash,name,data,$('card-import-type').value==='game'))throw new Error('Not enough free blocks or directory space on this card.');
  cardEdited=true;releaseAll();tone(-1);updateMode();renderCardFiles();
  try{await cardSync.checkpoint();}catch(error){$('sync-status').textContent='Card changed on phone, but sync failed. '+error.message;}
 }catch(error){$('card-summary').textContent=error.message;}
 showControls();
});
// A presence-only response cannot validate the pixels last drawn on the mirror.
let mirrorDelay=50,presenceSlot,presenceEtag;
async function pollPendingA1(selected,signal){
 if(selected!=='1'||!linkAvailable()||vmuLink.state!=='closed'||inviteRoom){
  if(pendingA1){pendingA1=undefined;updateMode();}
  return;
 }
 let room;
 try{
  const response=await fetch('link/pending',{cache:'no-store',signal});
  if(response.ok){
   const code=await response.text();
   if(/^[0-9a-f]{32}$/.test(code))room=code;
  }
 }catch(_){/* An unavailable invite does not interrupt the mini-game. */}
 if(slot.value===selected&&linkAvailable()&&vmuLink.state==='closed'&&!inviteRoom&&pendingA1!==room){
  pendingA1=room;updateMode();
 }
}
async function poll(){
 if(player.active&&!loading)cardSync.autoCheckpoint();
 if(document.hidden){mirrorDelay=50;setTimeout(poll,500);return;}
 const selected=slot.value,revision=blankRevision,presenceOnly=player.active||mirrorSleeping||loading;
 // Leave room for the one-second retry within the host's three-second presence window.
 const controller=new AbortController(),timeout=setTimeout(()=>controller.abort(),1500);
 const invite=pollPendingA1(selected,controller.signal);
 let delay=presenceOnly?1000:50;
 try{
  const known=presenceOnly?(presenceSlot===selected?presenceEtag:undefined):frameEtags.get(selected);
  const response=await fetch('frame/'+selected,{cache:'no-store',signal:controller.signal,headers:known?{'If-None-Match':known}:{}});
  if(response.status===304){
   if(!presenceOnly&&slot.value===selected&&revision===blankRevision&&frameEtags.get(selected)===known){
    mirrorDelay=Math.min(250,mirrorDelay*2);
    delay=mirrorDelay;
   }
  }else{
   if(!response.ok)throw new Error('Disconnected');
   const etag=response.headers.get('ETag');
   if(presenceOnly){presenceSlot=selected;presenceEtag=etag;}
   if(!presenceOnly&&!player.active&&!mirrorSleeping&&!loading&&!document.hidden&&slot.value===selected&&revision===blankRevision){
    const bytes=new Uint8Array(await response.arrayBuffer());
    if(bytes.length!==193)throw new Error('Invalid frame');
    if(!player.active&&!mirrorSleeping&&!loading&&!document.hidden&&slot.value===selected&&revision===blankRevision){
     if(etag)frameEtags.set(selected,etag);else frameEtags.delete(selected);
     const active=bytes[0]!==0;
     for(let i=0;i<mirrorPixels.length;++i)mirrorPixels[i]=active&&(bytes[1+(i>>3)]&(1<<(i&7)))?1:0;
     draw(mirrorPixels,32);notice(active?'VMU '+slot.selectedOptions[0].text+' connected':'Waiting for VMU '+slot.selectedOptions[0].text+'. Start a Dreamcast game, or open a VMU mini-game.',active);
    }
   }
   mirrorDelay=50;
  }
 }catch(_){
  if(!presenceOnly&&!player.active&&slot.value===selected&&revision===blankRevision){blank();notice('Connection lost. Keep Connect Phone enabled in Hollycast. Retrying…');}
  mirrorDelay=50;delay=1000;
 }finally{
  await invite;
  clearTimeout(timeout);
 }
 setTimeout(poll,delay);
}
function tickMiniGame(time){
 if(cardSync.returned)returnToDisplay();
 const paused=miniGamePaused();
 if(vmuLink.state==='linked'){
  if(!paused)vmuLink.tick(time);
  if(VMS.halted)player.finishIfHalted();
 }else player.tick(time,paused);
 if(VMS.halted)closeVmuLink();
}
function animate(time){tickMiniGame(time);requestAnimationFrame(animate);}
// Tabs can inherit an opener's card, even when they use different recovery keys.
// If a suspended tab cannot answer, the server rejects writes under its old lease.
let ownerChannel,recoveryProbe;
try{ownerChannel=new BroadcastChannel(progressKey);}catch(_){}
if(ownerChannel)ownerChannel.onmessage=({data})=>{
 if(!data||typeof data.lease!=='string')return;
 if(data.probe){
  if(pageVisible&&cardSync.owner?.lease===data.lease)
   ownerChannel.postMessage({lease:data.lease,busy:data.probe});
 }else if(data.busy===vmuLink.client&&recoveryProbe?.lease===data.lease)recoveryProbe.finish(true);
};
async function recoverCard(record){
 const key=cardSync.key;
 let lease;
 try{lease=JSON.parse(record??progressStorage?.getItem(key)??'null')?.owner?.lease;}catch(_){}
 if(!lease)return;
 if(journalReady){
  loading=true;updateMode();
  await journalReady;
  loading=false;
 }
 if(ownerChannel){
  loading=true;updateMode();
  const busy=await new Promise(resolve=>{
   const timer=setTimeout(()=>resolve(false),350);
   recoveryProbe={lease,finish:inUse=>{clearTimeout(timer);resolve(inUse);}};
   ownerChannel.postMessage({lease,probe:vmuLink.client});
  });
  recoveryProbe=null;loading=false;
  if(key!==cardSync.key){updateMode();return recoverCard();}
  if(busy){
   if(!record)try{progressStorage.removeItem(key);}catch(_){}
   $('sync-status').textContent='This card is open in another tab. Choose a different VMU slot.';
   updateMode();return;
  }
 }
 const recovered=cardSync.restore(record);
 if(!recovered&&record){$('sync-status').textContent='Cannot read the saved phone copy. It has been kept for recovery.';showControls();}
 if(recovered){
  try{slot.value=cardSync.owner.slot;openGame(recovered,'recovered-vmu.bin');$('sync-status').textContent=reviewLink()?'Linked progress recovered. Review before syncing.':'Recovered phone progress. Reconnecting to Hollycast…';}
  catch(_){
   // A card with its last game deleted is valid save data. Do not let
   // autosave or pagehide capture the previous game's flash in its place.
   VMS.flash.set(recovered);player.active=true;cardEdited=true;
   renderCardFiles();showControls();
   $('sync-status').textContent='Recovered card has no playable game. Download a copy or choose Return to Dreamcast.';
  }
 }
 updateMode();
}
recoverCard();
blank();updateMode();showControls();keepScreenAwake();poll();requestAnimationFrame(animate);
</script></body></html>)HTML";
}
