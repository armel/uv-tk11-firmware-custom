/* ATIS RX and DSC RX expect the received audio at 9600 Hz. The TK11 has no
 * known input for it. Take the bits from the data modem of the BK4829, as
 * APRS does, and play them to the app as the two tones it looks for. The
 * overlay still finds the call, checks it, shows it and keeps its history.
 *
 * Both signals are 1200 baud, 1300 Hz for a 1 (Y) and 2100 Hz for a 0 (B),
 * in symbols of 10 bits: 7 bits, least significant first, then their number
 * of zeros on 3 bits. A sequence is 20 dot bits, then the phasing symbols
 * DX 125 and RX 111, 110, 109... in turn, then the call.
 *
 * The modem does not follow the clock of the sender. It gives two samples a
 * bit, and this file finds the phasing in either one and in either polarity.
 * The dots and the phasing are then made anew for the app, whose clock and
 * levels need them, and each symbol received follows. */
#include "apps/dsc_rx.h"
#include "driver/bk4819.h"
#include "driver/bk_fsk.h"
#include "misc.h"
#include "radio.h"
#include "scheduler.h"
#include "settings.h"
#include <string.h>

#define SYMBOL_SAMPLES   20u    /* of the modem, 2 a bit */
#define DOTS             20u
#define PHASING          12u    /* symbols: six DX 125, RX 111 to 106 */
#define STREAM_MAX       78u    /* symbols: the longest call DSC RX keeps */
#define BAD_MAX          6u     /* in a row: both copies of a symbol are lost */
#define DX               125u
#define BAD              255u
#define QUEUE            128u   /* power of 2 */
#define LEAD             0x8000u  /* a new sequence: play the dots */

#define MID              2048u
#define SAMPLES_PER_BIT  8u     /* of the app */
#define TURN             96u    /* 9600 Hz in steps of 100 Hz */
#define STEP_Y           13u    /* 1300 Hz */
#define STEP_B           21u    /* 2100 Hz */

/* The settings that receive APRS on a TK11 (App/app/aprs.c), whose tones have
 * the same centre, 1700 Hz. Only the sync word differs: the end of a run of 15
 * equal samples. A carrier without a tone gives such a run (all nine frames of
 * tk11/archive/tests/aprs_recorded.json) and so does a voice, before the dots.
 * The phasing itself is a poor sync word: one sample off, and it is missed. */
#define SYNC_WORD        0xFFFEu
#define FFSK_1200_1800   0x3FC3u  /* REG_58, highest gain */
#define FFSK_1200_2400   0x73C9u  /* same for the other tones it knows, only in the diagnostic build */
#define NOISE_OPEN       37u      /* the modem disturbs the glitches, see aprs.c */
#define NOISE_CLOSE      42u

#define LATE_MS          60u    /* four words take 26.7 ms, the first ones 33 ms */
#define CHECK_MS         100u
#define WINDOW_MS        2000u  /* a listening lasts 6.8 s: start another in a quiet moment */

static struct {
    uint16_t queue[QUEUE];      /* symbols to play, first bit in bit 0 */
    uint8_t  head, count;
    bool     open, armed, synced, heard, inverted;
    uint8_t  phase;             /* of the last sample, 0 or 1 */
    uint8_t  index;             /* in the sequence, of the last symbol; 0: looking for the phasing */
    uint8_t  wait;              /* samples until the next symbol is read */
    uint8_t  bad;               /* symbols in a row */
    uint32_t sr[2];             /* the last 30 bits of each phase, the oldest in bit 0 */
    uint32_t since_ms, last_ms, check_ms;
    int16_t  rssi;
    uint16_t mask, tone1, tone2, gains, afc;  /* as found */
    uint16_t reg58, reg70;      /* as read back once armed */
    uint32_t word;              /* being played, and what is left of it */
    uint8_t  bits, sample, step, angle;
} rx;

#ifdef TK11_DSC_PROBE
#include "external/printf/printf.h"
static struct {
    int16_t peak;
    uint8_t syncs, blocks, locks, bad;
    bool    other, pressed;
} probe;
#endif

static uint32_t now_ms(void)
{
    return SCHEDULER_GetTick10ms() * 10u;
}

static void off(void)
{
    BK_FSK_Stop();
    BK4819_WriteRegister(BK4819_REG_3F, 0);
    BK4819_WriteRegister(BK4819_REG_59, 0);
    BK4819_WriteRegister(BK4819_REG_58, 0);
    BK4819_WriteRegister(BK4819_REG_02, 0);
}

/* The symbols already queued are still played. */
static void arm(void)
{
    static const uint16_t setup[][2] = {
        {0x71, 22714}, {0x70, 0x00C3}, {0x72, 24778},  /* tone 2 clocks the modem: 2400 Hz */
        {0x73, 0x4682},
        {0x58, FFSK_1200_1800},
        {0x5A, SYNC_WORD}, {0x5B, SYNC_WORD},
        {0x5C, 0xAA30}, {0x5D, 0xF9E0},                /* no chip CRC, 2042 bytes */
        {0x5E, 0x0200 | FIFO_WORDS},
        {0x59, 0x4000}, {0x59, 0x1000},                /* 16-bit sync; twice, or a new one may not count */
        {0x59, 0x4000}, {0x59, 0x1000},
    };

    off();
    BK4819_SetSquelchGlitch(255u, 255u);
    if (gEeprom.SQUELCH_LEVEL != 0)
        BK4819_SetSquelchNoise(MIN(gRxVfo->SquelchOpenNoiseThresh, NOISE_OPEN),
                               MIN(gRxVfo->SquelchCloseNoiseThresh, NOISE_CLOSE));
    for (unsigned i = 0; i < sizeof(setup) / sizeof(setup[0]); ++i) {
        uint16_t value = setup[i][1];
#ifdef TK11_DSC_PROBE
        if (setup[i][0] == 0x58 && probe.other)
            value = FFSK_1200_2400;
#endif
        BK4819_WriteRegister((BK4819_REGISTER_t)setup[i][0], value);
    }
    BK4819_WriteRegister(BK4819_REG_3F, BK4819_REG_3F_FSK_RX_SYNC |
                         BK4819_REG_3F_FSK_FIFO_ALMOST_FULL | BK4819_REG_3F_FSK_RX_FINISHED);
    rx.reg58 = BK4819_ReadRegister(BK4819_REG_58);
    rx.reg70 = BK4819_ReadRegister(BK4819_REG_70);
    rx.synced = false;
    rx.index = 0;
    rx.sr[0] = rx.sr[1] = 0;
    rx.since_ms = rx.last_ms = rx.check_ms = now_ms();
    BK_FSK_Start();
}

void DSC_Open(void)
{
    if (rx.open || BK_FSK_Running())
        return;
    memset(&rx, 0, sizeof(rx));
#ifdef TK11_DSC_PROBE
    memset(&probe, 0, sizeof(probe));
    probe.peak = -160;
#endif
    rx.mask = BK4819_ReadRegister(BK4819_REG_3F);
    rx.gains = BK4819_ReadRegister(BK4819_REG_70);
    rx.tone1 = BK4819_ReadRegister(BK4819_REG_71);
    rx.tone2 = BK4819_ReadRegister(BK4819_REG_72);
    rx.afc = BK4819_ReadRegister((BK4819_REGISTER_t)0x73);
    rx.open = true;
}

/* The squelch limits come back with RADIO_SetupRegisters(), after the app. */
void DSC_Close(void)
{
    if (!rx.open)
        return;
    off();
    BK4819_WriteRegister(BK4819_REG_70, rx.gains);
    BK4819_WriteRegister(BK4819_REG_71, rx.tone1);
    BK4819_WriteRegister(BK4819_REG_72, rx.tone2);
    BK4819_WriteRegister((BK4819_REGISTER_t)0x73, rx.afc);
    BK4819_WriteRegister(BK4819_REG_3F, rx.mask);
    rx.open = false;
}

/* The app reads the level once it has the whole call. ATIS ends the
 * transmission, so the carrier is gone by then: give the one of the phasing. */
int16_t DSC_RSSI(void)
{
    return rx.open && rx.heard ? rx.rssi : BK4819_GetRSSI_dBm();
}

static unsigned zeros_of(unsigned value)
{
    unsigned zeros = 7u;
    for (; value; value >>= 1)
        zeros -= value & 1u;
    return zeros;
}

/* A symbol and its check bits, the count with its most significant bit first */
static unsigned encode(unsigned value)
{
    const unsigned zeros = zeros_of(value);
    return value | ((zeros & 4u) << 5) | ((zeros & 2u) << 7) | ((zeros & 1u) << 9);
}

static unsigned decode(uint32_t word)
{
    const unsigned value = word & 127u;
    return encode(value) == (word & 1023u) ? value : BAD;
}

/* The last three symbols: DX, RX, DX or RX, DX, RX of the phasing. Gives the
 * place of the last one in the sequence, 0 if they are anything else. */
static unsigned find_phasing(uint32_t sr)
{
    const unsigned last = decode(sr >> 20);
    if (last == BAD)
        return 0;
    const unsigned middle = decode(sr >> 10), first = decode(sr);
    if (first == DX && last == DX && middle >= 107u && middle <= 111u)
        return 2u * (111u - middle) + 2u;
    if (middle == DX && last >= 106u && last <= 110u && first == last + 1u)
        return 2u * (111u - last) + 1u;
    return 0;
}

static void push(unsigned word)
{
    rx.queue[(rx.head + rx.count++) % QUEUE] = (uint16_t)word;
}

static void begin(unsigned index, bool inverted)
{
    rx.index = 0;
    if (rx.count + index + 2u > QUEUE)
        return;                 /* only after the app stopped asking for a while */
    push(LEAD);
    for (unsigned i = 0; i <= index; ++i)
        push(encode((i & 1u) ? 111u - i / 2u : DX));
    rx.index = (uint8_t)index;
    rx.inverted = inverted;
    rx.wait = SYMBOL_SAMPLES + 1u;
    rx.bad = 0;
    rx.rssi = BK4819_GetRSSI_dBm();
    rx.heard = true;
#ifdef TK11_DSC_PROBE
    ++probe.locks;
    probe.bad = 0;
#endif
}

/* One sample after the end of a symbol. The samples of the phase that found
 * the phasing give it. When its check bits are wrong, they may be too close to
 * the edges of the bits: try the samples just after and just before, and
 * stay with those that are right. This also follows the clock of the sender. */
static void read_symbol(void)
{
    const uint32_t flip = rx.inverted ? 0xFFFFFFFFu : 0u;
    const uint32_t ours = rx.sr[rx.phase ^ 1u] ^ flip, others = rx.sr[rx.phase] ^ flip;
    unsigned word = (ours >> 20) & 1023u;

    if (decode(word) == BAD) {
        const unsigned after = (others >> 20) & 1023u, before = (others >> 19) & 1023u;
        const bool a = decode(after) != BAD, b = decode(before) != BAD;
        if (a && b) {
            if (after == before)
                word = after;
        } else if (a) {
            word = after;
            ++rx.wait;
        } else if (b) {
            word = before;
            --rx.wait;
        }
    }
    if (decode(word) == BAD) {
        ++rx.bad;
#ifdef TK11_DSC_PROBE
        ++probe.bad;
#endif
    } else
        rx.bad = 0;

    if (rx.count == QUEUE) {
        rx.index = 0;
        return;
    }
    push(word);
    if (++rx.index == STREAM_MAX - 1u || rx.bad == BAD_MAX)
        rx.index = 0;
}

static void take(uint32_t level)
{
    rx.phase ^= 1u;
    const uint32_t sr = (rx.sr[rx.phase] >> 1) | (level << 29);
    rx.sr[rx.phase] = sr;

    /* Also after the phasing of a call: another one may follow, and the end
     * of this one is not known here. */
    if (!rx.index || rx.index >= PHASING) {
        unsigned index = find_phasing(sr);
        const bool inverted = !index;
        if (inverted)
            index = find_phasing(~sr);
        if (index) {
            begin(index, inverted);
            return;
        }
    }
    if (rx.index && !--rx.wait) {
        rx.wait = SYMBOL_SAMPLES;
        read_symbol();
    }
}

static bool restart_needed(uint32_t now)
{
    if (BK_FSK_Pending())
        return false;
    if (BK_FSK_Overrun() || (rx.synced && now - rx.last_ms >= LATE_MS))
        return true;
    if (now - rx.check_ms < CHECK_MS)
        return false;
    rx.check_ms = now;
    /* The beeps of DSC RX take the tones and leave them off */
    return BK4819_ReadRegister(BK4819_REG_58) != rx.reg58 ||
           BK4819_ReadRegister(BK4819_REG_70) != rx.reg70 ||
           (now - rx.since_ms >= WINDOW_MS && !rx.index &&
            !(BK4819_ReadRegister(BK4819_REG_0C) & 2u));
}

static void receive(void)
{
    BK_FSK_Event e;
    while (BK_FSK_Pop(&e)) {
        const bool data = (e.flags & BK4819_REG_02_FSK_FIFO_ALMOST_FULL) != 0;
        if (e.flags & BK4819_REG_02_FSK_RX_SYNC) {
            rx.synced = true;
            rx.index = 0;
            rx.since_ms = rx.last_ms = e.ms;
#ifdef TK11_DSC_PROBE
            ++probe.syncs;
#endif
        }
        if (data) {
            /* Words may have been overwritten: the samples no longer follow */
            if (rx.synced && e.ms - rx.last_ms >= LATE_MS) {
                arm();
                return;
            }
            rx.synced = true;
            rx.last_ms = e.ms;
#ifdef TK11_DSC_PROBE
            ++probe.blocks;
#endif
            for (unsigned i = 0; i < FIFO_WORDS; ++i) {
                /* The first byte received is the low byte of REG_5F. */
                const uint32_t word = __builtin_bswap16(e.words[i]);
                for (unsigned bit = 16; bit-- > 0;)
                    take((word >> bit) & 1u);
            }
        }
        if (e.flags & BK4819_REG_02_FSK_RX_FINISHED) {
            arm();
            return;
        }
    }
    if (restart_needed(now_ms()))
        arm();
}

/* The next bits to play. Within a sequence, wait for the modem rather than
 * leave a hole: the app catches up with its clock afterwards. receive() gives
 * the sequence up if nothing comes, so this cannot last. */
static bool fetch(void)
{
    while (!rx.count) {
        if (!rx.index)
            return false;
        receive();
    }
    const unsigned word = rx.queue[rx.head];
    rx.head = (rx.head + 1u) % QUEUE;
    --rx.count;
    rx.word = word == LEAD ? 0xAAAAAu : word;   /* B Y B Y... */
    rx.bits = word == LEAD ? DOTS : SYMBOL_SAMPLES / 2u;
    return true;
}

uint16_t DSC_Sample(void)
{
    if (!rx.open)
        return MID;
    if (!rx.armed) {
        /* The app opens the capture before the audio path: its first sample
         * comes once that is on and settled. */
        rx.armed = true;
        arm();
    }
    receive();
    if (!rx.sample) {
        if (!rx.bits && !fetch())
            return MID;
        rx.step = (rx.word & 1u) ? STEP_Y : STEP_B;
        rx.word >>= 1;
        --rx.bits;
    }
    rx.sample = (rx.sample + 1u) % SAMPLES_PER_BIT;
    rx.angle = (rx.angle + rx.step) % TURN;
    /* A parabola is close enough to a sine */
    const unsigned half = rx.angle % (TURN / 2u), swing = half * (TURN / 2u - half);
    return (uint16_t)(rx.angle < TURN / 2u ? MID + swing : MID - swing);
}

#ifdef TK11_DSC_PROBE
/* Called at every key scan: key 5 changes the setting of the modem. */
void DSC_ProbeKey(bool pressed)
{
    if (!rx.open)
        return;
    const int16_t level = BK4819_GetRSSI_dBm();
    if (level > probe.peak)
        probe.peak = level;
    if (pressed && !probe.pressed && rx.armed) {
        probe.other = !probe.other;
        probe.syncs = probe.blocks = probe.locks = probe.bad = 0;
        probe.peak = level;
        arm();
    }
    probe.pressed = pressed;
}

void DSC_ProbeLine(char *line)
{
    sprintf(line, "%c%c%4dS%02uD%02uL%02uB%02u", probe.other ? 'B' : 'A',
            !rx.heard ? ' ' : rx.inverted ? '-' : '+', (int)probe.peak,
            probe.syncs % 100u, probe.blocks % 100u, probe.locks % 100u, probe.bad % 100u);
}
#endif
