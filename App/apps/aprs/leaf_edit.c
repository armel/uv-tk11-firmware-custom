#include "aprs_edit.h"

/* v moved one step in direction d within 0..n-1, wrapping at both ends. */
static uint8_t step(uint8_t v, int8_t d, uint8_t n)
{
    if (d > 0) return (uint8_t)(v + 1u < n ? v + 1u : 0u);
    if (d < 0) return (uint8_t)(v ? v - 1u : n - 1u);
    return v;
}

static bool is_text(void)
{
    return g.item == ITEM_CALL || g.item == ITEM_COMMENT;
}

/* Point the text editor at the selected item's characters, MyCall (reread)
 * for the callsign, the profile's comment for every other item, and load
 * their length. */
static void select_text(void)
{
    if (g.item == ITEM_CALL) {
        g.A->my_call(CALL_BUF, APP_MY_CALL_MAX + 1u);
        g.text = CALL_BUF;
        g.len = 0u;
        while (g.text[g.len]) g.len++;
    } else {
        g.text = (char *)g.profile + APRS_PROFILE_COMMENT;
        g.len = g.profile[APRS_PROFILE_COMMENT_LEN];
    }
}

static bool position_ok(void)
{
    const uint8_t *d = g.profile + APRS_PROFILE_POS;
    for (uint8_t i = 0u; i < APRS_POS_DIGITS; i++) if (d[i] > 9u) return false;
    const uint8_t lat = (uint8_t)(d[0] * 10u + d[1]);
    const uint8_t lat_min = (uint8_t)(d[2] * 10u + d[3]);
    const uint16_t lon = (uint16_t)(d[6] * 100u + d[7] * 10u + d[8]);
    const uint8_t lon_min = (uint8_t)(d[9] * 10u + d[10]);
    if (lat > 90u || lat_min > 59u || lon > 180u || lon_min > 59u) return false;
    if (lat == 90u && (lat_min | d[4] | d[5])) return false;
    if (lon == 180u && (lon_min | d[11] | d[12])) return false;
    return true;
}

static void commit_pending(void)
{
    g.pending = false; g.pending_key = APP_KEY_INVALID; g.cycle = 0u; g.pending_ticks = 0u;
}

/* Both texts keep their length apart, so the editor never writes a
 * terminator. */
static bool insert_char(char c)
{
    if (g.len >= (g.item == ITEM_CALL ? APP_MY_CALL_MAX : COMMENT_LIMIT)) return false;
    for (uint8_t i = g.len; i > g.cursor; i--) g.text[i] = g.text[i - 1u];
    g.text[g.cursor++] = c; g.len++;
    return true;
}

static void edit_number(uint8_t key, bool long_press)
{
    const bool digit = long_press || g.mode == 2u;
    if (g.item == ITEM_CALL && !digit && key < 2u) return;
    if (digit) {
        commit_pending();
        insert_char((char)('0' + key));
        return;
    }
    char chars[KEYMAP_STRIDE];   /* NUL-padded: every entry is shorter than its stride */
    g.A->asset_read((uint16_t)(KEYMAP + key * KEYMAP_STRIDE), chars, KEYMAP_STRIDE);
    if (g.pending && g.pending_key == key) {
        if (!chars[++g.cycle]) g.cycle = 0u;
    } else {
        commit_pending();
        if (!insert_char(' ')) return;
        g.pending = true; g.pending_key = key; g.pending_pos = (uint8_t)(g.cursor - 1u);
    }
    char c = chars[g.cycle];
    if (g.item == ITEM_COMMENT && g.mode == 1u && c >= 'A' && c <= 'Z') c += 'a' - 'A';
    g.text[g.pending_pos] = c; g.pending_ticks = 0u;
}

static void erase_before_cursor(void)
{
    commit_pending(); if (!g.cursor) return; g.cursor--;
    for (uint8_t i = g.cursor; i + 1u < g.len; i++) g.text[i] = g.text[i + 1u];
    g.text[--g.len] = ' ';
}

static void open_editor(void)
{
    memcpy(g.backup, g.profile, APRS_PROFILE_LEN);
    g.screen = SCREEN_EDIT; g.bad = false; g.mode = 0u; g.cursor = 0u;
    select_text();
    /* a longer comment written by another tool is cut to what the editor shows */
    if (g.item == ITEM_COMMENT && g.len > COMMENT_LIMIT) {
        g.len = COMMENT_LIMIT;
        memset(g.text + COMMENT_LIMIT, ' ', APRS_COMMENT_MAX - COMMENT_LIMIT);
    }
    if (is_text()) g.cursor = g.len;
}

static void commit_editor(void)
{
    commit_pending();
    g.bad = (g.item == ITEM_LAT || g.item == ITEM_LON) && !position_ok();
    if (g.bad) return;
    if (g.item == ITEM_CALL) g.A->my_call_set(g.text, g.len);
    else if (is_text()) g.profile[APRS_PROFILE_COMMENT_LEN] = g.len;
    g.screen = SCREEN_INDEX;
    select_text();   /* MyCall as stored: my_call_set drops what it refuses */
    /* Each field confirmed is staged: kept across a switch-off, and an EXIT
     * after none saves nothing. */
    g.A->cfg_save((uint8_t *)&aprs.w->store, sizeof aprs.w->store);
}

static void index_key(uint8_t key)
{
    if (key == APP_KEY_MENU) open_editor();
    else if (key == APP_KEY_EXIT) {
        g.running = false;
    } else {
        g.item = step(g.item, g.A->nav_dir(key), MENU_COUNT);
        select_text();
    }
}

static void text_key(uint8_t key)
{
    if (key == APP_KEY_STAR) {
        commit_pending();
        if (g.item == ITEM_CALL) g.mode = g.mode == 2u ? 0u : 2u;
        else if (++g.mode == 3u) g.mode = 0u;
    } else if (key == APP_KEY_F) erase_before_cursor();
    else if (key <= APP_KEY_9) edit_number(key, false);
    else {
        commit_pending();   /* the cursor wraps between both ends of the text */
        g.cursor = step(g.cursor, g.A->nav_dir(key), (uint8_t)(g.len + 1u));
    }
}

static void value_key(uint8_t key)
{
    int8_t d = g.A->nav_dir(key);
    uint8_t *p = g.profile;
    const bool number = key <= APP_KEY_9;
    if (g.item == ITEM_SSID) {
        const uint8_t route = p[APRS_PROFILE_ROUTE];
        const uint8_t ssid = number ? key : (uint8_t)((route + d) & 15u);
        p[APRS_PROFILE_ROUTE] = (uint8_t)((route & 0xF0u) | ssid);
    } else if (g.item == ITEM_PATH) {
        const uint8_t route = p[APRS_PROFILE_ROUTE];
        p[APRS_PROFILE_ROUTE] = (uint8_t)((step((uint8_t)(route >> 4), d, PATH_MAX + 1u) << 4) |
                                          (route & 15u));
    } else if (g.item == ITEM_SYMBOL) {
        if (key == APP_KEY_STAR) {
            if (g.cycle) {
                uint8_t packed = (uint8_t)(p[APRS_PROFILE_HEMI] +
                                            (1u << APRS_OVERLAY_SHIFT));
                if (packed > (APRS_OVERLAY_MAX << APRS_OVERLAY_SHIFT | APRS_HEMI_MASK))
                    packed &= APRS_HEMI_MASK;
                p[APRS_PROFILE_HEMI] = packed;
            }
        } else if (key == APP_KEY_F) {
            p[APRS_PROFILE_HEMI] &= APRS_HEMI_MASK;
        } else {
            p[APRS_PROFILE_SYMBOL] = number ? (uint8_t)(key * SYM_JUMP)
                                            : step(p[APRS_PROFILE_SYMBOL], d, SYM_COUNT);
        }
    } else {
        const bool lat = g.item == ITEM_LAT;
        const uint8_t first = lat ? 0u : LAT_DIGITS;
        if (number) { p[APRS_PROFILE_POS + first + g.cursor] = key; g.bad = false; d = 1; }
        else if (key == APP_KEY_STAR) p[APRS_PROFILE_HEMI] ^= lat ? 1u : 2u;
        g.cursor = step(g.cursor, d, lat ? LAT_DIGITS : APRS_POS_DIGITS - LAT_DIGITS);
    }
}

static void edit_key(uint8_t key)
{
    if (key == APP_KEY_MENU) commit_editor();
    else if (key == APP_KEY_EXIT) {
        commit_pending(); memcpy(g.profile, g.backup, APRS_PROFILE_LEN);
        g.screen = SCREEN_INDEX;
        select_text();   /* drop an unconfirmed callsign */
    } else if (is_text()) text_key(key);
    else value_key(key);
}

static void short_key(uint8_t key)
{
    if (g.missing) { if (key == APP_KEY_EXIT) index_key(key); return; }
    if (g.screen == SCREEN_INDEX) index_key(key);
    else edit_key(key);
    g.dirty = true;
}

static void edit_enter(uint8_t held_key, bool resume)
{
    (void)resume;
    uint32_t magic;
    memset(&g, 0, sizeof g);
    g.A = aprs.A;
    g.profile = aprs.w->store.profile;
    g.backup = aprs.w->page.edit.backup;
    g.held_key = held_key;
    g.pending_key = APP_KEY_INVALID;
    g.running = true;
    g.dirty = true;
    memcpy(&magic, g.profile, sizeof magic);
    g.missing = magic != APRS_PROFILE_MAGIC ||
                g.profile[APRS_PROFILE_COMMENT_LEN] > APRS_COMMENT_MAX ||
                (g.profile[APRS_PROFILE_ROUTE] >> 4) > PATH_MAX ||
                g.profile[APRS_PROFILE_SYMBOL] >= SYM_COUNT ||
                (g.profile[APRS_PROFILE_HEMI] >> APRS_OVERLAY_SHIFT) > APRS_OVERLAY_MAX ||
                !position_ok();
    select_text();
    g.A->backlight_on();
    aprs.nav_locked = false;
}

static uint8_t edit_step(uint8_t key)
{
    const app_api_t *A = g.A;
    if (key == APP_KEY_SAVER || key == APP_KEY_WAKE) {
        g.held_key = APP_KEY_INVALID; g.held_ticks = 0u; g.long_fired = false; g.dirty = true;
    } else if (key == APP_KEY_INVALID) {
        if (g.held_key != APP_KEY_INVALID && !g.long_fired) short_key(g.held_key);
        g.held_key = APP_KEY_INVALID; g.held_ticks = 0u; g.long_fired = false;
    } else if (key != g.held_key) {
        g.held_key = key; g.held_ticks = 0u; g.long_fired = false;
        if (A->nav_dir(key)) { g.long_fired = true; short_key(key); }
    } else if (A->nav_dir(key)) {
        if (++g.held_ticks >= 32u && !(g.held_ticks & 7u)) short_key(key);
    } else if (!g.long_fired && !g.missing && g.screen == SCREEN_EDIT && is_text() &&
               key <= APP_KEY_9 && ++g.held_ticks >= HOLD_TICKS) {
        g.long_fired = true; edit_number(key, true); g.dirty = true;
    }
    if (g.pending && ++g.pending_ticks >= COMMIT_TICKS) { commit_pending(); g.dirty = true; }
    A->battery_sample(); A->backlight_update();
    aprs.nav_locked = g.screen != SCREEN_INDEX;
    if (g.running) return g.dirty ? APRS_ACT_EDIT_REDRAW : APRS_ACT_NONE;
    if (aprs.return_screen == APRS_SCREEN_RX) return APRS_ACT_RX;
    if (aprs.return_screen == APRS_SCREEN_TX) return APRS_ACT_TX;
    if (aprs.return_screen == APRS_SCREEN_MSG) return APRS_ACT_MSG;
    return APRS_ACT_EXIT;
}

static void edit_leave(void)
{
    commit_pending();
    aprs.nav_locked = false;
}

const aprs_leaf_ops_t aprs_edit_ops APRS_LEAF_OPS = {
    .enter = edit_enter, .step = edit_step, .leave = edit_leave, .service = NULL
};
