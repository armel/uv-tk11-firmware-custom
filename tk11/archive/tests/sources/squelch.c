#include <stdio.h>
#include <string.h>
#include "driver/bk4819.h"
#include "driver/factory.h"
#include "driver/py25q16.h"
#include "frequencies.h"
#include "misc.h"
#include "radio.h"
#include "settings.h"
EEPROM_Config_t gEeprom; 
static uint8_t area[0x11000]; static int generic;
bool PY25Q16_ReadFactory(uint32_t a, void *p, uint32_t n) { if (a < 0x90000 || a + n > 0xA1000) return false; memcpy(p, area + (a - 0x90000), n); return true; }
/* generic squelch marker: any read of the logical calibration */
void PY25Q16_ReadBuffer(uint32_t a, void *p, uint32_t n) { if (a >= 0x10000 && a < 0x100C0) generic++; memset(p, 42, n); }
#include "radio_squelch.inc"     // taken from App/radio.c by test_squelch.py
uint8_t gSetting_set_pwr, gSetting_F_LOCK; bool gSetting_350EN;
int main(int c, char **v) {
    FILE *f = fopen(v[1], "rb"); if (fread(area, 1, sizeof area, f) != sizeof area) return 2;
    FACTORY_Init(); unsigned freq, level;
    while (scanf("%u %u", &freq, &level) == 2) {
        VFO_Info_t i; memset(&i, 0, sizeof i); i.pRX = &i.freq_config_RX; i.pTX = &i.freq_config_TX; i.freq_config_RX.Frequency = freq; i.freq_config_TX.Frequency = 14550000; i.OUTPUT_POWER = 1;
        gEeprom.SQUELCH_LEVEL = level; generic = 0; RADIO_ConfigureSquelchAndOutputPower(&i);
        printf("%d %d %d %d %d %d %d\n", generic, i.SquelchOpenRSSIThresh, i.SquelchCloseRSSIThresh, i.SquelchOpenNoiseThresh, i.SquelchCloseNoiseThresh, i.SquelchOpenGlitchThresh, i.SquelchCloseGlitchThresh);
    } }
