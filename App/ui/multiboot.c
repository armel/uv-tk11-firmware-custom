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

#include <string.h>

#include "driver/backlight.h"
#include "driver/gpio.h"
#include "driver/keyboard.h"
#include "driver/mb_flash.h"
#ifdef ENABLE_FEAT_F4HWN_MULTIBOOT_HOT_CFG
#include "driver/py25q16.h"
#endif
#include "driver/st7565.h"
#include "driver/system.h"
#include "ui/helper.h"
#include "ui/multiboot.h"
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
#include "k5viewer.h"
#endif

static uint8_t gRunningSlot = 0xFFu;
static uint8_t gActiveBank  = 0u;

#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
static void mb_k5viewer_service(void)
{
    /* The Multiboot selector is modal and does not return to APP_Update(). */
    K5VIEWER_ParseInput();
    K5VIEWER_Update(false);
}
#endif

static uint8_t mb_remember_boot_state(uint8_t slot, uint8_t bank)
{
    gRunningSlot = slot;
    gActiveBank  = bank;
    return bank;
}

uint8_t MB_GetRunningSlot(void)
{
    return gRunningSlot;
}

uint8_t MB_GetActiveBank(void)
{
    return gActiveBank;
}

#ifdef ENABLE_FEAT_F4HWN_MULTIBOOT_HOT_CFG
void MB_ApplyBankMapping(uint8_t bank)
{
    /* A cached sector belongs to the old physical bank. Drop it before the
     * logical addresses start resolving against the new base. */
    PY25Q16_InvalidateCache();
    PY25Q16_SetBankBase(MB_BankBase(bank));
    gActiveBank = bank;
}
#endif

static const char *mb_error_text(uint8_t err)
{
    switch (err)
    {
        case MB_OK:                return "OK";
        case MB_ERR_MAGIC:         return "empty";
        case MB_ERR_VERSION:       return "new header";
        case MB_ERR_NOT_COMMITTED: return "incomplete";
        case MB_ERR_SIZE:          return "bad size";
        case MB_ERR_CRC:           return "CRC ERROR";
        case MB_ERR_SPI:           return "FLASH ERROR";
        case MB_ERR_SLOT:          return "bad index";
        case MB_ERR_AUTH:          return "auth";
        case MB_ERR_RAM_LOAD:      return "RAM ERROR";
        case MB_ERR_PROTECTED:     return "not free";
        case MB_ERR_MISMATCH:      return "not for TK11";
        default:                   return "error";
    }
}

static void mb_copy_label(char *dst, uint8_t cap, const char *src, uint8_t src_cap)
{
    uint8_t n = 0;
    while (n + 1u < cap && n < src_cap && src[n])
    {
        dst[n] = src[n];
        n++;
    }
    dst[n] = 0;
}

static uint8_t mb_copy_slot_version(char *dst, uint8_t cap, const mb_slot_header_t *header)
{
    uint8_t n = 0;

    dst[0] = 0;
    for (uint8_t i = 0; i + 1u < MB_VERSION_LEN && header->fw_version[i]; i++)
    {
        if (header->fw_version[i] == 'v' &&
            header->fw_version[i + 1u] >= '0' &&
            header->fw_version[i + 1u] <= '9')
        {
            if (n + 1u < cap)
                dst[n++] = 'v';
            i++;
            while (n + 1u < cap && i < MB_VERSION_LEN)
            {
                const char c = header->fw_version[i];
                if ((c < '0' || c > '9') && c != '.')
                    break;
                dst[n++] = c;
                i++;
            }
            break;
        }
    }

    dst[n] = 0;
    return n;
}

/* "F4HWN MULTIBOOT" banner in the top status bar, shown on every screen - the
 * same way the firmware puts mode labels there (inverse 3x5 capsule). */
static void mb_status_bar(void)
{
    UI_StatusClear();
    GUI_DisplaySmallestInverse("F4HWN MULTIBOOT", 34, 0, true, true, 94);

    /* Thin line dressing up the otherwise blank row between the status bar and
     * the first content row. Drawn on gFrameBuffer[0] (line 0), which every
     * multiboot screen leaves blank, so it shows on all of them. Bit 3 (~mid of
     * the row) stays clear of the selected-slot capsule's top edge (bit 7). */
    for (uint8_t x = 2u; x < LCD_WIDTH - 2u; x++)
        gFrameBuffer[0][x] |= 0x08u;
}

/* Fixed selection capsule around the firmware name.  The slot index stays in
 * the normal font while the version is plain 3x5 metadata. */
#define MB_NAME_BOX_START 12u
#define MB_NAME_BOX_END   96u
#define MB_NAME_TEXT_X    14u

static void mb_invert_name(uint8_t line)
{
    gFrameBuffer[line][MB_NAME_BOX_START] ^= 0x7Fu;
    for (uint8_t x = MB_NAME_BOX_START + 1u; x < MB_NAME_BOX_END; x++)
    {
        gFrameBuffer[line][x] ^= 0xFFu;
        gFrameBuffer[line - 1u][x] ^= 0x80u;
    }
    gFrameBuffer[line][MB_NAME_BOX_END] ^= 0x7Fu;
}

static void mb_show_message(const char *line1, const char *line2, const char *line3)
{
    UI_DisplayClear();
    mb_status_bar();
    if (line1) UI_PrintStringSmallNormal(line1, 2, 126, 2);
    if (line2) UI_PrintStringSmallNormal(line2, 2, 126, 4);
    if (line3) UI_PrintStringSmallNormal(line3, 2, 126, 6);
    ST7565_BlitStatusLine();
    ST7565_BlitFullScreen();
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    mb_k5viewer_service();
#endif
}

static void mb_wait_release(void)
{
    uint8_t stable = 0;
    while (stable < 10u)
    {
        if (!GPIO_IsPttPressed() && KEYBOARD_Poll() == KEY_INVALID)
            stable++;
        else
            stable = 0;
        SYSTEM_DelayMs(10);
    }
}

static KEY_Code_t mb_get_key(void)
{
    for (;;)
    {
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
        mb_k5viewer_service();
#endif
        KEY_Code_t key = KEYBOARD_Poll();
        if (key != KEY_INVALID)
        {
            SYSTEM_DelayMs(30);
            if (KEYBOARD_Poll() == key)
            {
                while (KEYBOARD_Poll() != KEY_INVALID)
                    SYSTEM_DelayMs(10);
                return key;
            }
        }
        SYSTEM_DelayMs(10);
    }
}

/* Shown from the normal settings menu (SetCfg), not the boot selector, so it does
 * NOT paint the "F4HWN MULTIBOOT" status banner - just a plain acknowledged message. */
void UI_MultibootShowConfigError(uint8_t err)
{
    char prompt[UI_TEXT_SIZE];

#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    gKeyReading0 = KEY_INVALID;
    gKeyReading1 = KEY_INVALID;
#endif
    UI_DisplayClear();
    UI_StatusClear();
    UI_PrintStringSmallNormal("CFG ERROR", 2, 126, 2);
    UI_PrintStringSmallNormal(mb_error_text(err), 2, 126, 4);
    UI_LoadText(prompt, sizeof(prompt), UI_TEXT_PRESS_ANY_KEY);
    UI_PrintStringSmallNormal(prompt, 2, 126, 6);
    ST7565_BlitStatusLine();
    ST7565_BlitFullScreen();
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    mb_k5viewer_service();
#endif
    /* The MENU press that confirmed SetCfg may still be down; wait for a clean
     * release first so it isn't consumed as the acknowledgement immediately. */
    mb_wait_release();
    (void)mb_get_key();
}

static void mb_scan_slots(mb_slot_header_t headers[MB_SLOT_COUNT], uint8_t status[MB_SLOT_COUNT])
{
    mb_show_message("Scanning slots...", NULL, "Please wait");
    for (uint8_t slot = 0; slot < MB_SLOT_COUNT; slot++)
        status[slot] = MB_ValidateSlot(slot, &headers[slot], NULL);
}

static void mb_render_slots(uint8_t selected,
                            const mb_slot_header_t headers[MB_SLOT_COUNT],
                            const uint8_t status[MB_SLOT_COUNT])
{
    char name[13];
    char version[8]; /* v + up to six version digits/dots in the 3x5 column. */

    UI_DisplayClear();
    mb_status_bar();

    for (uint8_t slot = 0; slot < MB_SLOT_COUNT; slot++)
    {
        const uint8_t fbLine = (uint8_t)(slot + 1u); /* page 1 stays blank */
        char index[2];
        uint8_t version_len = 0;
        uint8_t version_x = 0;

        memset(name, 0, sizeof(name));
        memset(version, 0, sizeof(version));
        /* The auto-backed-up main firmware is labelled 'M' (Main) so it
         * reads apart from the numbered user slots 1 and 2. */
        index[0] = (slot == 0u) ? 'M' : (char)('0' + slot);
        index[1] = '\0';

        if (status[slot] == MB_OK)
        {
            version_len = mb_copy_slot_version(version, sizeof(version), &headers[slot]);
            if (version_len)
                version_x = (uint8_t)(LCD_WIDTH - 2u - version_len * 4u);

            if (headers[slot].name[0])
                mb_copy_label(name, sizeof(name), headers[slot].name, MB_NAME_LEN);
            else if (!version_len)
                mb_copy_label(name, sizeof(name), headers[slot].fw_version, MB_VERSION_LEN);
        }
        else
            mb_copy_label(name, sizeof(name), mb_error_text(status[slot]), 20u);

        UI_PrintStringSmallNormal(index, 2u, 0, fbLine);
        UI_PrintStringSmallNormal(name, MB_NAME_TEXT_X, 0, fbLine);
        if (version_len)
            GUI_DisplaySmallest(version, version_x,
                                (uint8_t)(fbLine * 8u + 2u), false, true);

        /* Selected row: fixed rounded inverse capsule around the name only. */
        if (slot == selected)
            mb_invert_name(fbLine);
    }

    UI_DrawMenuKeyHints("SELECT", "QUIT");

    ST7565_BlitStatusLine();
    ST7565_BlitFullScreen();
}

static void mb_draw_progress_outline(void)
{
    /* Same rounded outline and hatch pattern as the scan progress gauge. */
    gFrameBuffer[6][3] = 0x0Cu;
    gFrameBuffer[6][4] = 0x12u;
    gFrameBuffer[6][123] = 0x12u;
    gFrameBuffer[6][124] = 0x0Cu;
    for (uint8_t x = 5; x < 123u; x++)
        gFrameBuffer[6][x] = 0x21u;
}

/* Full progress frame used while restoring a firmware slot. */
__attribute__((noinline)) static void mb_prepare_progress_screen(const char *title,
                                                                  const char *detail)
{
    UI_DisplayClear();
    mb_status_bar();
    UI_PrintStringSmallNormal(title, 2, 126, 1);
    UI_PrintStringSmallNormal("DO NOT POWER OFF", 2, 126, 3);
    UI_PrintStringSmallNormal(detail, 2, 126, 5);
    /* Empty gauge that the RAM copier fills as it reflashes. */
    mb_draw_progress_outline();
    ST7565_BlitStatusLine();
    ST7565_BlitFullScreen();
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    mb_k5viewer_service();
#endif
}

static void mb_prepare_progress(uint8_t slot)
{
    char slot_title[] = "Restore slot 0";
    slot_title[13] = (char)('0' + slot);
    const char *title = (slot == 0u) ? "Restore Main" : slot_title;

    mb_prepare_progress_screen(title, "Writing / Verify");

    /* The light is dimmed by an interrupt, and there are none during the copy: full
     * brightness is the only one that lasts. */
    BACKLIGHT_SetBrightness(10);
    BACKLIGHT_UpdateTickless();
}

/* Discreet "Main backup" screen shown once, at the first boot after a normal
 * Flash-Firmware install, while the running firmware is copied into slot M. */
static void mb_backup_prepare(void)
{
    UI_DisplayClear();
    UI_StatusClear();
    UI_PrintStringSmallNormal("Init Main", 2, 126, 1);
    UI_PrintStringSmallNormal("DO NOT POWER OFF", 2, 126, 3);
    mb_draw_progress_outline();
    ST7565_BlitStatusLine();
    ST7565_BlitFullScreen();
}

static void mb_backup_progress(uint32_t done, uint32_t total)
{
    if (done == 0)
    {
        mb_backup_prepare();
        /* Not BACKLIGHT_TurnOn(): the settings are not loaded yet, it would leave the
         * screen dark, and consume the start-up sound. Full brightness, or the screen
         * flickers: nothing dims the light while the flash is erased or written. */
        BACKLIGHT_SetBrightness(10);
        BACKLIGHT_UpdateTickless();
        return;
    }

    uint32_t cols = total ? (done * 118u / total) : 118u;
    if (cols > 118u)
        cols = 118u;
    for (uint32_t i = 0; i < cols; i++)
        gFrameBuffer[6][5u + i] = 0x2Du;
    ST7565_BlitFullScreen();
}

static void mb_confirm_screen(uint8_t slot)
{
    char slot_title[] = "Restore slot 0?";
    slot_title[13] = (char)('0' + slot);
    const char *title = (slot == 0u) ? "Restore Main?" : slot_title;

    UI_DisplayClear();
    mb_status_bar();
    UI_PrintStringSmallNormal(title, 2, 126, 3);
    UI_DrawMenuKeyHints("CONFIRM", "BACK");
    ST7565_BlitStatusLine();
    ST7565_BlitFullScreen();
}

void UI_MultibootSelector(void)
{
    mb_slot_header_t headers[MB_SLOT_COUNT];
    uint8_t status[MB_SLOT_COUNT];
    uint8_t selected = 0;
    char prompt[UI_TEXT_SIZE];

    UI_LoadText(prompt, sizeof(prompt), UI_TEXT_PRESS_ANY_KEY);

#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    /* The selector is entered from a boot key event. Clear that stale key so
     * K5Viewer is allowed to publish the first selector frame immediately. */
    gKeyReading0 = KEY_INVALID;
    gKeyReading1 = KEY_INVALID;
#endif

    /* Clear + blit the LCD BEFORE the backlight comes on, otherwise it reveals
     * the random power-on contents of the display RAM for a moment. */
    mb_show_message("Release keys", NULL, NULL);
    BACKLIGHT_TurnOn();
    mb_wait_release();
    mb_scan_slots(headers, status);

    /* Pre-select the exact firmware slot resolved at boot, independently of the
     * active config bank (SetCfg can point the bank elsewhere), so the cursor
     * lands on "where you are". An unknown or now-invalid slot falls back to the
     * first valid slot below. */
    selected = MB_GetRunningSlot();
    if (selected >= MB_SLOT_COUNT || status[selected] != MB_OK)
    {
        for (uint8_t slot = 0; slot < MB_SLOT_COUNT; slot++)
        {
            if (status[slot] == MB_OK)
            {
                selected = slot;
                break;
            }
        }
    }

    for (;;)
    {
        mb_render_slots(selected, headers, status);
        KEY_Code_t key = mb_get_key();

        if (key == KEY_EXIT)
        {
            /* MENU was latched by BOOT_GetMode(). Do not let that stale boot
             * key reach the normal application after leaving the selector. */
            gKeyReading0 = KEY_INVALID;
            gKeyReading1 = KEY_INVALID;
            gDebounceCounter = 0;
            return;
        }
        if (key == KEY_UP)
        {
            selected = (uint8_t)((selected + MB_SLOT_COUNT - 1u) % MB_SLOT_COUNT);
            continue;
        }
        if (key == KEY_DOWN)
        {
            selected = (uint8_t)((selected + 1u) % MB_SLOT_COUNT);
            continue;
        }
        if (key != KEY_MENU)
            continue;

        if (status[selected] != MB_OK)
        {
            mb_show_message("SLOT NOT VALID", mb_error_text(status[selected]), prompt);
            (void)mb_get_key();
            continue;
        }

        mb_confirm_screen(selected);
        key = mb_get_key();
        if (key != KEY_MENU)
            continue;

        /* Binds the slot to its own config, then copies it: both or nothing */
        mb_prepare_progress(selected);
        uint8_t err = MB_RestoreSlot(selected, gFrameBuffer[6]);

        /* Only reached on a refusal: the running program and config are unchanged. */
        status[selected] = err;
        mb_show_message("RESTORE REFUSED", mb_error_text(err), prompt);
        (void)mb_get_key();
        mb_scan_slots(headers, status);
    }
}

uint8_t MB_BootResolveState(void)
{
    mb_state_t             state, previous;
    mb_slot_header_t       header;
    const mb_mark_status_t status = MB_ReadActiveState(&state, &previous);
    bool                   known  = false;

    /* Not one byte is written when the state cannot be read: the running slot is unknown,
     * and config M is in use, as without multiboot. */
    if (status == MB_MARK_IO)
        return mb_remember_boot_state(0xFFu, 0);

    if (status == MB_MARK_VALID)
    {
        if (MB_InternalMatchesState(&state))
        {
            if (state.flags & MB_STATE_STARTING)
            {
                // First start of a slot: it is there, whole
                state.flags = 0;
                (void)MB_SetActiveState(&state);
            }
            known = true;
        }
        else if ((state.flags & MB_STATE_STARTING) && MB_InternalMatchesState(&previous))
        {
            /* The power was cut after the slot was recorded, and before the first change to
             * the program: the previous one still runs. */
            state = previous;
            (void)MB_SetActiveState(&state);
            known = true;
        }
    }
    else
    {
        // The state was lost: a slot that holds this very program tells where it comes from
        for (uint8_t slot = 0; slot < MB_SLOT_COUNT && !known; slot++)
        {
            if (!MB_GetSlotState(slot, &state))
                continue;
            state.config_bank = 0;
            known = MB_SetActiveState(&state) == MB_OK;
            // Its config only if the zone of that one is ours too
            if (known && MB_SetActiveBank(slot) == MB_OK)
                state.config_bank = slot;
        }
    }

    /* Another program, or the first start: it was installed over the cable, and becomes
     * slot M, even when a slot happens to hold the same one. */
    if (!known)
    {
        MB_GetInternalState(&state);
        if (MB_SetActiveState(&state) != MB_OK)
            return mb_remember_boot_state(0xFFu, 0);
    }

    // Also after a copy to slot M that was cut
    if (state.firmware_slot == MB_SLOT_BACKUP &&
        (MB_SlotInfo(MB_SLOT_BACKUP, &header) != MB_OK ||
         header.image_size != state.image_size || header.image_crc32 != state.image_crc32))
        // Nothing is shown when the zone of slot M is not ours: there is no backup then
        (void)MB_BackupToSlotM(mb_backup_progress);

    return mb_remember_boot_state(state.firmware_slot, state.config_bank);
}
