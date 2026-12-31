/* Copyright 2025 muzkr https://github.com/muzkr
 * Copyright 2023 Manuel Jinger
 * Copyright 2023 Dual Tachyon
 * https://github.com/DualTachyon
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

#include "driver/gpio.h"
#include "driver/keyboard.h"
#include "driver/systick.h"
#ifdef ENABLE_UART
    #include "driver/uart.h"
#endif
#include "app/dtmf.h"
#ifdef ENABLE_FMRADIO_EMBEDDED
    #include "app/fm.h"
#endif
#include "functions.h"
#include "misc.h"
#include "settings.h"
#include "ui/inputbox.h"
#include "ui/ui.h"

KEY_Code_t gKeyReading0     = KEY_INVALID;
KEY_Code_t gKeyReading1     = KEY_INVALID;
uint16_t   gDebounceCounter = 0;
bool       gWasFKeyPressed  = false;

#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
#include "k5viewer.h"

// Short press: hold key for SERIAL_KEY_SHORT_POLLS calls.
// Must exceed key_debounce_10ms (2) to trigger ProcessKey(key, true, false).
#define SERIAL_KEY_SHORT_POLLS  5

// Long press: hold key for SERIAL_KEY_LONG_POLLS calls.
// Must exceed key_repeat_delay_10ms (40) to trigger ProcessKey(key, true, true).
#define SERIAL_KEY_LONG_POLLS   45

// Packet types for serial key injection (K5Viewer → radio)
#define SERIAL_KEY_TYPE         0x03
#define SERIAL_KEY_TYPE_LONG    0x04
#define SERIAL_GPS_TYPE         0x07
#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG_K5VIEWER
#define SERIAL_FEATURE_TYPE     0x05
#endif

volatile KEY_Code_t gKeyFromSerial      = KEY_INVALID;
#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG_K5VIEWER
volatile uint8_t    gSerialViewerFeatures = 0;
#endif
static   uint8_t    gSerialKeyHoldCount = 0;
static   uint8_t    gSerialKeyLong      = 0;  // 0 = short press, 1 = long press

// Inject a short or long press from serial (UART or VCP).
// KEY_PTT is explicitly blocked — PTT release cannot be guaranteed over serial.
static inline void KEYBOARD_InjectKey(uint8_t keyCode, bool keyLong)
{
    if (keyCode < KEY_INVALID && keyCode != KEY_PTT) {
        gKeyFromSerial      = (KEY_Code_t)keyCode;
        gSerialKeyHoldCount = 0;
        gSerialKeyLong      = keyLong;
    }
}

static int32_t KEYBOARD_ReadI32Le(const uint8_t *bytes)
{
    const uint32_t value = (uint32_t)bytes[0] |
                           ((uint32_t)bytes[1] << 8) |
                           ((uint32_t)bytes[2] << 16) |
                           ((uint32_t)bytes[3] << 24);
    return (int32_t)value;
}

void KEYBOARD_ResetProtocolParser(ParseState_t *state)
{
    state->state = STATE_IDLE;
    state->payload_pos = 0;
}

bool KEYBOARD_ProcessProtocolByte(ParseState_t *state, uint8_t b)
{
    bool connected = false;

    switch (state->state)
    {
        case STATE_IDLE:
            if      (b == 0x55) state->state = STATE_KA_1;
            else if (b == 0xAA) state->state = STATE_KEY_1;
            break;
            
        case STATE_KA_1:
            state->state = (b == 0xAA) ? STATE_KA_2 : STATE_IDLE;
            break;
            
        case STATE_KA_2:
#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG_K5VIEWER
            if (b == 0x00)
                state->state = STATE_KA_3;
            else if (b == SERIAL_FEATURE_TYPE)
                state->state = STATE_KA_FEATURE;
            else
                state->state = STATE_IDLE;
#else
            state->state = (b == 0x00) ? STATE_KA_3 : STATE_IDLE;
#endif
            break;

        case STATE_KA_3:
            if (b == 0x00) {
#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG_K5VIEWER
                gSerialViewerFeatures = 0;
#endif
                connected = true;
            }
            state->state = STATE_IDLE;
            break;

#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG_K5VIEWER
        case STATE_KA_FEATURE:
            gSerialViewerFeatures = b;
            connected = true;
            state->state = STATE_IDLE;
            break;
#endif
            
        case STATE_KEY_1:
            state->state = (b == 0x55) ? STATE_KEY_2 : STATE_IDLE;
            break;
            
        case STATE_KEY_2:
            if (b == SERIAL_KEY_TYPE) {
                state->state = STATE_KEY_3;
            } else if (b == SERIAL_KEY_TYPE_LONG) {
                state->state = STATE_KEY_3L;
            } else if (b == SERIAL_GPS_TYPE) {
                state->state = STATE_GPS;
                state->payload_pos = 0;
            } else {
                state->state = STATE_IDLE;
            }
            break;
            
        case STATE_KEY_3:
        case STATE_KEY_3L:
            KEYBOARD_InjectKey(b, state->state == STATE_KEY_3L);
            connected = true;
            state->state = STATE_IDLE;
            break;

        case STATE_GPS:
            state->payload[state->payload_pos++] = b;
            if (state->payload_pos == sizeof(state->payload)) {
                uint8_t checksum = SERIAL_GPS_TYPE;
                for (uint8_t i = 0; i < sizeof(state->payload) - 1u; i++)
                    checksum ^= state->payload[i];
                if (checksum == state->payload[sizeof(state->payload) - 1u]) {
                    connected = K5VIEWER_SetGps(
                        KEYBOARD_ReadI32Le(state->payload),
                        KEYBOARD_ReadI32Le(state->payload + 4));
                }
                KEYBOARD_ResetProtocolParser(state);
            }
            break;

        default:
            KEYBOARD_ResetProtocolParser(state);
            break;
    }

    return connected;
}
#endif

// Matrix of the TK11: 5 columns driven low one at a time, 4 rows with external
// pull-ups. The columns are shared, which is why they all go back high after a
// scan: B4/B5 are the data and clock lines of the two BK48x9 (idle while their
// chip selects are high), B8/B9 the I2C lines of the RDA5807M.
#define COL_COUNT           5u
#define ROW_COUNT           4u

static const uint8_t COL_BITS[COL_COUNT] = { 9, 8, 6, 5, 4 };
static const uint8_t ROW_BITS[ROW_COUNT] = { 20, 21, 22, 26 };

#define PIN_MASK_COLS       ((1u << 9) | (1u << 8) | (1u << 6) | (1u << 5) | (1u << 4))
#define PIN_MASK_ROWS       ((1u << 20) | (1u << 21) | (1u << 22) | (1u << 26))

#define COL_I2C_SCL         0u  // B9
#define COL_I2C_SDA         1u  // B8

// Three keys the UV-K1/UV-K5 do not have. They act as F + digit, see below.
#define KEY_TK11_VM         ((KEY_Code_t)0x80)
#define KEY_TK11_AB         ((KEY_Code_t)0x81)
#define KEY_TK11_BAND       ((KEY_Code_t)0x82)

static const KEY_Code_t keyboard[COL_COUNT + 1u][ROW_COUNT] = {
    // No column driven: the side keys ground their row directly
    { KEY_SIDE1, KEY_SIDE2, KEY_INVALID, KEY_INVALID },
    { KEY_MENU,  KEY_1,     KEY_4,       KEY_7       },
    // LEFT and RIGHT take the place of UP and DOWN; the SetNav menu picks the
    // direction, as on the other radios with a horizontal pair
    { KEY_UP,    KEY_2,     KEY_5,       KEY_8       },
    { KEY_DOWN,  KEY_3,     KEY_6,       KEY_9       },
    { KEY_EXIT,  KEY_STAR,  KEY_0,       KEY_F       },
    { KEY_TK11_VM, KEY_TK11_AB, KEY_TK11_BAND, KEY_INVALID },
};

void KEYBOARD_Init(void)
{
    AP8048_GPIO_REG(GPIO_B_OUT)   |= PIN_MASK_COLS;
    AP8048_GPIO_REG(GPIO_B_IE)    &= ~PIN_MASK_COLS;
    AP8048_GPIO_REG(GPIO_B_OUTDS) &= ~PIN_MASK_COLS;
    AP8048_GPIO_REG(GPIO_B_OE)    |= PIN_MASK_COLS;

    AP8048_GPIO_REG(GPIO_B_OE)    &= ~PIN_MASK_ROWS;
    AP8048_GPIO_REG(GPIO_B_PU)    &= ~PIN_MASK_ROWS;
    AP8048_GPIO_REG(GPIO_B_PD)    &= ~PIN_MASK_ROWS;
    AP8048_GPIO_REG(GPIO_B_DS)    |= PIN_MASK_ROWS;
    AP8048_GPIO_REG(GPIO_B_IE)    |= PIN_MASK_ROWS;

    // Both PTT keys pull B24 down through different resistors
    SarAdcGpioSel(ADC_CHANNEL_B24);
}

// 12-bit reading of B24: about 4095 released, 1340 for PTT1, 0 for PTT2
#define PTT_ADC_THRESHOLD   2600u
#define PTT2_ADC_THRESHOLD   670u

PTT_Button_t KEYBOARD_ReadPtt(void)
{
    const uint16_t level = SarAdcChannelGetValue(ADC_CHANNEL_B24);
    if (level >= PTT_ADC_THRESHOLD)
        return PTT_NONE;
    return level < PTT2_ADC_THRESHOLD ? PTT_2 : PTT_1;
}

bool GPIO_IsPttPressed(void)
{
    return KEYBOARD_ReadPtt() != PTT_NONE;
}

// Keep raw PTT available at boot. In normal use, a level held through
// the end of a serial session must be released before it can key TX.
bool KEYBOARD_PttBlocked(bool pressed)
{
    static bool waitRelease;
    bool busy = SerialConfigInProgress();
#ifdef ENABLE_UART
    busy |= UART_PttBusy();
#endif
    if (busy) {
        waitRelease = true;
        return true;
    }
    if (!pressed)
        waitRelease = false;
    return waitRelease;
}

static inline void col_write(unsigned int Col, uint32_t Level)
{
    AP8048_GPIO_BIT(GPIO_B_OUT, COL_BITS[Col]) = Level;
}

static void cols_release(void)
{
    // SDA before SCL would be harmless too: rising together with SCL high is a
    // STOP, which only ends a transfer that is not in progress.
    for (unsigned int i = 0; i < COL_COUNT; i++)
        col_write(i, 1);
}

static inline uint32_t read_rows(void)
{
    return AP8048_GPIO_REG(GPIO_B_IN) & PIN_MASK_ROWS;
}

// Translates V/M, A/B and BAND into the F + 3, F + 2 and F + 1 shortcuts, which
// do exactly that, and only on the main screen, where those shortcuts exist.
// The F flag is raised on the second identical scan, once per press, before the
// debounce of app.c (key_debounce_10ms) reports the digit.
static KEY_Code_t KEYBOARD_MapExtraKey(KEY_Code_t Key)
{
    static KEY_Code_t previous = KEY_INVALID;
    static uint8_t    polls;
    static bool       accepted;

    if (Key != KEY_TK11_VM && Key != KEY_TK11_AB && Key != KEY_TK11_BAND)
    {
        previous = Key;
        return Key;
    }

    if (Key != previous)
    {
        previous = Key;
        polls    = 0;
        accepted = false;
        return KEY_INVALID;
    }

    if (polls < 1u)
    {
        polls++;
        accepted = gScreenToDisplay == DISPLAY_MAIN && gInputBoxIndex == 0 &&
                   gCurrentFunction != FUNCTION_TRANSMIT &&
#ifdef ENABLE_FMRADIO_EMBEDDED
                   !gFmRadioMode &&
#endif
                   !gDTMF_InputMode;
        // A locked keypad answers the bare digit with its usual message
        if (accepted && !gEeprom.KEY_LOCK)
            gWasFKeyPressed = true;
    }

    if (!accepted)
        return KEY_INVALID;

    return Key == KEY_TK11_VM ? KEY_3 : Key == KEY_TK11_AB ? KEY_2 : KEY_1;
}

static KEY_Code_t KEYBOARD_Scan(void);

KEY_Code_t KEYBOARD_Poll(void)
{
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    // Serial-injected key: hold it for SHORT or LONG polls depending on press type,
    // so the debounce counter in app.c reaches the right threshold:
    //   - Short: key_debounce_10ms (2)  → ProcessKey(key, true, false)
    //   - Long:  key_repeat_delay_10ms (40) → ProcessKey(key, true, true)
    // Once the hold count is exhausted we clear it — next call returns KEY_INVALID,
    // which triggers the release path in app.c naturally.
    if (gKeyFromSerial != KEY_INVALID) {
        KEY_Code_t injected  = gKeyFromSerial;
        uint8_t    threshold = gSerialKeyLong ? SERIAL_KEY_LONG_POLLS : SERIAL_KEY_SHORT_POLLS;
        if (++gSerialKeyHoldCount >= threshold) {
            gKeyFromSerial      = KEY_INVALID;
            gSerialKeyHoldCount = 0;
            gSerialKeyLong      = 0;
        }
        return injected;
    }
#endif

    return KEYBOARD_MapExtraKey(KEYBOARD_Scan());
}

static KEY_Code_t KEYBOARD_Scan(void)
{
    KEY_Code_t Key = KEY_INVALID;

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
    // Keep the BK4829 clock and data lines idle until both columns are released.
    // Leave the timer counting so a pending poll runs as soon as the scan ends.
    const bool polling = (NVIC->ISER[0] & (1u << TIMER0_IRQn)) != 0u;
    if (polling) {
        NVIC_DisableIRQ(TIMER0_IRQn);
        __DSB();
        __ISB();
    }
#endif

    // j = 0: no column driven (side keys), then one column at a time
    for (unsigned int j = 0; j <= COL_COUNT; j++)
    {
        uint32_t reg = 0;
        uint32_t match_count = 0;  // consecutive identical reads

        cols_release();

        if (j > 0)
        {
            // Lowering SDA while SCL is high would be an I2C START for the FM
            // receiver: hold SCL low for the time of the SDA column.
            if (j - 1u == COL_I2C_SDA)
            {
                col_write(COL_I2C_SCL, 0);
                SYSTICK_DelayUs(2);
                col_write(COL_I2C_SDA, 0);
                SYSTICK_DelayUs(2);
                col_write(COL_I2C_SCL, 1);
            }
            else
                col_write(j - 1u, 0);
        }

        // Stable means three identical reads in a row, 10 us apart
        for (unsigned int k = 0; k < 8; k++)
        {
            SYSTICK_DelayUs(10);
            const uint32_t reg2 = read_rows();

            if (reg2 != reg)
            {
                match_count = 0;
                reg = reg2;
            }
            else if (++match_count >= 2)
                break;
        }

        if (j == COL_I2C_SDA + 1u)
        {
            // Same precaution on the way back: SDA rises with SCL low
            col_write(COL_I2C_SCL, 0);
            SYSTICK_DelayUs(2);
            col_write(COL_I2C_SDA, 1);
            SYSTICK_DelayUs(2);
            col_write(COL_I2C_SCL, 1);
        }

        if (match_count < 2)
            continue;   // too noisy: ignore this column for this time

        for (unsigned int i = 0; i < ROW_COUNT; i++)
        {
            if (!(reg & (1u << ROW_BITS[i])))
            {
                Key = keyboard[j][i];
                break;
            }
        }

        if (Key != KEY_INVALID)
            break;
    }

    cols_release();

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
    if (polling)
        NVIC_EnableIRQ(TIMER0_IRQn);
#endif
    return Key;
}

KEY_Code_t KEYBOARD_GetKey(void)
{
    KEY_Code_t btn = KEYBOARD_Poll();
    const bool pressed = GPIO_IsPttPressed();
    if (!KEYBOARD_PttBlocked(pressed) && btn == KEY_INVALID && pressed)
    {
        btn = KEY_PTT;
    }
    return btn;
}

void HideFKeyIcon(void) {
    gWasFKeyPressed       = false;
    gUpdateStatus         = true;
}
