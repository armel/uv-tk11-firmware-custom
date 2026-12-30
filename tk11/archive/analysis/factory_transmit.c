/* Runs functions of the official firmware 5.00.19 as they are, and prints what they ask of the
 * two radio chips and of the pins. Compiled and started by factory_transmit.py. */
#include <stdbool.h>
#include <stdint.h>

static long sys(long n, long a, long b, long c, long d, long e, long f) {
    register long r0 __asm("r0") = a, r1 __asm("r1") = b, r2 __asm("r2") = c, r3 __asm("r3") = d,
                  r4 __asm("r4") = e, r5 __asm("r5") = f, r7 __asm("r7") = n;
    __asm volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7) : "memory");
    return r0;
}
static void put(const char *s) { long n = 0; while (s[n]) n++; sys(4, 1, (long)s, n, 0, 0, 0); }
static void hex(uint32_t v, int digits) {
    char t[9]; t[digits] = 0;
    for (int i = digits - 1; i >= 0; i--, v >>= 4) t[i] = "0123456789ABCDEF"[v & 15];
    put(t);
}
static void number(uint32_t v) { char t[11]; int i = 10; t[i] = 0; do t[--i] = '0' + v % 10; while (v /= 10); put(t + i); }
static void load(const char *name, void *to, long size) {
    long f = sys(5, (long)name, 0, 0, 0, 0, 0), k;
    while (size > 0 && (k = sys(3, f, (long)to, size, 0, 0, 0)) > 0) { to = (char *)to + k; size -= k; }
    sys(6, f, 0, 0, 0, 0, 0);
}
static void map(uint32_t at, uint32_t size) { if ((uint32_t)sys(192, at, size, 7, 0x32, -1, 0) != at) { put("no memory\n"); sys(248, 1, 0, 0, 0, 0, 0); } }

static uint8_t flash[0x200000];

/* ---- What takes the place of the lowest functions of the official firmware ---- */
static void reg(uint32_t chip, uint32_t address, uint32_t value) {
    put(chip ? "BK4819N " : "BK4829 "); put("REG_"); hex(address, 2); put("="); hex(value & 0xFFFF, 4); put("\n");
}
static void pin(uint32_t port, uint32_t bits, int level) {
    put("pin "); put(port == 1 ? "A" : port == 11 ? "B" : port == 21 ? "C" : "?"); number(31 - __builtin_clz(bits)); put(level ? "=1\n" : "=0\n");
}
static void set(uint32_t port, uint32_t bits) { pin(port, bits, 1); }
static void clear(uint32_t port, uint32_t bits) { pin(port, bits, 0); }
static void wait(uint32_t ms) { put("wait "); number(ms); put(" ms\n"); }
static void say(void) {}
static void flashRead(uint32_t at, uint8_t *to, uint32_t n) { while (n--) *to++ = flash[at++]; }

static void replace(uint32_t at, void *by) {
    if (at & 2) { *(volatile uint16_t *)at = 0xBF00; at += 2; }
    ((volatile uint16_t *)at)[0] = 0xF8DF; ((volatile uint16_t *)at)[1] = 0xF000;       /* ldr pc, [pc] */
    ((volatile uint32_t *)at)[1] = (uint32_t)by | 1;
}
#define CALL(at) ((void (*)(uint32_t, uint32_t, uint32_t, uint32_t))((at) | 1))

/* ---- Variables of the official firmware, named after its own messages ---- */
#define SETTINGS    0x200035F4u
#define CURRENT     (*(volatile uint32_t *)0x20001138)
struct channel { uint32_t frequency; uint8_t toneType, pad[3]; uint32_t tone; };
struct vfo {
    uint8_t pad0[16], powerLevel, pad17[6], squelch, pad24[72];
    struct channel *rx, *tx;                                        /* +96, +100 */
    uint8_t pad104[10], powLevelValue, paGainValue, rxBand, modulation, narrow, pad119[60];
};

/* The six thresholds of a frequency for the levels 1 to 9 */
static void squelch(struct vfo *vfo, uint32_t frequency) {
    put("squelch "); number(frequency); put(":");
    for (int level = 1; level < 10; level++) {
        vfo->squelch = level; CALL(0x11930)(0, (uint32_t)vfo, 0, 0);
        const uint8_t *t = (const uint8_t *)vfo + 108;          /* RSSI, noise, glitch to open, then to close */
        for (int i = 0; i < 6; i++) { put(i ? "," : " "); number(t[i]); }
    }
    put("\n");
}

__attribute__((used)) static void begin(long *sp) {
    char **argv = (char **)(sp + 1);
    static struct channel channel; static struct vfo vfo;
    map(0x8000, 0x60000 - 0x8000); map(0x20000000, 0x20000); map(0x40000000, 0x30000); map(0x42000000, 0x500000);
    load(argv[1], (void *)0x8000, 0x60000 - 0x8000); load(argv[2], flash, sizeof flash);
    replace(0xB3E2, reg); replace(0x41C08, set); replace(0x419E0, clear); replace(0x8D38, wait);
    replace(0xD534, say); replace(0x9072, flashRead);
    sys(983042, 0x8000, 0x60000, 0, 0, 0, 0);                       /* cacheflush */

    bool onlySquelch = argv[3][0] == '-';
    for (int i = 3 + onlySquelch; i < sp[0]; i++) {
        uint32_t f = 0; for (const char *p = argv[i]; *p; p++) f = f * 10 + *p - '0';
        channel.frequency = f; vfo.rx = vfo.tx = &channel; CURRENT = (uint32_t)&vfo;
        *(volatile uint32_t *)0x2000105C = 0x80008000u;             /* REG_33 of the two chips, after their start */

        if (onlySquelch) { squelch(&vfo, f); continue; }
        put("== frequency "); number(f); put("\n");
        for (int chip = 0; chip < 2; chip++) {                      /* one VFO at a time */
            *(volatile uint8_t *)(SETTINGS + 576) = 0; *(volatile uint8_t *)(SETTINGS + 16) = chip;
            *(volatile uint32_t *)(SETTINGS + chip * 140 + 736) = (uint32_t)&channel;
            put(chip ? "-- receive, VFO B\n" : "-- receive, VFO A\n");
            CALL(0x14F42)(0, 0, 0, 0); CALL(0xB796)(0, 2, 1, 0);
        }
        for (int level = 0; level < 3; level++) {
            vfo.powerLevel = level;
            CALL(0x11930)(0, (uint32_t)&vfo, 0, 0);
            put("power "); number(level); put(" bias "); number(vfo.powLevelValue); put(" gain "); number(vfo.paGainValue); put("\n");
        }
        *(volatile uint32_t *)0x2000105C = 0x80008000u;
        put("-- transmit\n"); CALL(0x16020)(0, 0, 0, 0);
        put("-- stop\n"); CALL(0x16932)(0, 0, 0, 0);
    }
    sys(248, 0, 0, 0, 0, 0, 0);
}
__attribute__((naked, used)) void _start(void) { __asm("mov r0, sp\n b begin"); }
