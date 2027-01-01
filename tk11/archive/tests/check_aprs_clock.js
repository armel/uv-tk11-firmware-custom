// How far from 48 MHz may the clock of a TK11 be when it sends APRS? The modem of the APRS app, the C of leaf_modem.c turned
// into JavaScript by check_aprs_send.js, runs on a processor that is not at 48 MHz; then three receivers read its tones:
//   - Dire Wolf: its bit clock goes 26 % of the way at each change of tone (pll_locked_inertia 0.74);
//   - multimon-ng: 1.4 % of a bit at each change (SPHASEINC / 8);
//   - Fusion on a TK11: the modem of the BK4829, two samples a bit, that follows nothing (App/app/aprs.c).
// These are models of how each follows the bits, not their code. Nothing is compiled, nothing is written.
// The first table is for a clock that is wrong and not known, as up to v8.0.1; the second one for a clock that the firmware
// measures on its crystal, as SYSTEM_MeasureRc() does, then gives to the app.
//   node tk11/archive/tests/check_aprs_clock.js [frames for each case]
const fs = require('fs'), path = require('path');
const FRAMES = +process.argv[2] || 30;       // about 40 s
const source = fs.readFileSync(path.join(__dirname, 'check_aprs_send.js'), 'utf8');
const MEASURES = +fs.readFileSync(path.join(__dirname, '../../../App/driver/system.c'), 'utf8').match(/#define RC_MEASURES (\d+)u/)[1];
const argv = process.argv; process.argv = argv.slice(0, 2);
// The clock, the radio and the frames of the other check, without its receiver nor its checks.
const kit = new Function('require', '__dirname', source.slice(0, source.indexOf('function listen(noise)')) +
  '\nreturn { frame, crc, run(f, options) { radio(f, options); send(); return { tones, end: t }; } };')(require, __dirname);
process.argv = argv;

let seed = 1;
const random = () => { seed = (seed * 1103515245 + 12345) % 2147483648; return seed / 2147483648; };

// Tones -> sound at `rate` -> mark or space, one value a sample. hz: the real clock of the processor.
const TABLES = {};
const table = rate => TABLES[rate] ||= [1200, 2200].map(f => [Math.cos, Math.sin].map(g =>
  Float64Array.from({ length: rate }, (_, i) => g(2 * Math.PI * f * i / rate))));
function slicer({ tones, end }, hz, rate, noise) {
  const N = Math.floor(rate / 1200), first = tones[0][0] / hz * rate + random();
  const length = Math.floor(end / hz * rate - first), sound = new Float64Array(length), level = new Uint8Array(length - N);
  const at = tones.map(x => x[0] / hz * rate - first), step = tones.map(x => 2 * Math.PI * x[1] / 10.32444 / rate);
  for (let i = 0, k = 0, phase = random() * 6; i < length; i++) {
    while (k + 1 < at.length && at[k + 1] <= i) k++;
    phase += step[k];
    sound[i] = Math.sin(phase) + noise * 2 * (random() + random() + random() - 1.5);
  }
  const [[mc, ms], [sc, ss]] = table(rate); let a = 0, b = 0, c = 0, d = 0;
  for (let i = 0; i < length; i++) {
    const j = i % rate; a += sound[i] * mc[j]; b += sound[i] * ms[j]; c += sound[i] * sc[j]; d += sound[i] * ss[j];
    if (i < N) continue;
    const q = (i - N) % rate, x = sound[i - N]; a -= x * mc[q]; b -= x * ms[q]; c -= x * sc[q]; d -= x * ss[q];
    level[i - N] = a * a + b * b > c * c + d * d ? 1 : 0;
  }
  return level;
}

// Levels, one a bit -> is the frame in them?
function holds(levels, wanted) {
  let ones = 0, data = [], last = 0;
  for (const v of levels) {
    const b = v == last ? 1 : 0; last = v;
    if (b) { ones++; data.push(1); continue; }
    if (ones == 6) {
      data.length -= Math.min(7, data.length);
      if (data.length == wanted.length * 8 &&
          wanted.every((x, i) => data.slice(i * 8, i * 8 + 8).reduce((a, y, j) => a | y << j, 0) == x)) return true;
      data = [];
    } else if (ones != 5) data.push(0);
    ones = 0;
  }
  return false;
}

const RECEIVERS = {
  'Dire Wolf': [48000, level => {
    const bits = []; let clock = 0, was = 0;                 // 0 at a change, +-0.5 in the middle of a bit
    for (const v of level) {
      if (v != was) { clock *= 0.74; was = v; }
      clock += 1200 / 48000;
      if (clock >= 0.5) { clock -= 1; bits.push(v); }
    }
    return [bits];
  }],
  'multimon-ng': [22050, level => {
    const INC = Math.floor(0x10000 * 1200 * 2 / 22050), bits = []; let phase = 0, was = 0;
    for (let i = 0; i < level.length; i += 2) {
      if (level[i] != was) { phase += phase < 0x8000 - INC / 2 ? INC >> 3 : -(INC >> 3); was = level[i]; }
      phase += INC;
      if (phase >= 0x10000) { phase &= 0xFFFF; bits.push(level[i]); }
    }
    return [bits];
  }],
  'Fusion on a TK11': [48000, level => {
    const start = Math.floor(random() * 20), two = [[], []];
    for (let i = start, n = 0; i < level.length; i += 20, n++) two[n & 1].push(level[i]);
    return two;
  }]
};

const SHORT = '!4852.45N/00219.32E>Test', LONG = SHORT + 'x'.repeat(120);
const ERRORS = [0, 0.02, 0.05, 0.1, 0.2, 0.5, 1, 2.1, 3.5];
const NOISE = 0.5, SENDINGS = 4, results = {}, corrected = {};
// ClkUseOsc32kCheckRc48m(): whole cycles in two periods of the crystal, times 16384
const measure = hz => { let sum = 0; for (let i = 0; i < MEASURES; i++) sum += Math.floor(hz / 16384 + random()) * 16384; return Math.floor(sum / MEASURES); };
const good = (read, rate, sent, f, hz) => {
  let n = 0;
  for (let i = 0; i < FRAMES; i++) if (read(slicer(sent[i % SENDINGS], hz, rate, NOISE)).some(bits => holds(bits, f))) n++;
  return Math.round(n / FRAMES * 100);
};
for (const [size, text] of [['short', SHORT], ['long', LONG]]) {
  const f = kit.frame(text);
  // The app counts cycles, whatever they last: the same sendings serve for every clock.
  const sent = Array.from({ length: SENDINGS }, (_, i) => kit.run(f, { irq: 5, start: i * 12345 }));
  for (const [name, [rate, read]] of Object.entries(RECEIVERS)) {
    const row = results[`${name}, ${size} (${f.length} bytes)`] = {};
    for (const error of ERRORS) row[`+${error} %`] = good(read, rate, sent, f, 48e6 * (1 + error / 100));
  }
  for (const mhz of [46.9, 48, 49.0, 49.7]) {
    const hz = mhz * 1e6 + random() * 2e4;
    const sent = Array.from({ length: SENDINGS }, (_, i) => kit.run(f, { irq: 5, start: i * 12345, hz, measured: measure(hz) }));
    for (const [name, [rate, read]] of Object.entries(RECEIVERS))
      (corrected[`${name}, ${size} (${f.length} bytes)`] ||= {})[`${mhz.toFixed(1)} MHz`] = good(read, rate, sent, f, hz);
  }
}
console.log(`Frames read, in %, for a clock that is too fast (${FRAMES} frames each, some noise):`);
console.table(results);
console.log(`The same with the clock measured by the firmware, ${MEASURES} times:`);
console.table(corrected);
