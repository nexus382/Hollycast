// SPDX-License-Identifier: GPL-2.0-or-later
// Generate an original Dreamcast test image that boots with Hollycast's HLE BIOS.
import { mkdirSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';

const output = process.argv[2];
if (!output || process.argv.length !== 3) {
  console.error('Usage: node make-color-test.mjs NEW_OUTPUT_DIRECTORY');
  process.exit(2);
}

const code = [];
const labels = new Map();
const fixups = [];
const literals = new Map();
const emit = (opcode) => code.push(opcode);
const label = (name) => labels.set(name, code.length * 2);
const nop = () => emit(0x0009);
const movImmediate = (n, value) => emit(0xE000 | (n << 8) | (value & 0xFF));
const addImmediate = (n, value) => emit(0x7000 | (n << 8) | (value & 0xFF));
const store = (m, n) => emit(0x2002 | (n << 8) | (m << 4));
const storeWord = (m, n) => emit(0x2001 | (n << 8) | (m << 4));
const load = (m, n) => emit(0x6002 | (n << 8) | (m << 4));
const mov = (m, n) => emit(0x6003 | (n << 8) | (m << 4));
const add = (m, n) => emit(0x300C | (n << 8) | (m << 4));
const shll2 = (n) => emit(0x4008 | (n << 8));
const dt = (n) => emit(0x4010 | (n << 8));
const test = (m, n) => emit(0x2008 | (n << 8) | (m << 4));
const testR0 = (mask) => emit(0xC800 | mask);
const xorR0 = (mask) => emit(0xCA00 | mask);

function branch(opcode, target, bits) {
  fixups.push({ at: code.length, target, bits });
  emit(opcode);
}

const bf = (target) => branch(0x8B00, target, 8);
const bt = (target) => branch(0x8900, target, 8);
function bra(target) {
  branch(0xA000, target, 12);
  nop();
}

function constant(n, value) {
  if (!literals.has(value)) {
    literals.set(value, `literal_${literals.size}`);
  }
  fixups.push({ at: code.length, target: literals.get(value), pcRelativeLong: true });
  emit(0xD000 | (n << 8));
}

function writeRegister(address, value, write = store) {
  constant(1, address);
  constant(2, value);
  write(2, 1);
}

// The HLE BIOS begins at IP.BIN + 0x300. Enter the executable it loaded at
// 0x8c010000, through the uncached alias used for this test.
const bootstrap = Buffer.alloc(12);
[0xD001, 0x402B, 0x0009, 0x0009].forEach((op, i) => bootstrap.writeUInt16LE(op, i * 2));
bootstrap.writeUInt32LE(0xAC010000, 8);

const width = 320;
const height = 240;
const frameBytes = width * height * 2;
const vram = 0xA5000000;
const framebufferAddress = 0xA05F8050;
const mapleStatus = 0xA05F6C18;
const aicaPanVolume = 0xA0700024;
const toneSamples = 100;

// PVR RGB565 scanout with 320x240 pixels doubled to the VGA scanout.
writeRegister(0xA05F80D0, 0);           // progressive VGA
writeRegister(0xA05F80D4, 0x007E0345);  // horizontal blanking
writeRegister(0xA05F80D8, 0x020C0359);  // 525 lines, 858 clocks per line
writeRegister(0xA05F80DC, 0x002801E0);  // vertical sync starts at line 480
writeRegister(0xA05F80CC, 0x002801E0);  // vertical blank interrupts
writeRegister(0xA05F80E8, 0x100);       // pixel doubling, unblank
writeRegister(0xA05F805C, (1 << 20) | ((height - 1) << 10) | (width / 2 - 1));

const colors = [0x025F, 0x04BF, 0xFBE0, 0xFAA0];
for (const [page, color] of colors.entries()) {
  constant(1, vram + page * frameBytes);
  constant(2, color * 0x10001);
  constant(3, frameBytes / 4);
  label(`fill${page}`);
  store(2, 1);
  addImmediate(1, 4);
  dt(3);
  bf(`fill${page}`);
}
writeRegister(0xA05F8044, 0x800007);    // 27 MHz RGB565, line doubling, enabled

// Maple port A controller condition request, one DMA packet per frame.
writeRegister(0xAC020000, 0x80000000);  // final descriptor, one 32-bit word
writeRegister(0xAC020004, 0x0C020020);  // receive buffer, physical address
writeRegister(0xAC020008, 0x00002009);  // recipient port A, GET CONDITION
writeRegister(0xA05F6C04, 0x0C020000);  // Maple DMA start address
writeRegister(0xA05F6C14, 1);           // Maple DMA enabled

// AICA loops a tiny mono PCM16 wave. Direct output is muted until A toggles
// the guest state. The ARM firmware is unnecessary for this channel.
for (const [half, sample] of [3500, -3500].entries()) {
  const pair = (sample & 0xFFFF) * 0x10001;
  constant(1, 0xA0801000 + half * toneSamples);
  constant(2, pair);
  movImmediate(3, toneSamples / 4);
  label(`wave${half}`);
  store(2, 1);
  addImmediate(1, 4);
  dt(3);
  bf(`wave${half}`);
}
writeRegister(0xA0700004, 0x1000, storeWord);        // sample offset
writeRegister(0xA070000C, toneSamples, storeWord);   // loop end
writeRegister(0xA0700010, 31, storeWord);            // fast attack, sustain
writeRegister(0xA0700028, 0x20, storeWord);          // low-pass filter off
writeRegister(0xA0702800, 15, storeWord);            // master volume
writeRegister(0xA0700000, 0xC200, storeWord);        // loop PCM16, key on

constant(4, 0xA05F810C);  // SPG status
constant(5, 1 << 13);     // SPG vertical sync status bit
constant(6, mapleStatus);
constant(7, 0xAC020028);  // response header + function code + button state
constant(8, framebufferAddress);
constant(9, vram);
constant(10, frameBytes);
movImmediate(11, 0);      // previous A press
movImmediate(12, 0);      // latched A state
movImmediate(13, 0);      // frame counter

label('waitVisible');
load(4, 0);
test(5, 0);
bf('waitVisible');
label('waitBlank');
load(4, 0);
test(5, 0);
bt('waitBlank');

movImmediate(0, 1);
store(0, 6);
label('waitMaple');
load(6, 0);
testR0(1);
bf('waitMaple');
load(7, 0);
testR0(4);                   // Maple A is active low
bf('released');
test(11, 11);
bf('draw');
movImmediate(11, 1);
mov(12, 0);
xorR0(1);
mov(0, 12);
constant(1, aicaPanVolume);
movImmediate(2, 0);
test(12, 12);
bt('volume');
constant(2, 0x0700);
label('volume');
storeWord(2, 1);
bra('draw');
label('released');
movImmediate(11, 0);

label('draw');
movImmediate(1, 0);
test(12, 12);
bt('phase');
add(10, 1);
add(10, 1);
label('phase');
mov(13, 0);
testR0(32);
bt('setFrame');
add(10, 1);
label('setFrame');
store(1, 8);
add(9, 1);
addImmediate(13, 1);
store(13, 1);                // mark this framebuffer dirty for the next vblank
bra('waitVisible');

if (code.length % 2 !== 0) {
  nop();
}
for (const [value, name] of literals) {
  label(name);
  emit(value & 0xFFFF);
  emit(value >>> 16);
}
for (const { at, target, bits, pcRelativeLong } of fixups) {
  const base = at * 2 + 4;
  const distance = labels.get(target) - (pcRelativeLong ? base & ~3 : base);
  if (pcRelativeLong) {
    if (distance % 4 !== 0 || distance < 0 || distance / 4 > 0xFF) {
      throw new Error(`SH-4 literal out of range at byte ${at * 2}`);
    }
    code[at] |= distance / 4;
  } else {
    const offset = distance / 2;
    const limit = 1 << (bits - 1);
    if (!Number.isInteger(offset) || offset < -limit || offset >= limit) {
      throw new Error(`SH-4 branch to ${target} out of range at byte ${at * 2}`);
    }
    code[at] |= offset & ((1 << bits) - 1);
  }
}

const sector = 2048;
const gdLba = 45000;
const disc = Buffer.alloc(sector * 32);
const bootName = 'COLOR.BIN';
const header = [
  [16, 'SEGA SEGAKATANA'], [16, 'HOLLYCAST'], [5, '0000'],
  [6, 'GD-ROM'], [5, '1/1'], [8, 'JUE'], [4, '0000'], [4, '0100'],
  [10, 'HC-COLOR'], [6, 'V1.000'], [8, '20261201'], [8, ''],
  [16, bootName], [16, 'HOLLYCAST'], [128, 'HOLLYCAST COLOR TEST'],
];
disc.write(header.map(([size, value]) => value.padEnd(size)).join(''), 0, 'ascii');
bootstrap.copy(disc, 0x300);

const pvd = disc.subarray(16 * sector, 17 * sector);
const terminator = disc.subarray(17 * sector, 18 * sector);
const root = disc.subarray(18 * sector, 19 * sector);
const bootFile = disc.subarray(19 * sector, 20 * sector);
if (code.length * 2 > bootFile.length) {
  throw new Error('Guest program is too large for the boot file sector');
}
code.forEach((op, i) => bootFile.writeUInt16LE(op, i * 2));

function wordBoth(buffer, at, value) {
  buffer.writeUInt16LE(value, at);
  buffer.writeUInt16BE(value, at + 2);
}

function longBoth(buffer, at, value) {
  buffer.writeUInt32LE(value, at);
  buffer.writeUInt32BE(value, at + 4);
}

function directoryRecord(name, lba, size, directory = false) {
  const record = Buffer.alloc(33 + name.length + Number(name.length % 2 === 0));
  record[0] = record.length;
  longBoth(record, 2, lba);
  longBoth(record, 10, size);
  record.set([126, 12, 1], 18);  // year since 1900, month, day
  record[25] = directory ? 2 : 0;
  wordBoth(record, 28, 1);
  record[32] = name.length;
  record.write(name, 33, 'ascii');
  return record;
}

pvd[0] = 1;
pvd.write('CD001', 1, 'ascii');
pvd[6] = 1;
pvd.write('HOLLYCAST_COLOR_TEST'.padEnd(32), 40, 'ascii');
longBoth(pvd, 80, gdLba + disc.length / sector);
wordBoth(pvd, 120, 1);
wordBoth(pvd, 124, 1);
wordBoth(pvd, 128, sector);
const rootRecord = directoryRecord('\0', gdLba + 18, sector, true);
rootRecord.copy(pvd, 156);
pvd[881] = 1;
terminator[0] = 255;
terminator.write('CD001', 1, 'ascii');
terminator[6] = 1;
Buffer.concat([
  rootRecord,
  directoryRecord('\x01', gdLba + 18, sector, true),
  directoryRecord(`${bootName};1`, gdLba + 19, sector),
]).copy(root);

mkdirSync(output);
writeFileSync(join(output, 'Hollycast Color Test.gdi'),
  '3\n1 0 4 2048 low.raw 0\n2 450 0 2352 silence.raw 0\n3 45000 4 2048 guest.raw 0\n');
writeFileSync(join(output, 'low.raw'), Buffer.alloc(sector));
writeFileSync(join(output, 'silence.raw'), Buffer.alloc(2352));
writeFileSync(join(output, 'guest.raw'), disc);
