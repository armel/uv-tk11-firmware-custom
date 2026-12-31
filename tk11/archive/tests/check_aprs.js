// Runs the APRS receiver of the firmware, the C of App/app/aprs.c turned into JavaScript, on frames made by an independent
// AX.25 encoder, behind a model of the modem of the BK4829: 2 samples a bit, a sync word of 16 bits, 8 words of FIFO, the
// flags of REG_02, a listening that ends after 2042 bytes. The main screen too: what it does to the chip when the squelch
// opens and closes, and its sound. Nothing is compiled.
//   node tk11/archive/tests/check_aprs.js [another aprs.c [another app.c]]
const fs = require('fs'), path = require('path'), { spawn } = require('child_process');
const PART = process.env.CHECK_APRS_PART;   // the checks run in parts, at the same time, in processes of their own
// Reproduce a run (including noise and clock phase) with CHECK_APRS_SEED.
let seed = (Number(process.env.CHECK_APRS_SEED || 11) + Number(PART || 0)) >>> 0;
const random = () => ((seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0) / 4294967296);
const c = fs.readFileSync(process.argv[2] || path.join(__dirname, '../../../App/app/aprs.c'), 'utf8') +
  '\n' + ['bk4819.h', 'bk_fsk.h', 'bk_fsk.c'].map(f => fs.readFileSync(path.join(__dirname, '../../../App/driver', f), 'utf8')).join('\n');
const app = fs.readFileSync(process.argv[3] || path.join(__dirname, '../../../App/app/app.c'), 'utf8');
const DUAL_HOLDS = /gScheduleDualWatch\s*\n#ifdef ENABLE_FEAT_F4HWN_APRS\s*\n\s*&& !APRS_IsBusy\(\)/.test(app);   // the dual watch waits for the end of a frame
const def = n => { const [, word, times, of] = c.match(new RegExp('#define ' + n + '\\s+(?:(\\w+)|\\((\\d+)u \\* (\\w+)\\))')) || [0, '0']; return of ? times * def(of) : Number(word.replace(/u$/i, '')); };
const NAMES = ['FRAME_MIN', 'FRAME_MAX', 'FCS_GOOD', 'NSL', 'PRE_BITS', 'FIFO_WORDS', 'FIFO_EVENTS', 'FIFO_POLL_US', 'LATE_MS', 'WINDOW_MS', 'CHECK_MS', 'DUP_MS', 'END_MS', 'SQUELCH_MS',
               'MODEM_REG_58', 'MODEM_REG_70', 'MODEM_REG_71', 'MODEM_REG_72', 'MODEM_REG_73', 'MODEM_SYNC_WORD', 'MODEM_CLEAR', 'MODEM_RX', 'SQUELCH_NOISE_OPEN', 'SQUELCH_NOISE_CLOSE'];
const K = Object.fromEntries(NAMES.map(n => [n, def(n)]));
K.DUAL_WATCH_OFF = 0;
K.BK4819_REG_71 = 0x71;
K.BK4819_REG_72 = 0x72;
Object.assign(K, { BK4819_REG_02_FSK_RX_SYNC: 2, BK4819_REG_02_FSK_FIFO_ALMOST_FULL: 0x1000, BK4819_REG_02_FSK_RX_FINISHED: 0x2000, MODEM_FLAGS: 0x3002,
  BK4819_REG_02: 2, BK4819_REG_0C: 0x0C, BK4819_REG_3F: 0x3F, BK4819_REG_58: 0x58, BK4819_REG_59: 0x59, BK4819_REG_5F: 0x5F, BK4819_REG_70: 0x70,
  MODEM_WAITS: 0, MODEM_GIVES: 1, MODEM_ENDED: 2, TIMER0_IRQn: 6, SCAN_OFF: 0, MODULATION_FM: 0, CODE_TYPE_OFF: 0, BK4819_REG_3F_CxCSS_TAIL: 0x400, BK4819_GPIO6_PIN2_GREEN: 0, BK4819_AF_MUTE: 0, BK4819_AF_FM: 1 });

// ---- C to JavaScript, for these functions only ----
function fn(name) {
  const i = c.search(new RegExp('^(static )?(inline )?(void|bool|uint16_t|uint32_t) ' + name + '\\([^;]*?\\)\\s*\\{', 'm'));
  if (i < 0) throw name + ' not found';
  const args = c.slice(c.indexOf('(', i) + 1, c.indexOf(')', i));
  let j = c.indexOf('{', i), k = j, depth = 0;
  do { if (c[k] == '{') depth++; if (c[k] == '}') depth--; k++; } while (depth);
  const body = c.slice(j, k).replace(/\/\*[\s\S]*?\*\//g, '').replace(/'(.)'/g, (m, x) => String(x.charCodeAt(0)))
    .replace(/static const uint16_t setup\[\]\[2\] = (\{[\s\S]*?\n    \});/, (m, t) => 'const setup = ' + t.replace(/\{/g, '[').replace(/\}/g, ']') + ';')
    .replace(/sizeof\(setup\) \/ sizeof\(setup\[0\]\)/, 'setup.length').replace(/memset\(s_sl, 0, sizeof\(s_sl\)\);/, 'clear();')
    .replace(/#ifdef (?:ENABLE_FMRADIO_EMBEDDED|TK11_POCSAG_PROBE)[\s\S]*?#endif/g, '').replace(/\(BK4819_REGISTER_t\)/g, '').replace(/(const )?sl_t \*(const )?m\s*= &/g, 'const m = ')
    .replace(/BK_FSK_Event \*event = &/g, 'const event = ')
    .replace('BK_FSK_Event event;', 'const event = {};').replace('BK_FSK_Pop(&event)', 'BK_FSK_Pop(event)')
    .replace('*event = s_fifo.events[tail % FIFO_EVENTS];', 'Object.assign(event, s_fifo.events[tail % FIFO_EVENTS]);')
    .replace('SCHEDULER_GetTick10ms() * 10u', 'aprs_ms()')
    .replace(/\((uint8_t|uint16_t)\)\(/g, (m, t) => (t == 'uint8_t' ? 'U8(' : 'U16('))
    .replace(/const (uint8_t|uint16_t|uint32_t|bool) /g, 'const ').replace(/\b(unsigned|uint8_t|uint16_t|uint32_t|bool) (\w+\s*=)/g, 'let $2')
    .replace(/\((int32_t|void)\)/g, '').replace(/->/g, '.').replace(/\b(0x[0-9A-Fa-f]+|\d+)u\b/g, '$1').replace(/now - ([\w.]+)/g, '(now - $1)')
    .replace(/hdlcBit\(m, lv == m\.last\)/, 'hdlcBit(m, lv == m.last ? 1 : 0)').replace(/!= 0;/g, '!= 0 ? 1 : 0;');
  const js = body.replace(/\b[A-Z]\w*\b/g, w => (w in K ? 'K.' + w : w));
  return `function ${name}(${args.split(',').map(x => x.trim().match(/\w*$/)[0]).filter(x => x != 'void')}) ${js}`;
}
const U8 = x => x & 255, U16 = x => x & 65535;
let now_ms, chip, s_sl, s_modem, s_fifo, s_held, gAprsRxActive, gScanStateDir, got, s_rx = 0;
let g_SquelchLost = false;
const gRxVfo = { Modulation: 0, pRX: { CodeType: 0 }, SquelchOpenGlitchThresh: 32, SquelchCloseGlitchThresh: 37, SquelchOpenNoiseThresh: 52, SquelchCloseNoiseThresh: 57 }, gEeprom = { SQUELCH_LEVEL: 1 }, MIN = Math.min, BK4819_ToggleGpioOut = () => {}, FUNCTION_IsRx = () => false,
  BK4819_SetSquelchGlitch = (open, close) => { chip.write(0x4E, 0x6F00 | open); chip.write(0x4D, 0xA000 | close); }, BK4819_SetSquelchNoise = (open, close) => chip.write(0x4F, close << 8 | open),
  limits = () => { BK4819_SetSquelchGlitch(gRxVfo.SquelchOpenGlitchThresh, gRxVfo.SquelchCloseGlitchThresh); BK4819_SetSquelchNoise(gRxVfo.SquelchOpenNoiseThresh, gRxVfo.SquelchCloseNoiseThresh); },   // BK4819_SetupSquelch(): 433 MHz, level 1
  BK4819_SetAF = mode => chip.write(0x47, 0x6042 | mode << 8);
const clear = () => { s_sl = Array.from({ length: K.NSL }, () => ({ n: 0, crc: 0, last: 0, sr: 0, ones: 0, byte: 0, nb: 0, inframe: 0, hdr: 0, bits: 0, pre: false, buf: [] })); };
let clock = 1;   // of the processor, against the one of the radio chip
const aprs_ms = () => {
  if (chip.waits && !chip.irq) chip.run(now_ms += 0.1);    // foreground waits for the last batch at squelch close
  return Math.floor((chip.irq ? chip.at : now_ms) * clock / 10) * 10;
};
const aprs_busy_elsewhere = () => false;
const __DMB = () => {}, __ISB = () => {}, __DSB = () => {}, Timer0IntClr = () => {}, NVIC_ClearPendingIRQ = () => {};
const Timer0Set = us => { chip.period = us / 1000 / clock; chip.next = now_ms + chip.period; };
const Timer0Close = () => { chip.next = Infinity; };
const NVIC_EnableIRQ = () => { chip.enabled = true; }, NVIC_DisableIRQ = () => { chip.enabled = false; };
const accept = m => { const f = m.buf.slice(0, m.n - 2), key = m.buf.slice(0, m.n).join(); if (!got.some(x => x.key == key && now_ms - x.at < K.DUP_MS)) { got.push({ key, at: now_ms, f }); s_rx++; } };
const BK4819_WriteRegister = (r, v) => chip.write(r, v);
const BK4819_ReadRegister = r => chip.read(r);
const HAS = ['modem_time', 'modem_missed', 'modem_squelch', 'modem_input', 'modem_mask', 'squelch_follow', 'aprs_rx_start', 'APRS_OnModulation', 'APRS_BeforeSetup', 'APRS_KeepModem'].filter(n => new RegExp('(void|bool|uint16_t|uint32_t) ' + n + '\\([^;]*\\)\\s*\\{').test(c));
eval([...HAS, 'BK4819_PollInterrupts', 'TIMER0_Handler', 'BK_FSK_Start', 'BK_FSK_Pause', 'BK_FSK_Stop', 'BK_FSK_Running', 'BK_FSK_Pending', 'BK_FSK_Overrun', 'BK_FSK_Pop', 'fifo_take', 'callChar', 'isUI', 'hdlcBit', 'slicers_reset', 'modem_off', 'modem_arm', 'modem_is_armed', 'modem_needs_restart', 'modem_read', 'APRS_OnSetup', 'APRS_PollRadio', 'APRS_IsBusy', 'aprs_drain', 'APRS_RxStop']
  .map(n => fn(n)).join('\n') + '\nglobalThis.F = { modem_arm, APRS_OnSetup, TIMER0_Handler, APRS_PollRadio, aprs_drain, APRS_IsBusy, modem_is_armed, APRS_RxStop, ' + HAS.join(', ') + ' };');

// ---- the chip ----
class Chip {
  constructor(level) { this.level = level; this.r = {}; this.flags = 0; this.ring = Array(8).fill(0); this.wp = this.rp = 0; this.on = false; this.squelch = 0; this.at = 0; this.armed = 0; this.lost = 0; }
  read(r) {
    if (r == 0x0C) return (this.flags & (this.r[0x3F] || 0) ? 1 : 0) | (this.squelch ? 2 : 0);
    if (r == 0x02) { const f = this.shown; this.shown = 0; return f; }
    if (r == 0x5F) { const v = this.ring[this.rp & 7]; this.rp++; return v; }   // empty: an old word, and it moves on all the same (supposed)
    return this.r[r] || 0;
  }
  write(r, v) {
    if (r == 0x02) { this.shown = this.rawFlags ? this.flags : this.flags & (this.r[0x3F] || 0); this.flags = 0; return; }
    this.r[r] = v & 0xFFFF;
    if (r == 0x58 && !v) this.on = false;
    if (r == 0x59 && v & 0x4000) this.wp = this.rp = 0;
    if (r == 0x59) { this.on = !!(v & 0x1000) && !!(this.r[0x58] & 1); this.sync = false; this.sr = 0; this.nb = 0; this.bytes = 0; if (this.on) this.armed++; }
  }
  run(to) {                                   // 2400 samples a second, whatever the main loop does
    for (; this.at < to; this.at += 1000 / 2400) {
      if (this.enabled && this.at >= this.next) {
        this.next += this.period;
        this.irq = true;
        F.TIMER0_Handler();
        this.irq = false;
      }
      if (!this.on || this.r[0x70] != K.MODEM_REG_70) continue;
      const deaf = this.gate && ((this.r[0x47] >> 8 & 15) != 1 || this.r[0x73] != K.MODEM_REG_73);   // see main()
      this.sr = (this.sr << 1 | (deaf ? 0 : this.level(this.at))) & 0xFFFF;
      if (!this.sync) {
        if (++this.nb >= 16 && (this.sr == this.r[0x5A] || this.sr == (this.r[0x5A] ^ 0xFFFF))) { this.sync = true; this.nb = 0; this.flags |= 2; }
      } else if (++this.nb == 16) {
        this.nb = 0;
        this.ring[this.wp++ & 7] = (this.sr << 8 | this.sr >> 8) & 0xFFFF;   // round and round
        // The flag comes one word after the fourth, then every four: the only way to get the wrong words recorded on a TK11
        if (this.wp > 4 && this.wp % (this.r[0x5E] & 7) == 1) this.flags |= 0x1000; if (this.wp - this.rp > 8) this.lost++;
        if ((this.bytes += 2) >= 2042) { this.on = false; this.flags |= 0x2000; }
      }
    }
  }
}

// The squelch wants few glitches and little noise: under a limit to open, not over another one to stay open. Measured on a real
// TK11 (2026-12-29). In a frame, 103 glitches on average while the modem takes data, none with the modem at rest; noise 19 to 32.
// With nobody there, 76 glitches at least, 34 while the modem takes data; noise 43 to 65 (54 on average). The level always passes
const quiet = (open, here) => { const x = Math.sin(Math.floor(now_ms / 30) * 12.9898) * 43758.5453, u = x - Math.floor(x);
  const glitches = here ? (chip.on && chip.sync ? 103 : 0) : chip.on && chip.sync ? 34 + 98 * u : 76 + 22 * u, noise = here ? 19 + 13 * u ** 6 : 43 + 22 * u;
  return glitches <= (chip.r[open ? 0x4D : 0x4E] & 255) && noise <= (chip.r[0x4F] >> (open ? 8 : 0) & 127); };

// ---- the sender ----
const crc = b => { let r = 0xFFFF; for (const v of b) for (let i = 0; i < 8; i++) { const x = (r ^ (v >> i)) & 1; r >>= 1; if (x) r ^= 0x8408; } return r ^ 0xFFFF; };
if (crc(Buffer.from('123456789')) !== 0x906E) throw 'encoder';
const addr = (s, last) => { const [n, i] = s.split('-'); return [...n.padEnd(6)].map(x => x.charCodeAt(0) << 1).concat(0x60 | (i || 0) << 1 | (last ? 1 : 0)); };
const frame = (to, from, digis, info) => { const a = [to, from, ...digis], b = a.flatMap((s, i) => addr(s, i == a.length - 1)).concat(3, 0xF0, ...Buffer.from(info)), f = crc(b); return b.concat(f & 255, f >> 8); };
function air(frame, lead = 45, tail = 3) {      // 45 flags: 300 ms
  const o = [], flag = () => o.push(0, 1, 1, 1, 1, 1, 1, 0); let ones = 0, l = 0;
  for (let i = 0; i < lead; i++) flag();
  for (const v of frame) for (let i = 0; i < 8; i++) { const x = v >> i & 1; o.push(x); ones = x ? ones + 1 : 0; if (ones == 5) { o.push(0); ones = 0; } }
  for (let i = 0; i < tail; i++) flag();
  return o.map(x => (x ? l : l ^= 1));
}
const coin = () => (random() < .5 ? 1 : 0);

// Transmissions at their times; noise between them. inv: tones the other way round; off: error of the sender's clock
function listen(sent, { until, pass = () => 3, inv = 0, off = 0, held = false, squelch = true, event, radio } = {}) {
  const list = sent.map(([at, f]) => { if (f.samples) return { at, raw: f.samples, end: at + f.samples.length / 2.4 }; const b = air(f); return { at, b, end: at + b.length / 1.2 }; });
  const level = t => { const s = list.find(x => t >= x.at && t < x.end); if (!s || chip.away) return coin(); if (s.raw) return s.raw[Math.floor((t - s.at) * 2.4)]; const i = (t - s.at) * 1.2 * (1 + off), k = Math.floor(i), x = i - k;
    const here = s.b[Math.min(k, s.b.length - 1)], near = x < .1 ? s.b[k - 1] : x > .9 ? s.b[k + 1] : here;
    return (near === undefined || near == here ? here : coin()) ^ inv; };      // unsure where the level changes
  chip = new Chip(level); now_ms = 0; got = []; s_held = held; gAprsRxActive = true; gScanStateDir = 0; clear();
  s_modem = { since_ms: 0, data_ms: 0, due: 0, check_ms: 0, reg58: 0, reg70: 0, reg73: 0x4691, mask: 0, phase: 0, lost: false, state: 0 };
  s_fifo = { running: false, events: Array.from({ length: K.FIFO_EVENTS }, () => ({ words: [] })) };
  limits(); F.APRS_OnSetup(0x0C0C);
  while (now_ms < until) {
    now_ms += pass(now_ms); chip.run(now_ms);
    chip.squelch = squelch && list.some(x => now_ms >= x.at && now_ms < x.end) ? 1 : 0;
    if (event) event(now_ms);
    if (!held) {                              // CheckRadioInterrupts(), once per pass in APRS_BgPoll
      let flags; while ((flags = F.APRS_PollRadio())) if (radio) radio(flags);
    }
    if (!held && F.squelch_follow) F.squelch_follow();
    F.aprs_drain();
  }
  return got.length;
}
// The main screen. RADIO_SetupRegisters(), as far as the modem is concerned, then APP_StartListening() when the squelch opens,
// and RADIO_SetupRegisters() again when it closes. gate: a chip whose modem hears nothing while its audio output is muted
// or REG_73 changed, which is not known. reads73: what REG_73 gives back
function main(sent, { gate = false, opens = 60, closes = 8, reads73 = v => v, ...more } = {}) {
  let open = false, last = -1e9, first = 0;
  const modulation = () => { chip.write(0x47, 0x6042); chip.write(0x47, 0x6142); chip.write(0x73, reads73(chip.r[0x73] || 0x4691) & ~0x10); if (F.APRS_OnModulation) F.APRS_OnModulation(); };
  const setup = () => { if (F.APRS_BeforeSetup) { chip.waits = true; F.APRS_BeforeSetup(); chip.waits = false; }
    modulation(); chip.write(0x70, 0); chip.write(0x47, 0x6042); chip.flags = 0; F.APRS_OnSetup(0x0C0C); };
  return listen(sent, { ...more, event: t => {
    chip.gate = gate;
    if (!first) { first = 1; setup(); }
    if (chip.squelch) { last = t; if (!open && t - (chip.up = chip.up || t) >= opens) { open = true; modulation(); } }
    else { chip.up = 0; if (open && t - last >= closes) { open = false; setup(); } }
  } });
}
// The whole main screen: the squelch by its interrupts, the speaker, the dual watch. tails: false tails a second while the
// modem runs. mute: the interrupts of the squelch never come. Neither was measured on a radio. Gives [frames, sound in %,
// noise heard with nobody there in %]
function screen(sent, { tails = 0, mute = false, dual = false, closed = () => false, ...more } = {}) {
  let on = false, tte = 0, hop = 0, level = 0, up = 0, was = 0, there = 0, heard = 0, hiss = 0, alone = 0, first = 0, t = 0;
  g_SquelchLost = false;
  gEeprom.DUAL_WATCH = Number(dual);
  const keep = () => F.APRS_KeepModem && F.APRS_KeepModem();
  const modulation = () => { chip.write(0x47, 0x6042); chip.write(0x47, 0x6142); if (F.APRS_OnModulation) F.APRS_OnModulation(); };
  const setup = () => { if (F.APRS_BeforeSetup) { chip.waits = true; F.APRS_BeforeSetup(); chip.waits = false; }
    modulation(); chip.write(0x70, 0); limits(); chip.write(0x47, 0x6042); chip.flags = 0; F.APRS_OnSetup(0x0C0C); on = false; tte = 0; up = 0; level = 0; g_SquelchLost = false; };
  const n = listen(sent, { ...more, event: now => {
    const dt = now - (was || now); was = t = now;
    if (!first) { first = 1; setup(); }
    const sends = chip.squelch, signal = quiet(level, sends && !chip.away); if (sends) there += dt; else alone += dt;
    if (!signal) up = 0; else if (!up) up = t;
    const next = signal && !closed(t) && t - up >= 20 ? 1 : 0;
    if (next != level) { level = next; if (!mute) chip.flags |= next ? 4 : 8; }
    chip.squelch = level;
    if (level && chip.on && random() < tails * dt / 1000) chip.flags |= 0x400;
    if (tte ? t >= tte : on && !g_SquelchLost) {
      if (!tte && keep()) on = false;
      else setup();
    }
    else if (!on && g_SquelchLost) { on = true; hop = t + 4200; if (!keep()) modulation(); }
    else if (dual && !on && t >= hop && !(DUAL_HOLDS && F.APRS_IsBusy())) { chip.away = !chip.away; hop = t + 100; setup(); }
    if (on && !tte && chip.squelch && (chip.r[0x47] >> 8 & 15) == 1) { if (sends) heard += dt; else hiss += dt; }
  }, radio: flags => { if (flags & 4) g_SquelchLost = true; if (flags & 8) g_SquelchLost = false; if (flags & 0x400 && on && !tte) tte = t + 200; } });
  return [n, Math.round(100 * heard / there), Math.round(100 * hiss / alone)];
}
// The APRS app: it opens the speaker on REG_0C bit 1. Gives the same
function inApp(sent, more) {
  let level = 0, up = 0, was = 0, there = 0, heard = 0, hiss = 0, alone = 0;
  const n = listen(sent, { ...more, held: true, pass: () => 11, event: t => {
    const dt = t - was, sends = chip.squelch; was = t; if (sends) there += dt; else alone += dt;
    if (!quiet(level, sends)) up = 0; else if (!up) up = t;
    level = up && t - up >= 20 ? 1 : 0; chip.squelch = level; if (level) { if (sends) heard += dt; else hiss += dt; }
  } });
  return [n, Math.round(100 * heard / there), Math.round(100 * hiss / alone)];
}
let bad = 0; const check = (t, ok) => { console.log(ok ? 'ok  ' : 'FAIL', t); if (!ok) bad++; };
const f = i => frame('APK10P', 'F4HWN-7', ['WIDE1-1', 'WIDE2-1'], `!4852.00N/00220.00E>Fusion TK11 test ${i}`);
const many = (n, step = 3000) => Array.from({ length: n }, (_, i) => [700 + i * step + random() * 900, f(i)]), all = { until: 200 * 3000 + 2000 };
const TEXT = '!4852.00N/00220.00E>Fusion TK11 test 0';

let n, beep, hop, sets;
const long = { until: 200 * 6000 + 2000 };
const screens = (name, more) => {
  for (const dual of [false, true]) { const [k, sound, hiss] = screen(many(200, 6000), { ...long, ...more, dual });
    check(`main screen, ${name}${dual ? ', dual watch' : ''}: ${k} of 200, sound ${sound} % of the time, noise ${hiss} %`, k >= (dual ? 180 : 196) && sound >= (dual ? 80 : 90) && hiss <= 1); }
};
const PARTS = [() => {
  n = listen([[500, f(0)]], { until: 3000 });
  check('one frame, whole', n == 1 && Buffer.from(got[0].f).toString('latin1').endsWith(TEXT) && got[0].f.join() == f(0).slice(0, -2).join());
  n = listen(many(200), all); check(`main screen: ${n} of 200 frames, ${chip.armed} listenings, ${chip.lost} words lost`, n >= 198);
  n = listen(many(200), { ...all, inv: 1, off: 3e-4 }); check(`tones the other way round, sender's clock 300 ppm off: ${n} of 200`, n >= 198);
  const [k, sound, hiss] = inApp(many(200), all); check(`in the APRS app, a pass every 11 ms: ${k} of 200, sound ${sound} % of the time, noise ${hiss} %`, k >= 198 && sound >= 90 && hiss <= 1);
  F.APRS_RxStop(); check('the limits of the squelch are put back when the receiver stops', (chip.r[0x4E] & 255) == 32 && (chip.r[0x4D] & 255) == 37 && chip.r[0x4F] == (57 << 8 | 52) && chip.r[0x58] == 0);
  chip.write(0x71, 0x1234); chip.write(0x72, 0x5678); chip.write(0x73, 0x4681);
  F.aprs_rx_start(); F.modem_arm(); F.APRS_RxStop();
  check('APRS gives the next app the original tones and AFC even after rearming',
    chip.r[0x71] == 0x1234 && chip.r[0x72] == 0x5678 && chip.r[0x73] == 0x4681);
  for (const [name, squelch, open, close, want] of [['level 0 stays always open', 0, 127, 127, 127 << 8 | 127], ['level 9 keeps its own limits', 9, 28, 33, 33 << 8 | 28]]) {
    const before = { ...gRxVfo }; Object.assign(gRxVfo, { SquelchOpenNoiseThresh: open, SquelchCloseNoiseThresh: close }); gEeprom.SQUELCH_LEVEL = squelch;
    gAprsRxActive = true; s_held = false; limits(); F.APRS_OnSetup(0x0C0C); check(`squelch, ${name}`, chip.r[0x4F] == want && (chip.r[0x4E] & 255) == 255); Object.assign(gRxVfo, before); gEeprom.SQUELCH_LEVEL = 1; }
}, () => {
  n = listen(many(200), { ...all, pass: () => 2 + random() * 18 }); check(`a slow main loop, up to 20 ms: ${n} of 200`, n >= 198);
  for (const ms of [60, 300]) {
    // Stall in the payload of each frame. TIMER0 must run throughout.
    const sent = many(200);
    let next = 0;
    n = listen(sent, { ...all, pass: t => next < sent.length && t >= sent[next][0] + 350 ? (next++, ms) : 3 });
    check(`stopped ${ms} ms in each frame: ${n} of 200, ${chip.lost} FIFO words lost`, next == 200 && n >= 198 && !chip.lost);
  }
}, () => {
  for (const [ms, every] of [[15, 200], [30, 1000], [30, 300]]) { const stops = t => (Math.floor(t / every) != Math.floor((t - ms) / every) ? ms : 3);
    n = listen(many(200), { ...all, pass: stops }); const [k] = screen(many(200, 6000), { until: 200 * 6000 + 2000, pass: stops });
    check(`stopped ${ms} ms every ${every} ms: ${n} of 200, main screen ${k} of 200`, n >= 194 && k >= 194); }
}, () => {
  for (const c of [0.98, 1.02]) { clock = c; n = listen(many(200), { ...all, pass: t => (Math.floor(t / 1000) != Math.floor((t - 15) / 1000) ? 15 : 5) }); clock = 1;
    check(`the same, the clock of the processor ${((c - 1) * 100).toFixed(0)} % off: ${n} of 200`, n >= 194); }
  n = listen(many(200), { ...all, squelch: false }); check(`squelch that stays closed: ${n} of 200`, n >= 190);
  n = listen([0, 1, 2, 3, 4].map(i => [600 + i * 900, f(i)]), { until: 6000 }); check(`five frames in a row: ${n}`, n == 5);
}, () => {
  beep = 0; n = listen(many(200), { ...all, event: t => { if (t - beep > 2100) { beep = t; chip.write(0x70, 0); } } });
  check(`a beep every 2.1 s turns the tones off: ${n} of 200, receiver rearmed`, n >= 100 && F.modem_is_armed());
  const retune = () => {
    chip.waits = true; F.APRS_BeforeSetup(); chip.waits = false;
    chip.write(0x70, 0); chip.flags = 0; F.APRS_OnSetup(0x0C0C);
  };
  hop = 0; n = listen(many(200), { ...all, event: t => { if (t - hop > 5000) { hop = t; retune(); } } }); check(`channel set again every 5 s: ${n} of 200`, n >= 150);
  sets = 0; hop = 0; listen([], { until: 5000, event: t => { gScanStateDir = 1; if (t - hop > 40) { hop = t; sets++; retune(); } } });
  check(`a scan of ${sets} channels arms the modem ${chip.armed} times`, chip.armed <= 4 && !chip.enabled);
  hop = 0; n = listen([[3000, f(0)]], { until: 5000, event: t => { gScanStateDir = 1; if (t < 2800 && t - hop > 40) { hop = t; retune(); } } }); check('a scan that stops on a channel receives there', n == 1 && chip.enabled);
}, () => {
  for (const closes of [3, 8, 15]) { n = main(many(200), { ...all, closes }); check(`main screen, the squelch closes ${closes} ms after the end: ${n} of 200`, n >= 196); }
  n = main(many(200), { ...all, gate: true }); check(`the same, if the modem needs the audio output: ${n} of 200`, n >= 196);
  n = main(many(200), { ...all, gate: true, opens: 1e9 }); check(`the same, on signals too weak for the squelch: ${n} of 200`, n >= 190);
  n = main(many(200), { ...all, gate: true, reads73: () => 0 }); check(`the same, if REG_73 cannot be read back: ${n} of 200`, n >= 196);
}, () => screens('as it should be', {}), () => screens('false tails', { tails: 4 }), () => screens('no interrupt from the squelch', { mute: true }), () => screens('both', { tails: 4, mute: true }), () => {
  n = listen([], { until: 1800000 }); check(`30 minutes of noise: ${n} frame, ${chip.armed} listenings`, n == 0);
  check('the interrupts of the radio are kept, but the tail on a channel without a code', chip.read(0x3F) == 0x380E);
  gRxVfo.pRX.CodeType = 1; F.APRS_OnSetup(0x0C0C); check('the tail too on a channel with a code', chip.read(0x3F) == 0x3C0E);
}];
PARTS.push(() => {                              // frames recorded on a real TK11, with the screen drawn meanwhile
  const real = JSON.parse(fs.readFileSync(path.join(__dirname, 'aprs_recorded.json'))).samples.map(h => ({ samples: [...h].flatMap(x => [8, 4, 2, 1].map(m => (parseInt(x, 16) & m ? 1 : 0))) }));
  const fixed = real.map((f, i) => [1000 + i * 2700, f]);
  const [through] = screen(fixed, { until: 26000, closed: t => fixed.some(([at]) => t >= at + 500 && t < at + 530) });
  check(`fixed FM, squelch closed for 30 ms mid-frame: ${through} of ${fixed.length}`, through === fixed.length && !chip.lost);
  check('keep the modem only on fixed FM without a receive code', F.APRS_KeepModem && F.APRS_KeepModem() &&
    /!g_SquelchLost && APRS_KeepModem\(\)/.test(app));
  gRxVfo.pRX.CodeType = 1;
  check('tone squelch keeps the normal setup', !F.APRS_KeepModem || !F.APRS_KeepModem());
  gRxVfo.pRX.CodeType = 0;
  gEeprom.DUAL_WATCH = 1;
  check('dual watch keeps the normal setup', !F.APRS_KeepModem || !F.APRS_KeepModem());
  gEeprom.DUAL_WATCH = 0;
  const N = 90, sent = Array.from({ length: N }, (_, i) => [1000 + i * 6000 + random() * 700, real[i % real.length]]);
  for (const [ms, every] of [[3, 1e9], [20, 100], [30, 500], [30, 300], [30, 150], [60, 300], [300, 500]]) {
    const n = listen(sent, { until: N * 6000 + 2000, pass: t => (Math.floor(t / every) != Math.floor((t - ms) / every) ? ms : 3) });
    check(`recorded frames, stopped ${ms} ms every ${every} ms: ${n} of ${N}`, n >= N * .97 && !chip.lost); }
});
PARTS.push(() => {
  listen([], { until: 0 });
  const inject = flags => { chip.flags |= flags; F.TIMER0_Handler(); };
  // Model REG_3F gating IRQ assertion but not every bit returned by REG_02.
  chip.rawFlags = true;
  inject(4 | K.BK4819_REG_02_FSK_RX_SYNC | 0x400);
  inject(8 | K.BK4819_REG_02_FSK_FIFO_ALMOST_FULL);
  check('ignore a masked tail, keep both squelch edges in order and read FIFO once', F.APRS_IsBusy() &&
    F.APRS_PollRadio() == 4 && F.APRS_PollRadio() == 8 && !F.APRS_PollRadio() && chip.rp == K.FIFO_WORDS);
  const armed = chip.armed;
  for (let i = 0; i < K.FIFO_EVENTS; i++) inject(K.BK4819_REG_02_FSK_FIFO_ALMOST_FULL);
  inject(4 | K.BK4819_REG_02_FSK_FIFO_ALMOST_FULL | 0x400);
  check('overrun leaves the oldest batch intact and the pending radio flag on the chip',
    s_fifo.overrun && s_fifo.head - s_fifo.tail == K.FIFO_EVENTS && (chip.flags & 4));
  check('after overrun, return pending squelch and rearm once', F.APRS_PollRadio() == 4 &&
    !s_fifo.overrun && chip.armed == armed + 2 && !F.APRS_PollRadio());
  inject(K.BK4819_REG_02_FSK_RX_SYNC);
  now_ms += K.LATE_MS + 10;
  inject(K.BK4819_REG_02_FSK_FIFO_ALMOST_FULL);
  F.APRS_PollRadio(); F.aprs_drain();
  check('a gap between captures triggers resynchronisation', chip.armed == armed + 4 && !chip.rp);
  inject(K.BK4819_REG_02_FSK_RX_SYNC | K.BK4819_REG_02_FSK_FIFO_ALMOST_FULL | K.BK4819_REG_02_FSK_RX_FINISHED);
  inject(8);
  check('finish consumes its own words and preserves a following squelch edge', F.APRS_PollRadio() == 8 && chip.rp == K.FIFO_WORDS);
  F.aprs_drain();
  check('rearm after the final batch', chip.armed == armed + 6 && chip.enabled);
  gRxVfo.pRX.CodeType = 1;
  F.APRS_OnSetup(0x0C0C);
  inject(0x400 | K.BK4819_REG_02_FSK_RX_SYNC);
  check('keep a requested CTCSS tail alongside a sync word', F.APRS_PollRadio() == 0x400);
  gRxVfo.pRX.CodeType = 0;
  F.APRS_RxStop(); chip.flags = 8;
  check('stopped timer gives REG_02 back to the radio', !chip.enabled && F.APRS_PollRadio() == 8);
  let overflow = false;
  n = listen([[500, f(0)], [2800, f(1)]], { until: 5000, pass: t => t == 900 ? 1200 : 3,
    event: () => { overflow ||= s_fifo.overrun; } });
  check('reception resumes after stalling beyond the ring capacity', overflow && got.some(x => x.f.join() == f(1).slice(0, -2).join()));
});
if (PART !== undefined) { PARTS[PART](); process.exitCode = bad ? 1 : 0; }
else {                                          // four at a time, printed in order
  const out = PARTS.map(() => null); let next = 0, shown = 0;
  const run = () => { const i = next++; if (i >= PARTS.length) return; let text = '';
    const p = spawn(process.execPath, process.argv.slice(1), { env: { ...process.env, CHECK_APRS_PART: i } });
    p.stdout.on('data', d => text += d); p.stderr.on('data', d => text += d);
    p.on('close', code => { if (code) bad++; out[i] = text; while (shown < out.length && out[shown] !== null) process.stdout.write(out[shown++]); process.exitCode = bad ? 1 : 0; run(); }); };
  for (let i = 0; i < 4; i++) run();
}
