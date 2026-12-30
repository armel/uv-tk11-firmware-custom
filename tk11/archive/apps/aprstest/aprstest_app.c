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
 * APRS Test - can the data modem of the BK4829 receive APRS? A trial, not an APRS app.
 *
 * On the UV-K1, APRS is decoded from the received audio, sampled by the processor. The TK11 has
 * no such input: only the modem of its radio chip can read data. APRS is 1200 and 2200 Hz at
 * 1200 bauds, which the documents of the chip do not list.
 *
 * Version 0.1 waited for the squelch, then for four flags at 1200 bauds: no sync word in any of
 * its six settings, on a real radio. This one follows what others measured on the same kind of
 * chip (see README.md): listen all the time; read two samples a bit, because the modem does not
 * follow the clock of the sender, and keep the one of the two that makes sense; and try another
 * value of REG_73, on which finding a sync word depends.
 *
 * It listens to one transmission with each setting in turn. SYNC, sync words followed by
 * data, also in the noise: it goes up with nobody on the air when the modem works at all. TX, transmissions heard
 * (the squelch opened); FLAG, pairs of 7E bytes in a row, rare in the noise; BAD, transmissions
 * with a frame whose checksum is wrong; OK, with a right one. The last good frame is below.
 *
 * Keys: UP/DOWN stay on one setting, 0 take them in turn again, 1 speaker, 2 clear,
 * 3 the first bytes of the last transmission, EXIT quit. It never transmits.
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "../../../../App/apps/app_api.h"

#define REG_02      0x02u   /* interrupt flags: write 0, then read           */
#define REG_0C      0x0Cu   /* <0> an interrupt is pending, <1> squelch open */
#define REG_3F      0x3Fu   /* interrupt enables                             */
#define REG_58      0x58u   /* modem: receive mode, gain, bandwidth, on      */
#define REG_59      0x59u   /* modem: FIFO clear, RX on                      */
#define REG_5F      0x5Fu   /* FIFO, 16 bits a word                          */
#define REG_70      0x70u   /* the tones of the modem                        */
#define REG_73      0x73u   /* frequency correction, and something the sync needs */
#define IRQ_SYNC    0x0002u
#define IRQ_ALMOST  0x1000u /* at least FIFO_WORDS in the FIFO               */
#define IRQ_DONE    0x2000u
#define FIFO_WORDS  4u
#define CTRL_RX     0x1000u
#define CTRL_CLEAR  0x4000u

#define HOUSE_MS    50u
#define HOLD_MS     100u    /* squelch closed for this long: the transmission is over */
#define SHORT_MS    150u    /* shorter than this, it was not a transmission  */
#define WINDOW_MS   2000u   /* a listening this old starts again when nobody transmits, */
                            /* so that a transmission never meets its end: 6.8 s at 2400 */
#define STUCK_MS    3000u   /* the squelch open for longer: the screen comes first */
#define FRAME_MIN   18u     /* two addresses, control, PID, checksum         */
#define FRAME_MAX   160u    /* a text of about 125 characters, to stay in 4 KiB */
#define FCS_GOOD    0xF0B8u
#define RAW_ROW     15u
#define RAW_MAX     (6u * RAW_ROW)
#define LINE_MAX    31u     /* characters of the small font on a line        */

typedef struct {
    uint16_t reg58, reg70, reg72, sync;
    uint16_t reg73;         /* 0: as the firmware has it */
    uint8_t  streams;       /* samples a bit */
    char     name[11];
} setting_t;

static const setting_t MODES[] = {
    { 0x3FC3u, 0x80E0u, 24778u,  0xFFFCu, 0x4682u, 2u, "2X  73=82"  },
    { 0x3FC3u, 0x80E0u, 24778u,  0xFFFCu, 0u,      2u, "2X  73=91"  },
    { 0x33A3u, 0x00E0u, 0x3065u, 0xFEFEu, 0x4682u, 1u, "1X  73=82"  },
    { 0x33A3u, 0x00E0u, 0x3065u, 0xFEFEu, 0u,      1u, "1X  73=91"  },
};
#define MODE_COUNT  (sizeof(MODES) / sizeof(MODES[0]))

/* One of the two samples of each bit, read as if it was alone */
typedef struct {
    uint8_t  level, shift, ones, byte, bits, inFrame, since;
    uint16_t n, crc;
    uint8_t  buf[FRAME_MAX];
} stream_t;

typedef struct {
    uint16_t heard, sync, flags, bad, ok;
} count_t;

/* Zeroed by the loader */
static struct {
    const app_api_t *A;
    count_t  count[MODE_COUNT];
    uint32_t tUp, tSeen, tSync;         /* transmission started, squelch last open, listening started */
    uint16_t reg73;
    uint8_t  mode, fixed, running, redraw, spk, view, prevKey;
    uint8_t  up, good, wrong;           /* the transmission being heard */
    uint8_t  synced;                    /* 1: a sync word, 2: its data too */
    uint8_t  phase, nRaw, rawMode;
    uint8_t  raw[RAW_MAX];
    stream_t s[2];
    char     last[LINE_MAX + 1u];
} g;

/* The compiler may call it by itself */
void *memset(void *dst, int c, size_t n)
{
    volatile uint8_t *d = dst;
    while (n--) *d++ = (uint8_t)c;
    return dst;
}

static void bkw(uint8_t reg, uint16_t v) { g.A->bk_write(reg, v); }

static void inc(uint16_t *v) { if (*v < 999u) ++*v; }

/* ---- the modem ---- */

static void modem_off(void)
{
    bkw(REG_3F, 0); bkw(REG_59, 0); bkw(REG_58, 0); bkw(REG_02, 0);
}

static void frame_reset(stream_t *r)
{
    r->n = 0; r->crc = 0xFFFFu;
    r->ones = r->byte = r->bits = 0;
}

static void streams_reset(void)
{
    for (unsigned i = 0; i < 2u; i++) {
        stream_t *const r = &g.s[i];
        r->inFrame = r->shift = 0;
        r->since = 0xFFu;
        frame_reset(r);
    }
    g.phase = 0;
}

/* Turning it off and on is what ends a listening. The FIFO is cleared and started twice: the
 * first time after a change of sync word is not always enough. */
static void modem_arm(void)
{
    const setting_t *m = &MODES[g.mode];

    modem_off();
    bkw(REG_73, m->reg73 ? m->reg73 : g.reg73);
    bkw(0x71u, 22714u);                 /* 2200 Hz */
    bkw(REG_70, m->reg70);
    bkw(0x72u, m->reg72);               /* bauds x 10.32444 */
    bkw(REG_58, m->reg58);
    bkw(0x5Au, m->sync); bkw(0x5Bu, m->sync);
    bkw(0x5Cu, 0xAA30u);                /* no checksum of its own */
    bkw(0x5Du, 0xF9E0u);                /* the longest listening, 2042 bytes */
    bkw(0x5Eu, 0x0200u | FIFO_WORDS);
    for (unsigned i = 0; i < 2u; i++) {
        bkw(REG_59, CTRL_CLEAR);        /* a sync word of 16 bits */
        bkw(REG_59, CTRL_RX);
    }
    bkw(REG_3F, IRQ_SYNC | IRQ_ALMOST | IRQ_DONE);
    bkw(REG_02, 0);
    g.synced = 0;
    streams_reset();
}

/* ---- the frames ---- */

static char *put(char *o, const char *end, char c)
{
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    if (o < end) *o++ = (c > ' ' && c <= 'Z') ? c : ' ';
    return o;
}

static char *put_call(char *o, const char *end, const uint8_t *a)
{
    const uint8_t ssid = (a[6] >> 1) & 15u;

    for (unsigned i = 0; i < 6u; i++)
        if (a[i] != (' ' << 1)) o = put(o, end, (char)(a[i] >> 1));
    if (ssid) {
        o = put(o, end, '-');
        if (ssid >= 10u) o = put(o, end, '1');
        o = put(o, end, (char)('0' + (ssid >= 10u ? ssid - 10u : ssid)));
    }
    return o;
}

/* "F4HWN-7>APK10P " and the start of the text */
static void keep_frame(const stream_t *f)
{
    char *o = g.last;
    const char *const end = o + LINE_MAX;
    unsigned i = 13u;

    o = put_call(o, end, f->buf + 7);
    o = put(o, end, '>');
    o = put_call(o, end, f->buf);
    o = put(o, end, ' ');
    while (!(f->buf[i] & 1u) && i + 7u < f->n) i += 7u;       /* the digipeaters */
    for (i += 3u; i + 2u < f->n; i++) o = put(o, end, (char)(f->buf[i] & 0x7Fu));
    *o = '\0';
}

static void frame_byte(stream_t *r, uint8_t v)
{
    if (r->n == FRAME_MAX) { r->inFrame = 0; return; }
    r->buf[r->n++] = v;
    r->crc ^= v;
    for (unsigned i = 0; i < 8u; i++)
        r->crc = (r->crc & 1u) ? (uint16_t)((r->crc >> 1) ^ 0x8408u) : (uint16_t)(r->crc >> 1);
}

static void bit_in(stream_t *r, uint8_t level)
{
    const uint8_t b = level == r->level;    /* same tone: 1, so the polarity does not matter */

    r->level = level;
    r->shift = (uint8_t)((r->shift >> 1) | (b << 7));
    if (r->since < 0xFFu) r->since++;
    if (r->shift == 0x7Eu) {
        if (r->since == 8u) inc(&g.count[g.mode].flags);
        r->since = 0;
        if (r->inFrame && r->n >= FRAME_MIN) {
            if (r->crc == FCS_GOOD) { g.good = 1; keep_frame(r); }
            else                    g.wrong = 1;
        }
        r->inFrame = 1;
        frame_reset(r);
        return;
    }
    if (b) {
        if (++r->ones > 6u) { r->ones = 7u; r->inFrame = 0; return; }
    } else {
        const bool stuffed = r->ones == 5u;
        r->ones = 0;
        if (stuffed) return;
    }
    if (!r->inFrame) return;
    r->byte |= (uint8_t)(b << r->bits);
    if (++r->bits == 8u) {
        const uint8_t v = r->byte;
        r->byte = r->bits = 0;
        frame_byte(r, v);
    }
}

static void byte_in(uint8_t v)
{
    if (g.up && g.nRaw < RAW_MAX) g.raw[g.nRaw++] = v;
    for (unsigned m = 0x80u; m; m >>= 1) {
        bit_in(&g.s[g.phase], (v & m) != 0u);
        if (MODES[g.mode].streams == 2u) g.phase ^= 1u;
    }
}

static void words_in(void)
{
    for (unsigned i = 0; i < FIFO_WORDS; i++) {
        const uint16_t w = g.A->bk_read(REG_5F);
        byte_in((uint8_t)w);
        byte_in((uint8_t)(w >> 8));
    }
}

/* The interrupts of the modem. A FIFO word has the first byte off the air in its low half. */
static void service(uint32_t now)
{
    for (unsigned k = 0; k < 8u && (g.A->bk_read(REG_0C) & 1u); k++) {
        bkw(REG_02, 0);
        const uint16_t f = g.A->bk_read(REG_02);
        if (f & IRQ_SYNC) {
            g.synced = 1; g.tSync = now;
            streams_reset();
        }
        if (f & IRQ_ALMOST) {
            if (g.synced != 2u) {       /* counted when its data come, not on the flag alone */
                inc(&g.count[g.mode].sync);
                g.synced = 2; g.tSync = now;
            }
            words_in();
        }
        if (f & IRQ_DONE) modem_arm();
    }
    if (!g.up && g.synced && now - g.tSync >= WINDOW_MS) modem_arm();
}

/* ---- the squelch tells the transmissions apart ---- */
static void carrier(uint32_t now)
{
    if (g.A->bk_read(REG_0C) & 2u) {
        g.tSeen = now;
        if (!g.up) {
            g.up = 1; g.tUp = now;
            g.good = g.wrong = 0;
            g.nRaw = 0; g.rawMode = g.mode;
        }
    } else if (g.up && now - g.tSeen >= HOLD_MS) {
        count_t *const c = &g.count[g.mode];

        if (g.synced == 2u) words_in(); /* the end of the frame may still be in the FIFO */
        g.up = 0;
        if (g.tSeen - g.tUp >= SHORT_MS) {
            inc(&c->heard);
            if (g.good)       inc(&c->ok);
            else if (g.wrong) inc(&c->bad);
            if (!g.fixed && ++g.mode == MODE_COUNT) g.mode = 0;
        }
        modem_arm();
        g.redraw = 1;
    }
}

/* ---- the screen ---- */

static void tiny(const char *s, uint8_t x, uint8_t y) { g.A->print_tiny(s, x, y, false, true); }

static void number(uint32_t v, uint8_t x, uint8_t y)
{
    char s[12];
    *g.A->append_u32(s, v) = '\0';
    tiny(s, x, y);
}

static void draw_status(void)
{
    static const uint16_t PLACES[] = { 10000u, 1000u, 100u, 10u };
    const app_api_t *A = g.A;
    const uint64_t q = A->uidivmod(A->rx_freq(), 100000u);  /* 10 Hz units: MHz, then the rest */
    const uint32_t rest = (uint32_t)(q >> 32);
    char s[24], *o;

    A->status_clear();
    A->print_tiny("APRS TEST", 0, 1, true, true);
    o = A->append_u32(s, (uint32_t)q);
    *o++ = '.';
    for (unsigned i = 0; i < 4u && rest < PLACES[i]; i++) *o++ = '0';
    *A->append_u32(o, rest) = '\0';
    A->print_tiny(s, 42, 1, true, true);
    A->print_tiny(g.fixed ? "FIXED" : "AUTO", 84, 1, true, true);
    if (g.up) A->print_tiny("RX", 116, 1, true, true);
}

static void draw_table(void)
{
    tiny("SETTING", 4, 0); tiny("SYNC", 46, 0); tiny("TX", 66, 0); tiny("FLAG", 82, 0); tiny("BAD", 101, 0); tiny("OK", 116, 0);
    for (unsigned i = 0; i < MODE_COUNT; i++) {
        const count_t *c = &g.count[i];
        const uint8_t y = (uint8_t)(9u + 9u * i);
        if (i == g.mode) tiny(">", 0, y);
        tiny(MODES[i].name, 4, y);
        number(c->sync, 46, y);
        number(c->heard, 66, y);
        number(c->flags, 82, y);
        number(c->bad, 101, y);
        number(c->ok, 116, y);
    }
    tiny(g.last[0] ? g.last : "NO GOOD FRAME YET", 0, 50);
}

static void draw_raw(void)
{
    char s[2u * RAW_ROW + 1u];

    tiny(g.nRaw ? MODES[g.rawMode].name : "NOTHING HEARD YET", 0, 0);
    for (unsigned i = 0, y = 8u; i < g.nRaw; y += 8u) {
        char *o = s;
        for (unsigned k = 0; k < RAW_ROW && i < g.nRaw; k++, i++) {
            *o++ = "0123456789ABCDEF"[g.raw[i] >> 4];
            *o++ = "0123456789ABCDEF"[g.raw[i] & 15u];
        }
        *o = '\0';
        tiny(s, 0, (uint8_t)y);
    }
}

static void draw(void)
{
    g.A->display_clear();
    draw_status();
    if (g.view) draw_raw();
    else        draw_table();
    g.A->blit_status();
    g.A->blit_full();
}

/* ---- the keys ---- */

static void choose(int d)
{
    g.fixed = 1;
    if (d > 0) g.mode = (uint8_t)(g.mode + 1u == MODE_COUNT ? 0u : g.mode + 1u);
    else       g.mode = (uint8_t)(g.mode ? g.mode - 1u : MODE_COUNT - 1u);
    modem_arm();
}

static void keys(void)
{
    const uint8_t key = g.A->get_key();

    if (key == g.prevKey) return;
    g.prevKey = key;
    if (key == APP_KEY_INVALID) return;
    g.redraw = 1;
    switch (key) {
        case APP_KEY_EXIT: g.running = 0; break;
        case APP_KEY_DOWN: choose(1);     break;
        case APP_KEY_UP:   choose(-1);    break;
        case APP_KEY_0:    g.fixed = 0;   break;
        case APP_KEY_1:    g.spk ^= 1u;   break;
        case APP_KEY_3:    g.view ^= 1u;  break;
        case APP_KEY_2:
            memset(g.count, 0, sizeof(g.count));
            g.last[0] = '\0';
            g.nRaw = 0;
            break;
        default: break;
    }
}

__attribute__((section(".text.entry"), used))
void app_main(const app_api_t *api)
{
    uint32_t tHouse, tShown = 0;

    g.A = api;
    g.running = g.redraw = g.spk = 1;
    g.prevKey = api->get_key();             /* the key that started the app */
    api->backlight_on();
    api->set_af(APP_AF_FM);
    g.reg73 = api->bk_read(REG_73);
    modem_arm();
    tHouse = api->ticks_ms();

    while (g.running) {
        const uint32_t now = api->ticks_ms();

        service(now);
        carrier(now);
        if (now - tHouse < HOUSE_MS) continue;
        tHouse = now;
        api->audio_path(g.spk && g.up);
        keys();
        api->backlight_update();
        if (now - tShown >= 1000u) g.redraw = 1;    /* SYNC goes up by itself */
        /* Not during a transmission: the FIFO holds 50 ms */
        if (g.redraw && (!g.up || now - g.tUp >= STUCK_MS)) { g.redraw = 0; tShown = now; draw(); }
    }

    modem_off();
    bkw(REG_70, 0);
    bkw(REG_73, g.reg73);
    api->set_af(APP_AF_MUTE);
    api->audio_path(false);
}
