// The dimmed screen light, whose interrupt is held up by the accesses to the radio chips and to
// the flash: the brightness must not follow the work of the radio. Runs the interrupt handler of
// App/driver/backlight.c, turned into JavaScript. Nothing is compiled.
//
//     node tk11/archive/tests/check_backlight.js [other backlight.c]
const fs = require("fs"), path = require("path");
const file = process.argv[2] || path.join(__dirname, "../../../App/driver/backlight.c");
const source = fs.readFileSync(file, "utf8");

const LEVELS = +/#define DUTY_CYCLE_LEVELS (\d+)/.exec(source)[1];
const TICK = +/#define TICK_US (\d+)/.exec(source)[1];
const CLOCK = 48;                       // cycles in a microsecond
const LOAD = CLOCK * 1000 - 1;          // SYSTICK_Init(): 1 ms
const WINDOW = 10000, WINDOWS = 200;    // microseconds: slower than that, the eye sees it

const handler = /void TIMER1_Handler\(void\)\s*\{([\s\S]*?)\n\}/.exec(source)[1]
    .replace(/\/\/.*/g, "").replace(/\b(?:const )?u?int(?:8|32)_t\s+(\w+)/g, "let $1")
    .replace(/SysTick->/g, "SysTick.");

function light(level, holds) {
    const SysTick = { LOAD, VAL: LOAD }, state = { on: false };
    const tick = new Function("SysTick", "Timer1IntClr", "GPIO_TurnOnBacklight", "GPIO_TurnOffBacklight",
        `const DUTY_CYCLE_LEVELS = ${LEVELS}, dutyLevel = ${level};
         let dutyAccumulator = 0, dutyOwed = 0, dutyTime = ${LOAD}, dutyLit = false;
         return () => {${handler}};`)(SysTick, () => {}, () => { state.on = true; }, () => { state.on = false; });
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
console.log(bad ? `${bad} FAIL` : "ALL GOOD");
process.exit(bad ? 1 : 0);
