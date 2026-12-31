/* Host test of the observations and cleanup, not a model of AP8048 wiring.
 * Run from this directory: cc -std=c11 -O2 check.c -o /tmp/check-dma && /tmp/check-dma
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint32_t registers[0x20000/4], nvic[0x300/4];
static uint32_t *reg(uint32_t address)
{
    if (address >= 0xe000e000u && address < 0xe000e300u)
        return &nvic[(address-0xe000e000u)/4];
    assert(address >= 0x40000000u && address < 0x40020000u);
    return &registers[(address-0x40000000u)/4];
}

#define DMA_TEST_HOST
#define REG(a) (*reg(a))
#define SYNC() ((void)0)
#define CLEAR_PENDING(mask) (IRQ_PENDING &= ~(mask))
typedef struct { uint32_t (*cycles_48mhz)(void); } app_api_t;
#include "dmatest_app.c"

static bool linked, dead, stopped;
static uint32_t elapsed;

/* A call takes 50 us. In the linked case only TIMER1 feeds CH0, at one
 * word per millisecond. Start close to the firmware clock's wrap. */
static uint32_t tick(void)
{
    static unsigned phase[2];
    elapsed += 2400u;
    const unsigned c = ENABLE == 2;
    assert(ENABLE == 1 || ENABLE == 2);
    assert(SOURCE(c) == (uint32_t)(uintptr_t)pattern);
    assert(DEST(c) == (uint32_t)(uintptr_t)&sink);
    if (SW_REQUEST) {
        assert(!c && SW_REQUEST == 1);
        SW_REQUEST = 0;
        if (!dead) sink = pattern[N-1];
    }
    for (unsigned t = 0; t < 2; ++t) {
        if ((TIMER(t,0) & 9u) != 9u || stopped) {
            phase[t] = 0;
            continue;
        }
        assert(TIMER(t,8) == 47999u);
        if (++phase[t] == 20) {
            phase[t] = 0;
            IRQ_PENDING |= TIMER_IRQ(t);
            if (linked && t == 1 && !c && sink < N) sink = pattern[sink];
        }
    }
    return elapsed - 100000u;
}

int main(void)
{
    const app_api_t a = { tick };
    CLOCK_EN = TIMER_CLOCKS;
    CLOCK_GATE = 0x12348;
    SOURCE(0) = 0x1122;
    TIMER(1,8) = 527;
    IRQ_ON = TIMER_IRQ(1);
    assert(strstr(run(&a), "BUSY"));
    IRQ_ON = 0;
    ENABLE = 2;
    assert(!strcmp(run(&a), "DMA BUSY") && ENABLE == 2);
    ENABLE = 0;
    assert(!strcmp(run(&a), "SW0 OK"));
    for (unsigned i = OFF; i <= T1; ++i)
        for (unsigned c = 0; c <= 1; ++c)
            assert(!strcmp(result[i][c], "000"));
    linked = true;
    assert(!strcmp(run(&a), "SW0 OK"));
    assert(!strcmp(result[T1][0], "258") && !strcmp(result[T1][1], "000"));
    assert(!strcmp(result[T0][0], "000") && !strcmp(result[OFF][0], "000"));
    dead = true;
    assert(!strcmp(run(&a), "SW0 FAIL"));
    dead = false;
    stopped = true;
    assert(!strcmp(run(&a), "SW0 OK - CHECK") && !strcmp(result[T1][0], "T--"));
    assert(!ENABLE && !MODE && !INT_ENABLE && !IRQ_ON);
    assert(SOURCE(0) == 0x1122 && TIMER(1,8) == 527);
    assert(CLOCK_EN == TIMER_CLOCKS && CLOCK_GATE == 0x12348);
    puts("OK: busy guards, no route, paced route, failed control, stopped timer, cleanup");
}
