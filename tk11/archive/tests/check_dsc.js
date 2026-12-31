// Runs the adapter that feeds ATIS RX and DSC RX, the C of App/apps/dsc_rx.c and App/driver/bk_fsk.c turned into JavaScript,
// behind a model of the modem of the BK4829. The calls come from the reference encoders of the two apps, and what the adapter
// plays goes to the models of their decoders (App/apps/atisrx/test, App/apps/atisdscrx/test). Nothing is compiled.
//   node tk11/archive/tests/check_dsc.js
// It says nothing about how well the real modem reads these tones: only a radio can.
const fs = require('fs'), path = require('path'), os = require('os'), { spawnSync, spawn } = require('child_process');
const ROOT = path.join(__dirname, '../../..'), read = f => fs.readFileSync(path.join(ROOT, f), 'utf8');
const c = ['App/apps/dsc_rx.c', 'App/driver/bk_fsk.c', 'App/driver/bk_fsk.h', 'App/driver/bk4819.h'].map(read).join('\n')
  .replace(/#ifdef TK11_\w+_PROBE[\s\S]*?#endif/g, '');
let seed = Number(process.env.CHECK_DSC_SEED || 7) >>> 0;
const random = () => ((seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0) / 4294967296), coin = () => (random() < .5 ? 1 : 0);

// ---- C to JavaScript, for these two files only ----
const K = { FLAG_SYNC: 2, FLAG_FULL: 0x1000, FLAG_END: 0x2000 };
for (const [, n, v] of c.matchAll(/^#define (\w+)\s+(0x[0-9A-Fa-f]+|\d+)u?\b/gm)) K[n] = Number(v);
const consts = c.replace(/BK4819_REG_(02|3F)_FSK_RX_SYNC/g, K.FLAG_SYNC).replace(/BK4819_REG_(02|3F)_FSK_FIFO_ALMOST_FULL/g, K.FLAG_FULL)
  .replace(/BK4819_REG_(02|3F)_FSK_RX_FINISHED/g, K.FLAG_END).replace(/BK4819_REG_([0-9A-F]{2})\b/g, '0x$1');
function fn(name) {
  const i = consts.search(new RegExp('^(static )?(inline )?(void|bool|int16_t|uint16_t|uint32_t|unsigned) ' + name + '\\([^;]*?\\)\\s*\\{', 'm'));
  if (i < 0) throw name + ' not found';
  const args = consts.slice(consts.indexOf('(', i) + 1, consts.indexOf(')', i));
  let j = consts.indexOf('{', i), k = j, depth = 0;
  do { if (consts[k] == '{') depth++; if (consts[k] == '}') depth--; k++; } while (depth);
  const body = consts.slice(j, k).replace(/\/\*[\s\S]*?\*\//g, '')
    .replace(/static const uint16_t setup\[\]\[2\] = (\{[\s\S]*?\n    \});/, (m, t) => 'const setup = ' + t.replace(/\{/g, '[').replace(/\}/g, ']') + ';')
    .replace(/sizeof\(setup\) \/ sizeof\(setup\[0\]\)/, 'setup.length').replace('memset(&rx, 0, sizeof(rx));', 'reset();')
    .replace(/BK_FSK_Event \*event = &/g, 'const event = ').replace('BK_FSK_Event e;', 'const e = {};').replace('BK_FSK_Pop(&e)', 'BK_FSK_Pop(e)')
    .replace('*event = s_fifo.events[tail % FIFO_EVENTS];', 'Object.assign(event, s_fifo.events[tail % FIFO_EVENTS]);')
    .replace(/\((BK4819_REGISTER_t|uint8_t|uint16_t|int)\)/g, '').replace(/->/g, '.')
    .replace(/\bi \/ 2u/g, '(i >> 1)')                                  // the only division that is not exact
    .replace(/\bconst (?:unsigned|uint\d+_t|bool) /g, 'const ').replace(/\b(?:unsigned|uint\d+_t|bool) (\w+\s*=)/g, 'let $1')
    .replace(/\b(0x[0-9A-Fa-f]+|\d+)u\b/g, '$1');
  return `function ${name}(${args.split(',').map(x => x.trim().match(/\w*$/)[0]).filter(x => x != 'void')}) ${body.replace(/\b[A-Z][A-Z0-9_]+\b/g, w => (w in K ? 'K.' + w : w))}`;
}
let rx, s_fifo, chip, now = 0;                                             // now: ms, of the processor
const reset = () => { rx = { queue: Array(K.QUEUE).fill(0), sr: [0, 0] };
  for (const f of ['head', 'count', 'open', 'armed', 'synced', 'heard', 'inverted', 'phase', 'index', 'wait', 'bad', 'since_ms', 'last_ms', 'check_ms', 'rssi', 'word', 'bits', 'sample', 'step', 'angle']) rx[f] = 0; };
const MIN = Math.min, gEeprom = { SQUELCH_LEVEL: 1 }, gRxVfo = { SquelchOpenNoiseThresh: 52, SquelchCloseNoiseThresh: 57 };
const SCHEDULER_GetTick10ms = () => { if (!chip.irq) chip.run(now += .02); return Math.floor((chip.irq ? chip.at : now) / 10); };  // time passes in a wait
const TIMER0_IRQn = 0, __DMB = () => {}, __ISB = __DMB, __DSB = __DMB, Timer0IntClr = __DMB, NVIC_ClearPendingIRQ = __DMB;
const Timer0Set = us => { chip.next = now + us / 1000; }, Timer0Close = () => { chip.next = Infinity; };
const NVIC_EnableIRQ = () => { chip.enabled = true; }, NVIC_DisableIRQ = () => { chip.enabled = false; };
const BK4819_WriteRegister = (r, v) => chip.write(r, v), BK4819_ReadRegister = r => chip.read(r), BK4819_GetRSSI_dBm = () => (chip.here() ? -60 : -130);
const BK4819_SetSquelchGlitch = () => {}, BK4819_SetSquelchNoise = () => {}, __builtin_bswap16 = v => (v << 8 | v >> 8) & 0xFFFF;
eval(['BK4819_PollInterrupts', 'TIMER0_Handler', 'BK_FSK_Start', 'BK_FSK_Pause', 'BK_FSK_Stop', 'BK_FSK_Running', 'BK_FSK_Pending', 'BK_FSK_Overrun', 'BK_FSK_Pop',
  'now_ms', 'off', 'arm', 'DSC_Open', 'DSC_Close', 'DSC_RSSI', 'zeros_of', 'encode', 'decode', 'find_phasing', 'push', 'begin', 'read_symbol', 'take', 'restart_needed', 'receive', 'fetch', 'DSC_Sample']
  .map(fn).join('\n') + '\nglobalThis.F = { DSC_Open, DSC_Close, DSC_Sample, DSC_RSSI, TIMER0_Handler };');

// ---- the chip, as in check_aprs.js: 2400 samples a second, a 16-bit sync word in either polarity, 8 words of FIFO, the
// flag one word after the fourth, a listening that ends after 2042 bytes ----
class Chip {
  constructor(air) { Object.assign(this, { air, r: { 0x3F: 0x1234, 0x70: 1, 0x71: 2, 0x72: 3, 0x73: 0x4691 }, flags: 0, ring: Array(8).fill(0), wp: 0, rp: 0, at: 0, next: Infinity, lost: 0, armed: 0, syncs: 0 }); }
  here() { return this.air.here(this.at); }
  read(r) {
    if (r == 0x0C) return (this.flags & this.r[0x3F] ? 1 : 0) | (this.here() ? 2 : 0);
    if (r == 0x02) { const f = this.shown; this.shown = 0; return f; }
    if (r == 0x5F) return this.ring[this.rp++ & 7];
    return this.r[r] || 0;
  }
  write(r, v) {
    if (r == 0x02) { this.shown = this.flags & this.r[0x3F]; this.flags = 0; return; }
    this.r[r] = v;
    if (r == 0x58 && !v) this.on = false;
    if (r == 0x59) { this.wp = this.rp = this.sr = this.nb = this.bytes = 0; this.sync = false; this.on = !!(v & 0x1000) && !!(this.r[0x58] & 1); if (this.on) this.armed++; }
  }
  run(to) {
    for (; this.at < to; this.at += 1000 / 2400) {
      if (this.enabled && this.at >= this.next) { this.next += 5; this.irq = true; F.TIMER0_Handler(); this.irq = false; }
      const bit = this.air.level(this.at);
      if (!this.on || this.r[0x70] != 0xC3) continue;
      this.sr = (this.sr << 1 | bit) & 0xFFFF;
      if (!this.sync) {
        if (++this.nb >= 16 && (this.sr == this.r[0x5A] || this.sr == (this.r[0x5A] ^ 0xFFFF))) { this.sync = true; this.syncs++; this.nb = 0; this.flags |= K.FLAG_SYNC; }
      } else if (++this.nb == 16) {
        this.nb = 0;
        this.ring[this.wp++ & 7] = __builtin_bswap16(this.sr);
        if (this.wp > 4 && this.wp % 4 == 1) this.flags |= K.FLAG_FULL;
        if (this.wp - this.rp > 8) this.lost++;
        if ((this.bytes += 2) >= 2042) { this.on = false; this.flags |= K.FLAG_END; }
      }
    }
  }
}

// ---- on the air ----
// sent: [{ at, bits }]. Before the bits, `lead` ms of carrier: silent (runs of 1, as recorded on a TK11, with a few wrong
// samples) or a voice (runs of any length). stretch: how much longer than the other the runs of one tone come out, in bits.
function on_air(sent, { lead = 100, voice = false, tail = 10, inv = 0, stretch = 0, ppm = 0, errors = 0 } = {}) {
  const list = sent.map(s => ({ ...s, end: s.at + s.bits.length / 1.2 / (1 + ppm / 1e6) })); let run = 0, held = 0;
  const flip = () => (random() < errors ? 1 : 0);
  return {
    here: t => list.some(s => t >= s.at - lead && t < s.end + tail),
    level: t => {
      const s = list.find(x => t >= x.at - lead && t < x.end + tail);
      if (!s) return coin();                                               // noise
      if (t >= s.end) return 1;
      if (t < s.at) { if (!voice) return random() < .02 ? 0 : 1; if (!run--) { held ^= 1; run = Math.floor(2 + random() ** 2 * 40); } return held; }
      const x = (t - s.at) * 1.2 * (1 + ppm / 1e6), k = Math.floor(x), f = x - k, b = s.bits[k], before = s.bits[k - 1];
      return (before === 0 && b === 1 && f < stretch ? 0 : b) ^ inv ^ flip();      // the higher tone (0) lingers
    },
  };
}
// The app: a sample every 1/9600 s; now and then the keys and the screen take time, only while it has no call under way
function listen(sent, until, options = {}) {
  now = 0; s_fifo = { events: Array.from({ length: K.FIFO_EVENTS }, () => ({ words: [0, 0, 0, 0] })), head: 0, tail: 0, overrun: false, running: false };
  chip = new Chip(on_air(sent, options)); const before = { ...chip.r }; reset(); F.DSC_Open();
  const out = []; let next = now, quiet = 0, slow = options.slow ?? 40, beeped = false;
  while (now < until) {
    if (now < next) now = next; chip.run(now); next += 1000 / 9600;
    const v = F.DSC_Sample(); out.push(v); now += .06;
    quiet = v == 2048 ? quiet + 1 : 0;
    if (quiet > 480 && out.length % 960 == 0) { now += slow; next = now; }      // draws
    if (options.beep && !beeped && now > options.beep) { beeped = true; chip.r[0x70] = 0; now += 1050; chip.run(now); next = now; }
  }
  const level = F.DSC_RSSI(); F.DSC_Close();
  const kept = Object.keys(before).every(r => chip.r[r] == before[r]);
  return { out, lost: chip.lost, kept, level, armed: chip.armed, syncs: chip.syncs };
}

// ---- the encoders and the decoders of the apps ----
const PY = `
import json, sys
sys.dont_write_bytecode = True
root = sys.argv[1]
sys.path[:0] = [root + "/App/apps/atisdscrx/test", root + "/App/apps/atisrx/test"]
import atis, dsc, model_rx, model_dsc
if sys.argv[2] == "encode":
    out = {"atis": {i: atis.bits(i) for i in atis.TEST_IDS.values()}, "dsc": {n: dsc.bits(c) for n, c in dsc.TEST_CALLS.items()}}
    out["bad"] = [atis.bits(atis.TEST_IDS["fm1234"], bad_ecc=True), dsc.bits(dsc.TEST_CALLS["routine"], bad_ecc=True)]
else:
    names = {tuple(c[:-1]): n for n, c in dsc.TEST_CALLS.items()}
    out = []
    for app, samples in json.load(sys.stdin):
        got = (model_dsc if app == "dsc" else model_rx).run(samples)
        out.append([names.get(g, "wrong: %r" % (g,)) for g in got] if app == "dsc" else got)
print(json.dumps(out))
`;
const refs = (() => { const p = spawnSync('python3', ['-c', PY, ROOT, 'encode'], { encoding: 'utf8' }); if (p.status) throw p.stderr; return JSON.parse(p.stdout); })();
const decode_all = jobs => Promise.all(Array.from({ length: Math.max(1, os.cpus().length >> 1) }, (_, w, n = Math.max(1, os.cpus().length >> 1)) => new Promise((done, fail) => {
  const mine = jobs.map((j, i) => [i, j]).filter(([i]) => i % n == w), p = spawn('python3', ['-c', PY, ROOT, 'decode']); let o = '', e = '';
  p.stdout.on('data', x => o += x); p.stderr.on('data', x => e += x);
  p.on('close', code => (code ? fail(e) : done(JSON.parse(o).map((r, k) => [mine[k][0], r])))); p.stdin.end(JSON.stringify(mine.map(([, j]) => j)));
}))).then(parts => { const r = []; for (const [i, v] of parts.flat()) r[i] = v; return r; });
const trim = s => { let a = s.findIndex(v => v != 2048), b = s.length; if (a < 0) return []; while (s[b - 1] == 2048) b--; return s.slice(Math.max(0, a - 200), b + 200); };

const jobs = [], tests = [];
function test(name, need, cases) {      // cases: [app, expected, sent, until, options]; need: how many must be right, of 1
  tests.push({ name, need, first: jobs.length, cases, runs: cases.map(([app, , sent, until, o]) => { const r = listen(sent, until, o); jobs.push([app, trim(r.out)]); return r; }) });
}
const ALL = [...Object.entries(refs.atis).map(([n, b]) => ['atis', n, b]), ...Object.entries(refs.dsc).map(([n, b]) => ['dsc', n, b])];
const each = (times, options, at = 400) => Array.from({ length: times }).flatMap(() => ALL.map(([app, n, b]) => { const t = at + random() * 100; return [app, [n], [{ at: t, bits: b }], t + b.length / 1.2 + 700, options()]; }));

test('every call, any clock phase', 1, each(6, () => ({})));
test('the tones the other way round', 1, each(3, () => ({ inv: 1 })));
test('after a voice, as ATIS', 1, each(6, () => ({ voice: true, lead: 1500 }), 1900));
test('samples right on the edge of the bits', 1, Array.from({ length: 4 }).flatMap(() => ALL.map(([app, n, b]) => [app, [n], [{ at: 500, bits: b }], 1200 + b.length / 1.2, {}])));
test('one tone lingers, up to 0.3 bit', 1, each(6, () => ({ stretch: random() * .3 })));
test('clock of the sender off by 200 ppm', 1, each(3, () => ({ ppm: coin() ? 200 : -200 })));       // the standards allow 30
test('only 15 ms of silent carrier', .9, each(6, () => ({ lead: 15 })));
test('one sample in 200 is wrong', .9, each(6, () => ({ errors: .005 })));
test('one sample in 50 is wrong', .4, each(6, () => ({ errors: .02 })));
test('two calls in a row', 1, ['urgency', 'safety', 'routine', 'test'].map((n, i, l) => { const m = l[(i + 1) % 4], a = refs.dsc[n], b = refs.dsc[m]; return ['dsc', [n, m], [{ at: 500, bits: [...a, ...b] }], 500 + (a.length + b.length) / 1.2 + 700, {}]; }));
test('another call after the beeps of the first one', 1, ['distress', 'dist_ack', 'urgency'].map(n => { const a = refs.dsc[n], end = 500 + a.length / 1.2; return ['dsc', [n, 'routine'], [{ at: 500, bits: a }, { at: end + 2200, bits: refs.dsc.routine }], end + 3600, { beep: end + 250 }]; }));
test('after 20 s of waiting', .85, each(1, () => ({}), 20000));
test('wrong error check: nothing', 1, [['atis', [], [{ at: 500, bits: refs.bad[0] }], 1500, {}], ['dsc', [], [{ at: 500, bits: refs.bad[1] }], 1700, {}]]);
test('60 s of noise: nothing', 1, [['atis', [], [], 60000, {}]]);

decode_all(jobs).then(got => {
  let failed = 0;
  for (const t of tests) {
    let good = 0, wrong = 0; const missed = [];
    t.cases.forEach(([, want], i) => { const g = got[t.first + i]; if (JSON.stringify(g) == JSON.stringify(want)) good++; else missed.push(`${want} -> ${g}`); if (g.some(x => !want.includes(x))) wrong++; });
    const lost = t.runs.reduce((a, r) => a + r.lost, 0), kept = t.runs.every(r => r.kept), heard = t.cases.every(([, w], i) => !w.length || !got[t.first + i].length || t.runs[i].level == -60);
    const ok = good >= t.need * t.cases.length && !wrong && !lost && kept && heard; failed += !ok;
    console.log(`${ok ? '✅' : '❌'} ${t.name}: ${good}/${t.cases.length}${wrong ? `, ${wrong} WRONG` : ''}${lost ? `, ${lost} words lost` : ''}${kept ? '' : ', registers not given back'}${heard ? '' : ', wrong level'}${ok || !missed.length ? '' : ' | ' + missed.slice(0, 4).join(' | ')}`);
  }
  console.log(failed ? `${failed} FAILED` : 'ALL GOOD'); process.exit(failed ? 1 : 0);
}).catch(e => { console.error(e); process.exit(2); });
