/* Copyright 2026 Armel F4HWN
 * Licensed under the Apache License, Version 2.0.
 *
 * SystemInfo for the TK11, adapted from the UV-K1. Static UI strings live in the app assets;
 * enumeration and aggregation stay in the overlay to preserve firmware flash.
 */

#include <stdint.h>
#include <stdbool.h>
#include "../app_overlay.h"
#include "driver/flash_layout.h"
#include "ui/tk11_qr.h"
#include "sysinfo_assets.h"

#define VISIBLE_ROWS      7u
#define ROW_HEIGHT        8u
#define SCROLL_STEP       8u
#define SCROLL_FRAME_STEP 2u
#define INPUT_TICK_MS     15u
#define NAV_REPEAT_DELAY_MS 300u
#define NAV_REPEAT_MS     120u
#define VALUE_X          54u
#define ROW_BLANK         0x7Fu
#define ROW_SECTION(n)    (0x80u | (n))
#define ROW_QR(wiki, page) (0x40u | ((wiki) << 3) | (page))
#define QR_WIDTH          33u
#define QR_X              47u

/* The TK11 linker currently uses the first 32 KiB. As in UI_GetMemPercents,
 * usage includes the overlay, the stack, .data and .bss. */
#define RAM_BASE          0x20000000u
#define RAM_BUDGET        (32u * 1024u)
_Static_assert(LAYOUT_VERSION == 2, "SystemInfo requires TK11 layout 2");
_Static_assert(T_KEY_STRIDE <= 12, "key must fit before its value");

static const uint8_t rows[] = {
    ROW_SECTION(0), ROW_BLANK, K_EDITION, K_VERSION, K_BUILD, K_TIME, K_COMMIT, ROW_BLANK,
    ROW_SECTION(1), ROW_BLANK, K_CPU, K_CORE, K_CLOCK, K_OVERLAY, K_UPTIME, ROW_BLANK,
    ROW_SECTION(2), ROW_BLANK, K_PROGRAM, K_RAM_USED, K_RAM_FREE, K_SPI_FLASH, K_APP_POOL, ROW_BLANK,
    ROW_SECTION(3), ROW_BLANK, K_VOLTAGE, K_LEVEL, K_TYPE, ROW_BLANK,
    ROW_SECTION(4), ROW_BLANK, K_CHANNELS, K_LISTS, K_AM_FM, K_WIDE_NARROW, K_CTCSS_DCS, ROW_BLANK,
    ROW_SECTION(5), ROW_BLANK, K_HF, K_VHF, K_UHF, K_AERO, K_OTHER, ROW_BLANK,
    ROW_SECTION(6), ROW_BLANK,
    ROW_QR(0, 0), ROW_QR(0, 1), ROW_QR(0, 2), ROW_QR(0, 3), ROW_QR(0, 4),
    ROW_BLANK,
    ROW_SECTION(7), ROW_BLANK,
    ROW_QR(1, 0), ROW_QR(1, 1), ROW_QR(1, 2), ROW_QR(1, 3), ROW_QR(1, 4),
};
#define ROW_COUNT ((uint16_t)sizeof(rows))

struct globals {
    const app_api_t *api;
    uint16_t battery_voltage;
    uint8_t battery_percent;
    uint16_t channels_used;
    uint16_t channels_hf;
    uint16_t channels_vhf;
    uint16_t channels_uhf;
    uint16_t channels_air;
    uint16_t channels_other;
    uint16_t channels_am;
    uint16_t channels_fm;
    uint16_t channels_wide;
    uint16_t channels_narrow;
    uint16_t channels_ctcss;
    uint16_t channels_dcs;
    uint8_t lists_used;
    uint16_t scroll;
    uint16_t target;
    bool running;
    bool dirty;
    bool suspended;
};
static struct globals g;
#define A (g.api)

static uint64_t divide(uint32_t n, uint32_t d)
{
    return A->uidivmod(n, d);
}

/* The resident formatter (API level 3). One local stub keeps every call a
 * plain bl: the service lies past the ldr immediate range of the table. */
__attribute__((noinline))
static char *put_u32(char *out, uint32_t value)
{
    out = A->append_u32(out, value);
    *out = '\0';
    return out;
}

static char *put_char(char *out, char value)
{
    *out++ = value;
    *out = '\0';
    return out;
}

static char *put_2digits(char *out, uint32_t value)
{
    if (value < 10u)
        out = put_char(out, '0');
    return put_u32(out, value);
}

static char *put_text(char *out, const char *text)
{
    uint8_t length = 0u;
    while (*text && length++ < 10u)
        *out++ = *text++;
    *out = '\0';
    return out;
}

static uint8_t text_length(const char *text)
{
    uint8_t length = 0;
    while (text[length])
        length++;
    return length;
}

static void refresh_power(void)
{
    A->battery_sample();
    g.battery_voltage = *A->sys_battery_voltage;
    g.battery_percent = (uint8_t)A->sys_battery_percent(g.battery_voltage);
}

/* Use the resident memory service so a different active config, or a
 * relocated sector of M, is handled exactly as it is in Channel Book. */
static void count_channels(void)
{
    uint32_t mask = 0;
    for (uint16_t i = 0; i < APP_MR_COUNT; i++) {
        app_beam_channel_t ch;
        const int list = A->mr(APP_MR_READ_FULL, i, &ch);
        if (list == APP_MR_INVALID)
            continue;
        g.channels_used++;
        if (ch.band == 1u)
            g.channels_air++;
        else if (ch.rx_frequency < 300000u)
            g.channels_other++;
        else if (ch.rx_frequency < 3000000u)
            g.channels_hf++;
        else if (ch.rx_frequency < 30000000u)
            g.channels_vhf++;
        else
            g.channels_uhf++;

        if (ch.modulation == 1u)
            g.channels_am++;
        else if (ch.modulation == 0u)
            g.channels_fm++;
        if (ch.channel_bandwidth)
            g.channels_narrow++;
        else
            g.channels_wide++;
        if (ch.rx_codetype == 1u || ch.tx_codetype == 1u)
            g.channels_ctcss++;
        if (ch.rx_codetype == 2u || ch.rx_codetype == 3u ||
            ch.tx_codetype == 2u || ch.tx_codetype == 3u)
            g.channels_dcs++;

        if (list == APP_MR_EVERY)
            mask = (1u << APP_MR_LISTS) - 1u;
        else if (list > 0 && list <= (int)APP_MR_LISTS)
            mask |= 1u << (list - 1);
    }
    while (mask) {
        mask &= mask - 1u;
        g.lists_used++;
    }
}

__attribute__((noinline, noclone))
static void format_size(char *out, uint32_t bytes, uint32_t total)
{
    uint64_t qr = divide(bytes, 1024u);
    out = put_u32(out, (uint32_t)qr);
    out = put_char(out, '.');
    out = put_u32(out, (uint32_t)divide((uint32_t)(qr >> 32) * 10u, 1024u));
    if (total != 0u) {
        out = put_char(out, '/');
        out = put_u32(out, (uint32_t)divide(total, 1024u));
    }
    put_char(out, 'K');
}

static char *format_pair(char *out, uint16_t value, uint16_t total)
{
    out = put_u32(out, value);
    out = put_char(out, '/');
    return put_u32(out, total);
}

static void format_uptime(char *out)
{
    uint32_t seconds = (uint32_t)divide(A->ticks_ms(), 1000u);
    uint64_t qr = divide(seconds, 60u);
    const uint32_t second = (uint32_t)(qr >> 32);
    qr = divide((uint32_t)qr, 60u);
    const uint32_t minute = (uint32_t)(qr >> 32);
    const uint32_t hour = (uint32_t)qr;

    out = put_u32(out, hour);
    out = put_char(out, ':');
    out = put_2digits(out, minute);
    out = put_char(out, ':');
    put_2digits(out, second);
}

static char *put_build_date(char *out, const char *date)
{
    *out++ = date[4] == ' ' ? '0' : date[4];
    *out++ = date[5];
    *out++ = ' ';
    *out++ = date[0];
    *out++ = date[1];
    *out++ = date[2];
    *out++ = ' ';
    *out++ = date[9];
    *out++ = date[10];
    *out = '\0';
    return out;
}

static void format_item_value(uint8_t item, char *out)
{
    switch (item) {
    case K_EDITION: put_text(out, A->sys_edition); break;
    case K_VERSION: {
        const char *version = A->sys_version;
        while (*version && *version != ' ')
            version++;
        put_text(out, *version ? version + 1 : A->sys_version);
        break;
    }
    case K_BUILD:  put_build_date(out, A->sys_build_date); break;
    case K_TIME:   put_text(out, A->sys_build_time); break;
    case K_COMMIT: put_text(out, A->sys_build_commit); break;
    case K_CPU:    A->asset_read(T_CPU, out, T_CPU_LEN); break;
    case K_CORE:   A->asset_read(T_CORE, out, T_CORE_LEN); break;
    case K_CLOCK:  A->asset_read(T_CLOCK, out, T_CLOCK_LEN); break;
    case K_OVERLAY:
        out = put_u32(put_text(out, "ABI"), A->abi_major);
        put_u32(put_text(out, "/API"), A->api_level);
        break;
    case K_UPTIME: format_uptime(out); break;
    case K_PROGRAM:
        format_size(out, (uintptr_t)A->sys_flash_end - LAYOUT_PROGRAM_BASE, LAYOUT_PROGRAM_SIZE);
        break;
    case K_RAM_USED:  format_size(out, (uintptr_t)A->sys_ram_end - RAM_BASE, RAM_BUDGET); break;
    case K_RAM_FREE:  format_size(out, RAM_BASE + RAM_BUDGET - (uintptr_t)A->sys_ram_end, 0); break;
    case K_SPI_FLASH: format_size(out, LAYOUT_FLASH_SIZE, 0); break;
    case K_APP_POOL:  format_size(out, LAYOUT_APP_POOL_SIZE, 0); break;
    case K_VOLTAGE: {
        const uint64_t qr = divide(g.battery_voltage, 100u);
        out = put_char(put_u32(out, (uint32_t)qr), '.');
        put_char(put_2digits(out, qr >> 32), 'V');
        break;
    }
    case K_LEVEL: put_char(put_u32(out, g.battery_percent), '%'); break;
    case K_TYPE: A->asset_read(T_BATTERY, out, T_BATTERY_LEN); break;
    case K_CHANNELS: format_pair(out, g.channels_used, APP_MR_COUNT); break;
    case K_LISTS: format_pair(out, g.lists_used, APP_MR_LISTS); break;
    case K_AM_FM: format_pair(out, g.channels_am, g.channels_fm); break;
    case K_WIDE_NARROW: format_pair(out, g.channels_wide, g.channels_narrow); break;
    case K_CTCSS_DCS: format_pair(out, g.channels_ctcss, g.channels_dcs); break;
    case K_HF:    put_u32(out, g.channels_hf); break;
    case K_VHF:   put_u32(out, g.channels_vhf); break;
    case K_UHF:   put_u32(out, g.channels_uhf); break;
    case K_AERO:  put_u32(out, g.channels_air); break;
    case K_OTHER: put_u32(out, g.channels_other); break;
    }
}

static void draw_tiny_capsule(const char *text, uint8_t line, bool status)
{
    const uint8_t end = (uint8_t)(2u + text_length(text) * 4u);
    A->print_inverse(text, 2u, line, status, true, end);
}

static void draw_section_capsule(const char *text, uint8_t line, bool close_top)
{
    const uint8_t start = 2u;
    const uint8_t end = (uint8_t)(start + text_length(text) * 7u + 1u);

    A->print_normal(text, start, 0u, line);
    A->fb[line][start - 1u] ^= 0x7Fu;
    for (uint8_t x = start; x < end; x++)
        A->fb[line][x] ^= 0xFFu;

    if (line != 0u) {
        for (uint8_t x = 1u; x < 127u; x += 2u)
            A->fb[line - 1u][x] |= 0x08u;
        for (uint8_t x = start; x < end; x++)
            A->fb[line - 1u][x] ^= 0x80u;
    }
    A->fb[line][end] ^= 0x7Fu;

    if (line == 0u && close_top) {
        /* Move the complete nine-pixel capsule into the visible area. Every
         * section is followed by a blank row, which receives its last pixel. */
        for (uint8_t x = start - 1u; x <= end; x++) {
            const uint8_t body = A->fb[0][x];
            A->fb[0][x] = (uint8_t)(body << 1);
            A->fb[1][x] |= body >> 7;
        }
        for (uint8_t x = start; x < end; x++)
            A->fb[0][x] |= 0x01u;
    }
}

static void draw_row(uint16_t row, uint8_t line, char *text, bool close_top)
{
    const uint8_t definition = rows[row];
    if (definition == ROW_BLANK)
        return;

    if (definition & 0x80u) {
        const uint8_t section = definition & 0x7Fu;
        A->asset_read(T_SECTION + section * T_SECTION_STRIDE, text,
                      T_SECTION_STRIDE);
        draw_section_capsule(text, line, close_top);
        return;
    }

    if ((definition & 0xF0u) == 0x40u) {
        const uint8_t *page = TK11_QR[(definition >> 3) & 1u][definition & 7u];
        for (uint8_t x = 0u; x < QR_WIDTH; x++)
            A->fb[line][QR_X + x] = page[x];
        return;
    }

    char *value = text + 12u;
    A->asset_read(T_KEY + definition * T_KEY_STRIDE, text, T_KEY_STRIDE);
    format_item_value(definition, value);
    draw_tiny_capsule(text, line, false);
    A->print_normal(value, VALUE_X, 0u, line);
}

static void shift_frame(uint8_t pixels, const uint8_t *next_row)
{
    for (uint8_t line = 0u; line < VISIBLE_ROWS; line++) {
        for (uint8_t x = 0u; x < 128u; x++) {
            const uint8_t next = line + 1u < VISIBLE_ROWS
                ? A->fb[line + 1u][x] : next_row[x];
            A->fb[line][x] = (uint8_t)((A->fb[line][x] >> pixels) |
                                      (next << (ROW_HEIGHT - pixels)));
        }
    }
}

static void draw_status(void)
{
    char title[T_TITLE_LEN];

    A->status_clear();
    A->asset_read(T_TITLE, title, T_TITLE_LEN);
    draw_tiny_capsule(title, 0u, true);
    A->draw_battery();
    A->blit_status();
}

static void draw(void)
{
    char text[32];
    uint8_t next_row[128];
    const uint16_t first = g.scroll / ROW_HEIGHT;
    const uint8_t phase = (uint8_t)(g.scroll & (ROW_HEIGHT - 1u));

    draw_status();

    if (phase != 0u) {
        A->display_clear();
        const uint16_t next = first + VISIBLE_ROWS;
        if (next < ROW_COUNT)
            draw_row(next, 0u, text, false);
        for (uint8_t x = 0u; x < 128u; x++)
            next_row[x] = A->fb[0][x];
    }

    A->display_clear();
    for (uint8_t visible = 0; visible < VISIBLE_ROWS; visible++) {
        const uint16_t row = first + visible;
        if (row >= ROW_COUNT)
            break;
        draw_row(row, visible, text, phase == 0u && visible == 0u);
    }
    if (phase != 0u)
        shift_frame(phase, next_row);
    A->blit_full();
}

static void navigate(int8_t direction)
{
    const int32_t maximum = (int32_t)(ROW_COUNT - VISIBLE_ROWS) * ROW_HEIGHT;
    int32_t target = (int32_t)g.target + (int32_t)direction * SCROLL_STEP;
    if (target < 0)
        target = 0;
    if (target > maximum)
        target = maximum;
    g.target = (uint16_t)target;
}

static void jump(uint8_t section)
{
    for (uint16_t row = 0; row < ROW_COUNT; row++) {
        if (rows[row] == ROW_SECTION(section)) {
            g.scroll = g.target = row * ROW_HEIGHT;
            g.dirty = true;
            return;
        }
    }
}

__attribute__((section(".text.entry"), used))
void app_main(const app_api_t *api)
{
    A = api;
    refresh_power();
    count_channels();
    g.running = true;
    g.dirty = true;
    A->backlight_on();

    uint8_t previous = APP_KEY_INVALID;
    uint8_t battery_ticks = 0;
    uint16_t repeat_ms = 0u;
    while (g.running) {
        const uint8_t key = A->get_key();
        if (key == APP_KEY_SAVER) {
            previous = APP_KEY_INVALID;
            repeat_ms = 0u;
            g.suspended = true;
        } else if (key == APP_KEY_WAKE) {
            previous = APP_KEY_INVALID;
            repeat_ms = 0u;
            g.suspended = false;
            refresh_power();
            battery_ticks = 0u;
            g.dirty = true;
        } else if (key == APP_KEY_INVALID) {
            previous = key;
            repeat_ms = 0u;
        } else if (key != previous) {
            const int8_t direction = (key == APP_KEY_DOWN) - (key == APP_KEY_UP);
            A->backlight_on();
            if (key == APP_KEY_EXIT)
                g.running = false;
            else if (direction != 0)
                navigate(direction);
            else if (key >= APP_KEY_1 && key <= APP_KEY_8)
                jump(key - APP_KEY_1);
            else if (key != APP_KEY_PTT)
                A->play_tone(500u, 60u);
            previous = key;
            repeat_ms = direction != 0 ? NAV_REPEAT_DELAY_MS : 0u;
        } else {
            const int8_t direction = (key == APP_KEY_DOWN) - (key == APP_KEY_UP);
            if (direction != 0) {
                if (repeat_ms > INPUT_TICK_MS) {
                    repeat_ms -= INPUT_TICK_MS;
                } else {
                    A->backlight_on();
                    navigate(direction);
                    repeat_ms = NAV_REPEAT_MS;
                }
            }
        }

        if (!g.suspended) {
            if (g.scroll < g.target) {
                g.scroll += SCROLL_FRAME_STEP;
                g.dirty = true;
            }
            if (g.scroll > g.target) {
                g.scroll -= SCROLL_FRAME_STEP;
                g.dirty = true;
            }
            if (g.dirty) { draw(); g.dirty = false; }
        }

        A->delay_ms(INPUT_TICK_MS);
        if (!g.suspended && ++battery_ticks >= 67u) {
            battery_ticks = 0u;
            refresh_power();
            const uint16_t first = g.scroll / ROW_HEIGHT;
            for (uint16_t row = first; row < first + VISIBLE_ROWS; row++) {
                if (rows[row] == K_UPTIME || rows[row] == K_VOLTAGE || rows[row] == K_LEVEL)
                    g.dirty = true;
            }
            if (!g.dirty)
                draw_status();
        }
        A->backlight_update();
    }
}
