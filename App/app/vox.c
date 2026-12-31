/* Copyright 2026
 *
 * Licensed under the Apache License, Version 2.0.
 */

#include "app/vox.h"
#include "app/action.h"
#include "app/app.h"
#include "app/aprs.h"
#include "app/chFrScanner.h"
#include "app/dtmf.h"
#ifdef ENABLE_FMRADIO_EMBEDDED
#include "app/fm.h"
#endif
#include "app/scanner.h"
#include "driver/bk4819.h"
#include "driver/keyboard.h"
#include "misc.h"
#include "settings.h"
#include "ui/inputbox.h"
#include "ui/menu.h"
#include "ui/ui.h"

enum {
    ATTACK_TICKS = 50 / 10,
    BLANK_TICKS = 800 / 10,
    LOW_SAMPLES = 8,
    MARGIN_STEP = 15,
};

static bool transmitting, waitQuiet, speech;
static uint8_t attack, sampleCount;
static uint16_t lowest[LOW_SAMPLES], noiseFloor, menuPeak;

static bool VoxCanStart(void)
{
    if (boot_counter_10ms || gRxIdleMode || gCurrentFunction != FUNCTION_FOREGROUND ||
        gScreenToDisplay != DISPLAY_MAIN || gRequestDisplayScreen == DISPLAY_MENU ||
        gCurrentVfo->Modulation != MODULATION_FM || gMonitor || g_SquelchLost ||
        gScanStateDir != SCAN_OFF || gCssBackgroundScan || SCANNER_IsScanning() ||
        gPttIsPressed || SerialConfigInProgress() ||
        gKeyReading1 != KEY_INVALID || gInputBoxIndex || gWasFKeyPressed || gDTMF_InputMode)
        return false;
#ifdef ENABLE_FEAT_F4HWN
    if (gEeprom.KEY_LOCK && (gSetting_set_lck & SET_LCK_PTT))
        return false;
#endif
#ifdef ENABLE_FEAT_F4HWN_ACTION_PICKER
    if (gActionPickerKey)
        return false;
#endif
#ifdef ENABLE_FEAT_F4HWN_APRS
    if (APRS_IsBusy())
        return false;
#endif
#ifdef ENABLE_FEAT_F4HWN_SLEEP
    if (gWakeUp)
        return false;
#endif
#ifdef ENABLE_DTMF_CALLING
    if (gSetting_KILLED)
        return false;
#endif
#ifdef ENABLE_FMRADIO_EMBEDDED
    if (gFmRadioMode)
        return false;
#endif
    return true;
}

// As on the K10 Pro, learn the eight lowest microphone readings while arming.
// A key click or a UI beep should not raise the threshold for the whole call.
static void LearnNoise(uint16_t amplitude)
{
    if (!amplitude)
        return;

    unsigned i = sampleCount;
    if (i < LOW_SAMPLES) {
        ++sampleCount;
    } else {
        --i;
        if (amplitude >= lowest[i])
            return;
    }

    while (i && amplitude < lowest[i - 1]) {
        lowest[i] = lowest[i - 1];
        --i;
    }
    lowest[i] = amplitude;

    if (sampleCount == LOW_SAMPLES) {
        uint32_t sum = 0;
        for (i = 0; i < LOW_SAMPLES; ++i)
            sum += lowest[i];
        noiseFloor = sum / LOW_SAMPLES;
    }
}

static uint16_t Margin(void)
{
    return (gEeprom.VOX_LEVEL + 1u) * MARGIN_STEP;
}

uint16_t VOX_GetTrigger(void)
{
    uint16_t threshold = noiseFloor + Margin();
    return threshold > gEeprom.VOX1_THRESHOLD ? threshold : gEeprom.VOX1_THRESHOLD;
}

static uint16_t ReleaseThreshold(void)
{
    uint16_t threshold = noiseFloor + Margin() / 2u;
    return threshold > gEeprom.VOX0_THRESHOLD ? threshold : gEeprom.VOX0_THRESHOLD;
}

uint16_t VOX_GetMenuPeak(void)
{
    return menuPeak;
}

bool VOX_IsTransmitting(void)
{
    return transmitting;
}

void VOX_OnTxEnd(void)
{
    if (transmitting && speech)
        waitQuiet = true;  // TxTOut must not immediately key the radio again
    transmitting = speech = false;
    attack = sampleCount = 0;
    gVoxResumeCountdown = BLANK_TICKS;
}

void VOX_OnKeyPress(void)
{
    gVoxResumeCountdown = BLANK_TICKS;
    attack = sampleCount = 0;
    if (transmitting && !gPttIsPressed) {
        APP_HandleEndTransmission();
        // Keep the key out of the TX/DTMF path even with a repeater tail delay.
        if (gRTTECountdown_10ms) {
            gRTTECountdown_10ms = 0;
            FUNCTION_Select(FUNCTION_FOREGROUND);
        }
        gUpdateStatus = gUpdateDisplay = true;
    }
}

void VOX_Tick10ms(bool inputBlocked)
{
    static uint16_t peak;
    if (!gEeprom.VOX_SWITCH) {
        waitQuiet = false;
        noiseFloor = menuPeak = peak = 0;
        attack = sampleCount = 0;
        return;
    }

    if (transmitting && gPttIsPressed) {
        transmitting = speech = false;  // manual PTT now owns the transmission
        return;
    }

    // The BK4829 exposes the microphone in REG_64 even without a VOX IRQ.
    // Read it once per 10 ms tick, independent of the main loop speed.
    uint16_t amplitude = 0;
    if (!gRxIdleMode && gCurrentVfo->Modulation == MODULATION_FM &&
        (transmitting || gCurrentFunction == FUNCTION_FOREGROUND)) {
        BK4819_GetVoxAmp(&amplitude);
        if (amplitude == 0x7FFF)  // all ones is also a failed bus read
            amplitude = 0;
    }

    if (transmitting) {
        if (amplitude < ReleaseThreshold())
            speech = false;
        else if (amplitude > VOX_GetTrigger())
            speech = true;
        if (speech)
            gVoxStopCountdown_10ms = vox_stop_count_down_10ms;
        if (inputBlocked || !gVoxStopCountdown_10ms) {
            APP_HandleEndTransmission();
            gUpdateStatus = gUpdateDisplay = true;
        }
        return;
    }

    if (gScreenToDisplay == DISPLAY_MENU && UI_MENU_GetCurrentMenuId() == MENU_VOX) {
        if (amplitude > peak)
            peak = amplitude;
        if (gFlashLightBlinkCounter % 10 == 0) {
            menuPeak = peak;
            peak = 0;
            gUpdateDisplay = true;
        }
    } else {
        peak = menuPeak = 0;
    }

    if (inputBlocked || !VoxCanStart()) {
        attack = sampleCount = 0;
        if (inputBlocked && amplitude > VOX_GetTrigger())
            waitQuiet = true;
        if (gVoxResumeCountdown < BLANK_TICKS)
            gVoxResumeCountdown = BLANK_TICKS;
        return;
    }

    if (waitQuiet) {
        if (amplitude < ReleaseThreshold())
            waitQuiet = false;
    }
    if (gVoxResumeCountdown) {
        --gVoxResumeCountdown;
        attack = 0;
        if (!waitQuiet)
            LearnNoise(amplitude);
        return;
    }
    sampleCount = 0;
    if (waitQuiet)
        return;

    // Follow a quieter room without treating speech as the new background.
    if (!attack && amplitude && amplitude < noiseFloor)
        noiseFloor = (3u * noiseFloor + amplitude + 2u) / 4u;
    if (amplitude <= VOX_GetTrigger()) {
        attack = 0;
        return;
    }
    if (++attack < ATTACK_TICKS)
        return;

    attack = 0;
#ifdef ENABLE_DTMF_CALLING
    gDTMF_ReplyState = DTMF_REPLY_NONE;
#endif
    RADIO_PrepareTX(PTT_NONE);
    if (gCurrentFunction == FUNCTION_TRANSMIT) {
        transmitting = speech = true;
        gVoxStopCountdown_10ms = vox_stop_count_down_10ms;
    } else {
        waitQuiet = true;  // one refusal per utterance
    }
    gUpdateDisplay = true;
}
