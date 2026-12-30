/* POCSAG RX 1.0 expects discriminator samples at 9600 Hz. The TK11 has
 * no known ADC tap for that signal. Use the BK4829's direct FSK receiver
 * at 1200 bit/s and present its bits as two levels around ADC mid-scale.
 * The overlay still owns BCH, page assembly, the UI and the record log.
 *
 * Modem profile and polarity detection from the UV-K1 trial (037d9e86).
 * A batch has 16 codewords. The modem consumes the first sync word and
 * delivers all subsequent sync words in the FIFO along with the data. */
#include "apps/pocsag_rx.h"
#include "driver/bk4819.h"
#include "driver/bk_fsk.h"
#include "scheduler.h"
#include <string.h>

#define SYNC_WORD        0x7CD215D8u
#define IDLE_WORD        0x7A89C197u
#define DATA_WORDS       16u
#define BATCH_BITS       (32u * (DATA_WORDS + 1u))
#define BATCH_COUNT      3u     /* playing, queued, filling */
#define BIT_CYCLES       (48000000u / 1200u)
#define LEAD_BITS        16u    /* after keys, 16 + 32 bits fit the next 50 ms */
#define STALL_MS         120u   /* a four-word FIFO event takes 53.3 ms */
#define MID              2048u

static const uint16_t setup[][2] = {
    {0x70, 0x00C3}, {0x72, 0x3065},       /* tone 2 clocks the modem */
    {0x5A, SYNC_WORD >> 16}, {0x5B, SYNC_WORD & 0xFFFFu},
    {0x5C, 0x5625}, {0x5D, 0xF7E0},       /* no chip CRC, 2040 bytes */
    {0x5E, 0x3204}, {0x58, 0x00C1},       /* four words, FSK 1.2K */
    {0x59, 0x40F8}, {0x59, 0x10F8},       /* clear, then RX, 32-bit sync */
};

typedef struct {
    uint32_t data[DATA_WORDS];
    int16_t rssi;
    bool more;
} batch_t;

static struct {
    batch_t batch[BATCH_COUNT];
    uint8_t front, count;                  /* completed batches */
    uint16_t mask, tone, rate, filter, afc;
    int16_t rssi, playing_rssi;
    bool open, synced, inverted;
    uint32_t last_ms, pair;
    uint8_t halves;
    enum { WAIT, LEAD, READY, START, PLAY } state;
    uint32_t origin;
} rx;

static void off(void)
{
    BK_FSK_Stop();
    BK4819_WriteRegister(BK4819_REG_3F, 0);
    BK4819_WriteRegister(BK4819_REG_59, 0);
    BK4819_WriteRegister(BK4819_REG_58, 0);
    BK4819_WriteRegister(BK4819_REG_02, 0);
}

static void arm(void)
{
    off();
    rx.synced = false;
    rx.halves = 0;
    for (unsigned i = 0; i < sizeof(setup) / sizeof(setup[0]); ++i)
        BK4819_WriteRegister((BK4819_REGISTER_t)setup[i][0], setup[i][1]);
    BK4819_WriteRegister(BK4819_REG_02, 0);
    BK4819_WriteRegister(BK4819_REG_3F, BK4819_REG_3F_FSK_RX_SYNC |
                         BK4819_REG_3F_FSK_FIFO_ALMOST_FULL | BK4819_REG_3F_FSK_RX_FINISHED);
    BK_FSK_Start();
}

void POCSAG_Open(void)
{
    if (rx.open || BK_FSK_Running())
        return;
    memset(&rx, 0, sizeof(rx));
    rx.mask = BK4819_ReadRegister(BK4819_REG_3F);
    rx.tone = BK4819_ReadRegister(BK4819_REG_70);
    rx.rate = BK4819_ReadRegister(BK4819_REG_72);
    rx.filter = BK4819_ReadRegister(BK4819_REG_2B);
    rx.afc = BK4819_ReadRegister((BK4819_REGISTER_t)0x73);
    rx.playing_rssi = BK4819_GetRSSI_dBm();
    rx.open = true;
    arm();
}

void POCSAG_Close(void)
{
    if (!rx.open)
        return;
    off();
    BK4819_WriteRegister(BK4819_REG_70, rx.tone);
    BK4819_WriteRegister(BK4819_REG_72, rx.rate);
    BK4819_WriteRegister(BK4819_REG_2B, rx.filter);
    BK4819_WriteRegister((BK4819_REGISTER_t)0x73, rx.afc);
    BK4819_WriteRegister(BK4819_REG_3F, rx.mask);
    rx.open = false;
}

/* closePage() reads RSSI after the batch has played, when the carrier
 * may already be gone. Return the reading at the hardware sync. */
int16_t POCSAG_RSSI(void)
{
    return rx.open ? rx.playing_rssi : BK4819_GetRSSI_dBm();
}

/* Either polarity can trigger the hardware sync. The following sync, or
 * the idle words in the final batch, tell us which way round the bits are. */
static bool finish(batch_t *batch, uint32_t next)
{
    unsigned errors = __builtin_popcount(next ^ SYNC_WORD);
    batch->rssi = rx.rssi;
    batch->more = errors <= 4u || errors >= 28u;
    if (batch->more) {
        rx.inverted = errors >= 28u;
    } else {
        int vote = 0;
        for (unsigned i = 0; i < DATA_WORDS; ++i) {
            unsigned e = __builtin_popcount(batch->data[i] ^ IDLE_WORD);
            vote += (e >= 30u) - (e <= 2u);
        }
        if (vote)
            rx.inverted = vote > 0;
    }
    if (rx.inverted)
        for (unsigned i = 0; i < DATA_WORDS; ++i)
            batch->data[i] = ~batch->data[i];
    ++rx.count;
    rx.halves = 0;
    return batch->more;
}

static batch_t *back(void)
{
    return &rx.batch[(rx.front + rx.count) % BATCH_COUNT];
}

static void receive(void)
{
    BK_FSK_Event e;
    while (BK_FSK_Pop(&e)) {
        if (e.flags & BK4819_REG_02_FSK_RX_SYNC) {
            rx.synced = true;
            rx.rssi = BK4819_GetRSSI_dBm();
            rx.inverted = false;
            rx.halves = 0;
            rx.last_ms = e.ms;
        }
        if (rx.synced && (e.flags & BK4819_REG_02_FSK_FIFO_ALMOST_FULL)) {
            if (e.ms - rx.last_ms >= STALL_MS)
                goto end;
            rx.last_ms = e.ms;
            for (unsigned i = 0; i < FIFO_WORDS; ++i) {
                if (rx.count == BATCH_COUNT) {
                    arm();                 /* never overwrite a queued page */
                    return;
                }
                /* The first byte received is the low byte of REG_5F. */
                rx.pair = (rx.pair << 16) | __builtin_bswap16(e.words[i]);
                if (++rx.halves & 1u)
                    continue;
                if (rx.halves <= 2u * DATA_WORDS)
                    back()->data[rx.halves / 2u - 1u] = rx.pair;
                else if (!finish(back(), rx.pair)) {
                    arm();
                    return;
                }
            }
        }
        if (e.flags & BK4819_REG_02_FSK_RX_FINISHED)
            goto end;
    }
    if (!BK_FSK_Overrun() && (!rx.synced ||
        SCHEDULER_GetTick10ms() * 10u - rx.last_ms < STALL_MS))
        return;
end:
    if (rx.halves == 2u * DATA_WORDS)
        finish(back(), 0);                 /* no following sync */
    arm();
}

/* The app skips samples to service the screen and keyboard. Start the
 * first sync shortly after such a slot, so the app hears all 32 bits. */
void POCSAG_KeyPoll(void)
{
    if (rx.open && rx.state == READY)
        rx.state = START;
}

uint16_t POCSAG_Sample(uint32_t cycles)
{
    if (!rx.open)
        return MID;
    receive();
    if (!rx.count)
        return MID;
    if (rx.state == WAIT) {
        rx.origin = cycles;
        rx.state = LEAD;
    }
    if (rx.state == LEAD || rx.state == READY) {
        /* Regenerate just enough of the consumed alternating preamble for
         * the overlay's 32-transition rate detector and timing loop. */
        unsigned lead = (cycles - rx.origin) / BIT_CYCLES;
        if (lead >= 40u)
            rx.state = READY;
        return (lead & 1u) ? MID + 1024u : MID - 1024u;
    }
    if (rx.state == START) {
        rx.origin = cycles;
        rx.state = PLAY;
    }
    /* Wall time also advances over the slots deliberately skipped by
     * listen(). Keep subsequent syncs and codewords on the same timeline. */
    unsigned bit = (cycles - rx.origin) / BIT_CYCLES;
    if (bit < LEAD_BITS)
        return (bit & 1u) ? MID + 1024u : MID - 1024u;
    bit -= LEAD_BITS;
    while (bit >= BATCH_BITS) {
        const bool more = rx.batch[rx.front].more;
        rx.front = (rx.front + 1u) % BATCH_COUNT;
        --rx.count;
        rx.origin += BATCH_BITS * BIT_CYCLES;
        bit -= BATCH_BITS;
        if (!more || !rx.count) {
            rx.state = WAIT;
            return MID;
        }
    }
    rx.playing_rssi = rx.batch[rx.front].rssi;
    const uint32_t word = bit < 32u ? SYNC_WORD : rx.batch[rx.front].data[bit / 32u - 1u];
    return (word & (0x80000000u >> (bit & 31u))) ? MID - 1024u : MID + 1024u;
}
