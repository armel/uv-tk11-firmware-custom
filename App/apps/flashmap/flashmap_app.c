/* Copyright 2026 Armel F4HWN
 * Licensed under the Apache License, Version 2.0.
 *
 * TK11 port of the UV-K1 FlashMap. Physical addresses, including the
 * running program and the original radio's data. No SPI register access.
 * The layout shows assigned places, even when a sector of config M has
 * temporarily stayed elsewhere. LIVE follows the latest valid FMP5 record.
 * MENU dumps the zone on the top card (hex or text, STAR toggles); in the
 * dump, UP/DOWN page through it and 0..9 jump to tenths of the zone.
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "../app_overlay.h"
#include "driver/mb_flash.h"
#include "flashmap_assets.h"

#define VISIBLE_ROWS        7u
#define ROW_HEIGHT          8u
#define CARD_ROWS           3u
#define CARD_HEIGHT         (CARD_ROWS * ROW_HEIGHT)
#define SCROLL_FRAME_STEP   2u
#define INPUT_TICK_MS       15u
#define NAV_REPEAT_DELAY_MS 300u
#define NAV_REPEAT_MS       120u
#define DESC_MAX            32u

/* The first zones have one card each. Then one per slot, bank and app
 * header page. The remaining pages of the contiguous pool share a card. */
#define STATE_FIRST         ZONE_STATE_A
#define FW_SLOT_FIRST       ZONE_SLOT
#define CONFIG_FIRST        (FW_SLOT_FIRST + LAYOUT_SLOT_COUNT)
#define APP_SLOT_FIRST      (CONFIG_FIRST + LAYOUT_CONFIG_COUNT)
#define APP_POOL_TAIL       (APP_SLOT_FIRST + APP_SLOT_COUNT)
#define JOURNAL_ENTRY       (APP_POOL_TAIL + 1u)
#define ENTRY_COUNT         (JOURNAL_ENTRY + 2u)
#define ROW_COUNT           (ENTRY_COUNT * CARD_ROWS)
#define NO_ENTRY            0xFFu

#define DUMP_LINES          8u
#define DUMP_HEX_BYTES      8u            /* bytes per line in hex view  */
#define DUMP_TEXT_BYTES     16u           /* bytes per line in text view */
#define DUMP_LINE_HEIGHT    6u

typedef union {
    mb_slot_header_t fw;
    app_header_t app;
} slot_header_t;

_Static_assert(LAYOUT_VERSION == 2, "FlashMap requires TK11 layout 2");
_Static_assert(APP_PAGE_BASE(APP_POOL_PAGES) == LAYOUT_APP_JOURNAL_BASE, "pool end");
_Static_assert(sizeof(mb_state_t) == 28 && sizeof(app_header_t) == 64, "TK11 records");
_Static_assert(ENTRY_COUNT <= 0xFFu, "entry indices must fit in one byte");
_Static_assert(T_DESC_STRIDE <= DESC_MAX && T_ZONE_STRIDE <= 20, "card text");

enum { MARK_MISSING, MARK_CORRUPT, MARK_IO, MARK_VALID };

struct globals {
    const app_api_t *api;
    uint32_t dump_start;
    uint32_t dump_end;
    uint32_t dump_addr;
    uint16_t scroll;
    uint16_t target;
    bool running;
    bool dirty;
    bool suspended;
    bool function_armed;
    bool dump;
    bool dump_text;
    uint8_t dump_entry;
    uint8_t live_fw;
    uint8_t live_cfg;
    uint8_t live_state;
};
static struct globals g;
#define A (g.api)

/* Each run starts at a sector boundary. Its end is the next run's start.
 * The byte range of a single card follows from the number of cards in the run. */
typedef struct {
    uint16_t sector;
    uint8_t first;
} run_t;

#define RUN(entry, base) { (base) / LAYOUT_SECTOR_SIZE, (entry) }
static const run_t runs[] = {
    [ZONE_BOOT]      = RUN(ZONE_BOOT, 0),
    [ZONE_PROGRAM]   = RUN(ZONE_PROGRAM, LAYOUT_PROGRAM_BASE),
    [ZONE_UPDATE]    = RUN(ZONE_UPDATE, LAYOUT_PROGRAM_BASE + LAYOUT_PROGRAM_SIZE),
    [ZONE_STOCK]     = RUN(ZONE_STOCK, LAYOUT_STOCK_BASE),
    [ZONE_KEEP]      = RUN(ZONE_KEEP, LAYOUT_STOCK_BASE + LAYOUT_STOCK_SIZE),
    [ZONE_DIRECTORY] = RUN(ZONE_DIRECTORY, LAYOUT_DIRECTORY_BASE),
    [ZONE_CAL]       = RUN(ZONE_CAL, LAYOUT_CALIBRATION_BASE),
    [ZONE_LOGO]      = RUN(ZONE_LOGO, LAYOUT_CALIBRATION_BASE + LAYOUT_SECTOR_SIZE),
    [ZONE_STATE_A]   = RUN(STATE_FIRST, LAYOUT_MB_STATE_BASE),
    [ZONE_STATE_B]   = RUN(STATE_FIRST + 1u, LAYOUT_MB_STATE_BASE + LAYOUT_SECTOR_SIZE),
    [ZONE_RF]        = RUN(ZONE_RF, LAYOUT_RXTX_LOG_BASE),
    [ZONE_APRS]      = RUN(ZONE_APRS, LAYOUT_APRS_LOG_BASE),
    [ZONE_WORK]      = RUN(ZONE_WORK, LAYOUT_WORKSPACE_BASE),
    [ZONE_FREE]      = RUN(ZONE_FREE, LAYOUT_FREE_BASE),
    [ZONE_SOUND]     = RUN(ZONE_SOUND, LAYOUT_STOCK_SOUND_BASE),
    [ZONE_SLOT]      = RUN(FW_SLOT_FIRST, LAYOUT_SLOTS_BASE),
    [ZONE_CONFIG]    = RUN(CONFIG_FIRST, LAYOUT_CONFIGS_BASE),
    [ZONE_APP]       = RUN(APP_SLOT_FIRST, LAYOUT_APP_POOL_BASE),
    [ZONE_TAIL]      = RUN(APP_POOL_TAIL, APP_PAGE_BASE(APP_SLOT_COUNT)),
    [ZONE_JOURNAL]   = RUN(JOURNAL_ENTRY, LAYOUT_APP_JOURNAL_BASE),
    [ZONE_OTHERS]    = RUN(JOURNAL_ENTRY + 1u, LAYOUT_OTHERS_BASE),
    RUN(ENTRY_COUNT, LAYOUT_FLASH_SIZE)
};

static const uint8_t section_entries[10] = {
    JOURNAL_ENTRY, ZONE_BOOT, ZONE_STOCK, ZONE_DIRECTORY, STATE_FIRST,
    ZONE_RF, FW_SLOT_FIRST, CONFIG_FIRST, APP_SLOT_FIRST, APP_POOL_TAIL,
};

static bool read_flash(uint32_t address, void *out, uint16_t size)
{
    return A->flash_ctl(APP_FLASH_READ, address, out, size) == APP_FLASH_OK;
}

static char bank_name(uint8_t bank)
{
    return bank ? (char)('0' + bank) : 'M';
}

static char hex_digit(uint8_t value)
{
    if (value < 10u)
        return (char)('0' + value);
    return (char)('A' + value - 10u);
}

static char *put_hex6(char *out, uint32_t address)
{
    for (int8_t shift = 20; shift >= 0; shift -= 4)
        *out++ = hex_digit((uint8_t)(address >> shift) & 0x0Fu);
    *out = '\0';
    return out;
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

static uint8_t text_length(const char *text)
{
    uint8_t length = 0u;
    while (text[length] != '\0')
        length++;
    return length;
}

static uint32_t crc32(const uint8_t *data, uint8_t length)
{
    uint32_t crc = 0xFFFFFFFFu;
    while (length-- != 0u) {
        crc ^= *data++;
        for (uint8_t bit = 0u; bit < 8u; bit++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static uint8_t entry_zone(uint16_t entry)
{
    uint8_t zone = ZONE_OTHERS;
    while (entry < runs[zone].first)
        zone--;
    return zone;
}

static void entry_range(uint16_t entry, uint32_t *start, uint32_t *end)
{
    const run_t *run = &runs[entry_zone(entry)];
    const uint32_t stride = (run[1].sector - run->sector) * LAYOUT_SECTOR_SIZE /
                            (run[1].first - run->first);
    *start = run->sector * LAYOUT_SECTOR_SIZE + (entry - run->first) * stride;
    *end = *start + stride - 1u;
}

static void format_range(char *out, uint32_t start, uint32_t end)
{
    *out++ = '0';
    *out++ = 'x';
    out = put_hex6(out, start);
    *out++ = '-';
    *out++ = '0';
    *out++ = 'x';
    put_hex6(out, end);
}

static void format_size(char *out, uint32_t bytes)
{
    out = put_u32(out, bytes >> 10);
    *out++ = ' ';
    *out++ = 'K';
    *out++ = 'B';
    *out = '\0';
}

static void asset_text(uint16_t offset, char *out, uint16_t length)
{
    A->asset_read(offset, out, length);
    out[length - 1u] = '\0';
}

static char *append_asset(char *out, uint16_t offset, uint16_t length)
{
    asset_text(offset, out, length);
    return out + text_length(out);
}

static char *put_slot(char *out, bool firmware, uint8_t slot)
{
    if (firmware) {
        *out++ = 'F';
        *out++ = 'W';
        *out++ = bank_name(slot);
    } else {
        const uint8_t shown_slot = (uint8_t)(slot + 1u);
        const uint64_t qr = A->uidivmod(shown_slot, 10u);
        *out++ = 'A';
        *out++ = (char)('0' + (uint8_t)qr);
        *out++ = (char)('0' + (uint8_t)(qr >> 32));
    }
    *out++ = ' ';
    *out = '\0';
    return out;
}

/* Return an index into T_HEADER_STATE, or -1 for a usable header. */
static int read_header(uint8_t slot, bool firmware, slot_header_t *h)
{
    const uint32_t base = firmware ? LAYOUT_SLOT_BASE(slot) : APP_SLOT_BASE(slot);
    if (!read_flash(base, h, sizeof(*h)))
        return 3;
    if (h->fw.magic == 0xFFFFFFFFu)
        return 0;
    if (firmware) {
        const mb_slot_header_t *fw = &h->fw;
        if (fw->magic == MB_SLOT_MAGIC && fw->hdr_version == MB_HDR_VERSION &&
            (fw->flags & MB_FLAG_COMMITTED) && fw->image_size > 256u &&
            fw->image_size <= LAYOUT_PROGRAM_SIZE)
            return -1;
    } else {
        const app_header_t *app = &h->app;
        const uint32_t limit = app->flags & APP_FLAG_PAGED
            ? APP_MAP_MAX * APP_SECTOR_SIZE : APP_OVERLAY_MAX;
        if (app->magic == APP_MAGIC && app->hdr_version == APP_HDR_VERSION &&
            (app->flags & APP_FLAG_COMMITTED) && app->code_size >= 2u &&
            app->code_size <= limit)
            return -1;
    }
    return 1;
}

/* TK11 pages are numbered upward, even past page 95. */
static uint8_t app_pages(uint8_t slot, uint32_t *low, uint32_t *high)
{
    slot_header_t h;
    app_map_t map;
    if (read_header(slot, false, &h) >= 0 ||
        !read_flash(APP_SLOT_BASE(slot) + APP_MAP_OFFSET, &map, sizeof(map)) ||
        !map.count || map.count > APP_MAP_MAX ||
        (uint16_t)crc32(&map.count, 2u + 2u * map.count) != map.crc)
        return 0;
    *low = LAYOUT_FLASH_SIZE;
    *high = 0;
    for (uint8_t i = 0; i < map.count; i++) {
        const uint16_t page = map.page[i];
        if (page >= APP_POOL_PAGES || page == slot)
            return 0;
        for (uint8_t j = 0; j < i; j++)
            if (page == map.page[j])
                return 0;
        const uint32_t base = APP_PAGE_BASE(page);
        if (base < *low)
            *low = base;
        if (base > *high)
            *high = base;
    }
    *high += APP_SECTOR_SIZE - 1u;
    return map.count;
}

/* Copy the printable prefix of a header string; returns the new end. */
static char *copy_printable(char *out, const char *text, uint8_t maximum)
{
    uint8_t count = 0u;
    while (count < maximum) {
        const uint8_t ch = (uint8_t)text[count];
        if (ch < 0x20u || ch > 0x7Eu)
            break;
        out[count++] = (char)ch;
    }
    out[count] = '\0';
    return out + count;
}

static void format_slot(uint8_t slot, bool firmware, char *out)
{
    slot_header_t header;
    const int state = read_header(slot, firmware, &header);
    char *name = put_slot(out, firmware, slot);
    if (state >= 0) {
        asset_text(T_HEADER_STATE + state * T_HEADER_STATE_STRIDE,
                   name, T_HEADER_STATE_STRIDE);
    } else if (copy_printable(name, firmware ? header.fw.name : header.app.name,
                              10u) == name) {
        asset_text(T_HEADER_STATE + 2u * T_HEADER_STATE_STRIDE,
                   name, T_HEADER_STATE_STRIDE);
    }
}

static char *put_kb(char *out, uint32_t bytes)
{
    out = put_u32(out, (bytes + 1023u) >> 10);
    *out++ = 'K';
    *out++ = 'B';
    *out = '\0';
    return out;
}

/* Keep the checks and the generation tie-break of mb_read_state(). */
static uint8_t read_state(uint8_t sector, mb_state_t *st)
{
    if (!read_flash(LAYOUT_MB_STATE_BASE + sector * LAYOUT_SECTOR_SIZE, st, sizeof(*st)))
        return MARK_IO;
    if (st->magic == 0xFFFFFFFFu)
        return MARK_MISSING;
    if (st->magic != MB_STATE_MAGIC ||
        crc32((const uint8_t *)st, offsetof(mb_state_t, state_crc32)) != st->state_crc32 ||
        (uint8_t)~st->slot_inv != st->firmware_slot || st->firmware_slot >= MB_SLOT_COUNT ||
        (uint8_t)~st->bank_inv != st->config_bank || st->config_bank >= MB_BANK_COUNT ||
        !st->image_size || st->image_size > LAYOUT_PROGRAM_SIZE)
        return MARK_CORRUPT;
    return MARK_VALID;
}

static void load_live(void)
{
    mb_state_t st[2];
    const uint8_t a = read_state(0, &st[0]);
    const uint8_t b = read_state(1, &st[1]);
    g.live_state = g.live_fw = g.live_cfg = NO_ENTRY;
    if (a == MARK_IO || b == MARK_IO || (a != MARK_VALID && b != MARK_VALID))
        return;
    const uint8_t i = a == MARK_VALID &&
        (b != MARK_VALID || (int32_t)(st[0].generation - st[1].generation) > 0) ? 0 : 1;
    g.live_state = STATE_FIRST + i;
    g.live_fw = FW_SLOT_FIRST + st[i].firmware_slot;
    g.live_cfg = CONFIG_FIRST + st[i].config_bank;
}

static void format_label(uint16_t entry, char *out)
{
    const uint8_t zone = entry_zone(entry);
    if (zone == ZONE_SLOT)
        format_slot(entry - FW_SLOT_FIRST, true, out);
    else if (zone == ZONE_APP)
        format_slot(entry - APP_SLOT_FIRST, false, out);
    else {
        asset_text(T_ZONE + zone * T_ZONE_STRIDE, out, T_ZONE_STRIDE);
        if (zone == ZONE_CONFIG)
            out[7] = bank_name(entry - CONFIG_FIRST);
    }
}

static void format_description(uint16_t entry, char *out)
{
    const uint8_t zone = entry_zone(entry);
    if (zone == ZONE_STATE_A || zone == ZONE_STATE_B) {
        mb_state_t st;
        const uint8_t mark = read_state(entry - STATE_FIRST, &st);
        char *tail = append_asset(out, T_STATE + mark * T_STATE_STRIDE, T_STATE_STRIDE);
        if (mark == MARK_VALID) {
            tail = put_u32(tail, st.generation);
            *tail++ = ' ';
            asset_text(T_LIVE_PAIR, tail, T_LIVE_PAIR_LEN);
            tail[LIVE_PAIR_FW] = bank_name(st.firmware_slot);
            tail[LIVE_PAIR_CFG] = bank_name(st.config_bank);
        }
        return;
    }
    if (zone == ZONE_SLOT || zone == ZONE_APP) {
        slot_header_t h;
        const bool fw = zone == ZONE_SLOT;
        if (read_header(entry - runs[zone].first, fw, &h) < 0) {
            char *tail = copy_printable(out, fw ? h.fw.fw_version : h.app.version, fw ? 10u : 6u);
            if (tail != out)
                *tail++ = ' ';
            if (fw) {
                tail = put_u32(tail, (h.fw.image_size + 1023u) >> 10);
                asset_text(T_FW_MAX, tail, T_FW_MAX_LEN);
            } else {
                tail = put_kb(tail, h.app.code_size);
                tail = append_asset(tail, T_UNIT, T_UNIT_STRIDE);
                if (h.app.asset_size) {
                    *tail++ = ' ';
                    tail = put_kb(tail, h.app.asset_size);
                    append_asset(tail, T_UNIT + T_UNIT_STRIDE, T_UNIT_STRIDE);
                }
            }
            return;
        }
    }
    asset_text(T_DESC + zone * T_DESC_STRIDE, out, T_DESC_STRIDE);
}

static void draw_type_capsule(uint16_t entry, uint8_t line)
{
    char type[T_TYPE_STRIDE];
    const bool live = entry == g.live_fw || entry == g.live_cfg || entry == g.live_state;
    const uint8_t zone = live ? ZONE_PROGRAM : entry_zone(entry);
    asset_text(T_TYPE + zone * T_TYPE_STRIDE, type, T_TYPE_STRIDE);
    A->print_inverse(type, (uint8_t)(127u - text_length(type) * 4u),
                     line, false, true, 127u);
}

static void draw_ribbon(bool separator, uint8_t line)
{
    const int16_t y = (int16_t)line * ROW_HEIGHT;

    A->draw_line(A->fb, 5, y, 5, y + 7, true);
    if (separator)
        for (int16_t x = 5; x < 128; x += 2)
            A->draw_line(A->fb, x, y + 7, x, y + 7, true);
}

static void draw_unused_band(uint8_t line)
{
    const int16_t y = (int16_t)line * ROW_HEIGHT;
    A->draw_line(A->fb, 6, y, 6, y + 7, true);
    A->draw_line(A->fb, 7, y, 7, y + 7, true);
}

static void print_size(uint32_t bytes, uint8_t y)
{
    char size[8];
    format_size(size, bytes);
    A->print_tiny(size, (uint8_t)(127u - text_length(size) * 4u), y, false, true);
}

static void draw_row(uint16_t row, uint8_t line)
{
    const uint64_t qr = A->uidivmod(row, CARD_ROWS);
    const uint8_t part = (uint8_t)(qr >> 32);
    const uint8_t text_x = 10u;
    const uint8_t y = (uint8_t)(line * ROW_HEIGHT + 1u);
    const uint16_t entry = (uint16_t)qr;

    if (entry == ZONE_UPDATE || entry == ZONE_FREE)
        draw_unused_band(line);
    draw_ribbon(part == 2u, line);
    if (part == 0u) {
        char label[20];
        format_label(entry, label);
        A->print_normal(label, text_x, 0u, line);
        draw_type_capsule(entry, line);
    } else if (part == 1u) {
        char description[DESC_MAX];
        format_description(entry, description);
        A->print_tiny(description, text_x, y, false, true);
    } else {
        char range[24];
        uint32_t start;
        uint32_t end;
        entry_range(entry, &start, &end);
        format_range(range, start, end);
        uint32_t bytes = end - start + 1u;
        if (entry >= APP_SLOT_FIRST && entry < APP_POOL_TAIL) {
            /* An app: "0x17A000 1FA000-1FAFFF", its header page then the
             * span of its other pages, '*' when they leave gaps; the size
             * counts every page of the app. */
            uint32_t low;
            uint32_t high;
            const uint8_t pages = app_pages((uint8_t)(entry - APP_SLOT_FIRST),
                                            &low, &high);
            if (pages != 0u) {
                char *out = &range[8];
                *out++ = ' ';
                out = put_hex6(out, low);
                *out++ = '-';
                out = put_hex6(out, high);
                if (high - low + 1u != (uint32_t)pages * APP_SECTOR_SIZE) {
                    *out++ = '*';
                    *out = '\0';
                }
                bytes += (uint32_t)pages * APP_SECTOR_SIZE;
            }
        }
        A->print_tiny(range, text_x, y, false, true);
        print_size(bytes, y);
    }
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
    asset_text(T_TITLE, title, T_TITLE_LEN);
    A->print_inverse(title, 2u, 0u, true, true, 38u);
    if (g.function_armed)
        A->asset_read(BMP_F, A->status_line + 70u, BMP_F_LEN);
    A->draw_battery();
    A->blit_status();
}

static void draw(void)
{
    uint8_t next_row[128];
    const uint16_t first = g.scroll / ROW_HEIGHT;
    const uint8_t phase = (uint8_t)(g.scroll & (ROW_HEIGHT - 1u));

    draw_status();
    if (phase != 0u) {
        A->display_clear();
        const uint16_t next = first + VISIBLE_ROWS;
        if (next < ROW_COUNT)
            draw_row(next, 0u);
        for (uint8_t x = 0u; x < 128u; x++)
            next_row[x] = A->fb[0][x];
    }

    A->display_clear();
    for (uint8_t visible = 0u; visible < VISIBLE_ROWS; visible++) {
        const uint16_t row = first + visible;
        if (row >= ROW_COUNT)
            break;
        draw_row(row, visible);
    }
    if (phase != 0u)
        shift_frame(phase, next_row);
    A->blit_full();
}

/* The last card can reach the top: the top card is the one MENU dumps. */
static uint16_t maximum_scroll(void)
{
    return (ENTRY_COUNT - 1u) * CARD_HEIGHT;
}

static void navigate(int8_t direction)
{
    const uint16_t maximum = maximum_scroll();
    int32_t target = (int32_t)g.target +
                     (int32_t)direction * (int32_t)CARD_HEIGHT;
    if (target < 0)
        target = 0;
    if (target > maximum)
        target = maximum;
    g.target = (uint16_t)target;
}

/* Instant jump: the smooth scroll would crawl across dozens of cards. */
static void jump_to_entry(uint8_t entry)
{
    const uint16_t target = (uint16_t)(entry * CARD_HEIGHT);
    g.target = target;
    g.scroll = target;
    g.dirty = true;
}

/* ---- hexdump of the zone on the top card ---- */

static uint32_t dump_page(void)
{
    return DUMP_LINES * (g.dump_text ? DUMP_TEXT_BYTES : DUMP_HEX_BYTES);
}

/* Zone starts and sizes are multiples of the page, so aligning the offset
 * keeps whole pages inside the zone. */
static void dump_seek(uint32_t offset)
{
    const uint32_t page = dump_page();
    const uint32_t last = g.dump_end + 1u - page - g.dump_start;
    offset &= ~(page - 1u);
    if (offset > last)
        offset = last;
    g.dump_addr = g.dump_start + offset;
    g.dirty = true;
}

static void dump_step(int8_t direction)
{
    const int32_t offset = (int32_t)(g.dump_addr - g.dump_start) +
                           (int32_t)direction * (int32_t)dump_page();
    dump_seek(offset < 0 ? 0u : (uint32_t)offset);
}

/* Keys 0..9 (and F+UP/DOWN as 0/10) jump to tenths of the zone. */
static void dump_tenths(uint8_t tenths)
{
    const uint32_t tenth = (uint32_t)A->uidivmod(g.dump_end - g.dump_start + 1u, 10u);
    dump_seek(tenth * tenths);
}

static void open_dump(void)
{
    const uint8_t entry = (uint8_t)A->uidivmod(g.target, CARD_HEIGHT);
    g.dump_entry = entry;
    entry_range(g.dump_entry, &g.dump_start, &g.dump_end);
    g.dump = true;
    dump_seek(0u);
}

static void step(int8_t direction)
{
    if (g.dump)
        dump_step(direction);
    else
        navigate(direction);
}

static void draw_dump(void)
{
    uint8_t bytes[DUMP_LINES * DUMP_TEXT_BYTES];
    char text[DESC_MAX];
    const uint8_t per_line = g.dump_text ? DUMP_TEXT_BYTES : DUMP_HEX_BYTES;

    draw_status();
    A->display_clear();
    format_label(g.dump_entry, text);
    A->print_inverse(text, 2u, 0u, false, true,
                     (uint8_t)(2u + text_length(text) * 4u));
    asset_text(T_DUMP_MODE + g.dump_text * T_DUMP_MODE_STRIDE,
               text, T_DUMP_MODE_STRIDE);
    A->print_tiny(text, (uint8_t)(127u - text_length(text) * 4u), 1u, false, true);

    if (!read_flash(g.dump_addr, bytes, dump_page())) {
        A->print_tiny("READ ERROR", 40, 24, false, true);
        A->blit_full();
        return;
    }
    for (uint8_t line = 0u; line < DUMP_LINES; line++) {
        const uint8_t *data = &bytes[line * per_line];
        char *out = put_hex6(text, g.dump_addr + (uint32_t)line * per_line);
        *out++ = ' ';
        for (uint8_t i = 0u; i < per_line; i++) {
            const uint8_t value = data[i];
            if (g.dump_text) {
                *out++ = value >= 0x20u && value <= 0x7Eu ? (char)value : '.';
            } else {
                *out++ = hex_digit(value >> 4);
                *out++ = hex_digit(value & 0x0Fu);
                *out++ = ' ';
            }
        }
        if (!g.dump_text)
            out--;                       /* drop the trailing space */
        *out = '\0';
        A->print_tiny(text, 1u, (uint8_t)(ROW_HEIGHT + line * DUMP_LINE_HEIGHT),
                      false, true);
    }
    A->blit_full();
}

__attribute__((section(".text.entry"), used))
void app_main(const app_api_t *api)
{
    if (!api->flash_ctl)
        return;
    A = api;
    g.running = true;
    g.dirty = true;
    A->backlight_on();
    load_live();

    uint8_t previous = APP_KEY_INVALID;
    uint16_t repeat_ms = 0u;
    while (g.running) {
        const uint8_t key = A->get_key();
        if (key == APP_KEY_SAVER) {
            previous = APP_KEY_INVALID;
            repeat_ms = 0u;
            g.suspended = true;
            g.function_armed = false;
        } else if (key == APP_KEY_WAKE) {
            previous = APP_KEY_INVALID;
            repeat_ms = 0u;
            g.suspended = false;
            g.function_armed = false;
            g.dirty = true;
        } else if (key == APP_KEY_INVALID) {
            previous = key;
            repeat_ms = 0u;
        } else if (key != previous) {
            const int8_t direction = (key == APP_KEY_DOWN) - (key == APP_KEY_UP);
            A->backlight_on();
            if (key == APP_KEY_EXIT) {
                if (g.dump) {
                    g.dump = false;      /* EXIT leaves the dump first */
                    g.dirty = true;
                } else {
                    g.running = false;
                }
            } else if (key == APP_KEY_F) {
                g.function_armed = !g.function_armed;
                g.dirty = true;
            } else if (direction != 0) {
                if (g.function_armed) {
                    if (g.dump)
                        dump_tenths(direction < 0 ? 0u : 10u);
                    else
                        jump_to_entry(direction < 0 ? 0u : ENTRY_COUNT - 1u);
                    g.function_armed = false;
                } else {
                    step(direction);
                }
            } else if (key == APP_KEY_MENU) {
                g.function_armed = false;
                if (g.dump) {
                    g.dump = false;
                    g.dirty = true;
                } else {
                    open_dump();
                }
            } else if (key == APP_KEY_STAR && g.dump) {
                g.function_armed = false;
                g.dump_text = !g.dump_text;
                dump_seek(g.dump_addr - g.dump_start);
            } else if (key <= APP_KEY_9) {
                g.function_armed = false;
                if (g.dump)
                    dump_tenths(key);
                else
                    jump_to_entry(section_entries[key]);
            } else if (key != APP_KEY_PTT) {
                g.function_armed = false;
                A->play_tone(500u, 60u);
            }
            previous = key;
            repeat_ms = direction != 0 && !g.function_armed
                ? NAV_REPEAT_DELAY_MS : 0u;
        } else {
            const int8_t direction = (key == APP_KEY_DOWN) - (key == APP_KEY_UP);
            if (direction != 0) {
                if (repeat_ms > INPUT_TICK_MS) {
                    repeat_ms -= INPUT_TICK_MS;
                } else {
                    A->backlight_on();
                    step(direction);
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
            if (g.dirty) {
                if (g.dump)
                    draw_dump();
                else
                    draw();
                g.dirty = false;
            }
        }

        A->delay_ms(INPUT_TICK_MS);
        A->backlight_update();
    }
}
