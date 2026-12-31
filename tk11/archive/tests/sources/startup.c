/* What this firmware makes of a flash when it starts: the real settings.c, radio.c, misc.c and
 * fm.c load it, then the values they hold are printed, one "name=value" per line.
 *
 *   startup IMAGE [AFTER]
 *     IMAGE   content of the flash, 2 MB (only read)
 *     AFTER   file that receives the flash after the start */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app/fm.h"
#include "driver/ap8048.h"
#include "driver/py25q16.h"
#include "misc.h"
#include "radio.h"
#include "settings.h"
extern int8_t dBmCorrTable[7];
static uint8_t flash[0x200000]; static unsigned writes, erases;
const char Version[] = "F4HWN v8.0.0";
FakeSCB fakeScb;
volatile uint32_t fake_gpio;
void BACKLIGHT_FlashBegin(bool programPage) { (void)programPage; } void BACKLIGHT_FlashEnd(void) {}
void SpiFlashInfoInit(void) {}
int32_t SpiFlashGetInfo(SPI_FLASH_INFO *i) { i->Capacity = sizeof flash; return 0; }
int32_t SpiFlashRead(uint32_t a, uint8_t *p, uint32_t n) { memcpy(p, flash + a, n); return 0; }
int32_t SpiFlashWrite(uint32_t a, uint8_t *p, uint32_t n) { writes++; for (uint32_t i = 0; i < n; i++) flash[a + i] &= p[i]; return 0; }
int32_t SpiFlashErase(uint32_t a, uint32_t n) { erases++; memset(flash + a, 0xFF, n); return 0; }
int32_t SpiFlashIOCtl(uint32_t c, ...) { return 0; }

#define SHOW(name) printf(#name "=%ld\n", (long)(name))
#define EEPROM(name) printf(#name "=%ld\n", (long)(gEeprom.name))

static void vfo(const char *name, const VFO_Info_t *v) {
    printf("%s=%u %u %d %d %d %d %d %d %d %d %d %d %d %d %d %d\n", name, (unsigned)v->pRX->Frequency, (unsigned)v->TX_OFFSET_FREQUENCY,
           v->TX_OFFSET_FREQUENCY_DIRECTION, v->Modulation, v->CHANNEL_BANDWIDTH, v->STEP_SETTING, v->OUTPUT_POWER, v->TX_LOCK,
           v->BUSY_CHANNEL_LOCK, v->FrequencyReverse, v->DTMF_PTT_ID_TX_MODE, v->freq_config_RX.CodeType, v->freq_config_RX.Code,
           v->freq_config_TX.CodeType, v->freq_config_TX.Code, v->Compander);
}

int main(int argc, char **argv) {
    FILE *f = fopen(argv[1], "rb"); if (!f || fread(flash, 1, sizeof flash, f) != sizeof flash) return 2; fclose(f);
    PY25Q16_Init(); SETTINGS_InitEEPROM();
    SHOW(gSetting_set_audio_fm); SHOW(gSetting_set_audio_am); EEPROM(SQUELCH_LEVEL); EEPROM(TX_TIMEOUT_TIMER); EEPROM(KEY_LOCK);
    EEPROM(SET_NAV); EEPROM(MENU_LOCK); EEPROM(SET_KEY); EEPROM(MIC_SENSITIVITY); EEPROM(BACKLIGHT_MAX); EEPROM(BACKLIGHT_MIN);
    EEPROM(CHANNEL_DISPLAY_MODE); EEPROM(CROSS_BAND_RX_TX); EEPROM(BATTERY_SAVE); EEPROM(DUAL_WATCH); EEPROM(BACKLIGHT_TIME);
    EEPROM(TAIL_TONE_ELIMINATION); SHOW(gSetting_set_nfm); EEPROM(ScreenChannel[0]); EEPROM(MrChannel[0]); EEPROM(FreqChannel[0]);
    EEPROM(ScreenChannel[1]); EEPROM(MrChannel[1]); EEPROM(FreqChannel[1]); EEPROM(FM_Band); EEPROM(BEEP_CONTROL);
    EEPROM(KEY_M_LONG_PRESS_ACTION); EEPROM(KEY_1_SHORT_PRESS_ACTION); EEPROM(KEY_1_LONG_PRESS_ACTION);
    EEPROM(KEY_2_SHORT_PRESS_ACTION); EEPROM(KEY_2_LONG_PRESS_ACTION); EEPROM(SCAN_RESUME_MODE); EEPROM(AUTO_KEYPAD_LOCK);
    EEPROM(POWER_ON_DISPLAY_MODE); SHOW(gSetting_set_rxg); EEPROM(ROGER); EEPROM(REPEATER_TAIL_TONE_ELIMINATION); EEPROM(TX_VFO);
    EEPROM(BATTERY_TYPE); EEPROM(DTMF_SIDE_TONE); EEPROM(DTMF_PRELOAD_TIME); EEPROM(DTMF_FIRST_CODE_PERSIST_TIME);
    EEPROM(DTMF_HASH_CODE_PERSIST_TIME); EEPROM(DTMF_CODE_PERSIST_TIME); EEPROM(DTMF_CODE_INTERVAL_TIME); EEPROM(SCAN_LIST_DEFAULT);
    EEPROM(SCAN_LIST_ENABLED); EEPROM(SCANLIST_PRIORITY_CH[0]); EEPROM(SCANLIST_PRIORITY_CH[1]); EEPROM(CHAN_1_CALL);
    EEPROM(SCAN_LIST_MIX_MASK); SHOW(gSetting_F_LOCK); SHOW(gSetting_350EN); SHOW(gSetting_live_DTMF_decoder);
    SHOW(gSetting_battery_text); SHOW(gSetting_mic_bar); SHOW(gSetting_backlight_on_tx_rx); SHOW(gSetting_set_pwr);
    SHOW(gSetting_set_ptt); SHOW(gSetting_set_scn); SHOW(gSetting_set_sav); SHOW(gSetting_set_tot); SHOW(gSetting_set_eot);
    SHOW(gSetting_set_inv); SHOW(gSetting_set_lck); SHOW(gSetting_set_met); SHOW(gSetting_set_gui); SHOW(gSetting_set_ctr);
    SHOW(gSetting_set_tmr); SHOW(gSetting_set_off);
#ifdef ENABLE_VOX
    EEPROM(VOX_SWITCH); EEPROM(VOX_LEVEL);
#endif
#ifdef ENABLE_FEAT_F4HWN_SET_FNT
    SHOW(gSetting_set_fnt);
#endif
#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG
    printf("RfLog=%d\n", SETTINGS_FetchRfLog());
#endif
    for (int i = 0; i < 7; i++) printf("dBmCorrTable[%d]=%d\n", i, dBmCorrTable[i]);
    for (int i = 0; i < 48; i++) printf("gFM_Channels[%d]=%u\n", i, gFM_Channels[i]);
    for (int i = 0; i < 24; i++) printf("gListName[%d]=%.3s\n", i, (const char *)gListName[i]);
    printf("DTMF_UP_CODE=%s\nDTMF_DOWN_CODE=%s\n", gEeprom.DTMF_UP_CODE, gEeprom.DTMF_DOWN_CODE);
    char text[17] = ""; SETTINGS_FetchMyCall(text); printf("MyCall=%s\n", text);
    const uint8_t aprs = SETTINGS_FetchAprsOptions();
    printf("AprsRx=%d\nAprsAk=%d\nAprsBn=%d\n", (aprs & APRS_OPT_LISTEN) != 0, (aprs & APRS_OPT_ACK) != 0, (aprs & APRS_OPT_BEACON) != 0);
    for (int i = 0; i < 2; i++) { memset(text, 0, sizeof text); PY25Q16_ReadBuffer(SETTINGS_BOOT_MESSAGE_LINE1_ADDR + 16 * i, text, 16); printf("Logo[%d]=%s\n", i, text); }

    const uint16_t screen[2] = {gEeprom.ScreenChannel[0], gEeprom.ScreenChannel[1]}; char name[20];
    for (int b = 0; b < 7; b++) for (int v = 0; v < 2; v++) {
        gEeprom.ScreenChannel[v] = FREQ_CHANNEL_FIRST + b; RADIO_ConfigureChannel(v, VFO_CONFIGURE_RELOAD);
        sprintf(name, "F%d%c", b + 1, 'A' + v); vfo(name, &gEeprom.VfoInfo[v]);
    }
    for (int c = 0; c < MR_CHANNELS_MAX; c++) {
        if (!RADIO_CheckValidChannel(c, false, 0)) continue;
        gEeprom.ScreenChannel[0] = c; RADIO_ConfigureChannel(0, VFO_CONFIGURE_RELOAD);
        if (gEeprom.ScreenChannel[0] != c) printf("M%d=replaced\n", c + 1);
        sprintf(name, "M%d", c + 1); vfo(name, &gEeprom.VfoInfo[0]);
        SETTINGS_FetchChannelName(text, c); const ChannelAttributes_t *a = MR_GetChannelAttributes(c);
        printf("M%d.name=%s\nM%d.band=%d\nM%d.scanlist=%d\n", c + 1, text, c + 1, a->band, c + 1, a->scanlist);
    }
    gEeprom.ScreenChannel[0] = screen[0]; gEeprom.ScreenChannel[1] = screen[1];
    fprintf(stderr, "startup: writes=%u erases=%u\n", writes, erases);
    if (argc > 2) { f = fopen(argv[2], "wb"); fwrite(flash, 1, sizeof flash, f); fclose(f); }
    return 0;
}
