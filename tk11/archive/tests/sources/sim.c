/* Fake TK11 for the computer: the real uart.c, py25q16.c and ramprobe.c of the firmware,
 * a fake flash in memory, a fake RAM, and a pseudo-terminal instead of the cable.
 *
 *   sim IMAGE NOISE SEED RESTART
 *     IMAGE     content of the flash, 2 MB (only read)
 *     NOISE     1 byte in NOISE is damaged or lost, 0 for a perfect line
 *     RESTART   the session is forgotten after this many answers, 0 for never
 *
 * Environment variables:
 *   IMG         file that receives the flash at the start, then at the end
 *   RAM         kind of RAM: full, 64k, 48k, mirror32, hole28, mixed, onebad, freeze, rom
 *   LIE=1       the radio shows a sector (0x150000) as blank although it is not
 *   CHANGE=hex  a setting changes during the copy, when this address is read
 *   ERASE=fail  the chip refuses to erase; ERASE=cut: power cut in the middle of an erase
 *   WRITE=weak  one written bit does not hold
 *
 * Prints the name of the pseudo-terminal, then a summary on the standard error. */
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include <util.h>
#include "driver/ap8048.h"
#include "driver/py25q16.h"
#include "driver/crc.h"
#include "app/uart.c"
static uint8_t flash[0x200000];
static unsigned writes, erases, reads, outside, unaligned, frames; static uint32_t low = ~0u, high;
static void report(int);
static bool is(const char *name, const char *value) { const char *v = getenv(name); return v && !strcmp(v, value); }
static void touched(uint32_t a, uint32_t n) { if (a < low) low = a; if (a + n > high) high = a + n; }
static int noise; static int pty = -1;
uint8_t UART_DMA_Buffer[256]; static uint8_t rx;
uint8_t UART_RxWriteIndex(void) { return rx; }
void BACKLIGHT_FlashBegin(bool programPage) { (void)programPage; } void BACKLIGHT_FlashEnd(void) {}
void SpiFlashInfoInit(void) {}
int32_t SpiFlashGetInfo(SPI_FLASH_INFO *i) { i->Capacity = sizeof flash; return 0; }
static void rom_scratch(void);
int32_t SpiFlashRead(uint32_t a, uint8_t *p, uint32_t n) {
    reads++; if (a < 0x90000 || a + n > 0xA1000) outside++; if ((uintptr_t)p & 3) unaligned++;
    rom_scratch(); memcpy(p, flash + a, n);
    if (getenv("LIE") && n == 64 && a / 4096 == 0x150) memset(p, 0xFF, n);   /* the radio's own count misses it */
    if (getenv("CHANGE") && n == 256 && a == strtoul(getenv("CHANGE"), 0, 16)) flash[0x163010] = 0x12; /* settings saved during the copy */
    return 0; }
int32_t SpiFlashWrite(uint32_t a, uint8_t *p, uint32_t n) { writes++; touched(a, n); for (uint32_t i = 0; i < n; i++) flash[a+i] &= p[i]; if (is("WRITE", "weak")) flash[a] |= 1; return 0; }
int32_t SpiFlashErase(uint32_t a, uint32_t n) { if (is("ERASE", "fail")) return -1; erases++; touched(a, n); if (is("ERASE", "cut")) { memset(flash + a, 0xFF, n / 8); report(0); } memset(flash + a, 0xFF, n); return 0; }
int32_t SpiFlashIOCtl(uint32_t c, ...) { return 0; }
void UART_Send(const void *b, uint32_t n) {
    const uint8_t *p = b;
    for (uint32_t i = 0; i < n; i++) {
        uint8_t c = p[i];
        if (noise && random() % noise == 0) { if (random() % 2) continue; c ^= 1u << (random() % 8); }
        write(pty, &c, 1);
    }
    if (n == 4 && p[2] == 0xDC) frames++;
}
FakeSCB fakeScb;
static uint32_t cells[0x8000], cells0[0x8000]; static const char *kind; static unsigned ramWrites, tick;
static void report(int s) {
    fprintf(stderr, "sim: ram=%s ramWrites=%u restored=%d actlr=%u\n", kind, ramWrites, !memcmp(cells, cells0, sizeof cells), fakeScb.ACTLR);
    { FILE *f = fopen(getenv("IMG"), "wb"); fwrite(flash, 1, sizeof flash, f); fclose(f); }
    fprintf(stderr, "sim: replies=%u reads=%u outside=%u unaligned=%u writes=%u erases=%u touched=%x-%x\n", frames, reads, outside, unaligned, writes, erases, low, high);
    _exit(0); }
static void restarted(void) { fprintf(stderr, "sim: restarted\n"); report(0); }   /* order 0x05DD, the last of CHIRP */
#define B 0x20000000u
/* returns a cell index, -1 absent, -2 reads 0 and ignores writes */
static int cell(uint32_t a) { uint32_t o = a - B; if (o >= 0x20000) return -1;
  if (!strcmp(kind,"full") || !strcmp(kind,"rom")) return o/4;
  if (!strcmp(kind,"64k")) return o < 0x10000 ? o/4 : -1;
  if (!strcmp(kind,"48k")) return o < 0xC000 ? o/4 : -1;
  if (!strcmp(kind,"mirror32")) return (o % 0x8000)/4;
  if (!strcmp(kind,"hole28")) return (o % 0x8000) < 0x7000 ? (o % 0x8000)/4 : -1;
  if (!strcmp(kind,"mixed")) return o < 0x10000 ? o/4 : o < 0x18000 ? -2 : o/4;
  if (!strcmp(kind,"freeze")) { if (o >= 0x10000) { fprintf(stderr,"sim: frozen\n"); for (;;) pause(); } return o/4; }
  if (!strcmp(kind,"onebad")) return o == 0x9ABC ? -2 : o/4;
  abort(); }
static void rom_scratch(void) { if (kind && !strcmp(kind,"rom")) for (int i = 0xFE00/4; i < 0xFE40/4; i++) cells[i] = cells0[i] = random(); }
static uint32_t rd(uint32_t a) { int c = cell(a); return c < 0 ? 0 : cells[c]; }
bool RAMPROBE_CanRead(uint32_t a) { return cell(a) != -1; }
bool RAMPROBE_Exchange(uint32_t a, uint32_t o, uint32_t p, uint32_t s[3]) {
  if (a < 0x20004800 ) { fprintf(stderr,"sim: WRITE IN USED RAM %x\n", a); abort(); }
  if (!(fakeScb.ACTLR & 2)) { fprintf(stderr,"sim: buffered writes\n"); abort(); }
  int c = cell(a), d = cell(o); if (c == -1 || d == -1) return false; ramWrites++;
  s[0] = rd(o); uint32_t old = rd(a); if (c >= 0) cells[c] = p; s[1] = rd(o); s[2] = rd(a); if (c >= 0) cells[c] = old; return true; }
uint16_t SimCrc(uint32_t a, uint16_t n) { static uint32_t b[256];
  if (!strcmp(kind,"mixed") && a >= 0x2001C000) cells[(a-B)/4+7] = cells0[(a-B)/4+7] = ++tick;
  for (int i = 0; i < n/4; i++) b[i] = rd(a+4*i); return CRC_Calculate(b, n); }
int main(int argc, char **argv) {
    char name[128]; int slave; struct termios t;
    noise = argc > 2 ? atoi(argv[2]) : 0; srandom(argc > 3 ? atoi(argv[3]) : 1); unsigned restart = argc > 4 ? atoi(argv[4]) : 0;
    FILE *f = fopen(argv[1], "rb"); if (!f || fread(flash, 1, sizeof flash, f) != sizeof flash) return 2; fclose(f);
    kind = getenv("RAM"); for (int i = 0; i < 0x8000; i++) cells[i] = cells0[i] = random() ^ (random() << 16);
    PY25Q16_Init(); f = fopen(getenv("IMG"), "wb"); fwrite(flash, 1, sizeof flash, f); fclose(f);
    fprintf(stderr, "sim: persistent=%d init writes=%u erases=%u\n", PY25Q16_IsPersistent(), writes, erases);
    writes = erases = reads = outside = unaligned = 0; low = ~0u; high = 0;
    openpty(&pty, &slave, name, NULL, NULL); tcgetattr(slave, &t); cfmakeraw(&t); tcsetattr(slave, TCSANOW, &t);
    fcntl(pty, F_SETFL, O_NONBLOCK);
    signal(SIGTERM, report);
    atexit(restarted);
    printf("%s\n", name); fflush(stdout);
    if (noise) UART_Send("UV-K5 Firmware, \xab\xcd\x05 noise\r\n", 26);
    for (;;) {
        uint8_t c; while (read(pty, &c, 1) == 1) { if (noise && random() % noise == 0) c ^= 4; UART_DMA_Buffer[rx++] = c; }
        UART_ServiceCommands(); usleep(200);
        if (restart && frames >= restart) { UART_Timestamp = 0; restart = 0; fprintf(stderr, "sim: session lost\n"); }
    }
}
