/* TK11 only. Test a prerequisite of TIM -> DMA -> backlight without writing a
 * GPIO or programming flash. Register layout and sequencing from the AP80
 * SDK and the TK11 driver.a (DmaMemoryCopy, DmaSetParameter, Timer0/1Set).
 * No DMA request mux is documented. Probe the default routing in BASIC mode.
 */
#ifndef DMA_TEST_HOST
#include "../../../../App/apps/app_api.h"
#define REG(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define SYNC() __asm volatile ("dsb" ::: "memory")
#define CLEAR_PENDING(mask) (REG(0xe000e280u) = (mask))
#endif

#define IRQ_ON      REG(0xe000e100u)
#define IRQ_PENDING REG(0xe000e200u)
#define CLOCK_EN    REG(0x4001f008u)
#define CLOCK_GATE  REG(0x4001f010u)
#define DMA_CLOCK   (1u << 3)
#define TIMER_CLOCKS (3u << 10)
#define DMA_IRQS    (3u << 8)
#define TIMER_IRQ(t) (1u << ((t) ? 14 : 6))
#define TIMER(t,n)  REG(0x4001b000u + (t)*0x1000u + (n))
#define DMA(n)      REG(0x40003000u + (n))
#define ENABLE      DMA(0)
#define MODE        DMA(8)
#define SW_REQUEST  DMA(12)
#define INT_ENABLE  DMA(16)
#define INT_CLEAR   DMA(20)
#define INT_STATUS  DMA(24)
#define ERROR       DMA(40)
#define ERROR_CLEAR DMA(44)
#define SOURCE(c)   DMA(0x40u + (c)*12u)
#define DEST(c)     DMA(0x44u + (c)*12u)
#define CONTROL(c)  DMA(0x48u + (c)*12u)

enum { OFF, T0, T1, SOFTWARE, N = 8 };
static volatile uint32_t pattern[N], sink;
static char result[3][2][4];

/* Make completion visible in RAM, even if the interrupt isn't raised. One
 * word per request, incrementing source, fixed destination. No DMA ISR. */
static bool trial(const app_api_t *a, unsigned c, unsigned which, char out[4])
{
    const uint32_t flag = 2u << c;  /* bit 0 belongs to alternate CH0 */
    const uint32_t bus = 1u << c;
    const unsigned timer = which == T1;
    const bool timed = which == T0 || which == T1;
    const uint32_t irq = TIMER_IRQ(timer);
    const uint32_t oldCtrl = TIMER(timer, 0), oldPeriod = TIMER(timer, 8);
    const uint32_t src = SOURCE(c), dst = DEST(c), ctrl = CONTROL(c);
    unsigned beats = 0, samples = 0;
    sink = 0;
    SOURCE(c) = (uint32_t)(uintptr_t)pattern;
    DEST(c) = (uint32_t)(uintptr_t)&sink;
    CONTROL(c) = ((N-1u) << 12) | 0x8bu |   /* 32-bit, fixed destination */
                 (which == SOFTWARE ? (N-1u) << 8 : 0u);
    MODE = (MODE & ~(3u << (2*c))) | (1u << (2*c));
    INT_ENABLE |= flag;
    SYNC();
    ENABLE = bus;
    if (timed) {
        TIMER(timer, 0) = 15u;  /* hold, interrupt, clear, periodic */
        TIMER(timer, 8) = 48000u - 1u;
        TIMER(timer, 0) = 27u;  /* reload */
        TIMER(timer, 0) = 9u;   /* run, with this IRQ disabled in the NVIC */
    } else if (which == SOFTWARE) {
        SW_REQUEST = 1u;         /* only CH0 has this documented RAM test */
    }

    const uint32_t start = a->cycles_48mhz();
    for (unsigned budget = 100000; budget && samples < 3; --budget) {
        if (timed && (IRQ_PENDING & irq)) {
            TIMER(timer, 0) = 13u;
            SYNC();
            CLEAR_PENDING(irq);
            ++beats;
        }
        uint32_t elapsed = a->cycles_48mhz() - start;
        if (elapsed >= 48000u * (2u + 3u*samples) + 24000u) {
            uint32_t word = sink;
            out[samples++] = word <= N ? (char)('0' + word) : '?';
        }
    }
    if (timed) {
        TIMER(timer, 0) = 6u;   /* hold, clear, disable interrupt */
        SYNC();
        CLEAR_PENDING(irq);
        TIMER(timer, 8) = oldPeriod;
        TIMER(timer, 0) = oldCtrl & ~20u;  /* don't replay reload/ack */
    }
    ENABLE = 0;
    INT_ENABLE &= ~flag;
    SYNC();
    const bool error = (ERROR & bus) != 0;
    if (error) ERROR_CLEAR = bus;
    INT_CLEAR = flag;
    CLEAR_PENDING(1u << (8+c));
    MODE &= ~(3u << (2*c));
    SOURCE(c) = src;
    DEST(c) = dst;
    CONTROL(c) = ctrl;
    SYNC();
    out[3] = 0;
    if (error || samples != 3 || (timed && beats < 7)) {
        out[0] = error ? 'E' : 'T';
        out[1] = out[2] = '-';
        return false;
    }
    return true;
}

static const char *run(const app_api_t *a)
{
    const uint32_t irqs = TIMER_IRQ(0) | TIMER_IRQ(1) | DMA_IRQS;
    if ((IRQ_ON | IRQ_PENDING) & irqs) return "BUSY - BLMax 10";
    if ((CLOCK_EN & TIMER_CLOCKS) != TIMER_CLOCKS) return "TIMER CLOCK OFF";
    if ((TIMER(0,0) | TIMER(1,0)) & 8u) return "TIMER BUSY";
    const uint32_t oldEn = CLOCK_EN, oldGate = CLOCK_GATE;
    CLOCK_EN |= DMA_CLOCK;
    CLOCK_GATE &= ~DMA_CLOCK;
    SYNC();
    const char *message = "DMA BUSY";
    if (!(ENABLE | MODE | INT_STATUS | INT_ENABLE | ERROR)) {
        for (unsigned i = 0; i < N; ++i) pattern[i] = i+1;
        char control[4];
        bool ok = true;
        for (unsigned i = OFF; i <= T1; ++i)
            for (unsigned c = 0; c <= 1; ++c)
                ok &= trial(a, c, i, result[i][c]);
        bool sw = trial(a, 0, SOFTWARE, control) && control[2] == '8';
        message = !sw ? "SW0 FAIL" : !ok ? "SW0 OK - CHECK" : "SW0 OK";
    }
    CLOCK_GATE = oldGate;
    CLOCK_EN = oldEn;
    SYNC();
    return message;
}

#ifndef DMA_TEST_HOST
__attribute__((section(".text.entry"), used))
void app_main(const app_api_t *a)
{
    /* A UV-K1 or K10 Pro also accepts this file. Check the resident code
     * address first, before accessing even one AP8048 register. */
    const uintptr_t entry = (uintptr_t)a->get_key;
    bool tk11 = entry >= 0x8000u && entry < 0x24000u &&
                ((REG(0xe000ed00u) >> 4) & 0xfffu) == 0xc23u;
    const char *message = tk11 ? "BLMax 10 BLTime ON" : "TK11 ONLY";
    unsigned prev = a->get_key();
    a->backlight_on();
    for (;;) {
        a->display_clear();
        a->status_clear();
        a->print_tiny("TK11  DMA TEST", 0, 1, true, true);
        a->print_normal(message, 0, 127, 0);
        if (message[0] == 'S') {
            a->print_bold("CH0", 56, 0, 1);
            a->print_bold("CH1", 92, 0, 1);
            for (unsigned i = OFF; i <= T1; ++i) {
                a->print_normal(i == OFF ? "OFF" : i == T0 ? "TIM0" : "TIM1", 0, 0, 2+i);
                a->print_normal(result[i][0], 56, 0, 2+i);
                a->print_normal(result[i][1], 92, 0, 2+i);
            }
        }
        a->print_normal(tk11 ? "MENU run EXIT quit" : "EXIT quit", 0, 127, 6);
        a->blit_status();
        a->blit_full();
        for (;;) {
            a->delay_ms(15);
            a->backlight_update();
            unsigned key = a->get_key();
            if (key == APP_KEY_EXIT) return;
            bool start = tk11 && key == APP_KEY_MENU && prev == APP_KEY_INVALID;
            prev = key;
            if (start) break;
        }
        message = run(a);
    }
}
#endif
