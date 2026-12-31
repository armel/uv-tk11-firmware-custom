/* Shared by the resident APRS receiver and the POCSAG RX overlay. */
#include "driver/bk_fsk.h"
#include "driver/bk4819.h"
#include "driver/ap8048.h"
#include "scheduler.h"

static struct {
    BK_FSK_Event events[FIFO_EVENTS];
    volatile uint32_t head, tail;
    volatile bool overrun;
    bool running;
} s_fifo;

#ifdef TK11_POCSAG_PROBE
volatile uint8_t gFskPollCount;
#endif

void TIMER0_Handler(void)
{
    Timer0IntClr();
#ifdef TK11_POCSAG_PROBE
    ++gFskPollCount;
#endif
    if (s_fifo.overrun)
        return;

    const uint32_t head = s_fifo.head;
    if (head - s_fifo.tail == FIFO_EVENTS) {
        /* Leave the pending flags on the chip. The consumer will finish the
         * intact batches, then resynchronise instead of joining across a gap. */
        if (BK4819_ReadRegister(BK4819_REG_0C) & 1u)
            s_fifo.overrun = true;
        return;
    }

    const uint16_t flags = BK4819_PollInterrupts();
    if (!flags)
        return;

    BK_FSK_Event *event = &s_fifo.events[head % FIFO_EVENTS];
    event->ms = SCHEDULER_GetTick10ms() * 10u;
    event->flags = flags;
    if (flags & BK4819_REG_02_FSK_FIFO_ALMOST_FULL)
        for (unsigned i = 0; i < FIFO_WORDS; i++)
            event->words[i] = BK4819_ReadRegister(BK4819_REG_5F);
    __DMB();                               /* publish only a complete event */
    s_fifo.head = head + 1u;
}

void BK_FSK_Pause(void)
{
    NVIC_DisableIRQ(TIMER0_IRQn);
    __DSB();
    __ISB();
}

void BK_FSK_Stop(void)
{
    if (!s_fifo.running)
        return;
    BK_FSK_Pause();
    Timer0Close();
    Timer0IntClr();
    NVIC_ClearPendingIRQ(TIMER0_IRQn);
    s_fifo.running = false;
}

void BK_FSK_Start(void)
{
    s_fifo.head = s_fifo.tail = 0;
    s_fifo.overrun = false;
    s_fifo.running = true;
    Timer0IntClr();
    NVIC_ClearPendingIRQ(TIMER0_IRQn);
    Timer0Set(FIFO_POLL_US);
    NVIC_EnableIRQ(TIMER0_IRQn);
}

void BK_FSK_Init(void)
{
    ClkModuleEn(TIMER0_CLK_EN);
    NVIC_SetPriority(TIMER0_IRQn, 2u);
}

bool BK_FSK_Running(void) { return s_fifo.running; }
bool BK_FSK_Pending(void) { return s_fifo.tail != s_fifo.head; }
bool BK_FSK_Overrun(void) { return s_fifo.overrun; }

/* Copy before releasing the slot. The decoder may be busy writing flash
 * while TIMER0 begins filling the slot again. */
bool BK_FSK_Pop(BK_FSK_Event *event)
{
    const uint32_t tail = s_fifo.tail;
    if (tail == s_fifo.head)
        return false;
    __DMB();
    *event = s_fifo.events[tail % FIFO_EVENTS];
    __DMB();
    s_fifo.tail = tail + 1u;
    return true;
}
