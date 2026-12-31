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

#include <stdint.h>
#include <stdio.h>

#include "settings.h"
#include "misc.h"

#include "audio.h"

#include "driver/bk4819.h"
#include "driver/factory.h"
#include "driver/gpio.h"
#include "driver/system.h"
#include "driver/systick.h"

// ---------------------------------------------------------------------------
// Receivers of the TK11
//
// Two chips share one clock and one data line and have their own chip select:
//
//   RX0  BK4829   receives either the station or the intermediate frequency.
//   RX1  BK4819N  local oscillator below 18 MHz and from 580 to 760 MHz.
//                 Asleep elsewhere, with its filter switches still active.
//
// Every register that could key the power stage is filtered in
// BK4819_WriteRegister(), whatever the application asks for. The filter only opens
// during a transmission started with the PTT, at the frequencies of
// FACTORY_GetTxPower(), up to the high power of the factory; never with ENABLE_RX_ONLY. See
// tk11/docs/tk11-transmit.md.
// ---------------------------------------------------------------------------

#define BIT_SDA     4u      // B4, also keypad column
#define BIT_SCL     5u      // B5, also keypad column

#define RX0         10u     // chip select, A10
#define RX1         11u     // chip select, A11

// REG_33 of the two chips drives the band switches of the radio. GPIO n is bit
// 6 - n, as everywhere in this driver (0x40 >> Pin). RX1 switches the filters
// even when it sleeps.
#define FRONT_END_OFF       0x8000u

#define RX0_430_RF1         (1u << 6)
#define RX0_5T_EN           (1u << 5)   // supply of the transmitter
#define RX0_5R_EN           (1u << 4)   // supply of the receiver
#define RX0_RF_5UC          (1u << 3)   // supply of the UHF stage
#define RX0_RF_5VC          (1u << 2)   // supply of the VHF stage
#define RX0_150_RF1         (1u << 1)

#define RX1_50RC            (1u << 6)
#define RX1_600RC           (1u << 5)
#define RX1_RF_30EN         (1u << 4)   // mixer of the up-converter
#define RX1_800RC           (1u << 3)
#define RX1_SW_MW           (1u << 2)   // 1 for medium waves

#define REG_30_PA_GAIN      (1u << 3)
#define REG_30_VCO_CALIB    (1u << 15)

// Frequencies in 10 Hz units
#define HF_UPPER_LIMIT      1800000u
#define UHF_CONVERTER_MIN   58000000u
#define UHF_CONVERTER_END   76000000u
#define HF_IF_DEFAULT       2140000u    // 21.4 MHz
#define HF_IF_ADDRESS       0x0A0340u   // factory value, in the calibration of the original firmware

static uint32_t gHfIntermediate = HF_IF_DEFAULT;
static uint32_t gLocalOscillator;       // zero for direct reception, retained in sleep
static bool     gOscillatorOn;

// What the original firmware sets to receive with RX0, band by band
typedef struct {
    uint32_t Below;
    uint8_t  Rx0;
    uint8_t  Rx1;
} FrontEnd_t;

static const FrontEnd_t FrontEnds[] =
{
    {           180000u, RX0_5R_EN,                            RX1_RF_30EN | RX1_SW_MW },
    {          1800000u, RX0_5R_EN,                            RX1_RF_30EN             },
    {          7600000u, RX0_5R_EN,                            RX1_50RC                },
    {         28000000u, RX0_5R_EN | RX0_RF_5VC | RX0_150_RF1, 0                       },
    { UHF_CONVERTER_MIN, RX0_5R_EN | RX0_RF_5UC | RX0_430_RF1, 0                       },
    { UHF_CONVERTER_END, RX0_5R_EN,                            RX1_600RC | RX1_800RC   },
    {        UINT32_MAX, RX0_5R_EN,                            RX1_800RC               },
};

static uint32_t gFrontEndFrequency;     // the one the filters are set for
static uint16_t gFrontEnd[2];           // REG_33 of RX0 and RX1, as last written

static const uint16_t FSK_RogerTable[7] = {0xF1A2, 0x7446, 0x61A4, 0x6544, 0x4E8A, 0xE044, 0xEA84};

//static const uint8_t DTMF_TONE1_GAIN = 65;
//static const uint8_t DTMF_TONE2_GAIN = 93;

static uint16_t gBK4819_GpioOutState;

#ifndef ENABLE_RX_ONLY
static bool     gTransmitGranted;
static uint32_t gTunedFrequency;        // as RX0 has it

static bool CanTransmit(void)
{
    // A receive IF can be inside the calibrated VHF transmit band.
    return gTransmitGranted && !gLocalOscillator && FACTORY_GetTxBiasMax(gTunedFrequency) > 0;
}
#else
static inline bool CanTransmit(void)
{
    return false;
}
#endif

// About 0.5 us and 1 us at 48 MHz
#define HALF_BIT_DELAY()                                                       \
  __asm volatile("nop\n nop\n nop\n nop\n nop\n nop\n"                         \
                 "nop\n nop\n nop\n nop\n nop\n nop\n"                         \
                 "nop\n nop\n nop\n nop\n nop\n nop\n"                         \
                 "nop\n nop\n nop\n nop\n nop\n nop\n")

#define SELECT_DELAY()      do { HALF_BIT_DELAY(); HALF_BIT_DELAY(); } while (0)

bool gRxIdleMode;

static inline void SCL_Write(uint32_t Level)
{
    AP8048_GPIO_BIT(GPIO_B_OUT, BIT_SCL) = Level;
}

static inline void SDA_Write(uint32_t Level)
{
    AP8048_GPIO_BIT(GPIO_B_OUT, BIT_SDA) = Level;
}

static inline void SDA_SetDir(bool Output)
{
    if (Output)
    {
        AP8048_GPIO_BIT(GPIO_B_IE, BIT_SDA) = 0;
        AP8048_GPIO_BIT(GPIO_B_OE, BIT_SDA) = 1;
    }
    else
    {
        AP8048_GPIO_BIT(GPIO_B_OE, BIT_SDA) = 0;
        AP8048_GPIO_BIT(GPIO_B_IE, BIT_SDA) = 1;
    }
}

static inline void CS_Write(uint32_t Chip, uint32_t Level)
{
    AP8048_GPIO_BIT(GPIO_A_OUT, Chip) = Level;
}

static void Bus_Init(void)
{
    CS_Write(RX0, 1);
    CS_Write(RX1, 1);
    for (uint32_t chip = RX0; chip <= RX1; chip++)
    {
        AP8048_GPIO_BIT(GPIO_A_IE, chip) = 0;
        AP8048_GPIO_BIT(GPIO_A_OE, chip) = 1;
    }

    SCL_Write(1);
    SDA_Write(1);
    AP8048_GPIO_BIT(GPIO_B_IE, BIT_SCL) = 0;
    AP8048_GPIO_BIT(GPIO_B_OE, BIT_SCL) = 1;
    SDA_SetDir(true);
}

static void Bus_SendByte(uint8_t Data)
{
    for (unsigned int i = 0; i < 8; i++)
    {
        SDA_Write((Data & 0x80) != 0);
        HALF_BIT_DELAY();
        SCL_Write(1);
        HALF_BIT_DELAY();
        SCL_Write(0);
        HALF_BIT_DELAY();
        Data <<= 1;
    }
}

// Interrupts are masked for the time of a transaction (about 40 us): the chips
// return wrong data when the clock is stretched in the middle of one.
static uint32_t Bus_Select(uint32_t Chip)
{
    const uint32_t primask = __get_PRIMASK();
    __disable_irq();

    SCL_Write(0);
    SELECT_DELAY();
    CS_Write(Chip, 0);
    SELECT_DELAY();

    return primask;
}

static void Bus_Deselect(uint32_t Chip, uint32_t Primask)
{
    CS_Write(Chip, 1);
    SELECT_DELAY();
    SCL_Write(1);
    SDA_Write(1);

    __set_PRIMASK(Primask);
}

static void Bus_Write(uint32_t Chip, uint8_t Register, uint16_t Data)
{
    const uint32_t primask = Bus_Select(Chip);

    Bus_SendByte(Register);
    Bus_SendByte(Data >> 8);
    Bus_SendByte(Data & 0xFF);

    Bus_Deselect(Chip, primask);
}

static uint16_t Bus_Read(uint32_t Chip, uint8_t Register)
{
    uint16_t       value   = 0;
    const uint32_t primask = Bus_Select(Chip);

    Bus_SendByte(Register | 0x80);

    SDA_SetDir(false);
    SELECT_DELAY();
    SELECT_DELAY();
    for (unsigned int i = 0; i < 16; i++)
    {
        SCL_Write(1);
        HALF_BIT_DELAY();
        value = (value << 1) | (AP8048_GPIO_BIT(GPIO_B_IN, BIT_SDA) != 0);
        SCL_Write(0);
        HALF_BIT_DELAY();
    }
    SDA_SetDir(true);

    Bus_Deselect(Chip, primask);

    return value;
}

// ---------------------------------------------------------------------------
// RX1 and the band switches
// ---------------------------------------------------------------------------

typedef struct {
    uint8_t  Register;
    uint16_t Value;
} RegisterValue_t;

static const RegisterValue_t RX1_InitTable[] =
{
    { 0x00, 0x8000 }, { 0x00, 0x0000 }, { 0x33, FRONT_END_OFF },
    { 0x37, 0x991F }, { 0x36, 0x0000 },
    { 0x10, 0x0318 }, { 0x11, 0x033A }, { 0x12, 0x03DB }, { 0x7B, 0x73DC },
    { 0x48, 0xB3A8 }, { 0x40, 0x34F0 },
    { 0x1C, 0x07C0 }, { 0x1D, 0xE555 }, { 0x1E, 0x4C58 },
    { 0x1F, 0x365A }, { 0x3E, 0x94C6 },
    { 0x73, 0x4691 }, { 0x77, 0x88EF }, { 0x7D, 0xE920 }, { 0x19, 0x104E },
    { 0x28, 0x0B40 }, { 0x29, 0xAA00 }, { 0x2A, 0x6600 }, { 0x2C, 0x1822 },
    { 0x2F, 0x9890 }, { 0x53, 0x2028 }, { 0x7E, 0x3029 }, { 0x46, 0x600A },
    { 0x4A, 0x5430 }, { 0x43, 0x3028 }, { 0x3F, 0x0000 },
    { 0x47, 0x6042 },   // AF muted: its audio output joins the one of RX0
};

static void RX1_Sleep(void)
{
    Bus_Write(RX1, BK4819_REG_36, 0x0000);
    Bus_Write(RX1, BK4819_REG_30, 0x0000);
    Bus_Write(RX1, BK4819_REG_37, 0x1D00);
    gOscillatorOn = false;
}

static void RX1_Init(void)
{
    for (unsigned int i = 0; i < ARRAY_SIZE(RX1_InitTable); i++)
        Bus_Write(RX1, RX1_InitTable[i].Register, RX1_InitTable[i].Value);

    RX1_Sleep();
}

static void RX1_SetFrequency(uint32_t Frequency)
{
    Bus_Write(RX1, BK4819_REG_38, Frequency & 0xFFFF);
    Bus_Write(RX1, BK4819_REG_39, Frequency >> 16);
}

#define RX1_REG_30_OSCILLATOR 0xC1FAu

// RX1 feeds the converter mixer. Only enable its output stage here.
static void RX1_StartOscillator(void)
{
    RX1_SetFrequency(gLocalOscillator);
    Bus_Write(RX1, BK4819_REG_47, 0x6042);
    Bus_Write(RX1, BK4819_REG_36, 0x0000);
    Bus_Write(RX1, BK4819_REG_7E, 0x303E);
    Bus_Write(RX1, BK4819_REG_52, 0x028F);
    Bus_Write(RX1, BK4819_REG_37, 0x9D1F);
    Bus_Write(RX1, BK4819_REG_30, 0x0000);
    Bus_Write(RX1, BK4819_REG_30, RX1_REG_30_OSCILLATOR);
    Bus_Write(RX1, BK4819_REG_36, 0xFFBF);
    gOscillatorOn = true;
}

static void RX1_TuneOscillator(void)
{
    RX1_SetFrequency(gLocalOscillator);

    // The PLL only settles on a new frequency after a VCO calibration
    Bus_Write(RX1, BK4819_REG_30, RX1_REG_30_OSCILLATOR & ~REG_30_VCO_CALIB);
    SYSTICK_DelayUs(300);
    Bus_Write(RX1, BK4819_REG_30, RX1_REG_30_OSCILLATOR);
}

// Translates the band switches of the UV-K1, as the application sets them, into
// those of the TK11, which has more of them: the frequency tells which.
static void UpdateFrontEnd(void)
{
    uint16_t rx0 = FRONT_END_OFF;
    uint16_t rx1 = FRONT_END_OFF;

    if (BK4819_IsGpioOutSet(BK4819_GPIO1_PIN29_PA_ENABLE) && CanTransmit())
        rx0 |= RX0_5T_EN | (gFrontEndFrequency < 28000000u ? RX0_RF_5VC : RX0_RF_5UC);
    else if (BK4819_IsGpioOutSet(BK4819_GPIO0_PIN28_RX_ENABLE) &&
        (BK4819_IsGpioOutSet(BK4819_GPIO3_PIN31_UHF_LNA) ||
         BK4819_IsGpioOutSet(BK4819_GPIO4_PIN32_VHF_LNA)))
    {
        const FrontEnd_t *p = FrontEnds;

        while (gFrontEndFrequency >= p->Below && p < &FrontEnds[ARRAY_SIZE(FrontEnds) - 1])
            p++;

        rx0 |= p->Rx0;
        rx1 |= p->Rx1;
    }

    if (rx0 != gFrontEnd[0])
    {
#ifndef ENABLE_RX_ONLY
        // As the original firmware: the band first, then the supply
        if (rx0 & ~gFrontEnd[0] & RX0_5T_EN)
            BK4819_WriteRegister(BK4819_REG_33, rx0 & ~RX0_5T_EN);
#endif
        gFrontEnd[0] = rx0;
        BK4819_WriteRegister(BK4819_REG_33, rx0);
    }

    if (rx1 != gFrontEnd[1])
    {
        gFrontEnd[1] = rx1;
        Bus_Write(RX1, BK4819_REG_33, rx1);
    }
}

static inline uint16_t scale_freq(const uint16_t freq)
{
//  return (((uint32_t)freq * 1032444u) + 50000u) / 100000u;   // with rounding
    return (((uint32_t)freq * 1353245u) + (1u << 16)) >> 17;   // with rounding
}

void BK4819_Init(void)
{
    uint32_t intermediate;

    Bus_Init();
    gLocalOscillator = 0;
    RX1_Init();

    if (SpiFlashRead(HF_IF_ADDRESS, (uint8_t *)&intermediate, sizeof(intermediate)) == 0 &&
        intermediate >= HF_UPPER_LIMIT && intermediate <= 10000000u)
        gHfIntermediate = intermediate;

    BK4819_WriteRegister(BK4819_REG_00, 0x8000);
    BK4819_WriteRegister(BK4819_REG_00, 0x0000);

    BK4819_WriteRegister(BK4819_REG_37, 0x9D1F);
    BK4819_WriteRegister(BK4819_REG_36, 0x0022);

    // BK4819_InitAGC(false);
    // BK4819_SetAGC(true);
    BK4819_WriteRegister(BK4819_REG_10, 0x0318);
    BK4819_WriteRegister(BK4819_REG_11, 0x033A);
    BK4819_WriteRegister(BK4819_REG_12, 0x03DB);
    BK4819_WriteRegister(BK4819_REG_13, 0x03DF);
    BK4819_WriteRegister(BK4819_REG_14, 0x0210);
    BK4819_WriteRegister(BK4819_REG_49, 0x2AB2);
    BK4819_WriteRegister(BK4819_REG_7B, 0x73DC);

    // BK4819_WriteRegister(BK4819_REG_19, 0b0001000001000001);   // <15> MIC AGC  1 = disable  0 = enable

    BK4819_WriteRegister(BK4819_REG_7D, 0xE920);

    // REG_48 .. RX AF level
    //
    // <15:12> 11  ???  0 to 15
    //
    // <11:10> 0 AF Rx Gain-1
    //         0 =   0dB
    //         1 =  -6dB
    //         2 = -12dB
    //         3 = -18dB
    //
    // <9:4>   60 AF Rx Gain-2  -26dB ~ 5.5dB   0.5dB/step
    //         63 = max
    //          0 = mute
    //
    // <3:0>   15 AF DAC Gain (after Gain-1 and Gain-2) approx 2dB/step
    //         15 = max
    //          0 = min
    //
    BK4819_WriteRegister(BK4819_REG_48, //  0xB3A8);     // 1011 00 111010 1000
        // (11u << 12) |     // ??? 0..15
        // ( 0u << 10) |     // AF Rx Gain-1
        // (58u <<  4) |     // AF Rx Gain-2
        // ( 8u <<  0));     // AF DAC Gain (after Gain-1 and Gain-2)
        0x33A8);

    BK4819_WriteRegister(0x40, 0x3516);

#if 1
    const uint8_t dtmf_coeffs[] = {111, 107, 103, 98, 80, 71, 58, 44, 65, 55, 37, 23, 228, 203, 181, 159};
    for (unsigned int i = 0; i < ARRAY_SIZE(dtmf_coeffs); i++)
        BK4819_WriteRegister(BK4819_REG_09, (i << 12) | dtmf_coeffs[i]);
#else
    // original code
    BK4819_WriteRegister(BK4819_REG_09, 0x006F);  // 6F
    BK4819_WriteRegister(BK4819_REG_09, 0x106B);  // 6B
    BK4819_WriteRegister(BK4819_REG_09, 0x2067);  // 67
    BK4819_WriteRegister(BK4819_REG_09, 0x3062);  // 62
    BK4819_WriteRegister(BK4819_REG_09, 0x4050);  // 50
    BK4819_WriteRegister(BK4819_REG_09, 0x5047);  // 47
    BK4819_WriteRegister(BK4819_REG_09, 0x603A);  // 3A
    BK4819_WriteRegister(BK4819_REG_09, 0x702C);  // 2C
    BK4819_WriteRegister(BK4819_REG_09, 0x8041);  // 41
    BK4819_WriteRegister(BK4819_REG_09, 0x9037);  // 37
    BK4819_WriteRegister(BK4819_REG_09, 0xA025);  // 25
    BK4819_WriteRegister(BK4819_REG_09, 0xB017);  // 17
    BK4819_WriteRegister(BK4819_REG_09, 0xC0E4);  // E4
    BK4819_WriteRegister(BK4819_REG_09, 0xD0CB);  // CB
    BK4819_WriteRegister(BK4819_REG_09, 0xE0B5);  // B5
    BK4819_WriteRegister(BK4819_REG_09, 0xF09F);  // 9F
#endif

    BK4819_WriteRegister(0x1C, 0x07C0);
    BK4819_WriteRegister(0x1D, 0xE555);
    BK4819_WriteRegister(0x1E, 0x4C58);

#ifndef ENABLE_RX_ONLY
    BK4819_WriteRegister(BK4819_REG_1F, 0xC65A);    // as the original firmware and the UV-K1
#else
    BK4819_WriteRegister(BK4819_REG_1F, 0x365A);    // PLL charge pump as proven on the TK11
#endif
    BK4819_WriteRegister(BK4819_REG_3E, 0x94C6);

    BK4819_WriteRegister(0x73, 0x4691);
    BK4819_WriteRegister(0x77, 0x88EF);
    BK4819_WriteRegister(BK4819_REG_19, 0x1041);
    BK4819_WriteRegister(BK4819_REG_28, 0x0B40);
    BK4819_WriteRegister(BK4819_REG_29, 0xAA00);
    BK4819_WriteRegister(0x2A, 0x6600);
    BK4819_WriteRegister(0x2C, 0x1822);
    BK4819_WriteRegister(0x2F, 0x9890);
    BK4819_WriteRegister(0x53, 0x2028);
    BK4819_WriteRegister(BK4819_REG_7E, 0x303E);
    BK4819_WriteRegister(BK4819_REG_46, 0x600A);
    BK4819_WriteRegister(0x4A, 0x5430);
    BK4819_WriteRegister(BK4819_REG_07, 0x61CE);

    gBK4819_GpioOutState = 0;
    gFrontEnd[0] = gFrontEnd[1] = 0;    // the chips were just reset
    UpdateFrontEnd();
    BK4819_WriteRegister(BK4819_REG_3F, 0);
}

static uint16_t reg_30_cache = 0xFFFF;
static uint16_t reg_47_cache = 0xFFFF;

uint16_t BK4819_ReadRegister(BK4819_REGISTER_t Register)
{
    uint16_t Value;

    Value = Bus_Read(RX0, Register);

    if (Register == BK4819_REG_30)
        reg_30_cache = Value;
    else if (Register == BK4819_REG_47)
        reg_47_cache = Value;

    return Value;
}

void BK4819_WriteRegister(BK4819_REGISTER_t Register, uint16_t Data)
{
#ifndef ENABLE_RX_ONLY
    if (Register == BK4819_REG_38)
        gTunedFrequency = (gTunedFrequency & 0xFFFF0000u) | Data;
    else if (Register == BK4819_REG_39)
        gTunedFrequency = (gTunedFrequency & 0x0000FFFFu) | ((uint32_t)Data << 16);
#endif

    // Last line of defence: the output stage of the chip and the transmit power
    // rail stay off, whoever asks. Always so with ENABLE_RX_ONLY.
    if (!CanTransmit())
    {
        if (Register == BK4819_REG_30)
            Data &= ~REG_30_PA_GAIN;
        else if (Register == BK4819_REG_33)
            Data &= ~RX0_5T_EN;
        else if (Register == BK4819_REG_36)
            Data &= 0x003Fu;            // bias 0 V, PA-CTL output off
    }
#ifndef ENABLE_RX_ONLY
    else if (Register == BK4819_REG_36 && (Data >> 8) > FACTORY_GetTxBiasMax(gTunedFrequency))
        Data = (FACTORY_GetTxBiasMax(gTunedFrequency) << 8) | (Data & 0xFFu);
#endif

    if (Register == BK4819_REG_30)
    {
        if (Data == reg_30_cache)
            return;
        reg_30_cache = Data;
    }
    else if (Register == BK4819_REG_47)
    {
        if (Data == reg_47_cache)
            return;
        reg_47_cache = Data;
    }

    Bus_Write(RX0, Register, Data);
}

#ifndef ENABLE_RX_ONLY
// Once CanTransmit() is false: bias, supply, then the output stage of the chip
static void CutTransmit(void)
{
    BK4819_WriteRegister(BK4819_REG_36, 0);
    UpdateFrontEnd();
    BK4819_WriteRegister(BK4819_REG_30, reg_30_cache & ~REG_30_PA_GAIN);
}
#endif

void BK4819_SetAGC(bool enable)
{
    uint16_t regVal = BK4819_ReadRegister(BK4819_REG_7E);
    if(!(regVal & (1 << 15)) == enable)
        return;

    BK4819_WriteRegister(BK4819_REG_7E, (regVal & ~(1 << 15) & ~(0b111 << 12))
        | (!enable << 15)   // 0  AGC fix mode
        | (3u << 12)       // 3  AGC fix index
    );

    // if(enable) {
    //  BK4819_WriteRegister(BK4819_REG_7B, 0x8420);
    // }
    // else {
    //  BK4819_WriteRegister(BK4819_REG_7B, 0x318C);

    //  BK4819_WriteRegister(BK4819_REG_7C, 0x595E);
    //  BK4819_WriteRegister(BK4819_REG_20, 0x8DEF);

    //  for (uint8_t i = 0; i < 8; i++) {
    //      //BK4819_WriteRegister(BK4819_REG_06, ((i << 13) | 0x2500u) + 0x036u);
    //      BK4819_WriteRegister(BK4819_REG_06, (i & 7) << 13 | 0x4A << 7 | 0x36);
    //  }
    // }
}

void BK4819_InitAGC(bool amModulation)
{

    /*
    // Old strategy
    BK4819_WriteRegister(BK4819_REG_13, 0x03BE);  // 0x03BE / 000000 11 101 11 110 /  -7dB
    BK4819_WriteRegister(BK4819_REG_12, 0x037B);  // 0x037B / 000000 11 011 11 011 / -24dB
    BK4819_WriteRegister(BK4819_REG_11, 0x027B);  // 0x027B / 000000 10 011 11 011 / -43dB
    BK4819_WriteRegister(BK4819_REG_10, 0x007A);  // 0x007A / 000000 00 011 11 010 / -58dB
    if(amModulation) {
        BK4819_WriteRegister(BK4819_REG_14, 0x0000);
        BK4819_WriteRegister(BK4819_REG_49, (0 << 14) | (50 << 7) | (32 << 0));
    }
    else{
        BK4819_WriteRegister(BK4819_REG_14, 0x0019);  // 0x0019 / 000000 00 000 11 001 / -79dB
        BK4819_WriteRegister(BK4819_REG_49, (0 << 14) | (84 << 7) | (56 << 0)); //0x2A38 / 00 1010100 0111000 / 84, 56
    }

    BK4819_WriteRegister(BK4819_REG_7B, 0x8420);
    */

    // New strategy
    // FM and SSB keep the profile of the stock BK4829 firmware. The AM one comes
    // from existing TK11 firmware: without it, AM overloads and whistles.

    BK4819_WriteRegister(BK4819_REG_10, 0x0318);
    BK4819_WriteRegister(BK4819_REG_11, 0x033A);
    BK4819_WriteRegister(BK4819_REG_12, 0x03DB);
    BK4819_WriteRegister(BK4819_REG_13, 0x03DF);
    BK4819_WriteRegister(BK4819_REG_14, amModulation ? 0x0000 : 0x0210);
    BK4819_WriteRegister(BK4819_REG_49, amModulation ? (50u << 7) | 32u : 0x2AB2);
    BK4819_WriteRegister(BK4819_REG_7B, 0x73DC);
}

int8_t BK4819_GetRxGain_dB(void)
{
    union {
        struct {
            uint16_t pga:3;
            uint16_t mixer:2;
            uint16_t lna:3;
            uint16_t lnaS:2;
        };
        uint16_t __raw;
    } agcGainReg;

    union {
        struct {
            uint16_t _ : 5;
            uint16_t agcSigStrength : 7;
            int16_t gainIdx : 3;
            uint16_t agcEnab : 1;
        };
        uint16_t __raw;
    } reg7e;

    reg7e.__raw = BK4819_ReadRegister(BK4819_REG_7E);
    uint8_t gainAddr = reg7e.gainIdx < 0 ? BK4819_REG_14 : BK4819_REG_10 + reg7e.gainIdx;
    agcGainReg.__raw = BK4819_ReadRegister(gainAddr);
    int8_t lnaShortTab[] = {-28, -24, -19, 0};
    int8_t lnaTab[] = {-24, -19, -14, -9, -6, -4, -2, 0};
    int8_t mixerTab[] = {-8, -6, -3, 0};
    int8_t pgaTab[] = {-33, -27, -21, -15, -9, -6, -3, 0};
    return lnaShortTab[agcGainReg.lnaS] + lnaTab[agcGainReg.lna] + mixerTab[agcGainReg.mixer] + pgaTab[agcGainReg.pga];
}

int16_t BK4819_GetRSSI_dBm(void)
{
    uint16_t rssi = BK4819_GetRSSI();
    return (rssi / 2) - 160;// - BK4819_GetRxGain_dB();
}

void BK4819_ToggleGpioOut(BK4819_GPIO_PIN_t Pin, bool bSet)
{
    if (bSet)
        gBK4819_GpioOutState |=  (0x40u >> Pin);
    else
        gBK4819_GpioOutState &= ~(0x40u >> Pin);

    if (Pin == BK4819_GPIO6_PIN2_GREEN || Pin == BK4819_GPIO5_PIN1_RED)
    {
        // The processor of the TK11 commands one LED, the green one. It also stands
        // for the red one, which blinks in sleep mode: lit while either is asked for,
        // so that the end of the sleep does not put out the LED of a reception.
        if (BK4819_IsGpioOutSet(BK4819_GPIO6_PIN2_GREEN) || BK4819_IsGpioOutSet(BK4819_GPIO5_PIN1_RED))
            GPIO_SetOutputPin(GPIO_PIN_LED_RX);
        else
            GPIO_ResetOutputPin(GPIO_PIN_LED_RX);
    }
    else
        UpdateFrontEnd();
}

bool BK4819_IsGpioOutSet(BK4819_GPIO_PIN_t Pin)
{
    return (gBK4819_GpioOutState & (0x40u >> Pin)) != 0;
}

void BK4819_SetCDCSSCodeWord(uint32_t CodeWord)
{
    // REG_51
    //
    // <15>  0
    //       1 = Enable TxCTCSS/CDCSS
    //       0 = Disable
    //
    // <14>  0
    //       1 = GPIO0Input for CDCSS
    //       0 = Normal Mode (for BK4819 v3)
    //
    // <13>  0
    //       1 = Transmit negative CDCSS code
    //       0 = Transmit positive CDCSS code
    //
    // <12>  0 CTCSS/CDCSS mode selection
    //       1 = CTCSS
    //       0 = CDCSS
    //
    // <11>  0 CDCSS 24/23bit selection
    //       1 = 24bit
    //       0 = 23bit
    //
    // <10>  0 1050HzDetectionMode
    //       1 = 1050/4 Detect Enable, CTC1 should be set to 1050/4 Hz
    //
    // <9>   0 Auto CDCSS Bw Mode
    //       1 = Disable
    //       0 = Enable
    //
    // <8>   0 Auto CTCSS Bw Mode
    //       0 = Enable
    //       1 = Disable
    //
    // <6:0> 0 CTCSS/CDCSS Tx Gain1 Tuning
    //       0   = min
    //       127 = max

    // Enable CDCSS
    // Transmit positive CDCSS code
    // CDCSS Mode
    // CDCSS 23bit
    // Enable Auto CDCSS Bw Mode
    // Enable Auto CTCSS Bw Mode
    // CTCSS/CDCSS Tx Gain1 Tuning = 51
    //
    BK4819_WriteRegister(BK4819_REG_51, 0xA033);
        // BK4819_REG_51_ENABLE_CxCSS         |
        // BK4819_REG_51_GPIO6_PIN2_NORMAL    |
        // BK4819_REG_51_TX_CDCSS_POSITIVE    |
        // BK4819_REG_51_MODE_CDCSS           |
        // BK4819_REG_51_CDCSS_23_BIT         |
        // BK4819_REG_51_1050HZ_NO_DETECTION  |
        // BK4819_REG_51_AUTO_CDCSS_BW_ENABLE |
        // BK4819_REG_51_AUTO_CTCSS_BW_ENABLE |
        // (51u << BK4819_REG_51_SHIFT_CxCSS_TX_GAIN1));

    // REG_07 <15:0>
    //
    // When <13> = 0 for CTC1
    // <12:0> = CTC1 frequency control word =
    //                          freq(Hz) * 20.64888 for XTAL 13M/26M or
    //                          freq(Hz) * 20.97152 for XTAL 12.8M/19.2M/25.6M/38.4M
    //
    // When <13> = 1 for CTC2 (Tail 55Hz Rx detection)
    // <12:0> = CTC2 (should below 100Hz) frequency control word =
    //                          25391 / freq(Hz) for XTAL 13M/26M or
    //                          25000 / freq(Hz) for XTAL 12.8M/19.2M/25.6M/38.4M
    //
    // When <13> = 2 for CDCSS 134.4Hz
    // <12:0> = CDCSS baud rate frequency (134.4Hz) control word =
    //                          freq(Hz) * 20.64888 for XTAL 13M/26M or
    //                          freq(Hz) * 20.97152 for XTAL 12.8M/19.2M/25.6M/38.4M
    //
    BK4819_WriteRegister(BK4819_REG_07, BK4819_REG_07_MODE_CTC1 | 2775u);

    // REG_08 <15:0> <15> = 1 for CDCSS high 12bit
    //               <15> = 0 for CDCSS low  12bit
    // <11:0> = CDCSShigh/low 12bit code
    //
    BK4819_WriteRegister(BK4819_REG_08, (0u << 15) | ((CodeWord >>  0) & 0x0FFF)); // LS 12-bits
    BK4819_WriteRegister(BK4819_REG_08, (1u << 15) | ((CodeWord >> 12) & 0x0FFF)); // MS 12-bits
}

void BK4819_SetCTCSSFrequency(uint32_t FreqControlWord)
{
    // REG_51 <15>  0                                 1 = Enable TxCTCSS/CDCSS           0 = Disable
    // REG_51 <14>  0                                 1 = GPIO0Input for CDCSS           0 = Normal Mode.(for BK4819v3)
    // REG_51 <13>  0                                 1 = Transmit negative CDCSS code   0 = Transmit positive CDCSScode
    // REG_51 <12>  0 CTCSS/CDCSS mode selection      1 = CTCSS                          0 = CDCSS
    // REG_51 <11>  0 CDCSS 24/23bit selection        1 = 24bit                          0 = 23bit
    // REG_51 <10>  0 1050HzDetectionMode             1 = 1050/4 Detect Enable, CTC1 should be set to 1050/4 Hz
    // REG_51 <9>   0 Auto CDCSS Bw Mode              1 = Disable                        0 = Enable.
    // REG_51 <8>   0 Auto CTCSS Bw Mode              0 = Enable                         1 = Disable
    // REG_51 <6:0> 0 CTCSS/CDCSS Tx Gain1 Tuning     0 = min                            127 = max

    uint16_t Config;
    if (FreqControlWord == 2625)
    {   // Enables 1050Hz detection mode
        // Enable TxCTCSS
        // CTCSS Mode
        // 1050/4 Detect Enable
        // Enable Auto CDCSS Bw Mode
        // Enable Auto CTCSS Bw Mode
        // CTCSS/CDCSS Tx Gain1 Tuning = 74
        //
        Config = 0x9440;   // 1 0 0 1 0 1 0 0 0 1001010
    }
    else
    {   // Enable TxCTCSS
        // CTCSS Mode
        // Enable Auto CDCSS Bw Mode
        // Enable Auto CTCSS Bw Mode
        // CTCSS/CDCSS Tx Gain1 Tuning = 74
        //
        Config = 0x9040;   // 1 0 0 1 0 0 0 0 0 1001010
    }
    BK4819_WriteRegister(BK4819_REG_51, Config);

    // REG_07 <15:0>
    //
    // When <13> = 0 for CTC1
    // <12:0> = CTC1 frequency control word =
    //                          freq(Hz) * 20.64888 for XTAL 13M/26M or
    //                          freq(Hz) * 20.97152 for XTAL 12.8M/19.2M/25.6M/38.4M
    //
    // When <13> = 1 for CTC2 (Tail RX detection)
    // <12:0> = CTC2 (should below 100Hz) frequency control word =
    //                          25391 / freq(Hz) for XTAL 13M/26M or
    //                          25000 / freq(Hz) for XTAL 12.8M/19.2M/25.6M/38.4M
    //
    // When <13> = 2 for CDCSS 134.4Hz
    // <12:0> = CDCSS baud rate frequency (134.4Hz) control word =
    //                          freq(Hz) * 20.64888 for XTAL 13M/26M or
    //                          freq(Hz) * 20.97152 for XTAL 12.8M/19.2M/25.6M/38.4M
    //
    BK4819_WriteRegister(BK4819_REG_07, BK4819_REG_07_MODE_CTC1 | (((FreqControlWord * 206488u) + 50000u) / 100000u));   // with rounding
}

// freq_10Hz is CTCSS Hz * 10
void BK4819_SetTailDetection(const uint32_t freq_10Hz)
{
    // REG_07 <15:0>
    //
    // When <13> = 0 for CTC1
    // <12:0> = CTC1 frequency control word =
    //                          freq(Hz) * 20.64888 for XTAL 13M/26M or
    //                          freq(Hz) * 20.97152 for XTAL 12.8M/19.2M/25.6M/38.4M
    //
    // When <13> = 1 for CTC2 (Tail RX detection)
    // <12:0> = CTC2 (should below 100Hz) frequency control word =
    //                          25391 / freq(Hz) for XTAL 13M/26M or
    //                          25000 / freq(Hz) for XTAL 12.8M/19.2M/25.6M/38.4M
    //
    // When <13> = 2 for CDCSS 134.4Hz
    // <12:0> = CDCSS baud rate frequency (134.4Hz) control word =
    //                          freq(Hz) * 20.64888 for XTAL 13M/26M or
    //                          freq(Hz) * 20.97152 for XTAL 12.8M/19.2M/25.6M/38.4M
    //
    BK4819_WriteRegister(BK4819_REG_07, BK4819_REG_07_MODE_CTC2 | ((253910 + (freq_10Hz / 2)) / freq_10Hz));  // with rounding
}

void BK4819_EnableVox(uint16_t VoxEnableThreshold, uint16_t VoxDisableThreshold)
{
    //VOX Algorithm
    //if (voxamp>VoxEnableThreshold)                VOX = 1;
    //else
    //if (voxamp<VoxDisableThreshold) (After Delay) VOX = 0;

    const uint16_t REG_31_Value = BK4819_ReadRegister(BK4819_REG_31);

    // 0xA000 is undocumented?
    BK4819_WriteRegister(BK4819_REG_46, 0xA000 | (VoxEnableThreshold & 0x07FF));

    // 0x1800 is undocumented?
    BK4819_WriteRegister(BK4819_REG_79, 0x1800 | (VoxDisableThreshold & 0x07FF));

    // Bottom 12 bits are undocumented, 15:12 vox disable delay *128ms
    BK4819_WriteRegister(BK4819_REG_7A, 0x289A); // vox disable delay = 128*5 = 640ms

    // Enable VOX
    BK4819_WriteRegister(BK4819_REG_31, REG_31_Value | (1u << 2));    // VOX Enable
}

void BK4819_SetFilterBandwidth(const BK4819_FilterBandwidth_t Bandwidth, const bool weak_no_different)
{
    (void)weak_no_different;

    // REG_43 on BK4829, per BK4829 Registers Table.
    //
    // <14:12> RF filter bandwidth (Apass = 0.1dB)
    //         000 = 2.0 kHz
    //         001 = 2.5 kHz
    //         010 = 3.0 kHz
    //         011 = 3.5 kHz
    //         100 = 4.0 kHz
    //         101 = 4.5 kHz
    //         110 = 5.0 kHz
    //         111 = 5.5 kHz
    // if REG_43<5> == 1, RF filter bandwidth *= 2
    //
    // <11:9> RF filter bandwidth when signal is weak (Apass = 0.1dB)
    //         000 = 2.0 kHz
    //         001 = 2.5 kHz
    //         010 = 3.0 kHz
    //         011 = 3.5 kHz
    //         100 = 4.0 kHz
    //         101 = 4.5 kHz
    //         110 = 5.0 kHz
    //         111 = 5.5 kHz
    // if REG_43<5> == 1, RF filter bandwidth *= 2
    //
    // <8:6> AF Tx LPF2 filter bandwidth (Apass = 1dB)
    //         100 = 5.5 kHz
    //         101 = 5.0 kHz
    //         110 = 4.5 kHz
    //         111 = 4.0 kHz
    //         000 = 3.0 kHz
    //         001 = 2.5 kHz
    //         010 = 2.75 kHz
    //         011 = 3.5 kHz
    //
    // <5:4> BW mode selection
    //         00 = 12.5k
    //         01 =  6.25k
    //         10 = 25k/20k
    //
    // <2> gain after FM demodulation
    //         0 = 0 dB
    //         1 = 6 dB
    //
    // <3> and <1:0> remain undocumented here.

    uint16_t val = 0;
    switch (Bandwidth)
    {
        case BK4819_FILTER_BW_WIDE: // 25kHz
            // 0x3028 = (0b011 << 12) | (0b000 << 9) | (0b000 << 6) |
            //          (0b10 << 4)  | (1 << 3)
            //        = RF 3.5 kHz and weak-RF 2.0 kHz, both doubled because
            //          bit<5> is set in 25k/20k mode => RF 7.0 kHz, weak-RF
            //          4.0 kHz, AF Tx LPF2 3.0 kHz, FM gain 0 dB.
            val = 0x3028;
            break;

        case BK4819_FILTER_BW_NARROW:   // 12.5kHz
            // 0x4048 = (0b100 << 12) | (0b000 << 9) | (0b001 << 6) |
            //          (0b00 << 4)  | (1 << 3)
            //        = RF 4.0 kHz, weak-RF 2.0 kHz, AF Tx LPF2 2.5 kHz,
            //          12.5k mode, FM gain 0 dB.
            val = 0x4048;
            break;

        case BK4819_FILTER_BW_NARROWER: // 6.25kHz
            // 0x2058 = (0b010 << 12) | (0b000 << 9) | (0b001 << 6) |
            //          (0b01 << 4)  | (1 << 3)
            //        = RF 3.0 kHz, weak-RF 2.0 kHz, AF Tx LPF2 2.5 kHz,
            //          6.25k mode, FM gain 0 dB.
            val = 0x2058;
            break;

        case BK4819_FILTER_BW_AM:   // Stock AM preset
            // 0x345C = (0b011 << 12) | (0b010 << 9) | (0b001 << 6) |
            //          (0b01 << 4)  | (1 << 3)     | (1 << 2)
            //        = RF 3.5 kHz, weak-RF 3.0 kHz, AF Tx LPF2 2.5 kHz,
            //          6.25k mode, bit<2> set. The "8.33kHz AM" label used in
            //          the codebase is functional/empirical; it does not come
            //          directly from the BW mode bits of REG_43.
            val = 0x345C;
            break;

        default:
            val = 0x5C;
            break;
    }

    BK4819_WriteRegister(BK4819_REG_43, val);
}

void BK4819_SetupPowerAmplifier(const uint8_t bias, const uint32_t frequency)
{
    // REG_36 <15:8> 0 PA Bias output 0 ~ 3.2V
    //               255 = 3.2V
    //                 0 = 0V
    //
    // REG_36 <7>    0
    //               1 = Enable PA-CTL output
    //               0 = Disable (Output 0 V)
    //
    // REG_36 <5:3>  7 PA gain 1 tuning
    //               7 = max
    //               0 = min
    //
    // REG_36 <2:0>  7 PA gain 2 tuning
    //               7 = max
    //               0 = min
    //
    //                                  280MHz       g1=1  g2=0 (-14.9dBm),  g1=4  g2=2 (0.13dBm)
    const uint8_t gain = (frequency < 28000000) ? 0x08 : 0x22;
    BK4819_SetupPowerAmplifierWithGain(bias, gain);
}

// The TK11 has its own gain in the factory calibration, as the UV-K10 Pro
void BK4819_SetupPowerAmplifierWithGain(const uint8_t bias, const uint8_t gain)
{
    const uint8_t enable = 1;
    BK4819_WriteRegister(BK4819_REG_36, (bias << 8) | (enable << 7) | (gain & 0x3Fu));
}

// The four 50 MHz rows at 0x0A0358 are identical on the two radios.
// Use the verified oscillators only. The last row extends to 780 MHz,
// but the factory switches back to direct reception at 760 MHz.
static uint32_t LocalOscillator(uint32_t frequency)
{
    static const uint32_t lo[] = {45000000u, 50000000u, 55000000u, 57000000u};
    if (frequency < HF_UPPER_LIMIT)
        return frequency + gHfIntermediate;
    if (frequency >= UHF_CONVERTER_MIN && frequency < UHF_CONVERTER_END)
        return lo[(frequency - UHF_CONVERTER_MIN) / 5000000u];
    return 0;
}

void BK4819_SetFrequency(uint32_t Frequency)
{
    const uint32_t oscillator = LocalOscillator(Frequency);
#ifndef ENABLE_RX_ONLY
    // Remove power before moving either PLL onto a receive-only path.
    if (oscillator)
        BK4819_GrantTransmit(false);
#endif
    gFrontEndFrequency = Frequency;
    UpdateFrontEnd();

    const uint32_t previous = gLocalOscillator;
    gLocalOscillator = oscillator;
    if (oscillator)
    {
        if (!gOscillatorOn)
            RX1_StartOscillator();
        else if (oscillator != previous)
            RX1_TuneOscillator();

        // For HF only the LO moves. In the UHF converter the LO stays
        // fixed within a row and RX0 must follow every step.
        if (Frequency < HF_UPPER_LIMIT)
        {
            if (previous && previous < HF_UPPER_LIMIT + gHfIntermediate)
                return;
            Frequency = gHfIntermediate;
        }
        else
            Frequency -= oscillator;
    }
    else if (gOscillatorOn)
        RX1_Sleep();

    BK4819_WriteRegister(BK4819_REG_38, (Frequency >>  0) & 0xFFFF);
    BK4819_WriteRegister(BK4819_REG_39, (Frequency >> 16) & 0xFFFF);

#ifndef ENABLE_RX_ONLY
    // Tuned out of the transmit bands during a transmission: it ends here
    if (BK4819_IsGpioOutSet(BK4819_GPIO1_PIN29_PA_ENABLE) && !CanTransmit())
        CutTransmit();
#endif
}

// 255 for both: the squelch does without the glitches
void BK4819_SetSquelchGlitch(uint8_t OpenThresh, uint8_t CloseThresh)
{
    // Glitch threshold for Squelch = close
    //
    // 0 ~ 255
    //
    BK4819_WriteRegister(BK4819_REG_4D, 0xA000 | CloseThresh);

    // REG_4E
    //
    // <15:14> 1 ???
    //
    // <13:11> 5 Squelch = open  Delay Setting
    //         0 ~ 7
    //
    // <10:9>  3 Squelch = close Delay Setting
    //         0 ~ 3
    //
    // <8>     1 ???
    //
    // <7:0>   8 Glitch threshold for Squelch = open
    //         0 ~ 255
    //
    BK4819_WriteRegister(BK4819_REG_4E,
    (1u << 14) |                  // 1 ???
    (5u << 11) |                  // 5 squelch = open  delay .. 0 ~ 7
    (3u <<  9) |                  // 3 squelch = close delay .. 0 ~ 3
    (1u <<  8) |                  // 1 ??? (matches stock BK4829)
    OpenThresh);                  // 0 ~ 255
}

void BK4819_SetSquelchNoise(uint8_t OpenThresh, uint8_t CloseThresh)
{
    // REG_4F
    //
    // <14:8> 47 Ex-noise threshold for Squelch = close
    //        0 ~ 127
    //
    // <7>    ???
    //
    // <6:0>  46 Ex-noise threshold for Squelch = open
    //        0 ~ 127
    //
    BK4819_WriteRegister(BK4819_REG_4F, ((uint16_t)CloseThresh << 8) | OpenThresh);
}

void BK4819_SetupSquelch(
        uint8_t SquelchOpenRSSIThresh,
        uint8_t SquelchCloseRSSIThresh,
        uint8_t SquelchOpenNoiseThresh,
        uint8_t SquelchCloseNoiseThresh,
        uint8_t SquelchCloseGlitchThresh,
        uint8_t SquelchOpenGlitchThresh)
{
    // REG_70
    //
    // <15>   0 Enable TONE1
    //        1 = Enable
    //        0 = Disable
    //
    // <14:8> 0 TONE1 tuning gain
    //        0 ~ 127
    //
    // <7>    0 Enable TONE2
    //        1 = Enable
    //        0 = Disable
    //
    // <6:0>  0 TONE2/FSK tuning gain
    //        0 ~ 127
    //
    BK4819_WriteRegister(BK4819_REG_70, 0);

    BK4819_SetSquelchGlitch(SquelchOpenGlitchThresh, SquelchCloseGlitchThresh);

    BK4819_SetSquelchNoise(SquelchOpenNoiseThresh, SquelchCloseNoiseThresh);

    // REG_78
    //
    // <15:8> 72 RSSI threshold for Squelch = open    0.5dB/step
    //
    // <7:0>  70 RSSI threshold for Squelch = close   0.5dB/step
    //
    BK4819_WriteRegister(BK4819_REG_78, ((uint16_t)SquelchOpenRSSIThresh   << 8) | SquelchCloseRSSIThresh);

    BK4819_SetAF(BK4819_AF_MUTE);

    BK4819_RX_TurnOn();
}

void BK4819_SetAF(BK4819_AF_Type_t AF)
{
    // AF Output Inverse Mode = Inverse
    // Undocumented bits 0x2040
    //
    BK4819_WriteRegister(BK4819_REG_47, 0x6042 | (AF << 8));
    // BK4819_WriteRegister(BK4819_REG_47, (6u << 12) | (AF << 8) | (1u << 6));
}

void BK4819_SetRegValue(RegisterSpec s, uint16_t v) {
  uint16_t reg = BK4819_ReadRegister(s.num);
  reg &= ~(s.mask << s.offset);
  BK4819_WriteRegister(s.num, reg | (v << s.offset));
}

void BK4819_RX_TurnOn(void)
{
    // DSP Voltage Setting = 1
    // ANA LDO = 2.7v
    // VCO LDO = 2.7v
    // RF LDO  = 2.7v
    // PLL LDO = 2.7v
    // ANA LDO bypass
    // VCO LDO bypass
    // RF LDO  bypass
    // PLL LDO bypass
    // Reserved bit is 1 instead of 0
    // Enable  DSP
    // Enable  XTAL
    // Enable  Band Gap
    //
    if (gLocalOscillator && !gOscillatorOn)
        RX1_StartOscillator();

    BK4819_WriteRegister(BK4819_REG_37, 0x9F1F);  // 0001111100001111

    // Turn off everything
    BK4819_WriteRegister(BK4819_REG_30, 0);


    BK4819_WriteRegister(BK4819_REG_30, 0xBFF1);
        // BK4819_REG_30_ENABLE_VCO_CALIB |
        // BK4819_REG_30_DISABLE_UNKNOWN |
        // BK4819_REG_30_ENABLE_RX_LINK |
        // BK4819_REG_30_ENABLE_AF_DAC |
        // BK4819_REG_30_ENABLE_DISC_MODE |
        // BK4819_REG_30_ENABLE_PLL_VCO |
        // BK4819_REG_30_DISABLE_PA_GAIN |
        // BK4819_REG_30_DISABLE_MIC_ADC |
        // BK4819_REG_30_DISABLE_TX_DSP |
        // BK4819_REG_30_ENABLE_RX_DSP );
}

void BK4819_PickRXFilterPathBasedOnFrequency(uint32_t Frequency)
{
    // Both at once: if none was set in between, UpdateFrontEnd() would cut the
    // supply of the receiver for a moment.
    gBK4819_GpioOutState &= ~((0x40u >> BK4819_GPIO4_PIN32_VHF_LNA) | (0x40u >> BK4819_GPIO3_PIN31_UHF_LNA));

    if (Frequency != 0xFFFFFFFF)        // that one means none
    {
        gBK4819_GpioOutState |= 0x40u >> (Frequency < 28000000 ? BK4819_GPIO4_PIN32_VHF_LNA : BK4819_GPIO3_PIN31_UHF_LNA);
        gFrontEndFrequency = Frequency;
    }

    UpdateFrontEnd();
}

void BK4819_DisableScramble(void)
{
    const uint16_t Value = BK4819_ReadRegister(BK4819_REG_31);
    BK4819_WriteRegister(BK4819_REG_31, Value & ~(1u << 1));
    BK4819_WriteRegister(BK4819_REG_2B, 0);
}

void BK4819_EnableScramble(uint8_t Type)
{
    uint16_t Value = BK4819_ReadRegister(BK4819_REG_31);
    BK4819_WriteRegister(BK4819_REG_31, Value | (1u << 1));

    BK4819_WriteRegister(BK4819_REG_71, 0x68DC + (Type * 1032));   // 0110 1000 1101 1100

    Value = BK4819_ReadRegister(BK4819_REG_2B);
    BK4819_WriteRegister(BK4819_REG_2B, Value | 1);
}

bool BK4819_CompanderEnabled(void)
{
    return (BK4819_ReadRegister(BK4819_REG_31) & (1u << 3)) ? true : false;
}

void BK4819_SetCompander(const unsigned int mode)
{
    // mode 0 .. OFF
    // mode 1 .. TX
    // mode 2 .. RX
    // mode 3 .. TX and RX
    //
    // On the BK4829, REG_31<3> is the only compander control and its built-in
    // settings match the BK4819 ones. REG_28/REG_29 are not compander
    // registers here: they hold the RX/TX AF noise gate (<8> enable, <7:0>
    // level) and the HPF1 filter (<11:9>): BK4819_SetCompander() leaves them
    // untouched; REG_28<8> is managed by radio.c (SetRxG). radio.c passes
    // mode 0 whenever the compander does not apply to the current direction
    // (RX or TX).

    const uint16_t r31 = BK4819_ReadRegister(BK4819_REG_31);

    if (mode == 0)
        BK4819_WriteRegister(BK4819_REG_31, r31 & ~(1u << 3));
    else
        BK4819_WriteRegister(BK4819_REG_31, r31 | (1u << 3));
}

void BK4819_DisableVox(void)
{
    const uint16_t Value = BK4819_ReadRegister(BK4819_REG_31);
    BK4819_WriteRegister(BK4819_REG_31, Value & 0xFFFB);
}

void BK4819_DisableDTMF(void)
{
    BK4819_WriteRegister(BK4819_REG_24, 0);
}

void BK4819_EnableDTMF(void)
{
    // no idea what this does
    BK4819_WriteRegister(BK4819_REG_21, 0x06D8);        // 0000 0110 1101 1000

    // REG_24
    //
    // <15>   1  ???
    //
    // <14:7> 24 Threshold
    //
    // <6>    1  ???
    //
    // <5>    0  DTMF/SelCall enable
    //        1 = Enable
    //        0 = Disable
    //
    // <4>    1  DTMF or SelCall detection mode
    //        1 = for DTMF
    //        0 = for SelCall
    //
    // <3:0>  14 Max symbol number for SelCall detection
    //
//  const uint16_t threshold = 24;    // default, but doesn't decode non-QS radios
    const uint16_t threshold = 130;   // but 128 ~ 247 does
    BK4819_WriteRegister(BK4819_REG_24,                      // 1 00011000 1 1 1 1110
        (1u        << BK4819_REG_24_SHIFT_UNKNOWN_15) |
        (threshold << BK4819_REG_24_SHIFT_THRESHOLD)  |      // 0 ~ 255
        (1u        << BK4819_REG_24_SHIFT_UNKNOWN_6)  |
                      BK4819_REG_24_ENABLE            |
                      BK4819_REG_24_SELECT_DTMF       |
        (15u       << BK4819_REG_24_SHIFT_MAX_SYMBOLS));     // 0 ~ 15
}

void BK4819_PrepareToPlayTone(bool bTuningGainSwitch)
{
    uint16_t ToneConfig = BK4819_REG_70_ENABLE_TONE1;

    BK4819_EnterTxMute();
    BK4819_SetAF(BK4819_AF_BEEP);

    if (bTuningGainSwitch == 0)
        ToneConfig |=  96u << BK4819_REG_70_SHIFT_TONE1_TUNING_GAIN;
    else
        ToneConfig |= 28u << BK4819_REG_70_SHIFT_TONE1_TUNING_GAIN;
    BK4819_WriteRegister(BK4819_REG_70, ToneConfig);

    BK4819_WriteRegister(BK4819_REG_30, 0);
    BK4819_WriteRegister(BK4819_REG_30, BK4819_REG_30_ENABLE_AF_DAC | BK4819_REG_30_ENABLE_DISC_MODE | BK4819_REG_30_ENABLE_TX_DSP);
}

void BK4819_PlayTone(uint16_t Frequency, bool bTuningGainSwitch)
{
    BK4819_PrepareToPlayTone(bTuningGainSwitch);

    BK4819_WriteRegister(BK4819_REG_71, scale_freq(Frequency));
}

void BK4819_PlayToneRaw(const unsigned int tone_Hz, const unsigned int delay) {
    BK4819_WriteRegister(BK4819_REG_71, scale_freq(tone_Hz));

    BK4819_ExitTxMute();
    SYSTEM_DelayMs(delay);
    BK4819_EnterTxMute();
}

// level 0 ~ 127
void BK4819_PlaySingleTone(const unsigned int tone_Hz, const unsigned int delay, const unsigned int level, const bool play_speaker)
{
    BK4819_EnterTxMute();

    if (play_speaker)
    {
        AUDIO_AudioPathOn();
        BK4819_SetAF(BK4819_AF_BEEP);
    }
    else
        BK4819_SetAF(BK4819_AF_MUTE);


    BK4819_WriteRegister(BK4819_REG_70, BK4819_REG_70_ENABLE_TONE1 | ((level & 0x7f) << BK4819_REG_70_SHIFT_TONE1_TUNING_GAIN));

    BK4819_EnableTXLink();
    SYSTEM_DelayMs(50);

    BK4819_PlayToneRaw(tone_Hz, delay);

    if (play_speaker)
    {
        AUDIO_AudioPathOff();
        BK4819_SetAF(BK4819_AF_MUTE);
    }

    BK4819_WriteRegister(BK4819_REG_70, 0x0000);
    BK4819_WriteRegister(BK4819_REG_30, 0xC1FE);
    BK4819_ExitTxMute();
}

void BK4819_EnterTxMute(void)
{
    BK4819_WriteRegister(BK4819_REG_50, 0xBB18);
}

void BK4819_ExitTxMute(void)
{
    BK4819_WriteRegister(BK4819_REG_50, 0x3B18);
}

void BK4819_Sleep(void)
{
    if (gOscillatorOn)
        RX1_Sleep();        // BK4819_RX_TurnOn() starts it again

    BK4819_WriteRegister(BK4819_REG_30, 0);
    BK4819_WriteRegister(BK4819_REG_37, 0x1D00);
}

void BK4819_TurnsOffTones_TurnsOnRX(void)
{
    BK4819_WriteRegister(BK4819_REG_70, 0);
    BK4819_SetAF(BK4819_AF_MUTE);

    BK4819_ExitTxMute();

    BK4819_WriteRegister(BK4819_REG_30, 0);
    BK4819_WriteRegister(BK4819_REG_30,
        BK4819_REG_30_ENABLE_VCO_CALIB |
        BK4819_REG_30_ENABLE_RX_LINK   |
        BK4819_REG_30_ENABLE_AF_DAC    |
        BK4819_REG_30_ENABLE_DISC_MODE |
        BK4819_REG_30_ENABLE_PLL_VCO   |
        BK4819_REG_30_ENABLE_RX_DSP);
}

#if defined(ENABLE_AIRCOPY) || defined(ENABLE_FEAT_F4HWN_OVERLAY_APPS)
    // AirCopy runs at 1200 bps. Every 2400 path was tried and abandoned:
    //  - plain FSK 2.4K: doubling REG_72 (0x60CA) broke the modulation; REG_58
    //    <3:1>=100 alone only widened the RX filter (RX-only) without raising the
    //    TX rate;
    //  - FFSK1200/2400 (REG_58 mode 011, 0x70C9): nothing transmitted.
    // The BK4829 Application Notes state the 2400 variants (FSK2400 / MDC2400)
    // require Beken's proprietary macros, i.e. extra register config the public
    // datasheet does not expose — the documented mode bits alone are not enough.
    // The throughput win therefore comes from multi-block framing, not 2400 bps.
    void BK4819_SetupAircopy(void)
    {
        BK4819_WriteRegister(BK4819_REG_70, 0x00C3);    // Enable Tone2, tuning gain 48
        BK4819_WriteRegister(BK4819_REG_72, 0x3065);    // Tone2 baudrate 1200
        BK4819_WriteRegister(BK4819_REG_58, 0x00C1);    // FSK Enable, FSK 1.2K RX Bandwidth, Preamble 0xAA or 0x55, RX Gain 0, RX Mode
                                                        // (FSK1.2K, FSK2.4K Rx and NOAA SAME Rx), TX Mode FSK 1.2K and FSK 2.4K Tx
        BK4819_WriteRegister(BK4819_REG_5C, 0x5665);    // Enable CRC among other things we don't know yet
        BK4819_WriteRegister(BK4819_REG_5D, 0x4700);    // FSK Data Length 72 Bytes (0xabcd + 2 byte length + 64 byte payload + 2 byte CRC + 0xdcba)
        BK4819_WriteRegister(0x5E, 0x3204);
    }
#endif

void BK4819_ResetFSK(void)
{
    BK4819_WriteRegister(BK4819_REG_3F, 0x0000);        // Disable interrupts
    BK4819_WriteRegister(BK4819_REG_59, 0x0068);        // Sync length 4 bytes, 7 byte preamble

    SYSTEM_DelayMs(30);

    BK4819_Idle();
}

void BK4819_Idle(void)
{
    BK4819_WriteRegister(BK4819_REG_30, 0x0000);
}

#ifdef ENABLE_BYP_RAW_DEMODULATORS
void BK4819_EnterBypass(void)
{
    // Keep AF output on normal path (REG_47 mode 0x1 is documented on BK4829).
    BK4819_SetAF(BK4819_AF_FM);

    // Bypass all AF filters (Rx + Tx) as recommended for digital bypass mode.
    // REG_2B:
    //  bit10: Disable AF Rx HPF300
    //  bit 9: Disable AF Rx LPF3K
    //  bit 8: Disable AF Rx de-emphasis
    //  bit 2: Disable AF Tx HPF300
    //  bit 1: Disable AF Tx LPF1
    //  bit 0: Disable AF Tx pre-emphasis
    uint16_t reg2b = BK4819_ReadRegister(BK4819_REG_2B);
    reg2b |= (1u << 10) | (1u << 9) | (1u << 8) | (1u << 2) | (1u << 1) | (1u << 0);
    BK4819_WriteRegister(BK4819_REG_2B, reg2b);

    // Keep AGC/AFC behavior aligned with FM-like bypass experiments.
    BK4819_SetRegValue(afcDisableRegSpec, false);
}

void BK4819_EnterRaw(void)
{
    // Keep AF output on a documented mode.
    BK4819_SetAF(BK4819_AF_FM);

    // RAW profile: bypass RX AF filters only, keep TX filter path unchanged.
    // REG_2B:
    //  bit10: Disable AF Rx HPF300
    //  bit 9: Disable AF Rx LPF3K
    //  bit 8: Disable AF Rx de-emphasis
    uint16_t reg2b = BK4819_ReadRegister(BK4819_REG_2B);
    reg2b |= (1u << 10) | (1u << 9) | (1u << 8);
    reg2b &= ~((1u << 2) | (1u << 1) | (1u << 0));
    BK4819_WriteRegister(BK4819_REG_2B, reg2b);

    // RAW profile keeps AFC disabled to preserve discriminator-like behavior.
    BK4819_SetRegValue(afcDisableRegSpec, true);
}
#endif

void BK4819_ExitBypass(void)
{
    BK4819_SetAF(BK4819_AF_MUTE);

#ifdef ENABLE_BYP_RAW_DEMODULATORS
    // Restore normal AF filters.
    uint16_t reg2b = BK4819_ReadRegister(BK4819_REG_2B);
    reg2b &= ~((1u << 10) | (1u << 9) | (1u << 8) | (1u << 2) | (1u << 1) | (1u << 0));
    BK4819_WriteRegister(BK4819_REG_2B, reg2b);
#endif

    // Keep existing REG_7E logic from your current implementation.
    uint16_t regVal = BK4819_ReadRegister(BK4819_REG_7E);
    BK4819_WriteRegister(BK4819_REG_7E, (regVal & ~(0b111 << 3)) | (5u << 3));
}

void BK4819_PrepareTransmit(void)
{
    BK4819_ExitBypass();
    BK4819_ExitTxMute();
    BK4819_TxOn_Beep();
}

#ifndef ENABLE_RX_ONLY
// Nothing can transmit without it, see CanTransmit()
void BK4819_GrantTransmit(bool Granted)
{
    if (Granted == gTransmitGranted)
        return;

    gTransmitGranted = Granted;

    if (!Granted)
        CutTransmit();
}
#endif

void BK4819_TxOn_Beep(void)
{
    BK4819_WriteRegister(BK4819_REG_36, 0);
    BK4819_WriteRegister(BK4819_REG_37, 0x9D1F);
    BK4819_WriteRegister(BK4819_REG_52, 0x028F);
    BK4819_WriteRegister(BK4819_REG_30, 0x0000);
    BK4819_WriteRegister(BK4819_REG_30, 0xC1FE);
}

void BK4819_ExitSubAu(void)
{
    // REG_51
    //
    // <15>  0
    //       1 = Enable TxCTCSS/CDCSS
    //       0 = Disable
    //
    // <14>  0
    //       1 = GPIO0Input for CDCSS
    //       0 = Normal Mode (for BK4819 v3)
    //
    // <13>  0
    //       1 = Transmit negative CDCSS code
    //       0 = Transmit positive CDCSS code
    //
    // <12>  0 CTCSS/CDCSS mode selection
    //       1 = CTCSS
    //       0 = CDCSS
    //
    // <11>  0 CDCSS 24/23bit selection
    //       1 = 24bit
    //       0 = 23bit
    //
    // <10>  0 1050HzDetectionMode
    //       1 = 1050/4 Detect Enable, CTC1 should be set to 1050/4 Hz
    //
    // <9>   0 Auto CDCSS Bw Mode
    //       1 = Disable
    //       0 = Enable
    //
    // <8>   0 Auto CTCSS Bw Mode
    //       0 = Enable
    //       1 = Disable
    //
    // <6:0> 0 CTCSS/CDCSS Tx Gain1 Tuning
    //       0   = min
    //       127 = max
    //
    BK4819_WriteRegister(BK4819_REG_51, 0x0000);
}

void BK4819_Conditional_RX_TurnOn_and_GPIO6_Enable(void)
{
    if (gRxIdleMode)
    {
        BK4819_ToggleGpioOut(BK4819_GPIO0_PIN28_RX_ENABLE, true);
        BK4819_RX_TurnOn();
    }
}

void BK4819_EnterDTMF_TX(bool bLocalLoopback)
{
    BK4819_EnableDTMF();
    BK4819_EnterTxMute();
    BK4819_SetAF(bLocalLoopback ? BK4819_AF_BEEP : BK4819_AF_MUTE);

    BK4819_WriteRegister(BK4819_REG_70, 0xC3C3);
        // BK4819_REG_70_MASK_ENABLE_TONE1                |
        // (DTMF_TONE1_GAIN << BK4819_REG_70_SHIFT_TONE1_TUNING_GAIN) |
        // BK4819_REG_70_MASK_ENABLE_TONE2                |
        // (DTMF_TONE2_GAIN << BK4819_REG_70_SHIFT_TONE2_TUNING_GAIN));

    // TODO: Delete?
    BK4819_EnableTXLink();
}

void BK4819_ExitDTMF_TX(bool bKeep)
{
    BK4819_EnterTxMute();
    BK4819_SetAF(BK4819_AF_MUTE);
    BK4819_WriteRegister(BK4819_REG_70, 0x0000);
    BK4819_DisableDTMF();
    BK4819_WriteRegister(BK4819_REG_30, 0xC1FE);
    if (!bKeep)
        BK4819_ExitTxMute();
}

void BK4819_EnableTXLink(void)
{
    BK4819_WriteRegister(BK4819_REG_30,
        BK4819_REG_30_ENABLE_VCO_CALIB |
        BK4819_REG_30_ENABLE_UNKNOWN   |
        BK4819_REG_30_DISABLE_RX_LINK  |
        BK4819_REG_30_ENABLE_AF_DAC    |
        BK4819_REG_30_ENABLE_DISC_MODE |
        BK4819_REG_30_ENABLE_PLL_VCO   |
        BK4819_REG_30_ENABLE_PA_GAIN   |
        BK4819_REG_30_DISABLE_MIC_ADC  |
        BK4819_REG_30_ENABLE_TX_DSP    |
        BK4819_REG_30_DISABLE_RX_DSP);
}

void BK4819_PlayDTMF(char Code)
{

    struct DTMF_TonePair {
        uint16_t tone1;
        uint16_t tone2;
    };

    const struct DTMF_TonePair tones[] = {
        {941, 1336},
        {697, 1209},
        {697, 1336},
        {697, 1477},
        {770, 1209},
        {770, 1336},
        {770, 1477},
        {852, 1209},
        {852, 1336},
        {852, 1477},
        {697, 1633},
        {770, 1633},
        {852, 1633},
        {941, 1633},
        {941, 1209},
        {941, 1477},
    };


    const struct DTMF_TonePair *pSelectedTone = NULL;
    switch (Code)
    {
        case '0'...'9': pSelectedTone = &tones[0  + Code - '0']; break;
        case 'A'...'D': pSelectedTone = &tones[10 + Code - 'A']; break;
        case '*': pSelectedTone = &tones[14]; break;
        case '#': pSelectedTone = &tones[15]; break;
        default: pSelectedTone = NULL;
    }

    if (pSelectedTone) {
        BK4819_WriteRegister(BK4819_REG_71, (((uint32_t)pSelectedTone->tone1 * 103244) + 5000) / 10000);   // with rounding
        BK4819_WriteRegister(BK4819_REG_72, (((uint32_t)pSelectedTone->tone2 * 103244) + 5000) / 10000);   // with rounding
    }
}

void BK4819_PlayDTMFString(const char *pString, bool bDelayFirst, uint16_t FirstCodePersistTime, uint16_t HashCodePersistTime, uint16_t CodePersistTime, uint16_t CodeInternalTime)
{
    unsigned int i;

    if (pString == NULL)
        return;

    for (i = 0; pString[i]; i++)
    {
        uint16_t Delay;
        BK4819_PlayDTMF(pString[i]);
        BK4819_ExitTxMute();
        if (bDelayFirst && i == 0)
            Delay = FirstCodePersistTime;
        else
        if (pString[i] == '*' || pString[i] == '#')
            Delay = HashCodePersistTime;
        else
            Delay = CodePersistTime;
        SYSTEM_DelayMs(Delay);
        BK4819_EnterTxMute();
        SYSTEM_DelayMs(CodeInternalTime);
    }
}

void BK4819_TransmitTone(bool bLocalLoopback, uint32_t Frequency)
{
    BK4819_EnterTxMute();

    // REG_70
    //
    // <15>   0 Enable TONE1
    //        1 = Enable
    //        0 = Disable
    //
    // <14:8> 0 TONE1 tuning gain
    //        0 ~ 127
    //
    // <7>    0 Enable TONE2
    //        1 = Enable
    //        0 = Disable
    //
    // <6:0>  0 TONE2/FSK amplitude
    //        0 ~ 127
    //
    // set the tone amplitude
    //
    BK4819_WriteRegister(BK4819_REG_70, BK4819_REG_70_MASK_ENABLE_TONE1 | (66u << BK4819_REG_70_SHIFT_TONE1_TUNING_GAIN));

    BK4819_WriteRegister(BK4819_REG_71, scale_freq(Frequency));

    BK4819_SetAF(bLocalLoopback ? BK4819_AF_BEEP : BK4819_AF_MUTE);

    BK4819_EnableTXLink();

    SYSTEM_DelayMs(50);

    BK4819_ExitTxMute();
}

void BK4819_GenTail(uint8_t Tail)
{
    // REG_52
    //
    // <15>    0 Enable 120/180/240 degree shift CTCSS or 134.4Hz Tail when CDCSS mode
    //         0 = Normal
    //         1 = Enable
    //
    // <14:13> 0 CTCSS tail mode selection (only valid when REG_52 <15> = 1)
    //         00 = for 134.4Hz CTCSS Tail when CDCSS mode
    //         01 = CTCSS0 120° phase shift
    //         10 = CTCSS0 180° phase shift
    //         11 = CTCSS0 240° phase shift
    //
    // <12>    0 CTCSSDetectionThreshold Mode
    //         1 = ~0.1%
    //         0 =  0.1 Hz
    //
    // <11:6>  0x0A CTCSS found detect threshold
    //
    // <5:0>   0x0F CTCSS lost  detect threshold

    // REG_07 <15:0>
    //
    // When <13> = 0 for CTC1
    // <12:0> = CTC1 frequency control word =
    //                          freq(Hz) * 20.64888 for XTAL 13M/26M or
    //                          freq(Hz) * 20.97152 for XTAL 12.8M/19.2M/25.6M/38.4M
    //
    // When <13> = 1 for CTC2 (Tail 55Hz Rx detection)
    // <12:0> = CTC2 (should below 100Hz) frequency control word =
    //                          25391 / freq(Hz) for XTAL 13M/26M or
    //                          25000 / freq(Hz) for XTAL 12.8M/19.2M/25.6M/38.4M
    //
    // When <13> = 2 for CDCSS 134.4Hz
    // <12:0> = CDCSS baud rate frequency (134.4Hz) control word =
    //                          freq(Hz) * 20.64888 for XTAL 13M/26M or
    //                          freq(Hz)*20.97152 for XTAL 12.8M/19.2M/25.6M/38.4M

    if (Tail <= 3)
        // 0: 134.4Hz CTCSS Tail
        // 1: 120° phase shift
        // 2: 180° phase shift
        // 3: 240° phase shift
        // Bit 15 (0x8000) must be set to enable the CTCSS/134.4Hz tail generation.
        // Without it no turn-off tone is emitted at end of TX, leaving a DCS squelch tail.
        BK4819_WriteRegister(BK4819_REG_52, 0x828F | (Tail << 13));
    else if (Tail == 4)
        // 4: 55Hz tone freq
        BK4819_WriteRegister(BK4819_REG_07, 0x046F);
}

void BK4819_PlayCDCSSTail(void)
{
    BK4819_GenTail(0);     // CTC134
    BK4819_WriteRegister(BK4819_REG_51, 0x8040); // 1 0 0 0 0 0 0 0  0  1001010
}

void BK4819_PlayCTCSSTail(void)
{
    #ifdef ENABLE_CTCSS_TAIL_PHASE_SHIFT
        BK4819_GenTail(2);       // 180° phase shift
    #else
        BK4819_GenTail(4);       // 55Hz tone freq
    #endif

    // REG_51
    //
    // <15>  0
    //       1 = Enable TxCTCSS/CDCSS
    //       0 = Disable
    //
    // <14>  0
    //       1 = GPIO0Input for CDCSS
    //       0 = Normal Mode (for BK4819 v3)
    //
    // <13>  0
    //       1 = Transmit negative CDCSS code
    //       0 = Transmit positive CDCSS code
    //
    // <12>  0 CTCSS/CDCSS mode selection
    //       1 = CTCSS
    //       0 = CDCSS
    //
    // <11>  0 CDCSS 24/23bit selection
    //       1 = 24bit
    //       0 = 23bit
    //
    // <10>  0 1050HzDetectionMode
    //       1 = 1050/4 Detect Enable, CTC1 should be set to 1050/4 Hz
    //
    // <9>   0 Auto CDCSS Bw Mode
    //       1 = Disable
    //       0 = Enable
    //
    // <8>   0 Auto CTCSS Bw Mode
    //       0 = Enable
    //       1 = Disable
    //
    // <6:0> 0 CTCSS/CDCSS Tx Gain1 Tuning
    //       0   = min
    //       127 = max

    BK4819_WriteRegister(BK4819_REG_51, 0x9040); // 1 0 0 1 0 0 0 0  0  1001010
}

uint16_t BK4819_GetRSSI(void)
{
    return BK4819_ReadRegister(BK4819_REG_67) & 0x01FF;
}

uint8_t  BK4819_GetGlitchIndicator(void)
{
    return BK4819_ReadRegister(BK4819_REG_63) & 0x00FF;
}

uint8_t  BK4819_GetExNoiceIndicator(void)
{
    return BK4819_ReadRegister(BK4819_REG_65) & 0x007F;
}

uint16_t BK4819_GetVoiceAmplitudeOut(void)
{
    return BK4819_ReadRegister(BK4819_REG_64);
}

uint8_t BK4819_GetAfTxRx(void)
{
    return BK4819_ReadRegister(BK4819_REG_6F) & 0x003F;
}

void BK4819_SetRxAudioGain(void) {
    BK4819_WriteRegister(BK4819_REG_48,
        (11u << 12)                |     // ??? .. 0 ~ 15, doesn't seem to make any difference
        ( 0u << 10)                |     // AF Rx Gain-1
        (gEeprom.VOLUME_GAIN << 4) |     // AF Rx Gain-2
        (gEeprom.DAC_GAIN    << 0));     // AF DAC Gain (after Gain-1 and Gain-2)
}

// Calls in a row without a result: the frequency search asks every 10 ms
static uint8_t gFrequencyScanCalls;

bool BK4819_GetFrequencyScanResult(uint32_t *pFrequency)
{
    // The filters only let one band through, and the frequency is not known yet: as
    // the original firmware, listen to the next band when nothing came for 1.28 s.
    static const uint32_t Bands[] = {43000000, 14500000, 5000000};
    static uint8_t        band;

    const uint16_t High     = BK4819_ReadRegister(BK4819_REG_0D);
    const bool     Finished = (High & 0x8000) == 0;
    if (Finished)
    {
        const uint16_t Low = BK4819_ReadRegister(BK4819_REG_0E);
        *pFrequency = (uint32_t)((High & 0x7FF) << 16) | Low;
    }
    else if (++gFrequencyScanCalls >= 128)
    {
        const uint16_t previous = gFrontEnd[0];

        gFrequencyScanCalls = 0;
        for (unsigned int i = 0; i < 2 && gFrontEnd[0] == previous; i++)    // not the same band again
        {
            band = (band + 1) % ARRAY_SIZE(Bands);
            BK4819_PickRXFilterPathBasedOnFrequency(Bands[band]);
        }
    }
    return Finished;
}

BK4819_CssScanResult_t BK4819_GetCxCSSScanResult(uint32_t *pCdcssFreq, uint16_t *pCtcssFreq)
{
    uint16_t Low;
    uint16_t High = BK4819_ReadRegister(BK4819_REG_69);

    if ((High & 0x8000) == 0)
    {
        Low         = BK4819_ReadRegister(BK4819_REG_6A);
        *pCdcssFreq = ((High & 0xFFF) << 12) | (Low & 0xFFF);
        return BK4819_CSS_RESULT_CDCSS;
    }

    Low = BK4819_ReadRegister(BK4819_REG_68);

    if ((Low & 0x8000) == 0)
    {
        *pCtcssFreq = ((Low & 0x1FFF) * 4843) / 10000;
        return BK4819_CSS_RESULT_CTCSS;
    }

    return BK4819_CSS_RESULT_NOT_FOUND;
}

void BK4819_SetFrequencyScan(bool enable)
{
    // REG_32
    //
    // <15:14> 0 frequency scan time
    //         0 = 0.2 sec
    //         1 = 0.4 sec
    //         2 = 0.8 sec
    //         3 = 1.6 sec
    //
    // <13:1>  ???
    //
    // <0>     0 frequency scan enable
    //         1 = enable
    //         0 = disable
    //
    gFrequencyScanCalls = 0;
    BK4819_WriteRegister(BK4819_REG_32,
        (  0u << 14) |          // 0 frequency scan Time
        (290u <<  1) |          // ???
        (enable ? 1u : 0u));    // frequency scan (1: enable | 0: disable)
}

void BK4819_SetScanFrequency(uint32_t Frequency)
{
    BK4819_SetFrequency(Frequency);

    // REG_51
    //
    // <15>  0
    //       1 = Enable TxCTCSS/CDCSS
    //       0 = Disable
    //
    // <14>  0
    //       1 = GPIO0Input for CDCSS
    //       0 = Normal Mode (for BK4819 v3)
    //
    // <13>  0
    //       1 = Transmit negative CDCSS code
    //       0 = Transmit positive CDCSS code
    //
    // <12>  0 CTCSS/CDCSS mode selection
    //       1 = CTCSS
    //       0 = CDCSS
    //
    // <11>  0 CDCSS 24/23bit selection
    //       1 = 24bit
    //       0 = 23bit
    //
    // <10>  0 1050HzDetectionMode
    //       1 = 1050/4 Detect Enable, CTC1 should be set to 1050/4 Hz
    //
    // <9>   0 Auto CDCSS Bw Mode
    //       1 = Disable
    //       0 = Enable
    //
    // <8>   0 Auto CTCSS Bw Mode
    //       0 = Enable
    //       1 = Disable
    //
    // <6:0> 0 CTCSS/CDCSS Tx Gain1 Tuning
    //       0   = min
    //       127 = max
    //
    BK4819_WriteRegister(BK4819_REG_51,
        BK4819_REG_51_DISABLE_CxCSS         |
        BK4819_REG_51_GPIO6_PIN2_NORMAL     |
        BK4819_REG_51_TX_CDCSS_POSITIVE     |
        BK4819_REG_51_MODE_CDCSS            |
        BK4819_REG_51_CDCSS_23_BIT          |
        BK4819_REG_51_1050HZ_NO_DETECTION   |
        BK4819_REG_51_AUTO_CDCSS_BW_DISABLE |
        BK4819_REG_51_AUTO_CTCSS_BW_DISABLE);

    BK4819_RX_TurnOn();
}

void BK4819_Disable(void)
{
    BK4819_WriteRegister(BK4819_REG_30, 0);
}

void BK4819_StopScan(void)
{
    BK4819_SetFrequencyScan(false);
    BK4819_Disable();
}

uint8_t BK4819_GetDTMF_5TONE_Code(void)
{
    return (BK4819_ReadRegister(BK4819_REG_0B) >> 8) & 0x0F;
}

uint8_t BK4819_GetCDCSSCodeType(void)
{
    return (BK4819_ReadRegister(BK4819_REG_0C) >> 14) & 3u;
}

uint8_t BK4819_GetCTCShift(void)
{
    return (BK4819_ReadRegister(BK4819_REG_0C) >> 12) & 3u;
}

uint8_t BK4819_GetCTCType(void)
{
    return (BK4819_ReadRegister(BK4819_REG_0C) >> 10) & 3u;
}

void BK4819_SendFSKData(uint16_t *pData, uint8_t words)
{
    unsigned int i;
    // TX-finished poll ceiling (units of 5 ms). It must exceed the on-air time of
    // the whole frame or a large frame gets cut off mid-transmission. At 1200 bps
    // one word (16 bits) takes ~13 ms (~3 ticks); +100 ticks of margin covers the
    // preamble/sync/CRC. A 100-word frame (~1.4 s) needs ~280 ticks, not the 200
    // (1 s) that only ever sufficed for the legacy 36-word frame.
    uint16_t Timeout = (uint16_t)words * 3u + 100u;

    SYSTEM_DelayMs(30);

    BK4819_WriteRegister(BK4819_REG_3F, BK4819_REG_3F_FSK_TX_FINISHED);
    BK4819_WriteRegister(BK4819_REG_59, 0x8068);
    BK4819_WriteRegister(BK4819_REG_59, 0x0068);

    // The FSK Data Length (REG_5D) is programmed by the caller before this call
    // so `words` here must match it; the whole frame fits the 128-word TX FIFO.
    for (i = 0; i < words; i++)
        BK4819_WriteRegister(BK4819_REG_5F, pData[i]);

    SYSTEM_DelayMs(20);

    BK4819_WriteRegister(BK4819_REG_59, 0x2868);

    while (Timeout-- && (BK4819_ReadRegister(BK4819_REG_0C) & 1u) == 0)
        SYSTEM_DelayMs(5);

    BK4819_WriteRegister(BK4819_REG_02, 0);

    SYSTEM_DelayMs(30);

    BK4819_ResetFSK();
}

void BK4819_PrepareFSKReceive(void)
{
    BK4819_ResetFSK();
    BK4819_WriteRegister(BK4819_REG_02, 0);
    BK4819_WriteRegister(BK4819_REG_3F, 0);
    BK4819_RX_TurnOn();
    BK4819_WriteRegister(BK4819_REG_3F, 0 | BK4819_REG_3F_FSK_RX_FINISHED | BK4819_REG_3F_FSK_FIFO_ALMOST_FULL);

    // Clear RX FIFO
    // FSK Preamble Length 7 bytes
    // FSK SyncLength Selection
    BK4819_WriteRegister(BK4819_REG_59, 0x4068);

    // Enable FSK Scramble
    // Enable FSK RX
    // FSK Preamble Length 7 bytes
    // FSK SyncLength Selection
    BK4819_WriteRegister(BK4819_REG_59, 0x3068);
}

static void BK4819_PlayRogerNormal(BK4819_FilterBandwidth_t Bandwidth)
{
    #if 0
        const uint32_t tone1_Hz = 500;
        const uint32_t tone2_Hz = 700;
    #else
        // motorola type
        const uint32_t tone1_Hz = 1540;
        const uint32_t tone2_Hz = 1310;
    #endif


    BK4819_EnterTxMute();
    BK4819_SetAF(BK4819_AF_MUTE);

    const uint8_t rogerToneGain = (Bandwidth == BK4819_FILTER_BW_WIDE) ? 32u : 67u;

    if (Bandwidth == BK4819_FILTER_BW_WIDE)
        BK4819_SetFilterBandwidth(BK4819_FILTER_BW_NARROW, true);

    BK4819_WriteRegister(BK4819_REG_71, scale_freq(tone1_Hz));

    BK4819_EnableTXLink();
    SYSTEM_DelayMs(50);

    BK4819_WriteRegister(BK4819_REG_70,
        BK4819_REG_70_ENABLE_TONE1 |
        (rogerToneGain << BK4819_REG_70_SHIFT_TONE1_TUNING_GAIN));

    BK4819_ExitTxMute();
    SYSTEM_DelayMs(80);
    BK4819_EnterTxMute();

    BK4819_PlayToneRaw(tone2_Hz, 80);

    BK4819_WriteRegister(BK4819_REG_70, 0x0000);

    if (Bandwidth == BK4819_FILTER_BW_WIDE)
        BK4819_SetFilterBandwidth(Bandwidth, true);

    BK4819_WriteRegister(BK4819_REG_30, 0xC1FE);   // 1 1 0000 0 1 1111 1 1 1 0
}


void BK4819_PlayRogerMDC(void)
{
    struct reg_value {
        BK4819_REGISTER_t reg;
        uint16_t value;
    };

    struct reg_value RogerMDC_Configuration [] = {
        { BK4819_REG_58, 0x37C3 },  // FSK Enable,
                                        // RX Bandwidth FFSK 1200/1800
                                        // 0xAA or 0x55 Preamble
                                        // 11 RX Gain,
                                        // 101 RX Mode
                                        // TX FFSK 1200/1800
        { BK4819_REG_72, 0x3065 },  // Set Tone-2 to 1200Hz
        { BK4819_REG_70, 0x00C3 },  // Enable Tone-2 and Set Tone2 Gain
        { BK4819_REG_5D, 0x0D00 },  // Set FSK data length to 13 bytes
        { BK4819_REG_59, 0x8068 },  // 4 byte sync length, 6 byte preamble, clear TX FIFO
        { BK4819_REG_59, 0x0068 },  // Same, but clear TX FIFO is now unset (clearing done)
        { BK4819_REG_5A, 0x5555 },  // First two sync bytes
        { BK4819_REG_5B, 0x5555 },  // End of sync bytes. Total 4 bytes: 555555aa
        { BK4819_REG_5C, 0xAA30 },  // Disable CRC
    };

    BK4819_SetAF(BK4819_AF_MUTE);

    for (unsigned int i = 0; i < ARRAY_SIZE(RogerMDC_Configuration); i++) {
        BK4819_WriteRegister(RogerMDC_Configuration[i].reg, RogerMDC_Configuration[i].value);
    }

    // Send the data from the roger table
    for (unsigned int i = 0; i < ARRAY_SIZE(FSK_RogerTable); i++) {
        BK4819_WriteRegister(BK4819_REG_5F, FSK_RogerTable[i]);
    }

    SYSTEM_DelayMs(20);

    // 4 sync bytes, 6 byte preamble, Enable FSK TX
    BK4819_WriteRegister(BK4819_REG_59, 0x0868);

    SYSTEM_DelayMs(180);

    // Stop FSK TX, reset Tone-2, disable FSK
    BK4819_WriteRegister(BK4819_REG_59, 0x0068);
    BK4819_WriteRegister(BK4819_REG_70, 0x0000);
    BK4819_WriteRegister(BK4819_REG_58, 0x0000);
}

void BK4819_PlayRoger(BK4819_FilterBandwidth_t Bandwidth)
{
    if (gEeprom.ROGER == ROGER_MODE_ROGER) {
        BK4819_PlayRogerNormal(Bandwidth);
    } else if (gEeprom.ROGER == ROGER_MODE_MDC) {
        BK4819_PlayRogerMDC();
    }
}

void BK4819_Enable_AfDac_DiscMode_TxDsp(void)
{
    BK4819_WriteRegister(BK4819_REG_30, 0x0000);
    BK4819_WriteRegister(BK4819_REG_30, 0x0302);
}

void BK4819_GetVoxAmp(uint16_t *pResult)
{
    *pResult = BK4819_ReadRegister(BK4819_REG_64) & 0x7FFF;
}

void BK4819_SetScrambleFrequencyControlWord(uint32_t Frequency)
{
    BK4819_WriteRegister(BK4819_REG_71, scale_freq(Frequency));
}

void BK4819_PlayDTMFEx(bool bLocalLoopback, char Code)
{
    BK4819_EnableDTMF();
    BK4819_EnterTxMute();

    BK4819_SetAF(bLocalLoopback ? BK4819_AF_BEEP : BK4819_AF_MUTE);

    BK4819_WriteRegister(BK4819_REG_70, 0xC3C3);
        // BK4819_REG_70_MASK_ENABLE_TONE1                |
        // (DTMF_TONE1_GAIN << BK4819_REG_70_SHIFT_TONE1_TUNING_GAIN) |
        // BK4819_REG_70_MASK_ENABLE_TONE2                |
        // (DTMF_TONE2_GAIN << BK4819_REG_70_SHIFT_TONE2_TUNING_GAIN));

    BK4819_EnableTXLink();

    SYSTEM_DelayMs(50);

    BK4819_PlayDTMF(Code);

    BK4819_ExitTxMute();
}
