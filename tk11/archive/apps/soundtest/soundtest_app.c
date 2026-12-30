/* Copyright 2026 Armel F4HWN
 * https://github.com/armel
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 *     Unless required by applicable law or agreed to in writing, software
 *     distributed under the License is distributed on an "AS IS" BASIS,
 *     WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *     See the License for the specific language governing permissions and
 *     limitations under the License.
 */

/*
 * Sound Test - why is nothing heard while the data modem of the BK4829 receives APRS? A trial.
 *
 * Heard with every setting: the noise (0.1), a voice, which also opens the squelch of the chip
 * (0.2), and real APRS frames, the speaker always open. What the main screen and the APRS app do
 * and none of these did: open the speaker on the squelch while the modem takes data. The noise
 * alone gives a sync word now and then, so it does most of the time.
 *
 * Page FRAMES (0.3) is Fusion's receiver. It sorts what it sees in four: noise or frame, before the
 * sync word or after it (+ DATA). For each: the squelch of the chip, open in percent, then a
 * squelch made here from the same measures and thresholds, which opens the speaker of this page.
 *
 * Keys: 0 page FRAMES; 1 by ear (UP/DOWN change line); 3 the squelch, line after line, with a
 * voice; 2 clear; EXIT quit. It never transmits.
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "../../../../App/apps/app_api.h"

#define HOUSE_MS    30u
#define LOOK_MS     150u    /* first look at a line, once the chip has settled */
#define LINE_MS     350u    /* second look, then the next line               */
#define COUNT_MAX   9u
#define SAMPLE_MS   10u     /* page FRAMES                                    */
#define SETTLE_MS   100u    /* not counted: a transmission starts or ends     */
#define SOFT_MS     30u     /* the squelch made here opens and closes after it */
#define WINDOW_MS   2000u   /* as Fusion: listens again after a false sync    */
#define STUCK_MS    3000u   /* longer than a frame: the screen comes first    */

/* What a line writes */
#define W73         0x01u   /* REG_73 = 4682                                 */
#define WSET        0x02u   /* tones, rate, sync word, length, thresholds    */
#define W58         0x04u   /* modem on                                      */
#define WRX         0x08u   /* REG_59: receive, and its interrupts           */
#define WREAD       0x10u   /* then reads the chip all the time, as Fusion   */
#define WALL        (W73 | WSET | W58 | WRX)

typedef struct {
    const char *name;
    uint16_t    reg58, reg70, reg72;
    uint8_t     writes;
} line_t;

static const line_t LINES[] = {
    { "NORMAL",      0,       0,       0,       0 },
    { "AS FUSION",   0x3FC3u, 0x00C3u, 24778u,  WALL },
    { "73 NOT SET",  0x3FC3u, 0x00C3u, 24778u,  WALL & ~W73 },
    { "70=0000",     0x3FC3u, 0,       24778u,  WALL },
    { "72=3065",     0x3FC3u, 0x00C3u, 0x3065u, WALL },
    { "58=33A3",     0x33A3u, 0x00C3u, 24778u,  WALL },
    { "58=00C1",     0x00C1u, 0x00C3u, 24778u,  WALL },
    { "58=0000",     0,       0x00C3u, 24778u,  WALL },
    { "59 NOT SET",  0x3FC3u, 0x00C3u, 24778u,  WALL & ~WRX },
    { "ONLY 73",     0,       0,       0,       W73 },
    { "ONLY 58",     0x3FC3u, 0,       0,       W58 },
    { "FUSION READ", 0x3FC3u, 0x00C3u, 24778u,  WALL | WREAD },
    { "70=80E0",     0x3FC3u, 0x80E0u, 24778u,  WALL },
    { "NORMAL READ", 0,       0,       0,       WREAD },
};
#define LINE_COUNT  (sizeof(LINES) / sizeof(LINES[0]))
#define ROWS        7u
#define LINE_FUSION 11u     /* FUSION READ */

enum { PAGE_FRAMES, PAGE_EAR, PAGE_SQUELCH };

/* noise, noise + data, frame, frame + data */
typedef struct {
    uint32_t n, chip, soft, level, noise, glitch;
    uint8_t  noiseWorst, glitchWorst;   /* lowest in the noise, highest in a frame */
} seen_t;
#define SEEN_COUNT  4u

/* Put back before each line */
static const uint8_t SAVED[] = { 0x71u, 0x72u, 0x73u, 0x5Au, 0x5Bu, 0x5Cu, 0x5Du, 0x5Eu };
#define SAVED_COUNT (sizeof(SAVED) / sizeof(SAVED[0]))
#define SAVED_73    2u

/* Zeroed by the loader */
static struct {
    const app_api_t *A;
    uint16_t saved[SAVED_COUNT];
    uint32_t tLine;
    uint16_t floor;                     /* the lowest level seen */
    uint32_t tSample, tSignal, tSoft, tSync, tShown;
    uint16_t limitLevel, limitNoise, limitGlitchOpen, limitGlitchClose;    /* of the squelch */
    seen_t   seen[SEEN_COUNT];
    uint8_t  line, running, prevKey, page, looked, there;
    uint8_t  soft, signal, synced;
    struct { uint8_t heard, open, noise, glitch; } count[LINE_COUNT];
} g;

static void bkw(uint8_t reg, uint16_t v) { g.A->bk_write(reg, v); }

/* The chip as the app found it, its receiver started again as BK4819_RX_TurnOn() does: a squelch
 * open on the line before closes, and must open again */
static void restore(void)
{
    bkw(0x30u, 0); bkw(0x30u, 0xBFF1u);
    bkw(0x3Fu, 0); bkw(0x59u, 0); bkw(0x58u, 0); bkw(0x70u, 0);
    for (unsigned i = 0; i < SAVED_COUNT; i++) bkw(SAVED[i], g.saved[i]);
    bkw(0x02u, 0);
}

static void receive(void)
{
    g.synced = 0;
    for (unsigned i = 0; i < 2u; i++) { bkw(0x59u, 0x4000u); bkw(0x59u, 0x1000u); }
    bkw(0x3Fu, g.page == PAGE_FRAMES ? 0x380Eu : 0x3002u);  /* as Fusion, or the modem's only */
}

/* The same order as modem_arm() of App/app/aprs.c */
static void apply(void)
{
    const line_t *const l = &LINES[g.line];

    restore();
    if (l->writes & W73) bkw(0x73u, 0x4682u);
    g.A->set_af(APP_AF_FM);
    if (l->writes & WSET) { bkw(0x71u, 22714u); bkw(0x70u, l->reg70); bkw(0x72u, l->reg72); }
    if (l->writes & W58)  bkw(0x58u, l->reg58);
    if (l->writes & WSET) {
        bkw(0x5Au, 0xFFFCu); bkw(0x5Bu, 0xFFFCu); bkw(0x5Cu, 0xAA30u);
        bkw(0x5Du, 0xF9E0u); bkw(0x5Eu, 0x0204u);
    }
    if (l->writes & WRX) receive();
}

/* As the main loop of Fusion: the interrupts, then the FIFO */
static void read_modem(void)
{
    if (!(g.A->bk_read(0x0Cu) & 1u)) return;
    bkw(0x02u, 0);
    const uint16_t flags = g.A->bk_read(0x02u);
    if ((flags & 0x1002u) && !g.synced) { g.synced = 1; g.tSync = g.A->ticks_ms(); }
    if (flags & 0x1000u) for (unsigned i = 0; i < 4u; i++) (void)g.A->bk_read(0x5Fu);
    if (flags & 0x2000u) receive();         /* the end of a listening */
}

static void number(uint32_t v, uint8_t x, uint8_t y, bool status)
{
    char s[12];
    *g.A->append_u32(s, v) = '\0';
    g.A->print_tiny(s, x, y, status, true);
}

static void draw_status(void)
{
    const app_api_t *A = g.A;
    char s[8];

    A->status_clear();
    A->print_tiny(g.page == PAGE_FRAMES ? "FRAMES" : g.page == PAGE_EAR ? "BY EAR" : "SQUELCH", 0, 1, true, true);
    if (g.page != PAGE_EAR) {               /* it opens under these two */
        A->print_tiny("N", 40, 1, true, true); number(g.limitNoise & 0x7Fu, 45, 1, true);
        A->print_tiny("G", 64, 1, true, true); number(g.limitGlitchOpen, 69, 1, true);
    }
    s[0] = '7'; s[1] = '3'; s[2] = '=';
    for (unsigned i = 0; i < 4u; i++) s[3u + i] = "0123456789ABCDEF"[(g.saved[SAVED_73] >> (12u - 4u * i)) & 15u];
    s[7] = '\0';
    A->print_tiny(s, 98, 1, true, true);
}

static void pair(uint32_t a, uint32_t b, uint8_t x, uint8_t y)
{
    char s[24];
    char *o = g.A->append_u32(s, a);
    *o++ = '/';
    *g.A->append_u32(o, b) = '\0';
    g.A->print_tiny(s, x, y, false, true);
}

static void draw_frames(void)
{
    static const char *const NAMES[SEEN_COUNT] = { "NOISE", "+ DATA", "FRAME", "+ DATA" };
    const app_api_t *A = g.A;

    A->print_tiny("CHIP", 28, 0, false, true);
    A->print_tiny("SOFT", 48, 0, false, true);
    A->print_tiny("NOISE", 68, 0, false, true);
    A->print_tiny("GLITCH", 98, 0, false, true);
    A->print_tiny("DBM", 0, 50, false, true);
    for (unsigned i = 0; i < SEEN_COUNT; i++) {
        const seen_t *const c = &g.seen[i];
        const uint8_t y = (uint8_t)(9u + 9u * i);
        A->print_tiny(NAMES[i], 0, y, false, true);
        if (!c->n) continue;
        number(100u * c->chip / c->n, 28, y, false);
        number(100u * c->soft / c->n, 48, y, false);
        pair(c->noise / c->n, c->noiseWorst, 68, y);
        pair(c->glitch / c->n, c->glitchWorst, 98, y);
        A->print_tiny("-", (uint8_t)(24u + 26u * i), 50, false, true);
        number(160u - c->level / c->n / 2u, (uint8_t)(28u + 26u * i), 50, false);
    }
}

static void draw_lines(void)
{
    const app_api_t *A = g.A;

    for (unsigned i = 0; i < LINE_COUNT; i++) {
        const uint8_t x = i < ROWS ? 0 : 66u, y = (uint8_t)(7u * (i % ROWS));
        if (i == g.line) A->print_tiny(">", x, y, false, true);
        number(i + 1u, (uint8_t)(x + 5u), y, false);
        if (g.page == PAGE_EAR) {
            A->print_tiny(LINES[i].name, (uint8_t)(x + 15u), y, false, true);
        } else if (g.count[i].heard) {
            number(g.count[i].open, (uint8_t)(x + 16u), y, false);
            A->print_tiny("/", (uint8_t)(x + 20u), y, false, true);
            number(g.count[i].heard, (uint8_t)(x + 24u), y, false);
            number(g.count[i].noise, (uint8_t)(x + 33u), y, false);
            number(g.count[i].glitch, (uint8_t)(x + 48u), y, false);
        }
    }
    A->print_tiny(g.page == PAGE_EAR ? "UP/DOWN: WHICH ARE SILENT" : "HOLD PTT ON THE OTHER RADIO", 0, 50, false, true);
}

static void draw(void)
{
    g.A->display_clear();
    draw_status();
    if (g.page == PAGE_FRAMES) draw_frames();
    else                       draw_lines();
    g.A->blit_status();
    g.A->blit_full();
}

static void go_to(unsigned line)
{
    g.line = (uint8_t)line;
    apply();
    draw();
    g.looked = 0;
    g.tLine = g.A->ticks_ms();
}

/* A transmission: 20 dB over the lowest level seen, and over the one that lets the squelch open */
static bool signal_there(void)
{
    const uint16_t level = g.A->bk_read(0x67u) & 0x1FFu;    /* half dB */

    if (!g.floor || level < g.floor) g.floor = level;
    return level >= g.floor + 40u && level >= (g.A->bk_read(0x78u) >> 8);
}

static void measure(void)
{
    const uint32_t spent = g.A->ticks_ms() - g.tLine;

    if (!g.looked && spent >= LOOK_MS) {
        g.looked = 1;
        g.there  = signal_there();
    }
    if (spent < LINE_MS) return;
    if (g.there && signal_there() && g.count[g.line].heard < COUNT_MAX) {
        g.count[g.line].heard++;
        if (g.A->bk_read(0x0Cu) & 2u) g.count[g.line].open++;
        g.count[g.line].noise  = (uint8_t)(g.A->bk_read(0x65u) & 0x7Fu);
        g.count[g.line].glitch = (uint8_t)(g.A->bk_read(0x63u) & 0xFFu);
    }
    go_to(g.line + 1u == LINE_COUNT ? 0u : g.line + 1u);
}

/* The rule of the chip, from its own measures: all three to open, any one to close */
static void soft_squelch(uint32_t now, uint16_t level, uint16_t noise, uint16_t glitch)
{
    const bool open = g.soft
        ? level >= (g.limitLevel & 0xFFu) && noise <= ((g.limitNoise >> 8) & 0x7Fu) && glitch <= g.limitGlitchClose
        : level >= (g.limitLevel >> 8)    && noise <= (g.limitNoise & 0x7Fu)        && glitch <= g.limitGlitchOpen;

    if (open == (g.soft != 0u))           g.tSoft = now;
    else if (now - g.tSoft >= SOFT_MS)  { g.tSoft = now; g.soft = open; }
}

static void frames(void)
{
    const app_api_t *const A = g.A;
    const uint32_t now = A->ticks_ms();

    if (now - g.tSample < SAMPLE_MS || now - g.tLine < LOOK_MS) return;
    g.tSample = now;

    const bool     chip   = (A->bk_read(0x0Cu) & 2u) != 0u;
    const uint16_t level  = A->bk_read(0x67u) & 0x1FFu;     /* half dB */
    const uint16_t noise  = A->bk_read(0x65u) & 0x7Fu;
    const uint16_t glitch = A->bk_read(0x63u) & 0xFFu;

    soft_squelch(now, level, noise, glitch);

    if (!g.floor || level < g.floor) g.floor = level;
    const bool signal = level >= g.floor + 40u;
    if (signal != (g.signal != 0u)) { g.signal = signal; g.tSignal = now; }

    if (now - g.tSignal >= SETTLE_MS) {
        seen_t *const c = &g.seen[(signal ? 2u : 0u) + (g.synced ? 1u : 0u)];
        if (!c->n) {
            c->chip = c->soft = c->level = c->noise = c->glitch = 0;
            c->noiseWorst  = (uint8_t)noise;
            c->glitchWorst = (uint8_t)glitch;
        }
        c->n++;
        c->chip   += chip;
        c->soft   += g.soft;
        c->level  += level;
        c->noise  += noise;
        c->glitch += glitch;
        if (signal ? noise > c->noiseWorst   : noise < c->noiseWorst)   c->noiseWorst  = (uint8_t)noise;
        if (signal ? glitch > c->glitchWorst : glitch < c->glitchWorst) c->glitchWorst = (uint8_t)glitch;
    }

    if ((signal || g.soft) && now - g.tSignal < STUCK_MS) return;   /* not in the middle of a frame */
    if (g.synced && now - g.tSync >= WINDOW_MS) {   /* off and on is what ends a listening */
        bkw(0x59u, 0); bkw(0x58u, 0);
        bkw(0x58u, LINES[LINE_FUSION].reg58);
        receive();
    }
    if (now - g.tShown >= 1000u) { g.tShown = now; draw(); }
}

static void open_page(uint8_t page)
{
    g.page = page;
    g.soft = g.signal = 0;
    go_to(page == PAGE_FRAMES ? LINE_FUSION : 0u);
}

static void keys(void)
{
    const uint8_t key = g.A->get_key();

    if (key == g.prevKey) return;
    g.prevKey = key;
    if (key == APP_KEY_EXIT) g.running = 0;
    if (key == APP_KEY_0) open_page(PAGE_FRAMES);
    if (key == APP_KEY_1) open_page(PAGE_EAR);
    if (key == APP_KEY_3) open_page(PAGE_SQUELCH);
    if (key == APP_KEY_2) {
        for (unsigned i = 0; i < LINE_COUNT; i++) g.count[i].heard = g.count[i].open = 0;
        for (unsigned i = 0; i < SEEN_COUNT; i++) g.seen[i].n = 0;
        open_page(g.page);
    }
    if (g.page == PAGE_EAR && key == APP_KEY_DOWN) go_to(g.line + 1u == LINE_COUNT ? 0u : g.line + 1u);
    if (g.page == PAGE_EAR && key == APP_KEY_UP)   go_to(g.line ? g.line - 1u : LINE_COUNT - 1u);
}

__attribute__((section(".text.entry"), used))
void app_main(const app_api_t *api)
{
    uint32_t tHouse;

    g.A = api;
    g.running = 1;
    g.prevKey = api->get_key();             /* the key that started the app */
    for (unsigned i = 0; i < SAVED_COUNT; i++) g.saved[i] = api->bk_read(SAVED[i]);
    g.limitLevel       = api->bk_read(0x78u);
    g.limitNoise       = api->bk_read(0x4Fu);
    g.limitGlitchOpen  = api->bk_read(0x4Eu) & 0xFFu;
    g.limitGlitchClose = api->bk_read(0x4Du) & 0xFFu;
    api->backlight_on();
    open_page(PAGE_FRAMES);
    tHouse = api->ticks_ms();

    while (g.running) {
        if (LINES[g.line].writes & WREAD) read_modem();
        else                              api->delay_ms(5u);
        if (g.page == PAGE_FRAMES)  frames();
        if (g.page == PAGE_SQUELCH) measure();
        if (api->ticks_ms() - tHouse < HOUSE_MS) continue;
        tHouse = api->ticks_ms();
        api->audio_path(g.page == PAGE_EAR || (g.page == PAGE_FRAMES ? g.soft != 0u : (api->bk_read(0x0Cu) & 2u) != 0u));
        keys();
        api->backlight_update();
    }

    api->audio_path(false);
    restore();
    api->set_af(APP_AF_MUTE);
}
