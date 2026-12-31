/* Run the actual overlay with ideal REG_62 samples made from the Flipper
 * files. The host clock wraps during reception. No TK11 or serial line. */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The ABI offset assertions assume 32-bit pointers, checked by build.sh. */
#define _Static_assert(...)
#include "../../app_api.h"
#undef _Static_assert
#undef memset
#undef memcpy
#define memset overlay_memset
#define memcpy overlay_memcpy
#include "../acarsrx_app.c"
#undef memset
#undef memcpy

static uint32_t edges[8192], edge_count, edge, now, start, end;
static uint8_t assets[3840], fb[7][128], status[128], view;
static size_t asset_bytes;
static bool invert, quiet, smooth, check_keys, saw_counters;
static unsigned reads, keys, shown, setup;
static message_t records[16];
static unsigned held;
static app_log_queue_t queue;

static void load(const char *name)
{
    char path[128], line[8192];
    snprintf(path, sizeof(path), "test/flipper/acars_%s.sub", name);
    FILE *f = fopen(path, "r");
    if (!f) { perror(path); exit(1); }
    edge_count = end = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "RAW_Data:", 9)) continue;
        char *p = line + 9;
        long us;
        while ((us = strtol(p, &p, 10))) {
            assert((us < 0) == (edge_count & 1u));
            assert(edge_count < sizeof(edges)/sizeof(edges[0]));
            end += 48u * labs(us);
            edges[edge_count++] = end;
        }
    }
    fclose(f);
    assert(edge_count && edges[0] > 4800000u && edges[0] < 4800000u + 128u*20000u);
}

static int32_t radio(uint8_t op, uint32_t arg, void *out)
{
    /* The receiver is set up exactly once, regardless of key presses. */
    assert(!out && arg == 0 && setup < 2);
    assert(op == (setup ? APP_RADIO_FILTER : APP_RADIO_MODULATION));
    ++setup;
    return 0;
}

static uint32_t cycles(void)
{
    now += 80u;
    assert(now < 180000000u);
    return now - 24000000u;
}

static uint16_t read_reg(uint8_t reg)
{
    assert(reg == 0x62 && setup == 2);
    uint32_t t = now - start;
    now += 1920u;   /* 40 us for a register read */
    if (quiet || t >= end) return 0x2800;
    ++reads;
    /* A second, synthetic input with a 16-byte pre-key and much less
     * contrast. Each interval between the recorded zeroes becomes a half
     * sine. This exercises the decoder, without modelling the radio's AGC. */
    if (smooth && t >= 4800000u) {
        t += 128u * 20000u;
        if (t >= end) return 0x2800;
        while (t >= edges[edge]) ++edge;
        const uint32_t prev = edges[edge-1u];
        const double half = sin(3.141592653589793 * (t - prev) / (edges[edge] - prev));
        const int sign = ((edge & 1u) ^ invert) ? -1 : 1;
        return (uint16_t)(128 + lround(6 * sign * half)) << 8;
    }
    while (t >= edges[edge]) ++edge;
    return ((edge & 1u) ^ invert) ? 0x2800 : 0xD000;
}

static uint8_t key(void)
{
    now += 9600u;
    if (now > start + end + 12000000u) return APP_KEY_EXIT;
    if (check_keys) {
        switch (++keys) {
        case 2: return APP_KEY_4;
        case 4: return APP_KEY_5;
        case 6: return APP_KEY_1;
        }
    }
    return APP_KEY_INVALID;
}

static int32_t log_op(uint8_t op, uint32_t arg, void *record)
{
    switch (op) {
    case APP_LOG_OPEN:
        assert((arg & 65535u) == sizeof(message_t));
        queue = *(app_log_queue_t *)record;
        return 0;
    case APP_LOG_COUNT: return (int32_t)(held + *queue.count);
    case APP_LOG_FLUSH:
        while (*queue.count) {
            assert(held < 16u);
            records[held++] = *(message_t *)queue.rec[--*queue.count];
            now += 96000u;
        }
        return 0;
    case APP_LOG_READ:
        if (arg < *queue.count) memcpy(record, queue.rec[arg], sizeof(message_t));
        else if (arg - *queue.count < held)
            *(message_t *)record = records[held - 1u - (arg - *queue.count)];
        else { memset(record, 0, sizeof(message_t)); return APP_LOG_BAD_ARG; }
        return sizeof(message_t);
    case APP_LOG_CLEAR: held = *queue.count = 0; return 0;
    default: assert(0); return -1;
    }
}

static void idle(void) {}
static void show(void) { ++shown; now += 240000u; }
static void af(uint8_t value) { assert(value == APP_AF_MUTE); }
static uint32_t freq(void) { return 43365000u; }
static int16_t dbm(void) { return -32; }
static void delay(uint32_t ms) { now += ms * 48000u; }
static void cfg_load(uint8_t *p, uint8_t n) { assert(n == 1); *p = view; }
static void cfg_save(const uint8_t *p, uint8_t n) { assert(n == 1); view = *p; }
static void frequency(uint32_t f, uint8_t x, uint8_t y) { assert(f == freq() && !x && y == 4); }
static char *decimal(char *p, int32_t n) { return p + snprintf(p, 12, "%d", (int)n); }
static uint16_t asset_read(uint16_t off, void *p, uint16_t len)
{
    assert(off + len <= asset_bytes);
    memcpy(p, assets + off, len);
    return len;
}
static void tiny(const char *s, uint8_t x, uint8_t y, bool bar, bool fill)
{
    assert(fill && x + strlen(s)*4 <= 128 && y + 6 <= (bar ? 8 : 56));
    if (check_keys && !bar && y == 49 && strstr(s, "SYN 1 CRC 0 PAR 0")) saw_counters = true;
}
static void normal(const char *s, uint8_t x, uint8_t right, uint8_t line)
{
    (void)right;
    assert(x + strlen(s)*7 <= 128 && line < 7);
}
static void inverse(const char *s, uint8_t x, uint8_t line, bool bar, bool fill, uint8_t right)
{
    (void)bar;
    assert(fill && right < 128 && x + strlen(s)*4 <= 128 && !line);
}
static const app_api_t api = {
    .fb=fb, .status_line=status, .display_clear=idle, .status_clear=idle,
    .print_bold=normal, .print_normal=normal, .print_tiny=tiny, .print_inverse=inverse,
    .draw_battery=idle, .draw_frequency=frequency, .blit_status=idle, .blit_full=show,
    .radio_ctl=radio, .bk_read=read_reg, .rx_freq=freq, .rssi_dbm=dbm, .set_af=af,
    .cfg_load=cfg_load, .cfg_save=cfg_save, .asset_read=asset_read, .rec_log=log_op,
    .get_key=key, .delay_ms=delay, .cycles_48mhz=cycles, .append_i32=decimal,
    .battery_sample=idle, .backlight_on=idle, .backlight_update=idle,
};

static void run(unsigned phase)
{
    memset(&g, 0, sizeof(g));   /* overlay reload */
    edge = now = keys = reads = shown = setup = 0;
    start = 14400000u + phase * 1000u;
    app_main(&api);
    assert(shown && setup == 2 && (quiet || reads));
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    FILE *f = fopen(argv[1], "rb");
    assert(f);
    asset_bytes = fread(assets, 1, sizeof(assets), f);
    fclose(f);
    const char *names[] = {"basic","long","h1_arinc","etb","repair","badcrc"};
    for (unsigned n = 0; n < sizeof(names)/sizeof(*names); ++n) {
        load(names[n]);
        for (unsigned p = 0; p < 160; ++p) {
            held = 0;
            smooth = p >= 80;
            view = (p / 40) & 1u;
            invert = (p / 20) & 1u;
            run(p % 20);
            if (g.stats.syncs != 1 || g.stats.nOk != (n != 5) || g.stats.corrected != (n == 4) ||
                g.stats.crcFails != (n == 5) || g.stats.parityFails || held != g.stats.nOk) {
                fprintf(stderr, "%s trial %u: SYN %u RX %u FIX %u CRC %u PAR %u held %u\n",
                        names[n], p, g.stats.syncs, g.stats.nOk, g.stats.corrected, g.stats.crcFails, g.stats.parityFails, held);
                return 1;
            }
            if (!n) assert(strstr(records[0].text, "FLIPPER ZERO ACARS TEST"));
        }
        printf("%s: %s (%u runs)\n", names[n], n == 5 ? "rejected" : n == 4 ? "repaired" : "valid", 160u);
    }
    smooth = invert = false;
    load("basic"); run(0);
    load("etb"); run(3);
    quiet = true;
    run(0);
    assert(!g.stats.syncs && !g.stats.nOk && held == 2 && g.total == 2);
    quiet = false;
    check_keys = true;
    run(0);
    assert(saw_counters && held == 3 && g.stats.nOk == 1);
    puts("History across reload, constant input, diagnostics and single receiver setup OK");
}
