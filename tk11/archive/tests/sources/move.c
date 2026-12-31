/* The settings of an earlier build, brought to their place by the real py25q16.c.
 *
 *   move IMAGE AFTER       starts on this content, writes the result to AFTER; then cuts
 *                          the power at each write and each erase, in several ways
 *   move - SEED COUNT      COUNT made-up radios: settings in any sectors, places partly
 *                          taken, cuts one after the other, chip that refuses to write
 *
 * Whatever happens: Fusion reads the same data as before, and the sectors that are
 * neither its own nor a place of its own never change. */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/ap8048.h"
#include "driver/flash_layout.h"
#include "driver/py25q16.c"

#define SECTORS (LAYOUT_FLASH_SIZE / 0x1000u)
typedef uint8_t Sector_t[4096];
static Sector_t flash[SECTORS], start[SECTORS], wanted[SECTOR_COUNT];
static const uint16_t PLACE[SECTOR_COUNT] = { 0x159, 0x15A, 0x15B, 0x15C, 0x15D, 0x15E, 0x15F, 0x160, 0x161, 0x162, 0x163, 0x0B1, 0x0B2 };
static const uint32_t LOGICAL[SECTOR_COUNT] = { 0x0, 0x1000, 0x2000, 0x3000, 0x4000, 0x5000, 0x6000, 0x7000, 0x8000, 0x9000, 0xA000, 0x10000, 0x11000 };

static int     ops, cutAt, failAt;      /* 0: never */
static int     faultAt;                 /* this write goes wrong: a bit does not hold, or it cannot be read back */
static uint32_t faultIn;                /* counts the writes to this sector only, 0: to any */
static bool    faultRead, readFails;
static jmp_buf power;

void BACKLIGHT_FlashBegin(bool programPage) { (void)programPage; } void BACKLIGHT_FlashEnd(void) {}
void SpiFlashInfoInit(void) {}
int32_t SpiFlashGetInfo(SPI_FLASH_INFO *i) { i->Capacity = sizeof flash; return 0; }
int32_t SpiFlashIOCtl(uint32_t c, ...) { return 0; }
int32_t SpiFlashRead(uint32_t a, uint8_t *p, uint32_t n)
{
    if (readFails) { readFails = false; return -1; }
    memcpy(p, (uint8_t *)flash + a, n);
    return 0;
}
int32_t SpiFlashWrite(uint32_t a, uint8_t *p, uint32_t n)
{
    uint8_t *cell = (uint8_t *)flash + a;
    ops++;
    if (failAt && ops >= failAt) return -1;
    if (ops == cutAt) {
        const uint32_t done = random() % (random() % 2 ? 6 : n + 1);     /* often in the magic number */
        for (uint32_t i = 0; i < done; i++) cell[i] &= p[i];
        if (done < n) cell[done] &= p[done] | random();     /* some bits only */
        longjmp(power, 1);
    }
    for (uint32_t i = 0; i < n; i++) cell[i] &= p[i];
    if (faultAt && (!faultIn || a / 4096 == faultIn) && --faultAt == 0) {
        if (faultRead) { readFails = true; return 0; }
        const uint32_t i = random() % n;
        for (uint32_t k = 0; k < n; k++)
            if (p[(i + k) % n] != 0xFF) { cell[(i + k) % n] |= ~p[(i + k) % n] & -(~p[(i + k) % n] & 0xFF); break; }
    }
    return 0;
}
int32_t SpiFlashErase(uint32_t a, uint32_t n)
{
    uint8_t *cell = (uint8_t *)flash + a;
    ops++;
    if (failAt && ops >= failAt) return -1;
    if (ops == cutAt) {
        const int kind = random() % 3;                      /* nothing, a part, some bits */
        for (uint32_t i = 0; i < n; i++)
            if (kind == 1 ? i < n / 3 : kind == 2) cell[i] |= kind == 1 ? 0xFF : random();
        longjmp(power, 1);
    }
    memset(cell, 0xFF, n);
    return 0;
}

/* One start of the radio. Returns false when the power was cut. */
static bool boot(int cut, int fail)
{
    ops = 0; cutAt = cut; failAt = fail;
    gCacheIndex = CACHE_EMPTY; gCalibrationBlank = true; readFails = false;
    if (setjmp(power)) return false;
    PY25Q16_Init();
    return true;
}

static bool blank(uint32_t s) { return IsBlank(flash[s], 4096); }
static bool blank_start(uint32_t s) { return IsBlank(start[s], 4096); }
static bool in(const uint16_t *list, uint32_t s) { for (int i = 0; i < SECTOR_COUNT; i++) if (list[i] == s) return true; return false; }

#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s (radio %d)\n", __LINE__, #x, radio); exit(1); } } while (0)
static int radio;

/* old: the sectors listed at the start; taken: the places that hold something else */
static void check(const uint16_t *old, uint32_t home, const bool *taken, bool finished)
{
    CHECK(gPersistent && !gFirstUse && gDirectorySector == home);
    for (int i = 0; i < SECTOR_COUNT; i++) {
        static Sector_t got;
        CHECK(!memcmp(flash[gSectorMap[i]], wanted[i], 4096));
        PY25Q16_ReadBuffer(LOGICAL[i], got, 4096);
        if (IsLogged(i)) CHECK(!memcmp(got, wanted[i], LOG_OFFSET) && IsBlank(got + LOG_OFFSET, 4096 - LOG_OFFSET));  /* made-up sectors: no valid log */
        else CHECK(i == INDEX_CALIBRATION && gCalibrationBlank ? !memcmp(got, &DEFAULT_CALIBRATION, sizeof DEFAULT_CALIBRATION) : !memcmp(got, wanted[i], 4096));
        if (finished) CHECK(gSectorMap[i] == (taken[i] ? old[i] : PLACE[i]));
    }
    for (uint32_t s = 0; s < SECTORS; s++) {
        if (s == home || in(gSectorMap, s)) continue;
        if (in(old, s)) { if (finished) CHECK(blank(s)); continue; }
        bool free_place = false;
        for (int i = 0; i < SECTOR_COUNT; i++) free_place |= PLACE[i] == s && !taken[i];
        if (!free_place) CHECK(!memcmp(flash[s], start[s], 4096));
    }
    if (finished) {
        /* A single valid record: an earlier build only reads the first one, and must not follow an old map */
        for (uint32_t page = 0; page < RECORD_COUNT; page++) {
            Directory_t d;
            CHECK((DirectoryRead(home, page, &d) != RECORD_NONE) == (page == gDirectoryPage));
        }
        /* Nothing left to do next time */
        static Sector_t same[SECTORS];
        memcpy(same, flash, sizeof flash);
        CHECK(boot(0, 0) && ops == 0 && !memcmp(same, flash, sizeof flash));
        memcpy(flash, same, sizeof flash);
    }
}

static void load(const uint16_t *map) { for (int i = 0; i < SECTOR_COUNT; i++) memcpy(wanted[i], start[map[i]], 4096); }

static int one_image(const char *image, const char *after)
{
    static const bool none[SECTOR_COUNT];
    uint16_t old[SECTOR_COUNT];
    uint32_t home = 0;
    FILE *f = fopen(image, "rb");
    if (!f || fread(start, 1, sizeof start, f) != sizeof start) return 2;
    fclose(f);
    for (uint32_t s = 0xB0; s < 0x1FC && !home; s++) if (!memcmp(start[s], "TUF4", 4)) home = s;
    memcpy(old, start[home] + 8, sizeof old);
    load(old);

    memcpy(flash, start, sizeof flash);
    boot(0, 0);
    const int total = ops;
    check(old, home, none, true);
    f = fopen(after, "wb");
    fwrite(flash, 1, sizeof flash, f);
    fclose(f);

    int cuts = 0;
    for (int cut = 1; cut <= total; cut++)
        for (int again = 0; again < 8; again++) {
            memcpy(flash, start, sizeof flash);
            CHECK(!boot(cut, 0));
            if (again >= 4) boot(1 + random() % 6, 0);      /* the next start is cut too */
            CHECK(boot(0, 0));
            check(old, home, none, true);
            cuts++;
        }
    printf("%d writes and erases, %d power cuts\n", total, cuts);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 3) return one_image(argv[1], argv[2]);

    int stayed = 0, cuts = 0, refused = 0, faults = 0;
    srandom(atoi(argv[2]));
    for (radio = 1; radio <= atoi(argv[3]); radio++) {
        uint16_t sector[SECTOR_COUNT + 1];
        bool     taken[SECTOR_COUNT];
        const int crowded = random() % 3;

        /* Earlier builds: the sectors after 0x0B0000, or any others, places included */
        memset(start, 0xFF, sizeof start);
        for (int i = 0; i <= SECTOR_COUNT; i++)
            for (bool again = true; again;) {
                sector[i] = !crowded ? 0xB0 + i : random() % 3 ? 0xB0 + random() % (0x1FC - 0xB0) : random() % 2 ? 0xB0 + random() % 3 : 0x159 + random() % 11;
                again = false;
                for (int j = 0; j < i; j++) again |= sector[j] == sector[i];
            }
        const uint32_t  home = sector[0];
        const uint16_t *old  = sector + 1;

        for (int i = 0; i < SECTOR_COUNT; i++)              /* blank, a few bytes, or full */
            for (int n = (int[]){ 0, 40, 4096 }[random() % 3]; n > 0; n--) start[old[i]][random() % 4096] = random();
        Directory_t d = { DIRECTORY_MAGIC, DIRECTORY_VERSION, SECTOR_COUNT };
        memcpy(d.Sector, old, sizeof d.Sector);
        d.Crc = CRC_Calculate(&d, offsetof(Directory_t, Crc));
        memcpy(start[home], &d, sizeof d);
        load(old);

        /* Other data around, and on some of the places */
        for (uint32_t s = 0; s < SECTORS; s++)
            if (s != home && !in(old, s) && random() % 100 < (crowded ? 30 : 2))
                for (int n = random() % 2 ? 1 : 500; n > 0; n--) start[s][random() % 4096] = random() % 255;
        for (int i = 0; i < SECTOR_COUNT; i++) {
            const uint32_t p = PLACE[i];
            taken[i] = p == home || (!in(old, p) && !blank_start(p));
        }
        /* A place held by a sector that cannot leave its own is taken too */
        for (bool change = true; change;) {
            change = false;
            for (int i = 0; i < SECTOR_COUNT; i++)
                for (int j = 0; j < SECTOR_COUNT; j++)
                    if (!taken[i] && i != j && old[j] == PLACE[i] && taken[j]) taken[i] = change = true;
        }
        /* Two sectors in each other's place: nobody can start, and that is fine */
        bool swap = false;
        for (int i = 0; i < SECTOR_COUNT; i++) {
            int j = i, steps = 0;
            while (steps++ < 14 && old[j] != PLACE[j]) {
                int k = 0;
                while (k < SECTOR_COUNT && old[k] != PLACE[j]) k++;
                if (k == SECTOR_COUNT) break;
                j = k;
            }
            swap |= steps >= 14;
        }

        memcpy(flash, start, sizeof flash);
        if (random() % 4 == 0) {                            /* the chip stops accepting writes */
            boot(0, 1 + random() % 30);
            check(old, home, taken, false);
            refused++;
        }
        else if (random() % 2 == 0) {                       /* one write goes wrong */
            faultIn   = random() % 2 ? home : 0;
            faultAt   = 1 + random() % (faultIn ? 6 : 200);
            faultRead = random() % 2;
            boot(0, 0);
            faultAt   = 0;
            check(old, home, taken, false);
            /* A setting changes before the next start: this one must not be lost. In a sector
             * without a log, to compare it with the flash itself */
            PY25Q16_WriteBuffer(0x8000, (uint8_t[]){ radio, radio >> 8, random(), 0x5A }, 4, false);
            memcpy(wanted[8], flash[gSectorMap[8]], 4096);
            check(old, home, taken, false);
            faults++;
            swap = true;                                    /* a sector may have to stay */
        }
        for (int n = random() % 6; n > 0; n--) cuts += !boot(1 + random() % (random() % 2 ? 8 : 200), 0);
        CHECK(boot(0, 0));
        check(old, home, taken, !swap);
        for (int i = 0; i < SECTOR_COUNT; i++) if (gSectorMap[i] != PLACE[i]) { stayed++; break; }
    }
    printf("ok, %d with sectors that could not move, %d power cuts, %d chips that refuse, %d writes gone wrong\n", stayed, cuts, refused, faults);
    return 0;
}
