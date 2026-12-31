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


#include "driver/bk1080.h"
#include "driver/gpio.h"
#include "driver/system.h"
#include "driver/systick.h"
#include "misc.h"

// ---------------------------------------------------------------------------
// Bit-banged I2C: SCL B9, SDA B8. Allow SDA time to rise when released.
//
// Both lines are also keypad columns (driver/keyboard.c). Everything here runs
// in the main loop, like the keypad scan, so the two never overlap, and both
// leave the lines driven high.
// ---------------------------------------------------------------------------

#define BIT_SDA 8
#define BIT_SCL 9

#define RDA_ADDRESS 0x22    // random access: one register per transfer

static inline void I2C_Delay(void)
{
    SYSTICK_DelayUs(5);
}

static inline void SCL_Write(uint32_t Level)
{
    AP8048_GPIO_BIT(GPIO_B_OUT, BIT_SCL) = Level;
}

static void SDA_Low(void)
{
    AP8048_GPIO_BIT(GPIO_B_IE, BIT_SDA)  = 0;
    AP8048_GPIO_BIT(GPIO_B_OUT, BIT_SDA) = 0;
    AP8048_GPIO_BIT(GPIO_B_OE, BIT_SDA)  = 1;
}

static void SDA_Release(void)
{
    AP8048_GPIO_BIT(GPIO_B_OE, BIT_SDA)  = 0;
    AP8048_GPIO_BIT(GPIO_B_OUT, BIT_SDA) = 1;
    AP8048_GPIO_BIT(GPIO_B_IE, BIT_SDA)  = 1;
}

static void I2C_Start(void)
{
    SDA_Release();
    I2C_Delay();
    SCL_Write(1);
    I2C_Delay();
    SDA_Low();
    I2C_Delay();
    SCL_Write(0);
    I2C_Delay();
}

static void I2C_Stop(void)
{
    SDA_Low();
    I2C_Delay();
    SCL_Write(1);
    I2C_Delay();
    SDA_Release();
    I2C_Delay();

    // Back to a keypad column, driven high
    AP8048_GPIO_BIT(GPIO_B_IE, BIT_SDA)  = 0;
    AP8048_GPIO_BIT(GPIO_B_OUT, BIT_SDA) = 1;
    AP8048_GPIO_BIT(GPIO_B_OE, BIT_SDA)  = 1;
}

static void I2C_WriteBit(bool Bit)
{
    if (Bit)
        SDA_Release();
    else
        SDA_Low();

    I2C_Delay();
    SCL_Write(1);
    I2C_Delay();
    SCL_Write(0);
    I2C_Delay();
}

static bool I2C_ReadBit(void)
{
    bool bit;

    SDA_Release();
    I2C_Delay();
    SCL_Write(1);
    I2C_Delay();
    bit = AP8048_GPIO_BIT(GPIO_B_IN, BIT_SDA) != 0;
    SCL_Write(0);
    I2C_Delay();

    return bit;
}

static bool I2C_WriteByte(uint8_t Data)
{
    for (unsigned int i = 0; i < 8; i++, Data <<= 1)
        I2C_WriteBit(Data & 0x80);

    return !I2C_ReadBit();  // ACK is active low
}

static uint8_t I2C_ReadByte(bool Last)
{
    uint8_t data = 0;

    for (unsigned int i = 0; i < 8; i++)
        data = (data << 1) | I2C_ReadBit();

    I2C_WriteBit(Last);

    return data;
}

// ---------------------------------------------------------------------------
// RDA5807M
// ---------------------------------------------------------------------------

#define REG_02_POWER_UP     0x0001
#define REG_02_SOFT_RESET   0x0002
#define REG_02_MONO         0x2000
#define REG_02_UNMUTE       0x4000
#define REG_02_HIGH_Z_OFF   0x8000

#define REG_03_TUNE         0x0010

#define REG_0A_TUNED        0x4000

#define REG_0B_STATION      0x0100
#define REG_0B_RSSI(Value)  ((Value) >> 9)

#define RSSI_STATION_MIN    20      // 0..127, logarithmic

typedef struct {
    uint8_t  Register;
    uint16_t Value;
} RegisterValue_t;

static const RegisterValue_t RDA_InitTable[] =
{
    { 0x03, 0x0000 }, { 0x04, 0x0400 },
    { 0x05, 0xC6AD },   // volume 13/15: the level for the VOL knob of the radio
    { 0x06, 0x6000 }, { 0x07, 0x4216 }, { 0x09, 0x0000 },
    { 0x12, 0x2A11 }, { 0x13, 0xB042 }, { 0x14, 0x2A11 }, { 0x15, 0xB831 },
    { 0x16, 0xC000 }, { 0x17, 0x2A91 }, { 0x18, 0x9400 }, { 0x1B, 0xF7CF },
    { 0x1C, 0x2ADC }, { 0x1D, 0x806F }, { 0x25, 0x0E1C },
};

static bool gIsPowered;
static bool gIsMuted;
static bool gTuneAccepted;

// A missing receiver leaves SDA high. Always finish with STOP to return
// the pins to the keypad, including after a NACK partway through a word.
static bool RDA_Transfer(uint8_t Register, uint16_t *value, bool read)
{
    for (unsigned attempt = 0; attempt < 2; attempt++)
    {
        I2C_Start();
        bool ok = I2C_WriteByte(RDA_ADDRESS) && I2C_WriteByte(Register);
        if (ok && read)
        {
            I2C_Start();
            ok = I2C_WriteByte(RDA_ADDRESS | 1u);
            if (ok)
            {
                *value = I2C_ReadByte(false) << 8;
                *value |= I2C_ReadByte(true);
                ok = *value != 0xFFFFu;  // impossible for either status register
            }
        }
        else if (ok)
            ok = I2C_WriteByte(*value >> 8) && I2C_WriteByte(*value & 0xFF);
        I2C_Stop();
        if (ok)
            return true;
    }
    return false;
}

static bool RDA_WriteRegister(uint8_t Register, uint16_t Value)
{
    return RDA_Transfer(Register, &Value, false);
}

static bool RDA_WriteControl(void)
{
    // gMute is the user's mute (ACTION_Mute), gIsMuted the one of the beeps
    return RDA_WriteRegister(0x02, REG_02_HIGH_Z_OFF | REG_02_MONO | REG_02_POWER_UP |
#ifdef ENABLE_FEAT_F4HWN
        ((gMute || gIsMuted) ? 0 : REG_02_UNMUTE));
#else
        (gIsMuted ? 0 : REG_02_UNMUTE));
#endif
}

void BK1080_Init0(void)
{
    RDA_WriteRegister(0x02, 0x0000);
    gIsPowered = false;
    gTuneAccepted = false;
}

void BK1080_Init(uint16_t freq, uint8_t band)
{
    if (freq == 0)
    {
        BK1080_Init0();
        return;
    }

    if (!gIsPowered)
    {
        if (!RDA_WriteRegister(0x02, REG_02_SOFT_RESET))
            return;
        SYSTEM_DelayMs(60);
        if (!RDA_WriteRegister(0x02, REG_02_HIGH_Z_OFF | REG_02_POWER_UP))
            return;
        SYSTEM_DelayMs(600);    // crystal start-up

        for (unsigned int i = 0; i < ARRAY_SIZE(RDA_InitTable); i++)
            if (!RDA_WriteRegister(RDA_InitTable[i].Register, RDA_InitTable[i].Value))
            {
                BK1080_Init0();
                return;
            }
    }

    gIsMuted = false;
    gIsPowered = RDA_WriteControl();
    BK1080_SetFrequency(freq, band);
}

void BK1080_Mute(bool Mute)
{
    gIsMuted = Mute;

    if (gIsPowered)
        gIsPowered = RDA_WriteControl();
}

void BK1080_SetFrequency(uint16_t frequency, uint8_t band)
{
    // Base frequency of the BAND field of register 3. The two lower bands follow
    // the data sheet; only 87-108 MHz is known to work on a TK11.
    uint16_t base   = 870;
    uint16_t select = 0;

    (void)band;

    if (!gIsPowered)
        return;

    if (frequency < 760)
    {
        base   = 650;
        select = 3;
    }
    else if (frequency < 870)
    {
        base   = 760;
        select = 2;
    }

    // Channel spacing 100 kHz
    gTuneAccepted = RDA_WriteRegister(0x03, ((frequency - base) << 6) | REG_03_TUNE | (select << 2));
}

bool BK1080_IsStation(void)
{
    uint16_t status;
    return gIsPowered && gTuneAccepted && RDA_Transfer(0x0A, &status, true) && (status & REG_0A_TUNED) &&
           RDA_Transfer(0x0B, &status, true) && (status & REG_0B_STATION) &&
           REG_0B_RSSI(status) >= RSSI_STATION_MIN;
}

uint16_t BK1080_GetFreqLoLimit(uint8_t band)
{
    static const uint16_t lim[] = {875, 760, 760, 650};
    return lim[band % 4];
}

uint16_t BK1080_GetFreqHiLimit(uint8_t band)
{
    static const uint16_t lim[] = {1080, 1080, 900, 760};
    return lim[band % 4];
}
