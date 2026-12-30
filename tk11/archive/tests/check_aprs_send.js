// Runs the modem of the APRS app, the C of the UV-K1's leaf_modem.c turned into JavaScript, against the clock and the bus of
// a TK11: a SysTick of 1 ms (10 ms on the UV-K1), 40 us for each write to the BK4829, interrupts in the way. Then an
// independent receiver reads the tones back. Nothing is compiled.
//   node tk11/archive/tests/check_aprs_send.js [path of leaf_modem.c]
const fs = require('fs'), path = require('path');
const file = process.argv[2] || path.join(__dirname, '../../../App/apps/aprs/leaf_modem.c');
const c = fs.readFileSync(file, 'utf8');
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
const HZ = 48e6, I32 = x => x | 0, U16 = x => x & 65535;
let LOAD, t, m, aprs, tones, calls, irq;
const pass = cycles => {                       // time goes by, with the 1 ms interrupt, longer every 10 ms
  const from = Math.floor(t / (LOAD + 1)); t += cycles;
  const to = Math.floor(t / (LOAD + 1));
  if (to > from) t += irq * (to % 10 ? 1 : 5);
};
const syst = () => { pass(24); return LOAD - Math.floor(t) % (LOAD + 1); };
function radio(frame, options) {
  LOAD = (options.tick || 0.001) * HZ - 1; irq = (options.irq || 0) * 48; t = options.start || 0; tones = []; calls = [];
  const bus = (options.bus || 40) * 48;
  aprs = { frame, tx_len: frame.length, tx_level: 66, tx_twist: options.twist || 0, tx_sent: 0, A: {
    tx_state: () => options.state || 0, tx_set_params: () => calls.push('on'), tx_tone: () => {}, tx_mute: () => calls.push('mute'), tx_end: () => calls.push('off'),
    bk_write: (r, v) => { pass(bus); if (r == 0x71) tones.push([t, v]); } } };
}
eval(['clock_cycles', 'tone', 'bit', 'byte', 'aprs_modem_send'].map(fn).join('\n') + '\nglobalThis.send = aprs_modem_send;');

// ---- an independent AX.25 frame and receiver ----
const crc = f => { let v = 0xFFFF; for (const b of f) { v ^= b; for (let i = 0; i < 8; i++) v = v & 1 ? (v >> 1) ^ 0x8408 : v >> 1; } return v ^ 0xFFFF; };
const call = (name, ssid, last) => [...name.padEnd(6)].map(x => x.charCodeAt(0) << 1).concat(0x60 | ssid << 1 | (last ? 1 : 0));
function frame(text) {
  const f = [...call('APFK11', 0), ...call('NOCALL', 7), ...call('WIDE1', 1, true), 3, 0xF0, ...Buffer.from(text)], v = crc(f);
  return f.concat(v & 255, v >> 8);
}
function listen(noise) {                       // tones -> sound at 48 kHz -> mark or space -> bits -> frames
  const RATE = 48000, end = t, sound = [];
  let phase = 0, k = 0;
  for (let i = Math.ceil(tones[0][0] / HZ * RATE); i / RATE * HZ < end; i++) {
    while (k + 1 < tones.length && tones[k + 1][0] <= i / RATE * HZ) k++;
    phase += 2 * Math.PI * tones[k][1] / 10.32444 / RATE;
    sound.push(Math.sin(phase) + noise * (Math.random() + Math.random() + Math.random() - 1.5));
  }
  const N = 40, level = [];
  const sums = [1200, 2200].map(f => { const re = [0], im = [0]; sound.forEach((s, i) => { const a = 2 * Math.PI * f * i / RATE; re.push(re[i] + s * Math.cos(a)); im.push(im[i] + s * Math.sin(a)); }); return [re, im]; });
  for (let i = N; i < sound.length; i++) { const e = sums.map(([re, im]) => (re[i] - re[i - N]) ** 2 + (im[i] - im[i - N]) ** 2); level.push(e[0] > e[1] ? 1 : 0); }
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

let read = 0, all = 0, worst = 0, slow = 0;
for (const irq of [0, 5, 20]) for (const start of [0, 1000, 47900, 123456]) for (const text of TEXTS) {
  const f = frame(text); radio(f, { irq, start });
  const sent = send(); all++; if (sent && same(listen(0.6), f)) read++;
  const at = tones.slice(1).map(x => (x[0] - tones[1][0]) / K.CYC_PER_BIT);
  worst = Math.max(worst, ...at.map(x => Math.abs(x - Math.round(x)))); slow = Math.max(slow, t / HZ);
  if (calls.join() != 'on,mute,off') check('order of the calls', false, calls);
}
check(`${read} frames of ${all} read back, with noise and interrupts`, read == all);
check(`no tone starts more than ${(worst * 100).toFixed(1)} % of a bit from its time`, worst < 0.15, worst);
check(`the longest one lasts ${slow.toFixed(2)} s`, slow < 3);
radio(frame(TEXTS[0]), { state: 1 });
check('refused by the firmware: nothing is sent', !send() && !calls.length && !tones.length, calls);
radio(frame(TEXTS[0]), { tick: 0.01 }); send(); const k1 = tones.map(x => x[1]).join();
radio(frame(TEXTS[0]), {}); send();
check('the same tones as with the clock of the UV-K1', tones.map(x => x[1]).join() == k1);
console.log(good ? 'ALL GOOD' : 'SOME FAILED');
process.exit(good ? 0 : 1);
