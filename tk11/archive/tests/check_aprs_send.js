// Runs the modem of the APRS app, its C (leaf_modem.c) turned into JavaScript, against the clock and the bus of a TK11: a
// SysTick of 1 ms (10 ms on the UV-K1), 40 us for each write to the BK4829, interrupts in the way, and a processor that is
// some percent away from 48 MHz, which the firmware has measured. Then an independent receiver reads the tones back.
// Nothing is compiled.
//   node tk11/archive/tests/check_aprs_send.js [path of leaf_modem.c]
const fs = require('fs'), path = require('path'), { Worker, isMainThread, parentPort, workerData } = require('worker_threads');
const file = process.argv[2] || path.join(__dirname, '../../../App/apps/aprs/leaf_modem.c');
const c = fs.readFileSync(file, 'utf8');
const app = name => fs.readFileSync(path.join(__dirname, '../../../App', name), 'utf8').replace(/\s+/g, ' ');
let good = true;
const check = (what, ok, more) => { console.log((ok ? 'ok      ' : 'FAILED  ') + what + (ok || more === undefined ? '' : ' ' + JSON.stringify(more))); good = good && ok; };

const def = n => { const t = c.match(new RegExp('#define ' + n + '\\s+(.+)'))[1].replace(/\/\*.*/, '').replace(/(\d)u\b/g, '$1'); return eval(t); };
const K = Object.fromEntries(['CYC_PER_BIT', 'REG_51', 'REG_70', 'REG_71', 'F_MARK', 'F_SPACE', 'TXDELAY_FLAGS', 'TAIL_FLAGS'].map(n => [n, def(n)]));

function fn(name) {
  const i = c.search(new RegExp('^(static )?(uint32_t|void|bool) ' + name + '\\(', 'm'));
  const args = c.slice(c.indexOf('(', i) + 1, c.indexOf(')', i));
  let j = c.indexOf('{', i), k = j, depth = 0;
  do { if (c[k] == '{') depth++; if (c[k] == '}') depth--; k++; } while (depth);
  const body = c.slice(j, k).replace(/\/\*[\s\S]*?\*\//g, '').replace(/memset\(&m, 0, sizeof m\);/, 'm = { space: 0, ones: 0, previous: 0, cycles: 0, next: 0 };')
    .replace(/const app_api_t \*A = aprs\.A;/, 'const A = aprs.A;').replace(/const uint8_t \*frame = [^;]*;/, 'const frame = aprs.frame;')
    .replace(/\((int32_t|uint16_t|uint32_t)\)(\(|\d)/g, (m, t, x) => (x == '(' ? { int32_t: 'I32', uint16_t: 'U16', uint32_t: '' }[t] + '(' : x))
    .replace(/const uint(8|32)_t /g, 'const ').replace(/\buint(8|32)_t (\w+\s*=)/g, 'let $2').replace(/\b(0x[0-9A-Fa-f]+|\d+)u\b/g, '$1')
    .replace(/m\.cycles \+= ([^;]*);/, 'm.cycles = (($1) + m.cycles) >>> 0;').replace(/->/g, '.').replace(/SYST_VAL/g, 'syst()').replace(/SYST_LOAD/g, 'LOAD')
    .replace(/\b(CYC_PER_BIT|REG_\d\d|F_MARK|F_SPACE|TXDELAY_FLAGS|TAIL_FLAGS)\b/g, 'K.$1');
  return `function ${name}(${args.split(',').map(x => x.trim().match(/\w*$/)[0]).filter(x => x != 'void')}) ${body}`;
}

// ---- the radio ----
const I32 = x => x | 0, U16 = x => x & 65535, app_cycles_before = (now, deadline) => I32(now - deadline) < 0;
let HZ, LOAD, t, m, aprs, tones, calls, irq;   // HZ: the real clock of the processor; t counts its cycles
const pass = cycles => {                       // time goes by, with the 1 ms interrupt, longer every 10 ms
  const from = Math.floor(t / (LOAD + 1)); t += cycles;
  const to = Math.floor(t / (LOAD + 1));
  if (to > from) t += irq * (to % 10 ? 1 : 5);
};
const syst = (cost = 24) => { pass(cost); return LOAD - Math.floor(t) % (LOAD + 1); };
// SYSTICK_SetClock() and app_cycles_raw(), written again here: say so if the C changes.
if (isMainThread) check('the clock of the firmware is the one of this check', app('driver/systick.c').includes('load = (Hz + 500) / 1000 - 1;') && app('apps/app_overlay.c')
  .includes('return tick * (APP_CYC_HZ / 1000u) + (SysTick->LOAD - val) * (APP_CYC_HZ / 1000u) / (SysTick->LOAD + 1u);'));
const cycles_48mhz = () => {                    // about 80 cycles: a call through the table, reads, a division
  const val = syst(80), tick = Math.floor(t / (LOAD + 1)), each = 48e6 * (LOAD > 1e5 ? 0.01 : 0.001);
  return (tick * each + Math.floor((LOAD - val) * each / (LOAD + 1))) >>> 0;
};
// options.hz: the real clock; options.measured: what the firmware takes it for, 48 MHz up to v8.0.1
function radio(frame, options) {
  HZ = options.hz || 48e6; LOAD = options.tick ? options.tick * HZ - 1 : Math.floor(((options.measured || HZ) + 500) / 1000) - 1;
  irq = (options.irq || 0) * HZ / 1e6; t = options.start || 0; tones = []; calls = [];
  const bus = (options.bus || 40) * HZ / 1e6;
  aprs = { frame, tx_len: frame.length, tx_level: 66, tx_twist: options.twist || 0, tx_sent: 0, A: { cycles_48mhz,
    tx_state: () => options.state || 0, tx_set_params: () => calls.push('on'), tx_tone: () => {}, tx_mute: () => calls.push('mute'), tx_end: () => calls.push('off'),
    bk_write: (r, v) => { pass(bus); if (r == 0x71) tones.push([t, v]); } } };
}
eval(['clock_cycles', 'wait_bit', 'tone', 'bit', 'byte', 'aprs_modem_send'].filter(n => c.includes(' ' + n + '(')).map(fn).join('\n') + '\nglobalThis.send = aprs_modem_send;');

// ---- an independent AX.25 frame and receiver ----
const crc = f => { let v = 0xFFFF; for (const b of f) { v ^= b; for (let i = 0; i < 8; i++) v = v & 1 ? (v >> 1) ^ 0x8408 : v >> 1; } return v ^ 0xFFFF; };
const call = (name, ssid, last) => [...name.padEnd(6)].map(x => x.charCodeAt(0) << 1).concat(0x60 | ssid << 1 | (last ? 1 : 0));
function frame(text) {
  const f = [...call('APFK11', 0), ...call('NOCALL', 7), ...call('WIDE1', 1, true), 3, 0xF0, ...Buffer.from(text)], v = crc(f);
  return f.concat(v & 255, v >> 8);
}
function listen(noise) {                       // tones -> sound at 48 kHz -> mark or space -> bits -> frames
  const RATE = 48000, end = t, sound = [], STEP = 240;   // both tones come back to the same phase after 240 samples
  let phase = 0, k = 0;
  for (let i = Math.ceil(tones[0][0] / HZ * RATE); i / RATE * HZ < end; i++) {
    while (k + 1 < tones.length && tones[k + 1][0] <= i / RATE * HZ) k++;
    phase += 2 * Math.PI * tones[k][1] / 10.32444 / RATE;
    sound.push(Math.sin(phase) + noise * (Math.random() + Math.random() + Math.random() - 1.5));
  }
  const N = 40, level = [];
  const sums = [1200, 2200].map(f => {
    const re = new Float64Array(sound.length + 1), im = new Float64Array(sound.length + 1);
    const [cos, sin] = [Math.cos, Math.sin].map(g => Float64Array.from({ length: STEP }, (_, i) => g(2 * Math.PI * f * i / RATE)));
    for (let i = 0; i < sound.length; i++) { re[i + 1] = re[i] + sound[i] * cos[i % STEP]; im[i + 1] = im[i] + sound[i] * sin[i % STEP]; }
    return [re, im];
  });
  const energy = ([re, im], i) => { const a = re[i] - re[i - N], b = im[i] - im[i - N]; return a * a + b * b; };
  for (let i = N; i < sound.length; i++) level.push(energy(sums[0], i) > energy(sums[1], i) ? 1 : 0);
  const frames = [], bits = []; let clock = 0, last = 0, was = 0;
  level.forEach((v, i) => { if (v != was) { clock += (N / 2 - clock) * 0.3; was = v; } if (++clock >= N) { clock -= N; bits.push(v == last ? 1 : 0); last = v; } });
  let ones = 0, data = [];
  for (const b of bits) {
    if (b) { ones++; data.push(1); continue; }
    if (ones == 6) { data.length -= Math.min(7, data.length);
      if (data.length >= 136 && data.length % 8 == 0) { const f = []; for (let i = 0; i < data.length; i += 8) f.push(data.slice(i, i + 8).reduce((a, x, j) => a | x << j, 0)); if (crc(f.slice(0, -2)) == (f.at(-2) | f.at(-1) << 8)) frames.push(f); }
      data = []; } else if (ones != 5) data.push(0);
    ones = 0;
  }
  return frames;
}
const TEXTS = ['!4852.45N/00219.32E>Test', ':NOCALL-7 :Hello{12', '\xFF\xFF\xFF\xFF\x7E\x7E~~~~\x00\x00', 'x'.repeat(180)];
const same = (a, b) => a.length == 1 && a[0].join() == b.join();

// All the sendings of a radio, one thread for each radio. 49.0 and 49.7 MHz: the two radios measured.
const CLOCKS = [48e6, 49.0e6, 49.7e6, 46.9e6];
function sendings(hz) {
  let read = 0, all = 0, worst = 0, slow = 0, order = true;
  for (const irq of [0, 5, 20]) for (const start of [0, 1000, 47900, 123456]) for (const text of TEXTS) {
    const f = frame(text); radio(f, { hz, irq, start });
    const sent = send(); all++; if (sent && same(listen(0.6), f)) read++;
    const at = tones.slice(1).map(x => (x[0] - tones[1][0]) / HZ * 1200);
    worst = Math.max(worst, ...at.map(x => Math.abs(x - Math.round(x)))); slow = Math.max(slow, t / HZ);
    order = order && calls.join() == 'on,mute,off';
  }
  return { read, all, worst, slow, order };
}
async function main() {
  const results = await Promise.all(CLOCKS.map(hz => new Promise((resolve, reject) =>
    new Worker(__filename, { workerData: hz, argv: process.argv.slice(2) }).on('message', resolve).on('error', reject))));
  results.forEach(({ read, all, worst, slow, order }, i) => {
    const mhz = `at ${(CLOCKS[i] / 1e6).toFixed(1)} MHz: `;
    check(`${mhz}${read} frames of ${all} read back, with noise and interrupts`, read == all);
    check(`${mhz}no tone starts more than ${(worst * 100).toFixed(1)} % of a bit from its time`, worst < 0.15, worst);
    check(`${mhz}the longest one lasts ${slow.toFixed(2)} s, the calls are in order`, slow < 3 && order);
  });
  radio(frame(TEXTS[0]), { state: 1 });
  check('refused by the firmware: nothing is sent', !send() && !calls.length && !tones.length, calls);
  radio(frame(TEXTS[0]), { tick: 0.01 }); send(); const k1 = tones.map(x => x[1]).join();
  radio(frame(TEXTS[0]), {}); send();
  check('the same tones as with the clock of the UV-K1', tones.map(x => x[1]).join() == k1);
  console.log(good ? 'ALL GOOD' : 'SOME FAILED');
  process.exit(good ? 0 : 1);
}
if (isMainThread) main(); else parentPort.postMessage(sendings(workerData));
