/* The real App/driver/bk4829.c, with its bus replaced: each write to REG_33 is printed.
 * The factory data of a dump is in the file given; commands on the standard input, see
 * test_front_end.py and test_transmit.py. */
#include <stdio.h>
#include <string.h>
#include "bk4829_bus.inc"

EEPROM_Config_t gEeprom;
int SpiFlashRead(uint32_t at, uint8_t *to, uint32_t n) { memset(to, 0xFF, n); return 0; }
void SYSTEM_DelayMs(uint32_t ms) {}
void SYSTICK_DelayUs(uint32_t us) {}
#ifndef ENABLE_RX_ONLY
static uint8_t area[0x11000];
bool PY25Q16_ReadFactory(uint32_t a, void *p, uint32_t n) { if (a < 0x90000 || a + n > 0xA1000) return false; memcpy(p, area + (a - 0x90000), n); return true; }
#endif

int main(int count, char **files) {
    char name[20]; unsigned a, b; uint32_t found;
#ifndef ENABLE_RX_ONLY
    fread(area, 1, sizeof area, fopen(files[1], "rb")); FACTORY_Init();
#endif
    while (scanf("%19s %u %u", name, &a, &b) == 3) {
        printf("%s %u %u:", name, a, b);
        if (!strcmp(name, "init")) BK4819_Init();
        else if (!strcmp(name, "tune")) BK4819_SetFrequency(a);
        else if (!strcmp(name, "path")) BK4819_PickRXFilterPathBasedOnFrequency(a);
        else if (!strcmp(name, "pin")) BK4819_ToggleGpioOut(a, b);
        else if (!strcmp(name, "write")) BK4819_WriteRegister(a, b);
        else if (!strcmp(name, "sleep")) BK4819_Sleep();
        else if (!strcmp(name, "on")) BK4819_RX_TurnOn();
        else if (!strcmp(name, "scan")) BK4819_SetFrequencyScan(a);
        else if (!strcmp(name, "poll")) while (a--) BK4819_GetFrequencyScanResult(&found);
#ifndef ENABLE_RX_ONLY
        else if (!strcmp(name, "grant")) BK4819_GrantTransmit(a);
        else if (!strcmp(name, "power")) BK4819_SetupPowerAmplifierWithGain(a, b);
#endif
        printf(" = %04X %04X\n", chips[0], chips[1]);
    }
    return 0;
}
