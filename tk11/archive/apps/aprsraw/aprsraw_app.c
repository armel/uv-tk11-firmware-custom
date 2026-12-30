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
 * APRS Raw - what does the data modem of the BK4829 give for an APRS frame? A trial, not an APRS app.
 *
 * With AprsRx on, Fusion decodes about two frames out of three. This app decodes nothing: it draws the
 * bits of the modem, as they come, one dot each, once a transmission is over. The computer reads
 * them there through the cable (tk11/tools/screen.py --record), and read_raw.py looks for what is wrong.
 *
 * The frame buffer is the memory of a transmission: 448 words of the modem, in their order, the first
 * byte off the air first, its first bit on top. So 3.0 s at 2400 bauds, 1.5 s at 4800. On the right of
 * the status line, 16 bytes say what it is: see show().
 *
 * Three settings of the modem, A every other time:
 *   A  as Fusion: two samples a bit
 *   B  the plain FSK receiver at 4800 bauds, a sampler of the audio (blowfang, see ../aprstest)
 *   C  as A, with four samples a bit and a sync word that any pair of flags holds
 *
 * Keys: UP/DOWN stay on one setting, 0 take them in turn again, 1 speaker, EXIT quit. It never transmits.
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "../../../../App/apps/app_api.h"

#define FIFO_WORDS  4u
#define WORDS_MAX   448u    /* the frame buffer: 7 lines of 128 bytes          */
#define HOUSE_MS    30u
#define LEVEL_MS    5u
#define HOLD_MS     60u     /* no signal for this long: the transmission is over */
#define SHORT_MS    150u    /* shorter than this, it was not one              */
#define STUCK_MS    4000u   /* longer than a frame                            */
#define WINDOW_MS   2000u   /* as Fusion: listens again after a false sync    */
#define REFRESH_MS  1000u   /* for a computer that comes late                 */
#define TAG_X       96u
#define TAG_SIZE    16u

typedef struct {
    uint16_t reg58, reg72, reg5d, sync;
} setting_t;

static const setting_t SETTINGS[] = {
    { 0x3FC3u, 24778u, 0xF9E0u, 0xFFFCu },
    { 0x00E9u, 49557u, 0xFFE0u, 0xAAAAu },
    { 0x3FC3u, 49557u, 0xF9E0u, 0xFFFEu },
};
#define SETTING_COUNT (sizeof(SETTINGS) / sizeof(SETTINGS[0]))
static const uint8_t TURNS[] = { 0, 1, 0, 2 };

/* Put back when the app ends */
static const uint8_t SAVED[] = { 0x71u, 0x72u, 0x73u, 0x5Au, 0x5Bu, 0x5Cu, 0x5Du, 0x5Eu };
#define SAVED_COUNT (sizeof(SAVED) / sizeof(SAVED[0]))

/* Zeroed by the loader */
static struct {
    const app_api_t *A;
    uint16_t saved[SAVED_COUNT];
    uint32_t tSync, tLevel, tUp, tSeen, tFirst, tShown;
    uint32_t noise, level, samples;     /* during the transmission */
    uint16_t floor;                     /* the lowest level seen */
    uint16_t words;
    uint8_t  setting, turn, fixed, seq;
    uint8_t  synced, before, ends;      /* a sync word came; before the transmission; listenings that ended in it */
    uint8_t  up, running, prevKey, spk;
} g;

static void bkw(uint8_t reg, uint16_t v) { g.A->bk_write(reg, v); }

/* ---- the modem ---- */

static void receive(void)
{
    g.synced = 0;
    for (unsigned i = 0; i < 2u; i++) { bkw(0x59u, 0x4000u); bkw(0x59u, 0x1000u); }
    bkw(0x3Fu, 0x3002u);
}

/* The same order as modem_arm() of App/app/aprs.c. Off and on is what ends a listening */
static void arm(void)
{
    const setting_t *const s = &SETTINGS[g.setting];

    bkw(0x3Fu, 0); bkw(0x59u, 0); bkw(0x58u, 0);
    bkw(0x73u, 0x4682u);
    bkw(0x71u, 22714u); bkw(0x70u, 0x00C3u); bkw(0x72u, s->reg72);
    bkw(0x58u, s->reg58);
    bkw(0x5Au, s->sync); bkw(0x5Bu, s->sync); bkw(0x5Cu, 0xAA30u);
    bkw(0x5Du, s->reg5d); bkw(0x5Eu, 0x0200u | FIFO_WORDS);
    bkw(0x02u, 0);
    receive();
}

/* The first byte off the air is in the low half of a word */
static void word(uint16_t v)
{
    if (!g.up || g.words == WORDS_MAX) return;
    if (!g.words) g.tFirst = g.A->ticks_ms();
    uint8_t *const p = &g.A->fb[0][0] + 2u * g.words++;
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void read_modem(void)
{
    if (!(g.A->bk_read(0x0Cu) & 1u)) return;
    bkw(0x02u, 0);
    const uint16_t flags = g.A->bk_read(0x02u);
    if ((flags & 0x1002u) && !g.synced) { g.synced = 1; g.tSync = g.A->ticks_ms(); }
    if (flags & 0x1000u) for (unsigned i = 0; i < FIFO_WORDS; i++) word(g.A->bk_read(0x5Fu));
    if (flags & 0x2000u) { g.ends++; arm(); }
}

/* ---- the screen ---- */

static void blit(void)
{
    g.A->blit_status();
    g.A->blit_full();                       /* and to the computer, 0.3 s at most */
    g.tShown = g.A->ticks_ms();
}

static void show(uint32_t duration)
{
    uint8_t *const t = g.A->status_line + TAG_X;
    const uint32_t first = g.words ? g.tFirst - g.tUp : 0xFFFFu;
    const uint32_t n     = g.samples ? g.samples : 1u;
    const uint32_t level = g.level / n;
    char s[12];

    g.A->status_clear();
    s[0] = (char)('A' + g.setting); s[1] = '\0';
    g.A->print_tiny("RAW", 0, 1, true, true);
    g.A->print_tiny(s, 16, 1, true, true);
    *g.A->append_u32(s, g.seq) = '\0';
    g.A->print_tiny(s, 28, 1, true, true);
    *g.A->append_u32(s, g.words) = '\0';
    g.A->print_tiny(s, 52, 1, true, true);

    t[0]  = 0xA5u; t[1] = 0x5Au;
    t[2]  = g.setting;
    t[3]  = g.seq;
    t[4]  = (uint8_t)g.words;  t[5]  = (uint8_t)(g.words >> 8);
    t[6]  = (uint8_t)first;    t[7]  = (uint8_t)(first >> 8);       /* ms, the first words */
    t[8]  = (uint8_t)duration; t[9]  = (uint8_t)(duration >> 8);    /* ms */
    t[10] = (uint8_t)level;    t[11] = (uint8_t)(level >> 8);       /* half dB, -160 dBm at 0 */
    t[12] = (uint8_t)(g.noise / n);
    t[13] = g.before;
    t[14] = g.ends;
    t[15] = 0;
    for (unsigned i = 0; i < TAG_SIZE - 1u; i++) t[15] = (uint8_t)(t[15] + t[i]);
    blit();
}

/* ---- the transmissions ---- */

static void next(void)
{
    if (!g.fixed) {
        g.turn    = (uint8_t)((g.turn + 1u) % sizeof(TURNS));
        g.setting = TURNS[g.turn];
    }
    arm();
}

static void start(uint32_t now)
{
    uint8_t *const p = &g.A->fb[0][0];

    for (unsigned i = 0; i < 2u * WORDS_MAX; i++) p[i] = 0;
    g.up     = 1;
    g.tUp    = g.tFirst = now;
    g.words  = 0;
    g.ends   = 0;
    g.before = g.synced;
    g.noise  = g.level = g.samples = 0;
}

static void carrier(void)
{
    const uint32_t now = g.A->ticks_ms();

    if (now - g.tLevel < LEVEL_MS) return;
    g.tLevel = now;

    const uint16_t level = g.A->bk_read(0x67u) & 0x1FFu;
    if (!g.floor || level < g.floor) g.floor = level;

    if (level >= g.floor + 40u) {           /* 20 dB over the noise */
        g.tSeen = now;
        if (!g.up) start(now);
        g.samples++;
        g.level += level;
        g.noise += g.A->bk_read(0x65u) & 0x7Fu;
        if (now - g.tUp >= STUCK_MS) g.floor = level;
    }
    if (g.up && now - g.tSeen >= HOLD_MS) {
        const uint32_t duration = g.tSeen - g.tUp;

        g.up = 0;
        if (duration >= SHORT_MS) {
            g.seq++;
            show(duration);
            next();
        }
    }
    if (g.up) return;

    if (g.synced && now - g.tSync >= WINDOW_MS) arm();
    if (now - g.tShown >= REFRESH_MS) blit();
}

/* ---- the keys ---- */

static void keys(void)
{
    const uint8_t key = g.A->get_key();

    if (key == g.prevKey) return;
    g.prevKey = key;
    if (key == APP_KEY_EXIT) g.running = 0;
    if (key == APP_KEY_1)    g.spk ^= 1u;
    if (key == APP_KEY_0)    g.fixed = 0;
    if (key == APP_KEY_UP || key == APP_KEY_DOWN) {
        const unsigned step = key == APP_KEY_DOWN ? 1u : SETTING_COUNT - 1u;

        g.fixed   = 1;
        g.setting = (uint8_t)((g.setting + step) % SETTING_COUNT);
        arm();
        g.A->status_clear();
        const char s[] = { 'O', 'N', 'L', 'Y', ' ', (char)('A' + g.setting), '\0' };
        g.A->print_tiny(s, 0, 1, true, true);
        g.A->blit_status();
    }
}

__attribute__((section(".text.entry"), used))
void app_main(const app_api_t *api)
{
    uint32_t tHouse;

    g.A = api;
    g.running = g.spk = 1;
    g.prevKey = api->get_key();             /* the key that started the app */
    for (unsigned i = 0; i < SAVED_COUNT; i++) g.saved[i] = api->bk_read(SAVED[i]);
    api->backlight_on();
    api->set_af(APP_AF_FM);
    arm();
    api->display_clear();
    api->status_clear();
    api->print_tiny("APRS RAW", 0, 1, true, true);
    api->print_normal("SEND FRAMES", 0, 127, 2);
    api->print_normal("ONE EVERY 4 S", 0, 127, 4);
    blit();
    tHouse = api->ticks_ms();

    while (g.running) {
        read_modem();
        carrier();
        if (api->ticks_ms() - tHouse < HOUSE_MS) continue;
        tHouse = api->ticks_ms();
        api->audio_path(g.spk && g.up);
        keys();
        api->backlight_update();
    }

    api->audio_path(false);
    bkw(0x3Fu, 0); bkw(0x59u, 0); bkw(0x58u, 0); bkw(0x70u, 0);
    for (unsigned i = 0; i < SAVED_COUNT; i++) bkw(SAVED[i], g.saved[i]);
    bkw(0x02u, 0);
    api->set_af(APP_AF_MUTE);
}
