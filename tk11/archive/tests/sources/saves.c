/* The VFOs and settings, and the log of their changes, by the real py25q16.c.
 *
 *   saves SEED COUNT       COUNT made-up radios: writes of any size, restarts, power cuts,
 *                          writes that go wrong, an older firmware that ignores the log
 *
 * What is read is always what was written. After a power cut, each byte is the old one
 * or the new one, unless the sector was being erased. Then: A/B pressed 5000 times. */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/ap8048.h"
#include "driver/flash_layout.h"
#include "driver/py25q16.c"

static uint8_t flash[LAYOUT_FLASH_SIZE];
static int     ops, erases, cutAt, faultAt;     /* 0: never */
static bool    erased;                          /* since the last write asked by the test */
static bool    cutAfterPage;
static jmp_buf power;

void BACKLIGHT_FlashBegin(bool programPage) { (void)programPage; } void BACKLIGHT_FlashEnd(void) {}
void SpiFlashInfoInit(void) {}
int32_t SpiFlashGetInfo(SPI_FLASH_INFO *i) { i->Capacity = sizeof flash; return 0; }
int32_t SpiFlashIOCtl(uint32_t c, ...) { return 0; }
int32_t SpiFlashRead(uint32_t a, uint8_t *p, uint32_t n) { memcpy(p, flash + a, n); return 0; }
int32_t SpiFlashWrite(uint32_t a, uint8_t *p, uint32_t n)
{
    uint8_t *cell = flash + a;
    if (n != 256 || a % 256 || ((uintptr_t)p & 3)) { printf("FAIL: write of %u bytes at %x\n", n, a); exit(1); }
    if (++ops == cutAt) {
        if (random() % 2) {                                 /* the first bytes */
            const uint32_t done = random() % n;
            for (uint32_t i = 0; i < done; i++) cell[i] &= p[i];
            cell[done] &= p[done] | random();
        }
        else                                                /* or some bits, anywhere */
            for (uint32_t i = 0; i < n; i++) cell[i] &= p[i] | random();
        longjmp(power, 1);
    }
    for (uint32_t i = 0; i < n; i++) cell[i] &= p[i];
    if (cutAfterPage) longjmp(power, 1);
    if (ops == faultAt)                                     /* a bit that does not hold */
        for (uint32_t i = random() % n, k = 0; k < n; k++, i = (i + 1) % n)
            if (p[i] != 0xFF) { cell[i] |= ~p[i] & -(~p[i] & 0xFF); break; }
    return 0;
}
int32_t SpiFlashErase(uint32_t a, uint32_t n)
{
    erases++;
    erased = true;
    if (++ops == cutAt) {
        const int kind = random() % 3;                      /* nothing, a part, some bits */
        for (uint32_t i = 0; i < n; i++)
            if (kind == 1 ? i < n / 3 : kind == 2) flash[a + i] |= kind == 1 ? 0xFF : random();
        longjmp(power, 1);
    }
    memset(flash + a, 0xFF, n);
    return 0;
}

static int radio;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s (radio %d)\n", __LINE__, #x, radio); exit(1); } } while (0)

/* What the VFOs and the settings must be, then a sector without a log */
#define PARTS 3
static const uint32_t PART[PARTS]  = { 0x9000, 0xA000, 0x8000 };
static const uint32_t ROOM[PARTS]  = { 0x200, 0x200, 0x1000 };
static uint8_t        want[PARTS][4096], old[4096], got[4096], data[4096];

static uint8_t *raw(int part) { return flash + gSectorMap[PART[part] / 4096] * 4096; }

static void restart(void)
{
    cutAt = faultAt = 0;
    gCacheIndex = CACHE_EMPTY;
    memset(gLogged, random(), sizeof gLogged);
    PY25Q16_Init();
    CHECK(gPersistent);
}

static void check(void)
{
    for (int part = 0; part < PARTS; part++) {
        PY25Q16_ReadBuffer(PART[part], got, 4096);
        CHECK(!memcmp(got, want[part], 4096));
        const uint32_t from = random() % 4096, size = 1 + random() % (4096 - from);
        PY25Q16_ReadBuffer(PART[part] + from, got, size);
        CHECK(!memcmp(got, want[part] + from, size));
    }
}

/* A write like those of the firmware: a block, of which a few bytes change */
static uint32_t from, size;
static void choose(int part)
{
    from = random() % (ROOM[part] < 4096 ? ROOM[part] + 64 : 4096 - 512);
    size = 1 + random() % (random() % 8 ? 16 : 200);
    memcpy(data, want[part] + from, size);
    for (int n = random() % 4 ? 1 + random() % 3 : size; n > 0; n--) data[random() % size] = random() % 3 ? random() : 0xFF;
    memcpy(old, want[part], 4096);
    for (uint32_t i = 0; i < size && from + i < ROOM[part]; i++) want[part][from + i] = data[i];
    erased = false;
}

int main(int argc, char **argv)
{
    static int cuts, lost, faults, full, others;
    static int part, step;
    static bool direct;

    srandom(atoi(argv[1]));
    for (radio = 1; radio <= atoi(argv[2]); radio++) {
        memset(flash, 0xFF, sizeof flash);
        memset(want, 0xFF, sizeof want);
        restart();
        check();

        for (step = 0; step < 300; step++) {
            part = random() % 5 % PARTS;
            const int what = random() % 100;

            if (what < 80) {                                /* a key, or the serial port */
                const int before = erases;
                choose(part);
                PY25Q16_WriteBuffer(PART[part] + from, data, size, false);
                full += part < 2 && erases != before;
            }
            else if (what < 90) {                           /* the power is cut */
                choose(part);
                direct = part == 2 || !gLogOpen[part];
                cutAt = ops + 1 + random() % (random() % 2 ? 1 : 4);
                if (!setjmp(power)) PY25Q16_WriteBuffer(PART[part] + from, data, size, false);
                else {
                    cuts++;
                    restart();
                    PY25Q16_ReadBuffer(PART[part], got, 4096);
                    lost += erased;
                    for (uint32_t i = 0; i < 4096 && !erased; i++) {
                        const uint8_t a = old[i], b = want[part][i], c = got[i];
                        CHECK(c == a || c == b || (direct && (a & b) == b && (c & b) == b && (c & ~a) == 0));
                    }
                    memcpy(want[part], got, 4096);
                }
                cutAt = 0;
            }
            else if (what < 95) {                           /* a bit does not hold */
                choose(part);
                faultAt = ops + 1;
                PY25Q16_WriteBuffer(PART[part] + from, data, size, false);
                faults += ops >= faultAt;
                faultAt = 0;
            }
            else if (what < 96) {                           /* reset to the default values */
                PY25Q16_SectorErase(PART[part]);
                memset(want[part], 0xFF, 4096);
            }
            else if (what < 98 && part < 2) {               /* an older firmware sets a bit; this one clears it again */
                uint8_t *const cell = raw(part) + random() % 0x200, value = *cell;
                if (value == 0xFF) continue;
                *cell |= value + 1;
                others++;
                memset(want[part], 0xFF, 4096);
                memcpy(want[part], raw(part), 0x200);
                restart();
                check();
                PY25Q16_WriteBuffer(PART[part] + (cell - raw(part)), &value, 1, false);
                want[part][cell - raw(part)] = value;
            }

            if (random() % 4 == 0) restart();
            check();
        }
        for (uint32_t s = 0xB3; s < 0x1FC; s++)             /* nothing else is touched */
            if (!IsListed(s)) CHECK(IsBlank(flash + s * 4096, 4096));
    }

    /* A complete page without the commit pass must not change the VFO.
     * The next append must leave the abandoned record invalid. */
    PY25Q16_SectorErase(PART[0]);
    PY25Q16_WriteBuffer(PART[0], &(uint8_t){ 0 }, 1, false);
    cutAfterPage = true;
    if (!setjmp(power)) {
        PY25Q16_WriteBuffer(PART[0], &(uint8_t){ 1 }, 1, false);
        CHECK(false);
    }
    cutAfterPage = false;
    restart();
    PY25Q16_WriteBuffer(PART[0] + 1, &(uint8_t){ 2 }, 1, false);
    restart();
    PY25Q16_ReadBuffer(PART[0], got, 2);
    CHECK(got[0] == 0 && got[1] == 2);

    /* A/B, 5000 times: TX_VFO in the settings, then the last frequency in the VFOs */
    const int before = erases;
    for (int i = 0; i < 5000; i++) {
        PY25Q16_WriteBuffer(0xA0C3, &(uint8_t){ i & 1 }, 1, false);
        if (i % 1000 == 0) restart();
    }
    CHECK(erases - before <= 5000 / 200);
    printf("ok, %d cuts, %d lost sectors, %d bad writes, %d full logs, %d older firmwares; A/B 5000 times: %d erases\n",
           cuts, lost, faults, full, others, erases - before);
    return 0;
}
