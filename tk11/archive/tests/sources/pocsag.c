/* Run the binary UV-K1 overlay against the TK11 FSK driver under Docker's
 * ARM emulator. stdin: app, then test transmissions as FIFO bytes. stdout:
 * the records the overlay handed to the log, including their text. */
#include <string.h>
#include "apps/app_api.h"
#include "apps/pocsag_rx.h"
#include "driver/bk4819.h"
#include "driver/bk_fsk.h"

extern void TIMER0_Handler(void);
static long syscall6(long n, long a, long b, long c, long d, long e, long f)
{
    register long r0 __asm("r0") = a, r1 __asm("r1") = b, r2 __asm("r2") = c, r3 __asm("r3") = d,
                  r4 __asm("r4") = e, r5 __asm("r5") = f, r7 __asm("r7") = n;
    __asm volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7) : "memory");
    return r0;
}
#define CHECK(x) do { if (!(x)) syscall6(248, __LINE__, 0, 0, 0, 0, 0); } while (0)
static void read_all(void *buf, int n)
{
    while (n > 0) {
        long k = syscall6(3, 0, (long)buf, n, 0, 0, 0);
        CHECK(k > 0);
        buf = (uint8_t *)buf + k;
        n -= k;
    }
}

static uint16_t reg[128], irq, latched;
static unsigned starts, fm_at, mode;
static unsigned now, next_tick, sync_at, length, consumed, tick_us, sample_cycles;
static bool started, timer;
static uint8_t bytes[2048], code[4096], assets[256], fb[8][128], status[128];
static app_log_queue_t queue;
static unsigned pages;
static uint8_t records[10][100];

void Timer0Set(uint32_t us) {
    CHECK(us == 5000 && !timer && starts == 1);
    timer = true;
    next_tick = now + us * 48;
}
void Timer0Close(void) { timer = false; }
void Timer0IntClr(void) {}
void ClkModuleEn(uint32_t mask) {}
uint32_t SCHEDULER_GetTick10ms(void) { return now / 480000; }
uint16_t BK4819_ReadRegister(BK4819_REGISTER_t r)
{
    now += 40 * 48;
    if (r == 12) return !!(irq & reg[63]);
    if (r == 2) return latched;
    if (r != 95) return reg[r];
    CHECK(consumed + 2 <= sizeof(bytes));
    consumed += 2;
    return bytes[consumed - 2] | bytes[consumed - 1] << 8;
}
void BK4819_WriteRegister(BK4819_REGISTER_t r, uint16_t v)
{
    now += 40 * 48;
    if (r == 2) { latched = irq; irq = 0; }
    if (r == 0x59) {
        CHECK(!(v & 0x0800u));  /* RX only */
        if (!v) starts = 0;
        if (v == 0x10F8 || v == 0x1000) {
            if (v == 0x1000) {
                CHECK(reg[r] == 0x4000 && reg[0x5A] == 0xAAAA && reg[0x5B] == 0xAAAA);
            } else {
                CHECK(reg[r] == 0x40F8 && reg[0x5A] == 0x7CD2 && reg[0x5B] == 0x15D8);
            }
            CHECK(fm_at && now - fm_at >= 50 * 48000);
            CHECK((reg[0x2B] & 0x0707) == 0x0700 && (reg[0x73] & 0x10));
            ++starts;
        }
    }
    reg[r] = v;
}
static void advance(unsigned ticks)
{
    now += ticks;
    while (timer && now >= next_tick) {
        next_tick += 5000 * 48;
        if (length && !started && now >= sync_at) {
            CHECK(reg[0x58] == 0xC1 && reg[0x72] == 0x3065 && reg[0x3F] == 0x3002);
            CHECK(reg[0x59] == ((mode & 1) ? 0x1000 : 0x10F8));
            if (!(mode & 2)) irq |= 2;
            started = true;
        }
        if (started && consumed < length && (now - sync_at) / 40000 >= (consumed + 8) * 8)
            irq |= 0x1000;
        TIMER0_Handler();
    }
}
static uint32_t clock48(void) { advance(420); return POCSAG_Clock(now - 48000000u); }  /* wrap at 1 s */
static uint16_t sample(void) { uint16_t v = POCSAG_Sample(); advance(sample_cycles); return v; }
static uint32_t ticks(void) { return now / 48000; }
static void delay(uint32_t ms) { advance(ms * 48000); }
static void screen(void) { advance(tick_us * 48); }
static uint8_t key(void)
{
    POCSAG_KeyPoll();
#ifdef TK11_POCSAG_PROBE
    POCSAG_ProbeKey((mode & 1) && ticks() < 350);  /* one press over multiple polls */
#endif
    advance(220 * 48);
    return ticks() > 4250 ? APP_KEY_EXIT : APP_KEY_INVALID;
}
static int32_t log_op(uint8_t op, uint32_t arg, void *p)
{
    if (op == APP_LOG_OPEN) queue = *(app_log_queue_t *)p;
    if (op == APP_LOG_FLUSH) {
        while (*queue.count) {
            CHECK(pages < 10);
            memcpy(records[pages++], queue.rec[--*queue.count], 100);
        }
    }
    return op == APP_LOG_READ ? APP_LOG_BAD_ARG : 0;
}
static uint16_t asset(uint16_t off, void *dest, uint16_t n)
{
    CHECK(off + n <= sizeof(assets));
    memcpy(dest, assets + off, n);
    return n;
}
static void nop(void) {}
static void toggle(bool on) {}
static void af(uint8_t m) { fm_at = m == APP_AF_FM ? now : 0; }
static void cfg(uint8_t *p, uint8_t n) { memset(p, 0, n); }
static void save_cfg(const uint8_t *p, uint8_t n) {}
static uint16_t rd(uint8_t r) { return BK4819_ReadRegister(r); }
static void wr(uint8_t r, uint16_t v) { BK4819_WriteRegister(r, v); }
static uint32_t freq(void) { return 43998750; }
int16_t BK4819_GetRSSI_dBm(void) { return started && consumed < length ? -85 : -120; }
static char *number(char *p, int32_t n) { *p++ = '0'; return p; }
static void tiny(const char *s, uint8_t a, uint8_t b, bool c, bool d) {}
static void inverse(const char *s, uint8_t a, uint8_t b, bool c, bool d, uint8_t e) {}
static void draw(uint32_t a, uint8_t b, uint8_t c) {}
static const app_api_t api = {
    .abi_major=APP_ABI_MAJOR, .api_level=APP_API_LEVEL, .api_size=sizeof(app_api_t),
    .fb=fb, .status_line=status, .display_clear=nop, .status_clear=nop, .draw_battery=nop,
    .print_tiny=tiny, .print_inverse=inverse, .draw_frequency=draw, .blit_full=screen, .blit_status=nop,
    .battery_sample=nop, .backlight_on=nop, .backlight_update=nop, .delay_ms=delay, .get_key=key,
    .ticks_ms=ticks, .cycles_48mhz=clock48, .rec_log=log_op, .cfg_load=cfg, .cfg_save=save_cfg, .asset_read=asset,
    .bk_read=rd, .bk_write=wr, .rx_freq=freq, .rssi_dbm=POCSAG_RSSI, .audio_path=toggle, .set_af=af,
    .led=toggle, .append_i32=number, .af_capture_open=POCSAG_Open, .af_capture_sample=sample,
    .af_capture_close=POCSAG_Close,
};
void _start(void)
{
    void *base = (void *)0x20000280;
    CHECK(syscall6(192, 0x20000000, 8192, 7, 0x32, -1, 0) == 0x20000000);
    CHECK((uint32_t)syscall6(192, 0xE000E000, 4096, 3, 0x32, -1, 0) == 0xE000E000);
    BK_FSK_Init();
    read_all(code, sizeof(code));
    read_all(assets, sizeof(assets));
    for (;;) {
        read_all(&length, 4);
        if (length == 0xFFFFFFFFu) break;
        CHECK(length <= sizeof(bytes));
        read_all(&sync_at, 4);
        read_all(&tick_us, 4);
        read_all(&sample_cycles, 4);
        read_all(&mode, 4);
        read_all(bytes, length);
        now = consumed = pages = irq = 0;
        started = false;
        reg[0x5A] = reg[0x5B] = 0xFFFC;   /* previous user was APRS */
        reg[0x3F] = 12; reg[0x70] = 0; reg[0x73] = 0x4681;
        memcpy(base, code, sizeof(code));
        ((void (*)(const app_api_t *))0x20000281)(&api);
        CHECK(!timer && !BK_FSK_Running() && !reg[0x58] && !reg[0x59] &&
              !reg[0x70] && reg[0x3F] == 12 && reg[0x73] == 0x4681 && reg[0x2B] == 0);
        CHECK(syscall6(4, 1, (long)&pages, 4, 0, 0, 0) == 4);
        CHECK(syscall6(4, 1, (long)records, pages * 100, 0, 0, 0) == (long)pages * 100);
    }
    syscall6(248, 0, 0, 0, 0, 0, 0);
}
