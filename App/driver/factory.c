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


#include "driver/factory.h"
#include "driver/py25q16.h"

#define BAND_COUNT          13u
#define SQUELCH_ADDRESS     0x0A0000u   // one record per band

#define LEVEL_MIN           1u
#define LEVEL_MAX           9u

/* Value at a squelch level: Base + Slope * level */
typedef struct __attribute__((packed)) {
    uint8_t Base;
    int8_t  Slope;
} Threshold_t;

typedef struct __attribute__((packed)) {
    Threshold_t OpenRssi;
    Threshold_t CloseRssi;
    Threshold_t OpenNoise;
    Threshold_t CloseNoise;
    Threshold_t OpenGlitch;
    Threshold_t CloseGlitch;
    uint8_t     Unknown[12];
} SquelchRecord_t;

_Static_assert(sizeof(SquelchRecord_t) == 24, "squelch record layout");

/* Lowest frequency of each band, 10 Hz units. The original firmware has them in its
 * program too: it does not use the band plan at 0x099030 for the squelch, which is
 * blank on the radios with a 5.x bootloader. */
static const uint32_t BandStart[BAND_COUNT] = {
        15300,   180000,  1800000,  3200000, 10800000, 13600000, 17400000,
     35000000, 40000000, 47000000, 58000000, 76000000, 100000000
};

static SquelchRecord_t gSquelch[BAND_COUNT] __attribute__((aligned(4)));
static bool            gSquelchValid;

static int At(Threshold_t Threshold, uint8_t Level)
{
    return Threshold.Base + Threshold.Slope * Level;
}

/* The signal must be better to open the squelch than to keep it open, and fit
 * the registers. Blank (0xFF) and zeroed flash both fail. */
static bool IsUsable(const SquelchRecord_t *pRecord, uint8_t Level)
{
    return At(pRecord->OpenRssi, Level)    <= 255 &&
           At(pRecord->OpenRssi, Level)    >  At(pRecord->CloseRssi, Level)  &&
           At(pRecord->CloseRssi, Level)   >= 0   &&
           At(pRecord->OpenNoise, Level)   >= 0   &&
           At(pRecord->OpenNoise, Level)   <  At(pRecord->CloseNoise, Level) &&
           At(pRecord->CloseNoise, Level)  <= 127 &&
           At(pRecord->OpenGlitch, Level)  >= 0   &&
           At(pRecord->OpenGlitch, Level)  <  At(pRecord->CloseGlitch, Level) &&
           At(pRecord->CloseGlitch, Level) <= 255;
}

#ifdef ENABLE_VOX
bool FACTORY_GetVox(uint8_t level, uint16_t *open, uint16_t *close)
{
    // Two tables of ten little-endian thresholds, at 0x0A0300 and 0x0A0318.
    struct {
        uint16_t open[10], reserved[2], close[10];
    } table __attribute__((aligned(4)));

    if (level >= 10 || !PY25Q16_ReadFactory(0x0A0300u, &table, sizeof(table)))
        return false;

    for (unsigned i = 0; i < 10; ++i) {
        if (!table.close[i] || table.close[i] >= table.open[i] || table.open[i] > 0x07FF ||
            (i && (table.open[i] <= table.open[i - 1] || table.close[i] <= table.close[i - 1])))
            return false;
    }

    *open = table.open[level];
    *close = table.close[level];
    return true;
}
#endif

#ifndef ENABLE_RX_ONLY
#define POWER_ADDRESS       0x0A0250u   // one record per band, from the third one on

typedef struct __attribute__((packed)) {
    uint8_t Low[3];                     // bottom, centre and top of the band
    uint8_t Medium[3];
    uint8_t High[3];
    uint8_t Gain;
    uint8_t Unknown[6];
} PowerRecord_t;

_Static_assert(sizeof(PowerRecord_t) == 16, "power record layout");

typedef struct {
    uint32_t First;                     // where it may transmit, if the menus agree
    uint32_t End;
    uint32_t Point[3];                  // where the original firmware measured the band
    uint8_t  Band;
    struct {
        uint8_t Percent;                // of the bias of the low power
        uint8_t Gain;                   // at most, as in REG_36
    } Low[FACTORY_LEVEL_LOW5];          // LOW 1 to 4
} TxBand_t;

// LOW 1 to 4 come from measures on a TK11, see tk11/docs/tk11-transmit.md. In VHF nothing comes
// out below 70 % of the bias. In UHF 0.4 W still do, whatever the bias, as long as the chip sends
// -15 dBm or more (gain 0x08): the stage in between saturates. It no longer does at -24 dBm
// (0x00). Hence 0x02 and 0x04, -23 and -17 dBm, for the two levels in between. Measured at
// 145.5 and 433.5 MHz only.
static const TxBand_t TxBands[] = {
    { 13600000, 17400000, { 13600000, 14600000, 17400000 }, 5, { { 64, 0x3F }, { 74, 0x3F }, { 81, 0x3F }, { 91, 0x3F } } },
    { 40000000, 47000000, { 40000000, 43500000, 47000000 }, 8, { { 50, 0x00 }, { 50, 0x02 }, { 50, 0x04 }, { 75, 0x3F } } },
};

#define TX_BAND_COUNT (sizeof(TxBands) / sizeof(TxBands[0]))

static PowerRecord_t gPower[TX_BAND_COUNT] __attribute__((aligned(4)));
static bool          gPowerValid[TX_BAND_COUNT];

static void InitPower(void)
{
    for (uint32_t i = 0; i < TX_BAND_COUNT; i++)
    {
        const PowerRecord_t *p = &gPower[i];

        gPowerValid[i] = PY25Q16_ReadFactory(POWER_ADDRESS + TxBands[i].Band * sizeof(PowerRecord_t), &gPower[i], sizeof(gPower[i])) &&
                         p->Gain > 0 && p->Gain <= 0x3F;

        // Blank (0xFF) and zeroed flash both fail
        for (uint32_t k = 0; k < 3; k++)
            if (p->Low[k] < 20 || p->Low[k] > 80 || p->Low[k] >= p->Medium[k] || p->Medium[k] >= p->High[k] || p->High[k] > 200)
                gPowerValid[i] = false;
    }
}

bool FACTORY_IsTxBand(uint32_t Frequency)
{
    for (uint32_t i = 0; i < TX_BAND_COUNT; i++)
        if (Frequency >= TxBands[i].First && Frequency < TxBands[i].End)
            return true;

    return false;
}

bool FACTORY_GetTxPower(uint32_t Frequency, uint8_t Level, uint8_t *pBias, uint8_t *pGain)
{
    for (uint32_t i = 0; i < TX_BAND_COUNT; i++)
        if (Frequency >= TxBands[i].First && Frequency < TxBands[i].End && gPowerValid[i])
        {
            const uint32_t *point = TxBands[i].Point;
            const uint32_t  half  = Frequency > point[1] ? 1 : 0;
            const uint8_t  *power = Level >= FACTORY_LEVEL_HIGH ? gPower[i].High :
                                    Level == FACTORY_LEVEL_MID  ? gPower[i].Medium : gPower[i].Low;
            const int32_t   from  = power[half];
            const int32_t   to    = power[half + 1];
            uint32_t        bias  = from + (to - from) * (int32_t)(Frequency - point[half]) / (int32_t)(point[half + 1] - point[half]);

            uint8_t         gain  = gPower[i].Gain;

            if (Level < FACTORY_LEVEL_LOW5)
            {
                bias = (bias * TxBands[i].Low[Level].Percent + 50) / 100;
                if (gain > TxBands[i].Low[Level].Gain)
                    gain = TxBands[i].Low[Level].Gain;
            }

            *pBias = bias;
            *pGain = gain;
            return true;
        }

    return false;
}

uint8_t FACTORY_GetTxBiasMax(uint32_t Frequency)
{
    uint8_t bias = 0;
    uint8_t gain;

    FACTORY_GetTxPower(Frequency, FACTORY_LEVEL_HIGH, &bias, &gain);
    return bias;
}
#endif

void FACTORY_Init(void)
{
#ifndef ENABLE_RX_ONLY
    InitPower();
#endif

    gSquelchValid = false;

    if (!PY25Q16_ReadFactory(SQUELCH_ADDRESS, gSquelch, sizeof(gSquelch)))
        return;

    // One wrong band means another layout: then trust none of them. The values
    // are linear, so checking the first and last level covers those in between.
    for (uint32_t i = 0; i < BAND_COUNT; i++)
        if (!IsUsable(&gSquelch[i], LEVEL_MIN) || !IsUsable(&gSquelch[i], LEVEL_MAX))
            return;

    gSquelchValid = true;
}

bool FACTORY_GetSquelch(uint32_t Frequency, uint8_t Level, FACTORY_Squelch_t *pSquelch)
{
    uint32_t band = BAND_COUNT - 1;

    if (!gSquelchValid || Level < LEVEL_MIN || Level > LEVEL_MAX)
        return false;

    // The plan has a gap (76 to 108 MHz): it goes with the band below
    while (band > 0 && Frequency < BandStart[band])
        band--;

    pSquelch->OpenRssi    = At(gSquelch[band].OpenRssi, Level);
    pSquelch->CloseRssi   = At(gSquelch[band].CloseRssi, Level);
    pSquelch->OpenNoise   = At(gSquelch[band].OpenNoise, Level);
    pSquelch->CloseNoise  = At(gSquelch[band].CloseNoise, Level);
    pSquelch->OpenGlitch  = At(gSquelch[band].OpenGlitch, Level);
    pSquelch->CloseGlitch = At(gSquelch[band].CloseGlitch, Level);

    return true;
}
