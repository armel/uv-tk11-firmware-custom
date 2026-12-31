/* Where does the real py25q16.c put the settings? First start on made-up flashes.
 *
 *   alloc IMAGE            starts on this content, prints what the driver chose
 *   alloc - SEED COUNT     COUNT random flashes, checked against a second, simpler
 *                          version of the rule written here
 *
 * The flash refuses, and reports, any write outside the sectors the rule allows. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/ap8048.h"
#include "driver/flash_layout.h"
#include "driver/py25q16.c"

#define SECTORS (LAYOUT_FLASH_SIZE / 0x1000u)
static uint8_t flash[LAYOUT_FLASH_SIZE];
static bool    touched[SECTORS];

void BACKLIGHT_FlashBegin(bool programPage) { (void)programPage; } void BACKLIGHT_FlashEnd(void) {}
void SpiFlashInfoInit(void) {}
int32_t SpiFlashGetInfo(SPI_FLASH_INFO *i) { i->Capacity = sizeof flash; return 0; }
int32_t SpiFlashRead(uint32_t a, uint8_t *p, uint32_t n) { memcpy(p, flash + a, n); return 0; }
int32_t SpiFlashWrite(uint32_t a, uint8_t *p, uint32_t n)
{
    touched[a / 4096] = true;
    for (uint32_t i = 0; i < n; i++) flash[a + i] &= p[i];
    return 0;
}
int32_t SpiFlashErase(uint32_t a, uint32_t n) { touched[a / 4096] = true; memset(flash + a, 0xFF, n); return 0; }
int32_t SpiFlashIOCtl(uint32_t c, ...) { return 0; }

static void start(void)
{
    memset(touched, 0, sizeof touched);
    PY25Q16_Init();
}

static void print(void)
{
    printf("persistent=%d first=%d sectors=", gPersistent, gFirstUse);
    if (gPersistent) {
        printf("%03x", gDirectorySector);
        for (int i = 0; i < SECTOR_COUNT; i++) printf(" %03x", gSectorMap[i]);
    }
    printf("\n");
}

#define CHECK(x) do { if (!(x)) { printf("FAIL line %d, flash %d\n", __LINE__, n); print(); return 1; } } while (0)

int main(int argc, char **argv)
{
    if (argc == 2) {
        FILE *f = fopen(argv[1], "rb");
        if (!f || fread(flash, 1, sizeof flash, f) != sizeof flash) return 2;
        start();
        print();
        return 0;
    }

    int full = 0, spilled = 0;
    srandom(atoi(argv[2]));
    for (int n = 0; n < atoi(argv[3]); n++) {
        static uint8_t before[sizeof flash];
        uint16_t want[14];
        int      count = 0;

        /* From nearly blank to nearly full; one byte is enough to use a sector */
        const int density = random() % 101;
        memset(flash, 0xFF, sizeof flash);
        for (uint32_t s = 0; s < SECTORS; s++)
            if (random() % 100 < density) flash[s * 4096 + random() % 4096] = random() % 255;
        memcpy(before, flash, sizeof flash);

        /* The place of each sector: directory, config M, calibration, logo. When it is
         * not blank: the next app page that is */
        static const uint16_t place[14] = { 0x0B0, 0x159, 0x15A, 0x15B, 0x15C, 0x15D, 0x15E, 0x15F,
                                            0x160, 0x161, 0x162, 0x163, 0x0B1, 0x0B2 };
        bool blank[SECTORS];
        for (uint32_t s = 0; s < SECTORS; s++) {
            blank[s] = true;
            for (int i = 0; i < 4096; i++) blank[s] &= flash[s * 4096 + i] == 0xFF;
        }
        uint32_t page = 0x17A;
        int      moved_out = 0;
        for (; count < 14; count++) {
            if (blank[place[count]]) { want[count] = place[count]; continue; }
            while (page < 0x1FB && !blank[page]) page++;
            if (page == 0x1FB) break;
            want[count] = page++;
            moved_out++;
        }

        start();
        CHECK(gFirstUse && gPersistent == (count == 14));
        if (count < 14) {
            CHECK(!memcmp(before, flash, sizeof flash));
            full++;
            continue;
        }
        CHECK(gDirectorySector == want[0]);
        for (int i = 0; i < 13; i++) CHECK(gSectorMap[i] == want[i + 1]);
        spilled += moved_out > 0;

        /* Write everywhere, start again: same place, same data, nothing else changed */
        static const uint32_t logical[] = { 0x0, 0x3FF0, 0x7FF0, 0x8000, 0x9000, 0xA000, 0x10000, 0x11000 };
        for (unsigned i = 0; i < sizeof logical / 4; i++) PY25Q16_WriteBuffer(logical[i], "TK11 layout test", 16, false);
        for (uint32_t s = 0; s < SECTORS; s++) {
            bool ours = false;
            for (int i = 0; i < 14; i++) ours |= want[i] == s;
            CHECK(ours || (!touched[s] && !memcmp(before + s * 4096, flash + s * 4096, 4096)));
        }
        start();
        CHECK(gPersistent && !gFirstUse && gDirectorySector == want[0]);
        for (unsigned i = 0; i < sizeof logical / 4; i++) {
            char data[16];
            PY25Q16_ReadBuffer(logical[i], data, 16);
            CHECK(!memcmp(data, "TK11 layout test", 16));
        }

        /* A directory anywhere it could be: still found */
        const uint32_t moved = 0x0C9 + random() % (0x1FC - 0x0C9);
        bool clash = false;
        for (int i = 0; i < 14; i++) clash |= want[i] == moved;
        if (!clash) {
            memcpy(flash + moved * 4096, flash + want[0] * 4096, 4096);
            memset(flash + want[0] * 4096, 0xFF, 4096);
            start();
            CHECK(gPersistent && !gFirstUse && gDirectorySector == moved && gSectorMap[12] == want[13]);
        }
    }
    printf("ok, %d without enough room, %d that also took app pages\n", full, spilled);
    return 0;
}
