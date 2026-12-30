#include "aprs_edit.h"

/* The resident formatter (API level 3). One local stub keeps every call a
 * plain bl: the service lies past the ldr immediate range of the table. */
#define put_u8(out, value) aprs_puti((out), (value))

/* "3/7" */
static char *put_ratio(char *out, uint8_t value, uint8_t total)
{
    out = put_u8(out, value); *out++ = '/';
    return put_u8(out, total);
}

/* While a multi-tap character is pending the cursor stays on it. */
static uint8_t text_cursor(void)
{
    return g.pending ? g.pending_pos : g.cursor;
}

/* A string centred in the right pane. */
static void pane(const char *s, uint8_t line, bool bold)
{
    (bold ? g.A->print_bold : g.A->print_normal)(s, PANE_X, 127u, line);
}

static void hint(const char *s, uint8_t y)
{
    g.A->print_tiny(s, PANE_X, y, false, true);
}

/* "06/48" capsule at the bottom of the pane: always 5 tiny characters. */
static void draw_ratio(uint8_t value, uint8_t total, uint8_t x)
{
    char text[6], *out = text;
    if (value < 10u) *out++ = '0';
    *put_ratio(out, value, total) = '\0';
    g.A->print_inverse(text, x, 6u, false, true, (uint8_t)(x + 20u));
}

static void draw_symbol(uint8_t symbol, uint8_t x, uint8_t overlay)
{
    (void)x;
    aprs_draw_symbol(symbol, (uint8_t)(overlay | APRS_SYMBOL_EDIT_FLAG));
}

static void draw_menu(const char *assets)
{
    char count[6];
    const char *menu = assets + T_MENU;
    const uint8_t previous = g.item ? (uint8_t)(g.item - 1u) : MENU_COUNT - 1u;
    const uint8_t next = g.item + 1u < MENU_COUNT ? (uint8_t)(g.item + 1u) : 0u;
    g.A->print_normal(menu + previous * T_MENU_STRIDE, 0u, 0u, 1u);
    g.A->print_string(menu + g.item * T_MENU_STRIDE, 0u, 0u, 2u, 8u);
    g.A->print_normal(menu + next * T_MENU_STRIDE, 0u, 0u, 4u);
    *put_ratio(count, (uint8_t)(g.item + 1u), MENU_COUNT) = '\0';
    g.A->print_normal(count, 6u, 0u, 6u);
    g.A->draw_line(g.A->fb, INDEX_SEP_X, 0, INDEX_SEP_X, 55, true);
    for (uint8_t x = 0u; x < INDEX_SEP_X; x += 2u) g.A->fb[5][x] = 0x40u;
}

/* The path name, in bold while it is being edited (as the SSID and symbol). */
static void draw_path(const char *assets, uint8_t path, bool bold)
{
    /* Every preset owns two independent eight-byte rows. Drawing the blank
     * second row too keeps this smaller than branching for both WIDE pairs. */
    const char *value = assets + T_PATHS + path * T_PATHS_STRIDE;
    pane(value, 2u, bold);
    pane(value + 8u, 3u, bold);
}

/* The comment in rows of the normal font. */
static void draw_text(void)
{
    char row[EDIT_CHARS + 1u];
    for (uint8_t line = 0u; line < EDIT_ROWS; line++) {
        const uint8_t start = (uint8_t)(line * EDIT_CHARS);
        uint8_t n = 0u;
        while (n < EDIT_CHARS && start + n < g.len) { row[n] = g.text[start + n]; n++; }
        row[n] = '\0';
        g.A->print_normal(row, PANE_X, 0u, line);
    }
}

/* The cursor at x, once its row is drawn: the character there again, in bold;
 * an insertion mark on a space or past the end (NUL). */
static void draw_cursor(char c, uint8_t x, uint8_t line)
{
    if (c > ' ') {
        const char one[2] = { c, '\0' };
        g.A->print_bold(one, x, 0u, line);
        return;
    }
    const int16_t y = (int16_t)(line * 8u + 7u);
    g.A->draw_line(g.A->fb, x, y, (int16_t)(x + 5), y, true);
}

/* A row of len characters and their NUL, centred on line 2 of the pane, with
 * the cursor on one of them or at len; NO_CURSOR shows none. */
static void draw_row(const char *row, uint8_t len, uint8_t cursor)
{
    const uint8_t start = (uint8_t)(PANE_X + (PANE_W - len * 7u) / 2u);
    g.A->print_normal(row, start, 0u, 2u);
    if (cursor <= len) draw_cursor(row[cursor], (uint8_t)(start + cursor * 7u), 2u);
}

static void draw_coord(uint8_t first, uint8_t count, char hemisphere, bool edit)
{
    char row[12]; char *out = row; uint8_t bold = NO_CURSOR;
    const uint8_t *digits = g.profile + APRS_PROFILE_POS + first;
    for (uint8_t i = 0u; i < count; i++) {
        if (i == count - 4u) *out++ = ' ';
        if (i == count - 2u) *out++ = '.';
        if (edit && i == g.cursor) bold = (uint8_t)(out - row);
        *out++ = (char)('0' + digits[i]);
    }
    *out++ = ' '; *out++ = hemisphere; *out = '\0';
    draw_row(row, (uint8_t)(out - row), bold);
}

static void draw_comment(bool edit)
{
    draw_text();
    if (!edit) return;
    const uint8_t cursor = text_cursor();
    uint8_t line = 0u, col = cursor;
    while (col >= EDIT_CHARS) { col -= EDIT_CHARS; line++; }
    draw_cursor(cursor < g.len ? g.text[cursor] : '\0', (uint8_t)(PANE_X + col * 7u), line);
    draw_ratio(g.len, COMMENT_LIMIT, RATIO_LEFT_X);   /* level with the mode capsule */
}

/* The selected field in the right pane: the index shows it as stored, the
 * editor adds its cursor and hints. */
static void draw_field(const char *assets)
{
    char value[12]; char *out = value;
    const uint8_t *p = g.profile;
    const bool edit = g.screen != SCREEN_INDEX;
    draw_menu(assets);
    if (g.item == ITEM_CALL) {
        if (!g.len) pane(assets + T_NOCALL, 2u, false);
        else {
            memcpy(value, g.text, g.len); value[g.len] = '\0';
            draw_row(value, g.len, edit ? text_cursor() : NO_CURSOR);
        }
    } else if (g.item == ITEM_LAT) {
        draw_coord(0u, LAT_DIGITS, (p[APRS_PROFILE_HEMI] & 1u) ? 'S' : 'N', edit);
    } else if (g.item == ITEM_LON) {
        draw_coord(LAT_DIGITS, APRS_POS_DIGITS - LAT_DIGITS,
                   (p[APRS_PROFILE_HEMI] & 2u) ? 'W' : 'E', edit);
    } else if (g.item == ITEM_PATH) {
        draw_path(assets, (uint8_t)(p[APRS_PROFILE_ROUTE] >> 4), edit);
    } else if (g.item == ITEM_COMMENT) {
        draw_comment(edit);
    } else {
        uint8_t line = 2u;
        if (g.item == ITEM_SSID) out = put_u8(out, (uint8_t)(p[APRS_PROFILE_ROUTE] & 15u));
        else {
            /* table/code pair on line 1, the icon on lines 2-4 (stored 4 px
             * down in its pages by gen_assets.py: y = 20-39); the editor
             * adds the position in the table as a capsule on line 6 */
            const uint8_t symbol = p[APRS_PROFILE_SYMBOL];
            const uint8_t overlay = (uint8_t)(p[APRS_PROFILE_HEMI] >> APRS_OVERLAY_SHIFT);
            if (edit) draw_ratio((uint8_t)(symbol + 1u), SYM_COUNT, RATIO_RIGHT_X);
            g.A->asset_read((uint16_t)(SYM_CODES + symbol * 2u), out, 2u);
            out += 2u;
            g.cycle = out[-2] == '\\';
            uint8_t rendered_overlay = 0u;
            if (g.cycle && overlay) {
                out[-2] = APRS_OVERLAY_CHAR(overlay);
                rendered_overlay = (uint8_t)out[-2];
            }
            draw_symbol(symbol, PANE_SYM_X, rendered_overlay);
            line = 1u;
        }
        *out = '\0';
        pane(value, line, edit);
    }
    if (!edit) return;
    if (g.bad) hint(assets + T_INVALID, 48u);
    if (g.item == ITEM_CALL || g.item == ITEM_COMMENT) /* ABC / abc / 123 */
        g.A->print_inverse(assets + T_MODE_UP + g.mode * 4u, MODE_CAPS_X, 6u, false, true,
                           MODE_CAPS_X + 12u);
}

static void draw(void)
{
    char assets[UI_SIZE] __attribute__((aligned(4)));
    const app_api_t *A = g.A;
    aprs_page_begin(assets, EDIT_UI, UI_SIZE, (uint8_t)(2u + T_TITLE_CHARS * 4u));
    if (g.missing) {
        A->print_bold(assets + T_MISSING1, 0u, 127u, 2u);     /* full width: no menu here */
        A->print_normal(assets + T_MISSING2, 0u, 127u, 3u);
    }
    else {
        draw_field(assets);
    }
    A->blit_status(); A->blit_full();
}

static bool edit_render(void)
{
    g.dirty=false;
    draw();
    return true;
}

const aprs_leaf_ops_t aprs_edit_render_ops APRS_LEAF_OPS = {
    .enter=NULL,.step=NULL,.leave=NULL,.service=edit_render
};
