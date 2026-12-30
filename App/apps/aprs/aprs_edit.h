/* State and layout shared by the input and rendering pages of the APRS editor. */
#ifndef APRS_EDIT_H
#define APRS_EDIT_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "aprs_app.h"
#include "aprs_assets.h"
#define T_TITLE               EDIT_T_TITLE
#define T_MODE_UP             EDIT_T_MODE_UP
#define T_MODE_LO             EDIT_T_MODE_LO
#define T_MODE_NUM            EDIT_T_MODE_NUM
#define T_NOCALL              EDIT_T_NOCALL
#define T_INVALID             EDIT_T_INVALID
#define T_MISSING1            EDIT_T_MISSING1
#define T_MISSING2            EDIT_T_MISSING2
#define T_MENU                EDIT_T_MENU
#define T_PATHS               EDIT_T_PATHS
#define T_MENU_STRIDE         EDIT_T_MENU_STRIDE
#define T_PATHS_STRIDE        EDIT_T_PATHS_STRIDE
#define KEYMAP                EDIT_KEYMAP
#define KEYMAP_STRIDE         EDIT_KEYMAP_STRIDE
#define UI_SIZE               EDIT_UI_LEN
#define T_TITLE_CHARS         9u

#define HOLD_TICKS    40u
#define COMMIT_TICKS  80u
#define LOOP_MS       10u
#define EDIT_CHARS    11u    /* comment: normal-font characters per pane row   */
#define EDIT_ROWS     6u     /* rows above the bottom capsules: no scrolling   */
#define PATH_MAX      APRS_PATH_MAX
#define LAT_DIGITS    6u
#define INDEX_SEP_X   48u
#define PANE_X        50u
#define PANE_W        (128u - PANE_X)
#define PANE_SYM_X    79u
#define NO_CURSOR     0xFFu
#define MODE_CAPS_X   115u   /* input mode capsule: 3 tiny characters, bottom right */
#define RATIO_LEFT_X  54u    /* "xx/yy" capsule, bottom left of the pane */
#define RATIO_RIGHT_X 107u   /* the same, bottom right */
#define SYM_JUMP      5u     /* a number key selects symbol key * SYM_JUMP */

enum { SCREEN_INDEX = 0, SCREEN_EDIT, SCREEN_PRESET };
enum {
    ITEM_CALL = 0, ITEM_SSID, ITEM_LAT, ITEM_LON,
    ITEM_PATH, ITEM_SYMBOL, ITEM_COMMENT, MENU_COUNT
};

_Static_assert(PANE_X + EDIT_CHARS * 7u <= 128u, "comment editor row must fit the pane");
_Static_assert(COMMENT_LIMIT < EDIT_ROWS * EDIT_CHARS && COMMENT_LIMIT <= APRS_COMMENT_MAX,
               "a full comment and its insertion cursor must fit above the capsules");
_Static_assert(PANE_SYM_X + SYM_W <= 128u, "APRS symbol must fit on screen");
_Static_assert(T_MODE_LO == T_MODE_UP + 4u && T_MODE_NUM == T_MODE_UP + 8u,
               "input mode names are indexed by mode * 4");
_Static_assert(9u * SYM_JUMP < SYM_COUNT, "symbol jump must stay in the table");

#define EDIT_STATE_ALIAS __attribute__((may_alias))
typedef struct EDIT_STATE_ALIAS {
    const app_api_t *A;
    uint8_t *profile, *backup;   /* live block, snapshot taken when a field opens */
    char *text;                  /* MyCall's buffer, or the profile's comment */
    uint8_t len, cursor;
    uint8_t mode, screen, item;
    uint8_t pending_key, pending_pos, cycle, held_key;
    uint16_t pending_ticks, held_ticks;
    bool pending, long_fired, dirty, running, missing, bad, return_to_tx;
} edit_state_t;
_Static_assert(sizeof(edit_state_t) <= APRS_LEAF_STATE_MAX,
               "APRS Edit state exceeds the shared leaf slot");
#define g APRS_LEAF_STATE(edit_state_t)
#define CALL_BUF (aprs.w->page.edit.call)   /* seen by both edit leaves */
#undef EDIT_STATE_ALIAS

#endif
