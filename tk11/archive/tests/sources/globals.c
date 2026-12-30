#include <stdint.h>
#include <stdbool.h>
#include "misc.h"
#include "settings.h"
#include "app/fm.h"
const char Version[] = "F4HWN v8.0.0";
volatile uint32_t fake_gpio;
void SETTINGS_InitEEPROM(void) {}
const uint8_t fm_radio_countdown_500ms = 6;
bool                  bHasCustomAesKey;
uint32_t              gChallenge[4];
volatile uint8_t      gSerialConfigCountDown_500ms;
        volatile uint8_t  gUART_LockK5Viewer; // lock the K5Viewer stream if Chirp is used
bool                  bIsInLockScreen;
uint8_t               gIsLocked;
uint8_t           gFmRadioCountdown_500ms;
