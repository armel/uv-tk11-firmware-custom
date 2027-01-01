/* A TK11 for the computer: the whole firmware, compiled for the same processor family and
 * run by the ARM emulator of Docker, with the chip around it replaced by this file: flash,
 * screen, keypad, serial port, clock. Overlay apps run as they are, in the memory they
 * have on the radio. See test_apps.py, which builds it.
 *
 *   radio FLASH SCENARIO [serial]
 *     FLASH      content of the flash, 2 MB; written back when the radio is switched off
 *     SCENARIO   one event per line, times in ms since the power came on, in order:
 *                  TIME key N DURATION   a key, KEY_Code_t of driver/keyboard.h
 *                  TIME ptt N DURATION   physical PTT 1 or 2, independent of the keypad
 *                  TIME shot FILE        what the screen shows: 1024 bytes, 8 rows of 128
 *                  TIME off              the power is cut: always the last line
 *     serial     the cable: standard input and output, in real time
 *
 * Environment: CUT=n cuts the power in the middle of the nth change of the flash;
 * FAST=n makes the cable n times faster than on the radio;
 * CIPHER=FILE a radio with a 5.x bootloader: for each word of the program, 1 if its bytes
 * are swapped, then what it is combined with (see emulator.py);
 * LIGHTS=1 and BUS=1 print the changes of the lights, and the writes to the radio chips;
 * REFUSE=1 the flash refuses to erase the program; WEAK=n one write of n does nothing.
 *
 * The program that runs is this one, but the firmware sees at 0x008000 the one of the flash,
 * as the processor of the radio shows it. Only the ROM functions change it.
 *
 * The clock only advances when the firmware waits, polls or changes the flash: a scenario
 * always gives the same result. Exit code: 0 switched off, 5 power cut by CUT, 9 the
 * firmware restarted the radio, 3 crash of the firmware. */
#include "driver/ap8048.h"
#include "driver/keyboard.h"
#include "scheduler.h"
#include <stddef.h>
#include <string.h>

extern void Main(void);
extern void SysTick_Handler(void);
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
extern void APP_Crashed(void);
extern uint32_t APP_CallSp;
#else
static void APP_Crashed(void) {}
static uint32_t APP_CallSp;
#endif
extern int snprintf_(char *, size_t, const char *, ...);

/* ---- Linux ---- */
static long sys(long n, long a, long b, long c, long d, long e, long f) {
    register long r0 __asm("r0") = a, r1 __asm("r1") = b, r2 __asm("r2") = c, r3 __asm("r3") = d,
                  r4 __asm("r4") = e, r5 __asm("r5") = f, r7 __asm("r7") = n;
    __asm volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7) : "memory");
    return r0;
}
#define EXIT(c)         sys(248, c, 0, 0, 0, 0, 0)
#define READ(f, p, n)   sys(3, f, (long)(p), n, 0, 0, 0)
#define WRITE(f, p, n)  sys(4, f, (long)(p), n, 0, 0, 0)
#define OPEN(p, m)      sys(5, (long)(p), m, 0666, 0, 0, 0)
#define CLOSE(f)        sys(6, f, 0, 0, 0, 0, 0)
#define LOG(...)        do { char t_[200]; int n_ = snprintf_(t_, sizeof t_, __VA_ARGS__); WRITE(2, t_, n_); } while (0)

#define PROGRAM 0x8000u
#define PROGRAM_END 0x37000u
static uint8_t flash[0x200000];
static uint32_t cipher[(PROGRAM_END - PROGRAM) / 4][2]; static bool boot5, refuse; static unsigned weak, programWrites;
static const char *flashFile;
static unsigned writes, erases, unaligned, crashes, cut;

static void save(const char *name, const uint8_t *p, long n) {
    long f = OPEN(name, 0x241);         /* write, create, truncate */
    while (n > 0) { long k = WRITE(f, p, n); if (k <= 0) break; p += k; n -= k; }
    CLOSE(f);
}
static void stop(int code) {
    save(flashFile, flash, sizeof flash);
    LOG("radio: writes=%u erases=%u unaligned=%u crashes=%u\n", writes, erases, unaligned, crashes);
    EXIT(code);
}
void RADIO_Restart(void) { LOG("radio: restarted\n"); stop(9); }

/* ---- screen: an ST7565, without its settings ---- */
static uint8_t lcd[8][132]; static unsigned page, column;
void SpiMasterInit(uint8_t mode, uint8_t div) {}
void SpiMasterSendByte(uint8_t b) {
    if (AP8048_GPIO_BIT(GPIO_B_OUT, 2)) { if (page < 8 && column < 132) lcd[page][column++] = b; }
    else if (b >= 176 && b < 192) page = b - 176;
    else if (b >= 0x10 && b < 0x20) column = (column & 0x0F) | (b & 0x0F) << 4;
    else if (b < 0x10) column = (column & 0xF0) | b;
}

/* ---- scenario ---- */
static char script[8192]; static char *next = script;
static uint32_t now, us;                /* since the power came on */
static int key = KEY_INVALID; static uint32_t keyEnd, pttEnd, ptt2End;
static unsigned pendingBytes;
static uint16_t irqMask, irqPending, irqStatus, reg31, micAmplitude;
static uint32_t number(char **p) { uint32_t v = 0; while (**p == ' ') ++*p; while (**p >= '0' && **p <= '9') v = v * 10 + *(*p)++ - '0'; return v; }
static void events(void) {
    if (key != KEY_INVALID && now >= keyEnd) key = KEY_INVALID;
    while (*next) {
        char *p = next; uint32_t at = number(&p); if (at > now) return;
        char *end = strchr(p, '\n'); *end = 0; next = end + 1; p++;
        if (!strncmp(p, "key", 3)) {
            p += 3;
            int button = number(&p);
            uint32_t until = now + number(&p);
            /* PTT is on the ADC, independent of the keypad (PTT + SIDE2). */
            if (button == KEY_PTT) pttEnd = until;
            else { key = button; keyEnd = until; }
        }
        else if (!strncmp(p, "ptt ", 4)) {
            p += 4;
            uint32_t *endTime = number(&p) == 2 ? &ptt2End : &pttEnd;
            *endTime = now + number(&p);
        }
        else if (!strncmp(p, "shot", 4)) { uint8_t s[1024]; for (int i = 0; i < 1024; i++) s[i] = lcd[i / 128][i % 128 + 4]; save(p + 5, s, sizeof s); }
        else if (!strncmp(p, "mic ", 4)) { p += 4; micAmplitude = number(&p); }
        else if (!strncmp(p, "irq ", 4)) {
            p += 4;
            uint16_t flags = number(&p);
            if (!(reg31 & 4)) flags &= ~0x30;  /* VOX disabled */
            irqPending |= flags & irqMask;
        }
        else if (!strcmp(p, "burst")) pendingBytes = 2;
        else if (!strcmp(p, "break")) pendingBytes = 1;
        else if (!strcmp(p, "off")) stop(0);
        else { LOG("radio: unknown event %s\n", p); stop(2); }
    }
}

/* ---- cable: 38400 bauds ---- */
#define READY 5000      /* ms: the start is not in real time, the cable only works after it */
static bool cable; static unsigned room, fast = 1;
int32_t BuartInit(uint32_t r, uint8_t d, uint8_t p, uint8_t s) { return 0; }
int32_t BuartIOctl(int32_t c, uint32_t a) { return 0; }
int32_t BuartSend(uint8_t *p, uint32_t n) { if (cable) WRITE(1, p, n); return n; }
int32_t BuartRecv(uint8_t *p, uint32_t n, uint32_t wait) {
    if (pendingBytes) { *p = --pendingBytes ? 0x55 : 0; return 1; }
    if (!cable || !room || now < READY) return 0;
    struct { int fd; short events, revents; } q = { 0, 1, 0 };
    if (sys(168, (long)&q, 1, 0, 0, 0, 0) != 1) return 0;
    long k = READ(0, p, 1); if (k == 0) stop(0);     /* cable unplugged: end of the test */
    room--; return k == 1; }

/* ---- lights: with LIGHTS=1, each change of the LED and of the light of the screen ---- */
static bool lights;
static void lamps(void) {
    static int last = -1;
    int state = (AP8048_GPIO_BIT(GPIO_C_OUT, 13) ? 1 : 0) | (AP8048_GPIO_BIT(GPIO_A_OUT, 12) ? 2 : 0);
    if (state != last) LOG("lights: %u ms, LED %d, screen %d\n", (unsigned)now, state & 1, state >> 1);
    last = state;
}

/* ---- radio chips: with BUS=1, each write, register=value in decimal; chip 0 is the BK4829, chip 1 the BK4819N ---- */
static bool bus;
/* ... and each change of pin C12, which joins the sound of the processor to the microphone */
static void soundPin(void) {
    static int last = -1;
    int state = (AP8048_GPIO_BIT(GPIO_C_OE, 12) ? 2 : 0) | (AP8048_GPIO_BIT(GPIO_C_OUT, 12) ? 1 : 0);
    if (state != last) LOG("sound: %u ms, C12 output %d, level %d\n", (unsigned)now, state >> 1, state & 1);
    last = state;
}
void RADIO_Bus(int chip, int address, int value) {
    if (chip == 0) {
        if (address == 0x31) reg31 = value;
        if (address == 0x3F) irqMask = value;
        if (address == 2 && !value) { irqStatus = irqPending; irqPending = 0; }
    }
    if (bus) LOG("bus: %u ms, chip %d %d=%d\n", (unsigned)now, chip, address, value);
}
uint16_t RADIO_Read(uint8_t address) {
    if (address == 0x31) return reg31;
    if (address == 0x64) return (reg31 & 4) ? micAmplitude : 0;
    if (address == 0x0C) return irqPending != 0;
    return irqStatus;
}

/* ---- time ---- */
static void advance(uint32_t n) {
    static bool busy; if (busy) return; busy = true;
    us += n;
    while (us >= 1000) {
        us -= 1000; now++; room = 4 * fast;
        if (cable && now == READY) WRITE(2, "ready\n", 6);
        if (cable && now > READY) { struct { int fd; short events, revents; } q = { 0, 1, 0 }; if (sys(168, (long)&q, 1, 0, 0, 0, 0) == 0) sys(168, 0, 0, 1, 0, 0, 0); }
        if (lights) lamps();
        if (bus) soundPin();
        events(); SysTick_Handler();
    }
    SysTick->VAL = SysTick->LOAD - us * 48; busy = false;
}
void systick_interrupt(void) {}
/* Wiring, from driver/keyboard.c */
static const uint8_t KEYPAD_COLS[5] = { 9, 8, 6, 5, 4 }, KEYPAD_ROWS[4] = { 20, 21, 22, 26 };
/* The keypad is read right after a wait: put on its rows what the driven column gives */
static void keypad(void) {
    static const uint8_t keys[6][4] = { { KEY_SIDE1, KEY_SIDE2, 255, 255 }, { KEY_MENU, KEY_1, KEY_4, KEY_7 }, { KEY_UP, KEY_2, KEY_5, KEY_8 },
        { KEY_DOWN, KEY_3, KEY_6, KEY_9 }, { KEY_EXIT, KEY_STAR, KEY_0, KEY_F }, { 255, 255, 255, 255 } };
    uint32_t rows = ~0u;
    for (int c = 0; c < 6; c++) for (int r = 0; r < 4; r++)
        if (keys[c][r] == key && (c == 0 || !AP8048_GPIO_BIT(GPIO_B_OUT, KEYPAD_COLS[c - 1]))) rows &= ~(1u << KEYPAD_ROWS[r]);
    AP8048_GPIO_REG(GPIO_B_IN) = rows;
}
void __wrap_SYSTICK_DelayUs(uint32_t n) { advance(n); keypad(); }
void __real_APP_Update(void);
void __wrap_APP_Update(void) { advance(500); __real_APP_Update(); }
uint32_t __real_SCHEDULER_GetTick1ms(void);
uint32_t __wrap_SCHEDULER_GetTick1ms(void) { advance(2); return __real_SCHEDULER_GetTick1ms(); }
uint16_t SarAdcChannelGetValue(uint8_t c) { return now < ptt2End ? 0 : now < pttEnd ? 1340 : 4095; }
uint16_t SarAdcGetGpioVoltage(uint8_t c) { return 1300; }

/* ---- flash ---- */
static void changing(void) { if (cut && --cut == 0) { LOG("radio: power cut\n"); stop(5); } }
void SpiFlashInfoInit(void) {}
int32_t SpiFlashGetInfo(SPI_FLASH_INFO *i) { i->Capacity = sizeof flash; return 0; }
int32_t SpiFlashIOCtl(uint32_t c, ...) { return 0; }
int32_t SpiFlashRead(uint32_t a, uint8_t *p, uint32_t n) { if ((uintptr_t)p & 3) unaligned++; if (a + n > sizeof flash) return -1; memcpy(p, flash + a, n); return 0; }
int32_t SpiFlashWrite(uint32_t a, uint8_t *p, uint32_t n) {
    if (a < 0xB0000) { LOG("radio: WRITE AT %x\n", a); stop(3); }
    writes++; for (uint32_t i = 0; i < n; i++) { if (i == n / 2) changing(); flash[a + i] &= p[i]; } advance(700); return 0; }
int32_t SpiFlashErase(uint32_t a, uint32_t n) {
    if (a < 0xB0000) { LOG("radio: ERASE AT %x\n", a); stop(3); }
    erases++; memset(flash + a, 0xFF, n / 2); changing(); memset(flash + a, 0xFF, n); advance(45000); return 0; }

/* ---- ROM of the chip: the only code that changes the program ---- */
static void show(uint32_t a, uint32_t n) {      /* the program, as the processor reads it */
    for (uint32_t i = (a & ~3u); i < a + n; i += 4) {
        uint32_t w; memcpy(&w, flash + i, 4);
        if (boot5) { w ^= cipher[(i - PROGRAM) / 4][1]; if (cipher[(i - PROGRAM) / 4][0]) w = __builtin_bswap32(w); }
        *(volatile uint32_t *)i = w;
    }
}
static void rom(const char *what, uint32_t a, uint32_t n, bool change) {
    if (*(volatile uint32_t *)0x4001F010 & 32) { LOG("radio: %s with the clock gated\n", what); stop(3); }
    if (change && (a < PROGRAM || a + n > PROGRAM_END)) { LOG("radio: ROM %s AT %x\n", what, (unsigned)a); stop(3); }
    if (change && !(*(volatile uint32_t *)0xE000E180)) { LOG("radio: %s with interrupts\n", what); stop(3); }
}
static int32_t romRead(void *i, uint32_t a, void *p, uint32_t n) { rom("read", a, n, false); memcpy(p, flash + a, n); return 0; }
static int32_t romWrite(void *i, uint32_t a, const uint8_t *p, uint32_t n) {
    rom("write", a, n, true); writes++;
    if (weak && ++programWrites % weak == 0) return -1;
    for (uint32_t k = 0; k < n; k++) { if (k == n / 2) changing(); flash[a + k] &= p[k]; }
    show(a, n); return 0; }
static int32_t romErase(void *i, uint32_t a, uint32_t n) {
    rom("erase", a, n, true); erases++;
    if (refuse) return -1;
    memset(flash + a, 0xFF, n / 2); changing(); memset(flash + a, 0xFF, n); show(a, n); return 0; }
static int32_t romIoctl(void *i, uint32_t c, void *p, uint32_t n) { rom("ioctl", 0, 0, false); return 0; }
/* The copier restarts the radio by itself, then waits: look at it from time to time */
static void watch(int s) { if (SCB->AIRCR == 0x05FA0004u) { SCB->AIRCR = 0; RADIO_Restart(); } }

/* ---- the rest of the chip ---- */
void ClkDpllClose(void) {} uint32_t ClkModuleClkSelGet(void) { return 0; } void ClkModuleDivSet(uint32_t d) {} void ClkModuleEn(uint32_t m) {}
void ClkModuleGateEn(uint32_t m) {} void ClkSwitchDpllToRc(void) {} uint32_t RC48MHzTrimBy1MHz(void) { return 0; } uint32_t ClkUseOsc32kCheckRc48m(void) { return 0; } void GpioBuartRxIoConfig(uint8_t c) {} void GpioBuartTxIoConfig(uint8_t c) {}
void GpioClrRegBits(uint8_t r, uint32_t g) {} void GpioSpimIoConfig(uint8_t c) {} void GpioSwIoConfig(uint8_t c) {}
void Timer0Close(void) {} void Timer0IntClr(void) {} void Timer0Set(uint32_t u) {}
void SarAdcGpioSel(uint8_t c) {} void SarAdcLdoinVolInit(void) {} void Timer1Close(void) {} void Timer1IntClr(void) {}
/* A stopwatch during page writes. Pulse timing is tested by check_backlight.js. */
static uint32_t timer1Start;
void Timer1Set(uint32_t u) { timer1Start = now * 1000u + us; }
uint32_t Timer1GetTime(void) { return (now * 1000u + us - timer1Start) * 48u; }

/* ---- faults: what Core/Src/appcall.S does on the radio ---- */
struct context { unsigned long flags, link, stack[3], trap, error, mask, r[16], cpsr, address; };
static void fault(int s, void *info, struct context *c) {
    crashes++;
    LOG("radio: fault, signal %d, pc=%x address=%x at %u ms, app running: %d\n", s, (unsigned)c->r[15], (unsigned)c->address, (unsigned)now, APP_CallSp != 0);
    if (!APP_CallSp) stop(3);
    c->r[0] = c->r[1] = c->r[2] = c->r[3] = 0; c->r[13] = APP_CallSp; c->r[15] = (uint32_t)APP_Crashed & ~1u; c->cpsr |= 0x20; c->cpsr &= ~0x0600FC00u;
}
__attribute__((naked)) static void back(void) { __asm("movs r7, #173\n svc 0"); }
static void map(uint32_t at, uint32_t size) { if ((uint32_t)sys(192, at, size, 3, 0x32, -1, 0) != at) { LOG("radio: no memory at %x\n", (unsigned)at); EXIT(4); } }

__attribute__((used)) static void begin(long *sp) {
    char **argv = (char **)(sp + 1), **env = argv + sp[0] + 1;
    static uint8_t other[16384];
    if (sp[0] < 3) EXIT(2);
    for (; *env; env++) {
        char *p = *env;
        if (!strncmp(p, "CUT=", 4)) { p += 4; cut = number(&p); }
        else if (!strncmp(p, "FAST=", 5)) { p += 5; fast = number(&p); }
        else if (!strncmp(p, "REFUSE=", 7)) refuse = true;
        else if (!strncmp(p, "LIGHTS=", 7)) lights = true;
        else if (!strncmp(p, "BUS=", 4)) bus = true;
        else if (!strncmp(p, "WEAK=", 5)) { p += 5; weak = number(&p); }
        else if (!strncmp(p, "CIPHER=", 7)) { long c = OPEN(p + 7, 0); boot5 = READ(c, cipher, sizeof cipher) == sizeof cipher; CLOSE(c); if (!boot5) EXIT(2); }
    }
    flashFile = argv[1]; cable = sp[0] > 3;
    long f = OPEN(argv[1], 0), k, n = 0; while (n < (long)sizeof flash && (k = READ(f, flash + n, sizeof flash - n)) > 0) n += k; CLOSE(f);
    if (n != sizeof flash) EXIT(2);
    f = OPEN(argv[2], 0); READ(f, script, sizeof script - 1); CLOSE(f);
    map(0x40000000, 0x30000); map(0x42000000, 0x500000); map(0xE000E000, 0x1000);
    map(PROGRAM, PROGRAM_END - PROGRAM); show(PROGRAM, PROGRAM_END - PROGRAM);
    map(0x7C0000, 0x1000); sys(125, 0x7C0000, 0x1000, 7, 0, 0, 0);
    void *const functions[5] = { romRead, romWrite, romErase, 0, romIoctl };
    for (int i = 0; i < 5; i++) {       /* ldr pc, [pc, #0x40 - 4], and the address there */
        ((uint16_t *)(0x7C0410 + 4 * i))[0] = 0xF8DF; ((uint16_t *)(0x7C0410 + 4 * i))[1] = 0xF03C;
        *(void **)(0x7C0450 + 4 * i) = functions[i];
    }
    *(volatile uint32_t *)0x4001F010 = ~0u;             /* clocks that stop between two uses */
    *(volatile uint32_t *)0x4222041C = 1;               /* the byte for the screen is sent */
    sys(125, 0x20000000, 0x2000, 7, 0, 0, 0);       /* apps run from there */
    struct { void *p; int flags; uint32_t size; } stack = { other, 0, sizeof other }; sys(186, (long)&stack, 0, 0, 0, 0, 0);
    struct { void *handler; unsigned long flags; void *restorer; uint32_t mask[2]; } act = { fault, 0x4C000004u, (void *)((uint32_t)back | 1u), { 0, 0 } };
    for (int s = 4; s <= 11; s++) if (s == 4 || s == 5 || s == 7 || s == 8 || s == 11) sys(174, s, (long)&act, 0, 8, 0, 0);
    act.handler = watch; act.flags = 0x14000004u; sys(174, 14, (long)&act, 0, 8, 0, 0);
    uint32_t every[4] = { 0, 20000, 0, 20000 }; sys(104, 0, (long)every, 0, 0, 0, 0);
    Main();
}
__attribute__((naked, used)) void _start(void) { __asm("mov r0, sp\n b begin"); }
