/* Copyright 2025 muzkr https://github.com/muzkr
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

#include "driver/backlight.h"
#include "driver/gpio.h"
#include "driver/systick.h"
#include "settings.h"
#include "external/printf/printf.h"

#ifdef ENABLE_FEAT_F4HWN
    #include "driver/system.h"
    #include "audio.h"
    #include "misc.h"
#endif

// Brightness levels of the software modulator, 0 = off, 32 = full
#define DUTY_CYCLE_LEVELS 32

// A12 is a plain output: TIMER1 interrupts every TICK_US and a first-order
// sigma-delta spreads the "on" ticks evenly, which pushes the flicker well above
// what a classic PWM of the same rate would give. The timer only runs while the
// backlight is dimmed, never at 0 or at full brightness.
//
// Interrupts are late whenever they are masked: about 40 us for each access to a radio
// chip, and more for the flash. The light is then stuck on, or off, for several ticks. So
// the time really spent is measured, and what was given in excess is taken back at once:
// otherwise the brightness changes with the work of the radio, and the screen flickers.
#define TICK_US 11

static volatile uint8_t dutyLevel;
static int32_t          dutyOwed;       // light still to be given: clock cycles x DUTY_CYCLE_LEVELS
static uint32_t         dutyTime;       // SysTick, which counts down, at the last interrupt
static bool             dutyLit;
static bool             timerRunning;

// this is decremented once every 500ms
uint16_t gBacklightCountdown_500ms = 0;
bool gUpdateBacklight = false;
bool backlightOn;

static uint8_t currentIndex = 0;
static int16_t currentBrightness = 0;
static int16_t targetBrightness = 0;
static int16_t fadeStep = 0;

static void BACKLIGHT_SetHardwareBrightness(uint8_t brightness);

#ifdef ENABLE_FEAT_F4HWN
    // Power-on fade-in tuning.
    // STEPS  = number of intermediate brightness stops (smoothness).
    // STEP_MS = pacing between stops.
    // STEPS * STEP_MS ~= total fade duration in ms.
    #define BL_STARTUP_FADE_STEPS   40
    #define BL_STARTUP_FADE_STEP_MS 12
    // First PWM value that produces a non-zero duty cycle with 32 levels.
    #define BL_STARTUP_VISIBLE_MIN  ((255 + DUTY_CYCLE_LEVELS - 1) / DUTY_CYCLE_LEVELS)
#endif

#ifdef ENABLE_FEAT_F4HWN
    const uint8_t value[] = {
        0,    // 0 off
        8,    // 1 visible in the dark
        16,   // 2
        24,   // 3
        32,   // 4
        48,   // 5
        72,   // 6
        104,  // 7
        150,  // 8
        200,  // 9
        255   // 10 max
    };
#endif

#ifdef ENABLE_FEAT_F4HWN_SLEEP
    uint16_t gSleepModeCountdown_500ms = 0;
#endif

// Keep the 11 us interrupt free of extra calls even in a size-optimised build.
static __attribute__((always_inline)) inline void BACKLIGHT_Account(int32_t elapsed)
{
    dutyOwed += elapsed * dutyLevel;
    if (dutyLit)
        dutyOwed -= elapsed * DUTY_CYCLE_LEVELS;
}

static __attribute__((always_inline)) inline void BACKLIGHT_AccountTick(void)
{
    const uint32_t now     = SysTick->VAL;
    int32_t        elapsed = dutyTime - now;

    if (elapsed < 0)
        elapsed += SysTick->LOAD + 1;
    dutyTime = now;
    BACKLIGHT_Account(elapsed);
}

static __attribute__((always_inline)) inline void BACKLIGHT_Drive(bool lit)
{
    dutyLit = lit;
    if (dutyLit)
        GPIO_TurnOnBacklight();
    else
        GPIO_TurnOffBacklight();
}

void TIMER1_Handler(void)
{
    Timer1IntClr();
    BACKLIGHT_AccountTick();
    BACKLIGHT_Drive(dutyOwed > 0);
}

// Code runs from the flash. Hold A12 off while it is busy, except near full
// brightness. An erase is too long to compensate without a visible flash.
// For pages, borrow the stopped modulator's timer as a stopwatch. SysTick
// alone loses whole milliseconds while the processor cannot service it.
#define PAGE_CLOCK_US    100000
#define PAGE_LIMIT_US      2000
#define PAGE_ADVANCE_US     100
#define PAGE_INITIAL_US     700
#define CYCLES_PER_US (SystemCoreClock / 1000000)

static uint32_t lastPageUs = PAGE_INITIAL_US;
static uint32_t pageStart;

void BACKLIGHT_FlashBegin(bool programPage)
{
    if (!timerRunning)
        return;

    NVIC_DisableIRQ(TIMER1_IRQn);
    __DSB();
    __ISB();

    const bool hold = dutyLevel >= DUTY_CYCLE_LEVELS * 3 / 4;
    pageStart = UINT32_MAX;
    if (programPage) {
        // Put part of the correction before the gap. At BLMax 4 (4/32),
        // 50 us on balances half of a 700 us pause. Only TIMER1 is masked.
        const uint32_t loss = hold ? DUTY_CYCLE_LEVELS - dutyLevel : dutyLevel;
        uint32_t advance = lastPageUs * loss / (2 * (DUTY_CYCLE_LEVELS - loss));
        if (advance > PAGE_ADVANCE_US)
            advance = PAGE_ADVANCE_US;

        Timer1Set(PAGE_CLOCK_US);
        NVIC_ClearPendingIRQ(TIMER1_IRQn);
        BACKLIGHT_AccountTick();
        if (advance) {
            BACKLIGHT_Drive(!hold);
            SYSTICK_DelayUs(advance);
            BACKLIGHT_AccountTick();
        }
        pageStart = Timer1GetTime();
    }
    BACKLIGHT_Drive(hold);
}

void BACKLIGHT_FlashEnd(void)
{
    if (!timerRunning)
        return;

    if (pageStart == UINT32_MAX) {
        dutyOwed = 0;
    } else {
        const uint32_t elapsed = Timer1GetTime() - pageStart;
        if (elapsed > PAGE_LIMIT_US * CYCLES_PER_US || NVIC_GetPendingIRQ(TIMER1_IRQn)) {
            dutyOwed = 0;
        } else {
            // Only the advance is estimated. Settle the actual time on A12.
            BACKLIGHT_Account(elapsed);
            lastPageUs = elapsed / CYCLES_PER_US;

            // Adjacent pages can leave no time for recovery between writes.
            // Carry at most one millisecond of missing or excess light.
            const int32_t cycles = SysTick->LOAD + 1;
            const int32_t high = dutyLevel * cycles;
            const int32_t low = high - DUTY_CYCLE_LEVELS * cycles;
            if (dutyOwed > high)
                dutyOwed = high;
            if (dutyOwed < low)
                dutyOwed = low;
        }
        Timer1Set(TICK_US);
        NVIC_ClearPendingIRQ(TIMER1_IRQn);
        BACKLIGHT_Drive(dutyOwed > 0);
    }
    dutyTime = SysTick->VAL;
    NVIC_EnableIRQ(TIMER1_IRQn);
}

static void BACKLIGHT_StopTimer(void)
{
    if (!timerRunning)
        return;

    NVIC_DisableIRQ(TIMER1_IRQn);
    __DSB();
    __ISB();
    Timer1Close();
    Timer1IntClr();
    NVIC_ClearPendingIRQ(TIMER1_IRQn);
    timerRunning = false;
}

// A12 lights the screen; the original firmware drives no other pin for the light of
// the keys. Like it, leave the output strength as the chip starts with it: do not
// lower it to 8 mA in GPIO_A_OUTDS.
void BACKLIGHT_InitHardware()
{
    GPIO_TurnOffBacklight();
    AP8048_GPIO_BIT(GPIO_A_IE, 12)    = 0;
    AP8048_GPIO_BIT(GPIO_A_OE, 12)    = 1;

    ClkModuleEn(TIMER1_CLK_EN);
    // TIMER0 (priority 2) can read seven BK4829 registers in one pass.
    // Service A12 between transactions. Bus_Select still masks interrupts
    // within each transaction, and SysTick and the UART keep priority 0.
    NVIC_SetPriority(TIMER1_IRQn, 1u);
}

static void BACKLIGHT_Sound(void)
{
    if (gEeprom.POWER_ON_DISPLAY_MODE == POWER_ON_DISPLAY_MODE_SOUND ||
        gEeprom.POWER_ON_DISPLAY_MODE == POWER_ON_DISPLAY_MODE_ALL
#ifdef ENABLE_FEAT_F4HWN_LOGO
        || gEeprom.POWER_ON_DISPLAY_MODE == POWER_ON_DISPLAY_MODE_LOGO
#endif
    )
    {
        AUDIO_PlayBeep(BEEP_880HZ_60MS_TRIPLE_BEEP);
        AUDIO_PlayBeep(BEEP_880HZ_60MS_TRIPLE_BEEP);
    }

    gK5startup = false;
}

void BACKLIGHT_UpdateTickless(void) {
    while(gUpdateBacklight) {
        BACKLIGHT_Update();
        SYSTEM_DelayMs(10);
    }
}

#ifdef ENABLE_FEAT_F4HWN
// Soft, progressive power-on fade-in.
// Starts at the first visible PWM level, then ramps to targetBrightness using
// a smoothstep (3x^2 - 2x^3) easing curve. Avoiding sub-PWM values removes the
// apparent pause between drawing the welcome screen and lighting it.
static void BACKLIGHT_FadeInStartup(void)
{
    const int16_t from = targetBrightness < BL_STARTUP_VISIBLE_MIN
        ? targetBrightness
        : BL_STARTUP_VISIBLE_MIN;
    const int16_t span = targetBrightness - from;

    currentBrightness = from;
    BACKLIGHT_SetHardwareBrightness((uint8_t)currentBrightness);

    if (span <= 0) {
        gUpdateBacklight = false;
        return;
    }

    for (uint16_t s = 1; s < BL_STARTUP_FADE_STEPS; s++) {
        // x in Q8 (0..256), e = smoothstep(x) in Q16 (0..65536)
        uint32_t x = (uint32_t)s * 256 / BL_STARTUP_FADE_STEPS;
        uint32_t e = (x * x * (768 - 2 * x)) >> 8;
        currentBrightness = from + (int16_t)(((uint32_t)span * e) >> 16);
        BACKLIGHT_SetHardwareBrightness((uint8_t)currentBrightness);
        SYSTEM_DelayMs(BL_STARTUP_FADE_STEP_MS);
    }

    currentBrightness = targetBrightness;
    BACKLIGHT_SetHardwareBrightness((uint8_t)currentBrightness);
    gUpdateBacklight = false;
}
#endif

void BACKLIGHT_TurnOn(void)
{
    #ifdef ENABLE_FEAT_F4HWN_SLEEP
        gSleepModeCountdown_500ms = gSetting_set_off * 120;
    #endif

    #ifdef ENABLE_FEAT_F4HWN
        gBacklightBrightnessOld = BACKLIGHT_GetBrightness();
    #endif

    if (gEeprom.BACKLIGHT_TIME == 0) {
        BACKLIGHT_TurnOff();
        #ifdef ENABLE_FEAT_F4HWN
            if(gK5startup == true) 
            {
                BACKLIGHT_Sound();
            }
        #endif
        return;
    }

    backlightOn = true;

    BACKLIGHT_SetBrightness(gEeprom.BACKLIGHT_MAX);

#ifdef ENABLE_FEAT_F4HWN
    if(gK5startup == true)
#else
    static bool startup = true;
    
    if(startup)
#endif
    {
#ifdef ENABLE_FEAT_F4HWN
        BACKLIGHT_FadeInStartup();
        BACKLIGHT_Sound();
#else
        BACKLIGHT_UpdateTickless();
        startup = false;
#endif
    }

    switch (gEeprom.BACKLIGHT_TIME) {
        default:
        case 1 ... 60:  // 5 sec * value
            gBacklightCountdown_500ms = 1 + (gEeprom.BACKLIGHT_TIME * 5) * 2;
            break;
        case 61:    // always on
            gBacklightCountdown_500ms = 0;
            break;
    }
}

void BACKLIGHT_TurnOff()
{
    BACKLIGHT_SetBrightness(gEeprom.BACKLIGHT_MIN);
    gBacklightCountdown_500ms = 0;
    backlightOn = false;
}

bool BACKLIGHT_IsOn()
{
    return backlightOn;
}

static void BACKLIGHT_SetHardwareBrightness(uint8_t brightness)
{
    const uint8_t level = (uint32_t)(brightness) * DUTY_CYCLE_LEVELS / 255;

    if (level == 0)
    {
        BACKLIGHT_StopTimer();
        GPIO_TurnOffBacklight();
    }
    else if (level >= DUTY_CYCLE_LEVELS)
    {
        BACKLIGHT_StopTimer();
        GPIO_TurnOnBacklight();
    }
    else
    {
        dutyLevel = level;

        if (!timerRunning)
        {
            timerRunning = true;
            dutyOwed     = 0;
            dutyLit      = false;
            dutyTime     = SysTick->VAL;
            Timer1IntClr();
            Timer1Set(TICK_US);
            NVIC_EnableIRQ(TIMER1_IRQn);
        }
    }
}

void BACKLIGHT_Update(void)
{
    if (gUpdateBacklight) {
        currentBrightness += fadeStep;

        if ((fadeStep > 0 && currentBrightness >= targetBrightness) || 
            (fadeStep < 0 && currentBrightness <= targetBrightness)) {
            currentBrightness = targetBrightness;
            gUpdateBacklight = false;
        }

        BACKLIGHT_SetHardwareBrightness((uint8_t)currentBrightness);
    }
}

void BACKLIGHT_SetBrightness(uint8_t targetIndex)
{
    if (currentIndex == targetIndex) {
        return;
    }

    currentIndex = targetIndex;
    targetBrightness = value[targetIndex];

    int16_t diff = targetBrightness - currentBrightness;

    if (diff == 0) {
        gUpdateBacklight = false;
        return;
    }
    
    fadeStep = diff > 0 ? -(-diff >> 4) : diff >> 4;

    gUpdateBacklight = true;
}

uint8_t BACKLIGHT_GetBrightness(void)
{
    return currentIndex;
}
