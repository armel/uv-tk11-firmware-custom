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
#define SAMPLES_PER_BIT  (9600u / 1200u)
#define SAMPLE_CYCLES    (48000000u / 9600u)
#define LEAD_BITS        16u    /* after keys, 16 + 32 bits fit the next 50 ms */
#define STALL_MS         120u   /* a four-word FIFO event takes 53.3 ms */
#define MID              2048u

static const uint16_t setup[][2] = {
    {0x70, 0x00C3}, {0x72, 0x3065},       /* tone 2 clocks the modem */
    {0x5A, SYNC_WORD >> 16}, {0x5B, SYNC_WORD & 0xFFFFu},
    {0x5C, 0x5625}, {0x5D, 0xF7E0},       /* no chip CRC, 2040 bytes */
    {0x5E, 0x3204}, {0x58, 0x00C1},       /* four words, FSK 1.2K */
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
    uint16_t sample;
    bool clocked, slot;
    uint32_t next, pause;
} rx;

#ifdef TK11_POCSAG_PROBE
#include "external/printf/printf.h"
static struct {
    uint32_t shift;
    int16_t peak;
    uint8_t bits, ticks, syncs, blocks, locks, batches;
    bool soft, pressed, ticking, locked;
} probe;
#endif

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
    uint16_t ctrl = 0x00F8;                /* 32-bit POCSAG sync */
#ifdef TK11_POCSAG_PROBE
    probe.locked = false;
    probe.bits = 0;
    probe.shift = 0;
    if (probe.soft) {
        /* Acquire the alternating preamble. The payload sync may then
         * start at any bit offset in the FIFO. */
        BK4819_WriteRegister(BK4819_REG_5A, 0xAAAA);
        BK4819_WriteRegister(BK4819_REG_5B, 0xAAAA);
        ctrl = 0;                          /* 16-bit sync as for APRS */
    }
#endif
    BK4819_WriteRegister(BK4819_REG_59, 0x4000 | ctrl);
    BK4819_WriteRegister(BK4819_REG_59, 0x1000 | ctrl);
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
#ifdef TK11_POCSAG_PROBE
    memset(&probe, 0, sizeof(probe));
    probe.peak = -160;
#endif
    rx.mask = BK4819_ReadRegister(BK4819_REG_3F);
    rx.tone = BK4819_ReadRegister(BK4819_REG_70);
    rx.rate = BK4819_ReadRegister(BK4819_REG_72);
    rx.filter = BK4819_ReadRegister(BK4819_REG_2B);
    rx.afc = BK4819_ReadRegister((BK4819_REGISTER_t)0x73);
    rx.playing_rssi = BK4819_GetRSSI_dBm();
    rx.open = true;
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
#ifdef TK11_POCSAG_PROBE
    ++probe.batches;
#endif
    rx.halves = 0;
    return batch->more;
}

static batch_t *back(void)
{
    return &rx.batch[(rx.front + rx.count) % BATCH_COUNT];
}

static bool aligned_word(uint16_t word)
{
    if (rx.count == BATCH_COUNT)
        return false;                      /* never overwrite a queued page */
    rx.pair = (rx.pair << 16) | word;
    if (++rx.halves & 1u)
        return true;
    if (rx.halves > 2u * DATA_WORDS)
        return finish(back(), rx.pair);
    back()->data[rx.halves / 2u - 1u] = rx.pair;
    return true;
}

#ifdef TK11_POCSAG_PROBE
static bool preamble_word(uint16_t word)
{
    for (unsigned i = 0; i < 16; ++i) {
        probe.shift = (probe.shift << 1) | ((word >> (15u - i)) & 1u);
        if (!probe.locked) {
            if (probe.bits < 32)
                ++probe.bits;
            if (probe.bits < 32)
                continue;
            const unsigned errors = __builtin_popcount(probe.shift ^ SYNC_WORD);
            if (errors > 2 && errors < 30)
                continue;
            probe.locked = true;
            ++probe.locks;
            rx.inverted = errors >= 30;
            rx.rssi = BK4819_GetRSSI_dBm();
            probe.bits = 0;
        } else if (++probe.bits == 16) {
            probe.bits = 0;
            if (!aligned_word((uint16_t)probe.shift))
                return false;
        }
    }
    return true;
}

void POCSAG_ProbeKey(bool pressed)
{
    if (!rx.open)
        return;
    if (pressed && !probe.pressed && !rx.count) {
        probe.soft = !probe.soft;
        probe.syncs = probe.blocks = probe.locks = probe.batches = 0;
        probe.peak = BK4819_GetRSSI_dBm();
        arm();
    }
    probe.pressed = pressed;
}

void POCSAG_ProbeLine(char *line)
{
    sprintf(line, "%c%4d%cS%02uD%02uL%02uB%02u", probe.soft ? 'B' : 'A',
            (int)probe.peak, probe.ticking ? '+' : '!', probe.syncs % 100u,
            probe.blocks % 100u, probe.locks % 100u, probe.batches % 100u);
}
#endif

static void receive(void)
{
    BK_FSK_Event e;
    while (BK_FSK_Pop(&e)) {
        bool start = (e.flags & BK4819_REG_02_FSK_RX_SYNC) != 0;
#ifdef TK11_POCSAG_PROBE
        if (start)
            ++probe.syncs;
        if (e.flags & BK4819_REG_02_FSK_FIFO_ALMOST_FULL)
            ++probe.blocks;                /* even if no sync IRQ was seen */
        if (probe.soft)
            start = !rx.synced && (start || (e.flags & BK4819_REG_02_FSK_FIFO_ALMOST_FULL));
        else if (start)
            ++probe.locks;
#endif
        if (start) {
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
                /* The first byte received is the low byte of REG_5F. */
                const uint16_t word = __builtin_bswap16(e.words[i]);
#ifdef TK11_POCSAG_PROBE
                const bool more = probe.soft ? preamble_word(word) : aligned_word(word);
#else
                const bool more = aligned_word(word);
#endif
                if (!more) {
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
    if (!rx.open)
        return;
    rx.slot = true;
#ifdef TK11_POCSAG_PROBE
    const uint8_t ticks = gFskPollCount;
    probe.ticking = ticks != probe.ticks;
    probe.ticks = ticks;
    const int16_t level = BK4819_GetRSSI_dBm();
    if (level > probe.peak)
        probe.peak = level;
#endif
    if (rx.state == READY)
        rx.state = START;
}

/* POCSAG RX 1.0 uses cycles_48mhz only to pace listen(). Its first clock
 * read sets the first sample deadline. A real ADC loses samples during
 * house(), so listen() inserts zeros for every deadline missed there.
 * The TK11 already holds those bits in RAM. Pause this playback clock
 * across that slot and advance at most to the next requested sample.
 * TIMER0, the receive timeout and the UI still use real time. */
uint32_t POCSAG_Clock(uint32_t cycles)
{
    if (!rx.open)
        return cycles;
    if (!rx.clocked) {
        /* af_capture_open precedes the overlay's filter and AFC writes.
         * Its first clock read is at listen(), after AF is on and the
         * 50 ms settling delay. Start FSK once, on that stable input. */
        arm();
        rx.clocked = true;
        rx.next = cycles;
    }
    if (rx.slot) {
        rx.slot = false;
        rx.pause = cycles - (rx.next - SAMPLE_CYCLES);
    }
    const uint32_t now = cycles - rx.pause;
    return (int32_t)(now - rx.next) < 0 ? now : rx.next;
}

uint16_t POCSAG_Sample(void)
{
    if (!rx.open)
        return MID;
    rx.next += SAMPLE_CYCLES;
    receive();
    if (!rx.count)
        return MID;
    if (rx.state == WAIT) {
        rx.sample = 0;
        rx.state = LEAD;
    }
    if (rx.state == LEAD || rx.state == READY) {
        /* Regenerate just enough of the consumed alternating preamble for
         * the overlay's 32-transition rate detector and timing loop. */
        unsigned lead = rx.sample++ / SAMPLES_PER_BIT;
        if (lead >= 40u)
            rx.state = READY;
        return (lead & 1u) ? MID + 1024u : MID - 1024u;
    }
    if (rx.state == START) {
        rx.sample = 0;
        rx.state = PLAY;
    }
    // The overlay advances its slicers once per sample request, even when
    // late. Each buffered bit must reach them exactly eight times.
    unsigned bit = rx.sample++ / SAMPLES_PER_BIT;
    if (bit < LEAD_BITS)
        return (bit & 1u) ? MID + 1024u : MID - 1024u;
    bit -= LEAD_BITS;
    if (bit >= BATCH_BITS) {
        const bool more = rx.batch[rx.front].more;
        rx.front = (rx.front + 1u) % BATCH_COUNT;
        --rx.count;
        rx.sample -= BATCH_BITS * SAMPLES_PER_BIT;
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
