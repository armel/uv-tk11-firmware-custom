/* Script the SDA input of the real FM driver. No receiver or radio needed. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "driver/gpio.h"

static uint32_t pins[32][32];
static unsigned bits[256], pos, end;

static uint32_t *pin(unsigned index, unsigned bit)
{
    if (index == GPIO_B_IN && bit == 8) {
        assert(pos < end);
        pins[index][bit] = bits[pos++];
    }
    return &pins[index][bit];
}

#undef AP8048_GPIO_BIT
#define AP8048_GPIO_BIT(index, bit) (*pin(index, bit))
#include "driver/bk1080.c"

bool gMute;
void SYSTICK_DelayUs(uint32_t n) {}
void SYSTEM_DelayMs(uint32_t n) {}

static void status(uint16_t word)
{
    end += 3;   /* address, register and read address acknowledged */
    for (int bit = 15; bit >= 0; --bit)
        bits[end++] = (word >> bit) & 1;
}

static void idle(void)
{
    assert(pos == end);
    assert(pins[GPIO_B_OUT][BIT_SDA] && pins[GPIO_B_OUT][BIT_SCL]);
    assert(pins[GPIO_B_OE][BIT_SDA] && !pins[GPIO_B_IE][BIT_SDA]);
    pos = end = 0;
    memset(bits, 0, sizeof(bits));
}

int main(void)
{
    bits[end++] = 1;
    bits[end++] = 1;
    BK1080_Init(875, 0);
    assert(!BK1080_IsStation());
    idle();

    end += 4 * (ARRAY_SIZE(RDA_InitTable) + 4);
    BK1080_Init(875, 0);
    idle();
    bits[end++] = 1;   /* retry after a transient NACK */
    status(0x4005);
    status(0x2900);    /* RSSI 20, station present */
    assert(BK1080_IsStation());
    idle();

    end += 2;
    bits[end++] = 1;   /* read address refused */
    bits[end++] = 1;
    assert(!BK1080_IsStation());
    idle();
    status(0x4005);
    status(0xFFFF);
    status(0xFFFF);
    assert(!BK1080_IsStation());
    idle();
    status(0x4005);
    status(0x2700);    /* RSSI 19 */
    assert(!BK1080_IsStation());
    idle();

    bits[end++] = 1;
    bits[end++] = 1;
    BK1080_SetFrequency(876, 0);
    assert(!BK1080_IsStation());   /* stale status must not count */
    end += 4;
    BK1080_SetFrequency(877, 0);
    status(0x4007);
    status(0x2900);
    assert(BK1080_IsStation());
    end += 4;
    BK1080_Init0();
    assert(!BK1080_IsStation());
    idle();
    puts("ok   FM station, absent chip, retry, failed retune, RSSI and keypad lines");
}
