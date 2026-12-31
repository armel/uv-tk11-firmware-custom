// The dimmed screen light, whose interrupt is held up by the accesses to the radio chips and to
// the flash: the brightness must not follow the work of the radio, nor go up while the flash is
// erased. Runs the interrupt handler of App/driver/backlight.c, and what it does around a change of
// the flash, turned into JavaScript. Nothing is compiled.
//
//     node tk11/archive/tests/check_backlight.js [other backlight.c]
const fs = require("fs"), path = require("path");
const assert = require("node:assert/strict");
const file = process.argv[2] || path.join(__dirname, "../../../App/driver/backlight.c");
const source = fs.readFileSync(file, "utf8");

const LEVELS = +/#define DUTY_CYCLE_LEVELS (\d+)/.exec(source)[1];
const TICK = +/#define TICK_US (\d+)/.exec(source)[1];
const CLOCK = 48;                       // cycles in a microsecond
const LOAD = CLOCK * 1000 - 1;          // SYSTICK_Init(): 1 ms
const WINDOW = 10000, WINDOWS = 200;    // microseconds: slower than that, the eye sees it

const body = name => new RegExp(`void ${name}\\([^)]*\\)\\s*\\{([\\s\\S]*?)\\n\\}`).exec(source)[1]
    .replace(/\/\/.*/g, "").replace(/\b(?:const )?(?:u?int(?:8|32)_t|bool)\s+(\w+)/g, "let $1")
    .replace(/\b(?:NVIC_(?:DisableIRQ|EnableIRQ|ClearPendingIRQ)\(TIMER1_IRQn\)|__[DI]SB\(\));/g, "")
    .replace(/SysTick->/g, "SysTick.");

const pageDefines = [...source.matchAll(/^#define (PAGE_\w+)\s+(\d+)/gm)]
    .map(([, name, value]) => `const ${name} = ${value};`).join("\n");

// SysTick wraps every millisecond. TIMER1 measures a page without this wrap.
function driver(level, SysTick, state) {
    return new Function("SysTick", "state",
        `${pageDefines}
         const DUTY_CYCLE_LEVELS = ${LEVELS}, dutyLevel = ${level}, timerRunning = dutyLevel > 0 && dutyLevel < DUTY_CYCLE_LEVELS;
         const TICK_US = ${TICK}, CYCLES_PER_US = ${CLOCK}, UINT32_MAX = 0xffffffff, TIMER1_IRQn = 14;
         let dutyOwed = 0, dutyTime = ${LOAD}, dutyLit = false, pageStart, lastPageUs = PAGE_INITIAL_US;
         function Timer1IntClr() {}
         function Timer1Set(period) { state.period = period; state.reload = state.time; }
         function Timer1GetTime() { return ((state.time - state.reload) % state.period) * CYCLES_PER_US; }
         function NVIC_GetPendingIRQ() { return state.time - state.reload >= state.period; }
         function SYSTICK_DelayUs(us) { state.advance(Math.floor(us)); }
         function GPIO_TurnOnBacklight() { state.on = true; }
         function GPIO_TurnOffBacklight() { state.on = false; }
         function BACKLIGHT_Account(elapsed) {${body("BACKLIGHT_Account")}}
         function BACKLIGHT_AccountTick() {${body("BACKLIGHT_AccountTick")}}
         function BACKLIGHT_Drive(lit) {${body("BACKLIGHT_Drive")}}
         return [() => {${body("TIMER1_Handler")}}, (programPage = false) => {${body("BACKLIGHT_FlashBegin")}},
             () => {${body("BACKLIGHT_FlashEnd")}}, () => dutyOwed];`)(SysTick, state);
}

function light(level, holds) {
    const SysTick = { LOAD, VAL: LOAD }, state = { on: false };
    const [tick] = driver(level, SysTick, state);
    const lit = new Float64Array(WINDOWS);
    let last = 0, next = 0;
    // The timer asks every TICK; masked, the request waits for the end, and only one is kept
    for (let ask = TICK; ask < WINDOW * WINDOWS;) {
        while (next < holds.length && holds[next][1] <= ask) next++;
        const now = next < holds.length && holds[next][0] <= ask ? holds[next][1] : ask;
        if (state.on)
            for (let t = last; t < now;) {
                const w = Math.floor(t / WINDOW), end = Math.min(now, (w + 1) * WINDOW);
                if (w < WINDOWS) lit[w] += end - t;
                t = end;
            }
        SysTick.VAL = LOAD - Math.floor(now * CLOCK) % (LOAD + 1);
        tick();
        last = now;
        ask = Math.floor(now / TICK + 1) * TICK;
    }
    return lit.map(us => us / WINDOW);
}

let seed = 1;
const random = () => (seed = seed * 48271 % 0x7FFFFFFF) / 0x7FFFFFFF;

// [start, end] in microseconds: bursts of accesses, at the start of each 10 ms
function work(accesses, length, gap) {
    const holds = [];
    for (let w = 0; w < WINDOWS; w++) {
        let t = w * WINDOW + random() * 500;
        for (let i = 0, n = Math.round(accesses * random()); i < n; i++) {
            holds.push([t, t + length]);
            t += length + gap * (0.5 + random());
        }
    }
    return holds;
}

let bad = 0;
const cases = [["nothing held up", []], ["some accesses to the radio chip", work(20, 40, 6)],
    ["many of them, as the APRS receiver does", work(120, 40, 15)], ["reads of the flash", work(8, 300, 100)]];
for (const [name, holds] of cases)
    for (const level of [1, 4, 6, 13, 25]) {
        const got = light(level, holds).slice(5), want = level / LEVELS;
        const mean = got.reduce((a, b) => a + b) / got.length;
        const ripple = (Math.max(...got) - Math.min(...got)) / want * 100;
        // At 1/32, being held up for 300 us while lit already gives the light of 10 ms
        const most = level === 1 && name === "reads of the flash" ? 60 : 12;
        const right = Math.abs(mean / want - 1) < 0.02 && ripple < most;
        if (!right) bad++;
        console.log(`${right ? "ok  " : "FAIL"} ${name}, brightness ${level}/${LEVELS}: ` +
            `${(mean / want * 100).toFixed(1)} % of what is asked, varies by ${ripple.toFixed(1)} %`);
    }
// TIMER0 polls at 5 ms. Three times in 80 ms it services a four-word
// FIFO batch at 2400 bit/s. Each bus transaction masks all interrupts.
// Only a higher priority timer can run in the gaps inside TIMER0.
function fifoPeak(preempt) {
    let peak = 0;
    for (let start = 3600; start < 5400; start += 19) {
        const holds = [];
        for (let t = start, k = 0; t < WINDOWS * WINDOW; t += 5000, k++) {
            const count = [0, 5, 11].includes(k % 16) ? 7 : 1;
            if (preempt) {
                for (let i = 0; i < count; i++) holds.push([t + 44 * i, t + 44 * i + 40]);
            } else holds.push([t, t + count * 44 - 4]);
        }
        for (const fraction of light(4, holds).slice(1))
            peak = Math.max(peak, Math.abs(fraction * LEVELS / 4 - 1) * 100);
    }
    return peak;
}
const fsk = fs.readFileSync(path.join(__dirname, "../../../App/driver/bk_fsk.c"), "utf8");
const lightPriority = +/NVIC_SetPriority\(TIMER1_IRQn, (\d+)/.exec(source)[1];
const fskPriority = +/NVIC_SetPriority\(TIMER0_IRQn, (\d+)/.exec(fsk)[1];
const blocked = fifoPeak(false), between = fifoPeak(lightPriority < fskPriority);
assert(lightPriority > 0 && between < 5 && between < blocked);
console.log(`ok   APRS FIFO at BLMax 4, peak 10 ms error: ${blocked.toFixed(2)} % blocked, ${between.toFixed(2)} % between transactions`);

// Simulated page times, not measurements on the radio. Keep a running total of
// the on-time so we can slide a 10 ms window across both edges of a write.
function page(level, from, duration, compensate = true) {
    const SysTick = { LOAD, VAL: LOAD }, state = { time: 0, on: level === LEVELS, period: TICK, reload: 0 };
    const [tick, begin, end, owed] = driver(level, SysTick, state);
    const lit = new Uint32Array(3 * WINDOW + 1);
    state.advance = us => {
        const stop = state.time + us;
        for (let t = state.time; t < stop && t + 1 < lit.length; t++)
            lit[t + 1] = lit[t] + Number(state.on);
        state.time = stop;
        SysTick.VAL = LOAD - stop * CLOCK % (LOAD + 1);
    };
    let next = TICK;
    function run(until) {
        while (next < until) {
            state.advance(next - state.time);
            tick();
            next += TICK;
        }
        state.advance(until - state.time);
    }
    run(from);
    begin(compensate);
    const before = state.time - from;
    assert(before >= 0 && before <= 100);
    assert.equal(state.on, level >= LEVELS * 3 / 4);
    state.advance(duration);
    end();
    assert.equal(state.period, TICK);
    if (!compensate) {
        // Old behaviour: discard the error and take the pending interrupt.
        tick();
        next = (Math.floor(state.time / TICK) + 1) * TICK;
    } else next = state.time + TICK;
    if (duration > 2000) {
        assert.equal(owed(), 0);
        return;
    }
    run(3 * WINDOW);
    const error = t => Math.abs((lit[t + WINDOW] - lit[t]) * LEVELS / (level * WINDOW) - 1) * 100;
    let peak = 0;
    for (let t = 0; t <= 2 * WINDOW; t++) peak = Math.max(peak, error(t));
    return { before, peak, centered: error(from - WINDOW / 2) };
}

let oldPeak = 0, newPeak = 0;
for (let phase = 0; phase < LEVELS * TICK; phase++) {
    const from = WINDOW + phase, result = page(4, from, 700);
    assert.equal(result.before, 50);
    oldPeak = Math.max(oldPeak, page(4, from, 700, false).peak);
    newPeak = Math.max(newPeak, result.peak);
}
assert(newPeak < 5 && newPeak < oldPeak);
console.log(`ok   700 us page at BLMax 4, worst 10 ms error: ${oldPeak.toFixed(2)} % before, ${newPeak.toFixed(2)} % now`);
for (const level of [1, 2, 3, 4, 6, 9, 13, 18, 25])
    for (const duration of [350, 700, 1000])
        for (const phase of [0, 3, 17, 103, 207])
            assert(page(level, WINDOW + phase, duration).centered <= 3.53 / level);
assert(page(4, WINDOW, 1300).centered < 1);
for (const duration of [2001, 50000, 100700]) page(4, WINDOW, duration);
// No tick between pages. Learn the new duration, but do not accumulate a
// correction for a whole sector to be delivered when the last write ends.
for (const level of [4, 18, 25]) {
    const SysTick = { LOAD, VAL: LOAD }, state = { time: 0 };
    state.advance = us => { state.time += us; SysTick.VAL = LOAD - state.time * CLOCK % (LOAD + 1); };
    const [, begin, end, owed] = driver(level, SysTick, state);
    for (let i = 0; i < 16; i++) {
        const start = state.time;
        begin(true);
        if (level === 4) assert.equal(state.time - start, i === 0 ? 50 : 25);
        state.advance(350);
        end();
        assert(owed() <= level * (LOAD + 1) && owed() >= (level - LEVELS) * (LOAD + 1));
    }
}
for (const level of [0, LEVELS]) {
    const state = { on: !!level }, [, begin, end] = driver(level, {}, state);
    begin(true);
    end();
    assert.deepEqual(state, { on: !!level });
}
console.log("ok   variable and consecutive page writes, timer wrap, timeouts and steady levels");

// A sector is erased, and nothing runs meanwhile. How long is supposed, not measured.
// Brightest and darkest 10 ms, over many moments to start, against what is asked.
const ERASE = 50000;
for (const level of [1, 2, 3, 4, 6, 9, 13, 18, 25]) {
    let most = 0, least = 9, flashes = 0;
    for (let start = 0; start < 200; start++) {
        const SysTick = { LOAD, VAL: LOAD }, state = { on: false }, [tick, begin, end] = driver(level, SysTick, state);
        const lit = new Float64Array(10), from = 20000 + start * 7.3;
        const pass = (a, b) => {
            for (let t = a; t < b && t < 100000;) {
                const w = Math.floor(t / WINDOW), stop = Math.min(b, (w + 1) * WINDOW);
                if (state.on && w < 10) lit[w] += stop - t;
                t = stop;
            }
        };
        const clock = t => { SysTick.VAL = LOAD - Math.floor(t * CLOCK) % (LOAD + 1); };
        let last = 0;
        for (let ask = TICK; ask < 100000; ask = Math.floor(last / TICK + 1) * TICK) {
            if (last < from && ask >= from) {
                pass(last, from); clock(from); begin();
                pass(from, from + ERASE); clock(from + ERASE); end();
                last = from + ERASE;
            } else {
                pass(last, ask);
                last = ask;
            }
            clock(last);
            tick();
        }
        const got = Array.from(lit.slice(1), us => us / WINDOW / (level / LEVELS));
        most = Math.max(most, ...got); least = Math.min(least, ...got); flashes += Math.max(...got) > 1.4;
    }
    const right = flashes === 0;
    if (!right) bad++;
    console.log(`${right ? "ok  " : "FAIL"} a sector is erased, brightness ${level}/${LEVELS}: between ${(least * 100).toFixed(0)} ` +
        `and ${(most * 100).toFixed(0)} % of what is asked, too bright ${flashes / 2} % of the times`);
}
console.log(bad ? `${bad} FAIL` : "ALL GOOD");
process.exit(bad ? 1 : 0);
