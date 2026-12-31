/* Resident APRS RX - see aprs.h.
 *
 * As on the UV-K1 (Armel F4HWN, Apache-2.0), but for the demodulator. There, the
 * processor samples the received audio. The TK11 has no such input: the data modem
 * of the BK4829 gives the bits, and this module does the rest, NRZI, HDLC and FCS.
 *
 * Every frame goes to the APRS log in the flash; the APRS app shows it (aprs_ctl,
 * API level 5) and runs this receiver while it is open: one receiver, one store.
 *
 * The scheduler of the direct messages, of their ACK (AprsAk) and of the beacons
 * (AprsBn) is here too. The APRS app builds the frames and sends them.
 */
#include "app/aprs.h"

#ifdef ENABLE_FEAT_F4HWN_APRS

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include "driver/ap8048.h"
#include "driver/bk4819.h"
#include "driver/bk_fsk.h"
#include "driver/flash_layout.h"
#include "driver/py25q16.h"
#include "scheduler.h"
#include "settings.h"
#include "functions.h"
#include "misc.h"
#include "radio.h"
#include "app/app.h"
#include "app/chFrScanner.h"
#include "app/scanner.h"
#ifdef ENABLE_FMRADIO_EMBEDDED
#include "app/fm.h"
#endif
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
#include "driver/backlight.h"
#include "driver/gpio.h"
#include "helper/battery.h"
#include "apps/app_api.h"
#include "apps/app_overlay.h"
#include "apps/aprs_profile.h"
#endif

#define DUP_MS          1000u              /* the same frame from the other slicer */
#define NSL             2                  /* one slicer for each of the two samples of a bit */
#define PRE_BITS        24u

/* ---- AX.25 ---- */
#define FRAME_MAX   330u
#define FRAME_MIN   18u
#define FCS_GOOD    0xF0B8u

/* ---- APRS log: two 4 KiB sectors of the flash (driver/flash_layout.h) ---- */
#define LOG_BASE    LAYOUT_APRS_LOG_BASE
#define LOG_SECTOR  0x1000u
#define LOG_TAG     8u                     /* start word + done word */
#define LOG_FREE    0xFFFFFFFFu            /* an erased word */
#define LOG_MARK    0xA5u                  /* top byte of a start word */
#define LOG_ALL     0xFFFFu                /* log_walk: count every frame */

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
_Static_assert(2u * LOG_SECTOR == LAYOUT_APRS_LOG_SIZE, "the APRS log is two sectors");
_Static_assert(FRAME_MAX == APP_APRS_FRAME_MAX, "app_aprs_frame_t holds a whole frame");
#endif

/* one slicer: NRZI, HDLC */
typedef struct {
    uint16_t n, crc;
    uint8_t  last;
    uint8_t  sr, ones, byte, nb;
    uint8_t  inframe, hdr;
    uint8_t  bits;
    bool     pre;
    uint8_t  buf[FRAME_MAX];
} sl_t;

static sl_t s_sl[NSL];

static uint32_t aprs_ms(void) { return SCHEDULER_GetTick10ms() * 10u; }

bool gAprsRxActive   = false;          /* drives power-save suppression + main-loop BgPoll */
bool gAprsAutoListen = false;          /* saved (APRS_Init): listening keeps the radio out of power save */

static bool s_held;                    /* an overlay app runs (APRS_Suspend) */

/* The last frame logged, to drop the copy another slicer gives of it. */
static uint16_t s_rx;                  /* frames logged since power-on */
static uint16_t s_seen;                /* s_rx at APRS RX's last poll: the frames
                                          after it are unread (status bar) */
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
static uint16_t s_message_rx;           /* sequence of the newest direct message */
static uint8_t  s_message_ack;          /* its ackNN ID, or 0 for the newest frame */
static bool     s_message_unread;       /* it has not been opened in APRS RX */
#endif
static uint16_t s_last_n, s_last_fcs;
static uint32_t s_last_ms;

static uint8_t s_options;               /* APRS_OPT_* (settings.h) */

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
static void rx_message(const uint8_t *buf, uint16_t n, uint16_t fcs);
static void tx_init(void);
static void tx_beacon_rearm(void);
static void tx_ack_cancel(void);
static uint8_t tx_app_slot(void);
static void tx_beacon_tick(void);
static void tx_poll(void);
#endif

/* Transmitting, looking for a frequency or asleep: the receiver is not ours. */
static bool aprs_busy_elsewhere(void)
{
    return gCurrentFunction == FUNCTION_TRANSMIT || gCurrentFunction == FUNCTION_POWER_SAVE ||
           SCANNER_IsScanning();
}

/* ---- the APRS log ----
 * Two sectors, newest frames last, shown newest first. A sector starts with
 * its generation, programmed right after its erase: of two sectors, the one
 * with the higher generation is the newest, the other one is full. Then come
 * the frames, one after the other, each in a place of its own size: a start
 * word (LOG_MARK in the top byte, -RSSI in dBm, the frame bytes with their
 * FCS in the low half), a done word, the bytes (rounded up to 4). The start
 * word is programmed first, so the place after the last one started is always
 * blank; then the bytes; the done word (0) last, so a frame a switch-off cut
 * short is skipped. When the next frame does not fit in the newest sector, it
 * erases the other one, which becomes the newest: the frames it held, the
 * oldest, are dropped. The log goes straight to the flash, not through the
 * cache of the settings. */
static struct {
    uint32_t cur;          /* the newest sector; 0: none written yet */
    uint32_t gen;          /* its generation                         */
    uint16_t used;         /* its bytes used: where the next frame goes */
    uint16_t count;        /* complete frames in the newest sector   */
    uint16_t count_old;    /* complete frames in the other one       */
} s_log;

static uint32_t log_other(uint32_t sector)
{
    return sector == LOG_BASE ? LOG_BASE + LOG_SECTOR : LOG_BASE;
}

/* Walk a sector from its first place: the complete frames before the n-th one
 * (LOG_ALL: all of them), *off where the walk stopped, at that frame or at the
 * first blank place. A word that is neither blank nor a start word ends the
 * sector (*off = LOG_SECTOR): nothing is ever programmed over it. */
static uint16_t log_walk(uint32_t sector, uint16_t n, uint32_t *off)
{
    uint32_t o = 4u;
    uint16_t done = 0;
    while (o + LOG_TAG <= LOG_SECTOR) {
        uint32_t tag[2];
        PY25Q16_PoolRead(sector + o, tag, sizeof tag);
        if (tag[0] == LOG_FREE)
            break;
        const uint32_t len = tag[0] & 0xFFFFu;
        if ((tag[0] >> 24) != LOG_MARK || len < FRAME_MIN || len > FRAME_MAX) {
            o = LOG_SECTOR;
            break;
        }
        if (tag[1] == 0u) {
            if (done == n)
                break;
            done++;
        }
        o += LOG_TAG + ((len + 3u) & ~3u);
    }
    *off = o;
    return done;
}

static void log_open(void)
{
    uint32_t other = 0;
    s_log.cur = 0;
    for (uint32_t s = LOG_BASE; s < LOG_BASE + 2u * LOG_SECTOR; s += LOG_SECTOR) {
        uint32_t gen;
        PY25Q16_PoolRead(s, &gen, sizeof gen);
        if (gen == LOG_FREE)
            continue;
        if (s_log.cur && gen < s_log.gen) {
            other = s;
            continue;
        }
        other     = s_log.cur;
        s_log.cur = s;
        s_log.gen = gen;
    }
    s_log.count = s_log.count_old = 0;
    if (s_log.cur) {
        uint32_t off;
        s_log.count = log_walk(s_log.cur, LOG_ALL, &off);
        s_log.used  = (uint16_t)off;
        if (other)
            s_log.count_old = log_walk(other, LOG_ALL, &off);
    }
}

/* One frame, FCS included. Now and then, a sector to erase first: the processor
 * runs from the same flash and stops meanwhile, but the frame is over by then. */
static void log_append(const uint8_t *buf, uint16_t n, int16_t rssi)
{
    const uint32_t place = LOG_TAG + ((n + 3u) & ~3u);
    if (!s_log.cur || s_log.used + place > LOG_SECTOR) {
        const uint32_t s = log_other(s_log.cur);
        s_log.count_old = s_log.cur ? s_log.count : 0u;
        s_log.gen++;
        PY25Q16_PoolErase(s);
        PY25Q16_PoolWrite(s, &s_log.gen, sizeof s_log.gen);
        s_log.cur   = s;
        s_log.count = 0;
        s_log.used  = 4u;
    }
    const uint32_t a = s_log.cur + s_log.used;
    const uint32_t level = rssi < 0 ? (uint32_t)(-rssi) & 0xFFu : 0u;
    const uint32_t tag[2] = { ((uint32_t)LOG_MARK << 24) | (level << 16) | n, 0u };
    PY25Q16_PoolWrite(a, &tag[0], sizeof tag[0]);
    PY25Q16_PoolWrite(a + LOG_TAG, buf, n);
    PY25Q16_PoolWrite(a + 4u, &tag[1], sizeof tag[1]);
    s_log.count++;
    s_log.used = (uint16_t)(s_log.used + place);
}

/* ---- AX.25 (verbatim from the UV-K1) ---- */
static bool callChar(uint8_t c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' '; }

static bool isUI(const uint8_t *f, uint16_t n)
{
    uint16_t end = (uint16_t)(n - 2u), e = 13;
    while (!(f[e] & 1u) && e + 7u < end) e += 7;
    return (f[e] & 1u) && e + 2u < end && f[e + 1] == 0x03u && f[e + 2] == 0xF0u;
}

/* A good frame from a slicer: logged unless another slicer just gave it (the
 * same length and FCS within DUP_MS). */
static void accept(const sl_t *m)
{
    const uint16_t n   = m->n;
    const uint16_t fcs = (uint16_t)(m->buf[n - 2u] | (m->buf[n - 1u] << 8));
    const uint32_t t   = aprs_ms();
    if (!(s_rx && n == s_last_n && fcs == s_last_fcs && t - s_last_ms < DUP_MS)) {
        log_append(m->buf, n, BK4819_GetRSSI_dBm());   /* while the carrier is still up */
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
        s_message_ack = 0u;             /* rx_message sets it for a direct ACK */
        rx_message(m->buf, n, fcs);     /* direct-message alert + optional ACK */
#endif
        s_last_n   = n;
        s_last_fcs = fcs;
        s_rx++;
        gUpdateStatus = true;           /* unread count / direct-message badge */
    }
    s_last_ms = t;
}

__attribute__((noinline))
static void hdlcBit(sl_t *m, uint8_t b)
{
    if (m->bits < 255u) m->bits++;
    m->sr = (uint8_t)((m->sr >> 1) | (b << 7));
    if (m->sr == 0x7Eu) {
        bool ok = m->inframe && m->n >= FRAME_MIN && m->crc == FCS_GOOD && isUI(m->buf, m->n);
        m->pre  = m->bits == 8u;
        m->bits = 0;
        if (ok) accept(m);
        m->inframe = 1; m->hdr = 1; m->n = 0; m->crc = 0xFFFFu;
        m->ones = m->byte = m->nb = 0;
        return;
    }
    if (b) {
        if (++m->ones > 6u) { m->ones = 7; m->inframe = 0; return; }
    } else {
        if (m->ones == 5u) { m->ones = 0; return; }
        m->ones = 0;
    }
    if (!m->inframe) return;
    m->byte |= (uint8_t)(b << m->nb);
    if (++m->nb == 8u) {
        if (m->n < FRAME_MAX) {
            uint16_t c = m->crc ^ m->byte;
            for (uint8_t i = 0; i < 8u; i++) c = (c & 1u) ? (uint16_t)((c >> 1) ^ 0x8408u) : (uint16_t)(c >> 1);
            m->crc = c;
            if (m->n < 6u && ((m->byte & 1u) || !callChar((uint8_t)(m->byte >> 1)))) m->hdr = 0;
            m->buf[m->n++] = m->byte;
        } else m->inframe = 0;
        m->byte = m->nb = 0;
    }
}

/* ---- the data modem of the BK4829 ----
 * Its documents know 1200/1800 Hz, not the 1200/2200 Hz of APRS. These settings read it, as
 * measured by Justin KD8IAY (github.com/MegaTheLEGEND/Open-UV5R-Mini, issue 164), then on a
 * TK11 with tk11/archive/apps/aprstest. The modem does not follow the clock of the sender: it
 * takes two samples a bit, and the slicer that has the good one gives the frame. The sync word
 * is two flags at that rate, in either polarity. It also comes in the noise: the modem then
 * listens on, and a frame that starts later is read all the same.
 *
 * REG_70 is not theirs (0x80E0, tone 1 on) but what the UV-K1 and the UV-K10 Pro receive data
 * with on this chip (AirCopy, Beam), tone 2 only. A TK11 receives with both.
 *
 * The modem disturbs one of the three measures of the squelch: while it takes the data of a frame, a
 * TK11 counts 103 glitches on average, 255 at worst, and none on a voice with the modem at rest. The
 * squelch opens under 20 to 37: it stayed closed and nothing was heard, frames were only read. So it
 * does without the glitches while the receiver runs. But they also kept it closed when nobody is there,
 * where the noise goes down to 43 for a limit of 52 at level 1: it opened by itself. So the noise
 * must also be lower, between that and the one of a frame, 19 on average and 32 at worst: the limits
 * of the original firmware for level 6. See tk11/archive/apps/soundtest.
 *
 * Tone 2 is on while it receives, as its bit clock. It would be heard on the air:
 * RADIO_SetTxParameters() stops the receiver first. */
#define MODEM_REG_58    0x3FC3u            /* FFSK 1200/1800, highest gain, on */
#define MODEM_REG_70    0x00C3u            /* tone 2 on, tone 1 off */
#define MODEM_REG_71    22714u             /* tone 1: 2200 Hz, as measured; off, it may not count */
#define MODEM_REG_72    24778u             /* tone 2, the bit clock: 2400 Hz */
#define MODEM_REG_73    0x4682u            /* with 0x6681, others never got a sync word; the TK11 has 0x4691 */
#define SQUELCH_NOISE_OPEN  37u            /* at most, while the receiver runs */
#define SQUELCH_NOISE_CLOSE 42u
#define MODEM_SYNC_WORD 0xFFFCu
#define MODEM_CLEAR     0x4000u            /* REG_59 */
#define MODEM_RX        0x1000u
#define MODEM_FLAGS     (BK4819_REG_02_FSK_RX_SYNC | BK4819_REG_02_FSK_FIFO_ALMOST_FULL | BK4819_REG_02_FSK_RX_FINISHED)
#define LATE_MS         60u                /* the flag should have come */
#define WINDOW_MS       2000u              /* a listening lasts 6.8 s: start another one in a quiet moment, */
                                           /* so that no frame meets its end */
#define CHECK_MS        100u
#define END_MS          50u                /* the last words of a frame, once the squelch is closed */
#define SQUELCH_MS      30u                /* its interrupt should have come */

_Static_assert(BK4819_REG_02_FSK_RX_SYNC == BK4819_REG_3F_FSK_RX_SYNC &&
               BK4819_REG_02_FSK_FIFO_ALMOST_FULL == BK4819_REG_3F_FSK_FIFO_ALMOST_FULL &&
               BK4819_REG_02_FSK_RX_FINISHED == BK4819_REG_3F_FSK_RX_FINISHED, "one mask for both");

static struct {
    uint32_t since_ms;                     /* this listening: its start, then its sync word */
    uint32_t data_ms;                      /* its last words */
    uint32_t check_ms;
    uint32_t squelch_ms;                   /* the squelch was last as the main screen has it */
    uint16_t reg58, reg70;                 /* as read back once armed */
    uint16_t reg71, reg72, reg73;          /* before APRS took the tones and AFC */
    uint16_t mask;                         /* the interrupts of the radio, without the modem's */
    uint8_t  phase;                        /* slicer of the next sample */
    bool     lost;                         /* the radio was set for a channel since */
    enum { MODEM_WAITS, MODEM_GIVES, MODEM_ENDED } state;
} s_modem;

static void slicers_reset(void)
{
    memset(s_sl, 0, sizeof(s_sl));
    s_modem.phase = 0;
}

static void modem_off(void)
{
    BK_FSK_Stop();
    BK4819_WriteRegister(BK4819_REG_3F, s_modem.mask);
    BK4819_WriteRegister(BK4819_REG_59, 0);
    BK4819_WriteRegister(BK4819_REG_58, 0);
}

/* The main screen must leave the chip as the APRS app does, which is what was seen to receive:
 * audio output on, and REG_73 as set here. RADIO_SetupRegisters() mutes that output until the
 * squelch opens, then RADIO_SetModulation() writes both again. Nothing is heard: the speaker
 * amplifier is off while the squelch is closed, but not under the FM radio. APRS is FM: the
 * other modes keep their own settings. */
static void modem_input(void)
{
    if (gRxVfo->Modulation != MODULATION_FM)
        return;
    BK4819_WriteRegister((BK4819_REGISTER_t)0x73, MODEM_REG_73);
#ifdef ENABLE_FMRADIO_EMBEDDED
    if (gFmRadioMode)
        return;
#endif
    BK4819_SetAF(BK4819_AF_FM);
}

/* The interrupts of the radio, but for the tail of a transmission on a channel without a code: a
 * wrong one in a frame would cut the sound, then set the chip again 200 ms later, and the frame
 * would be lost. The maker only says that DTMF and SELCALL work along with the modem. */
static uint16_t modem_mask(void)
{
    const bool tail = gRxVfo->Modulation == MODULATION_FM && gRxVfo->pRX->CodeType != CODE_TYPE_OFF;
    return (uint16_t)((tail ? s_modem.mask : s_modem.mask & ~BK4819_REG_3F_CxCSS_TAIL) | MODEM_FLAGS);
}

/* The main screen opens on an interrupt of the squelch. Follow the squelch itself too, as the
 * apps do, in case that interrupt does not come while the modem runs. Not while the radio
 * scans: the modem is off then. */
static void squelch_follow(void)
{
    // The timer already collects the edges every 5 ms. Only sample the
    // fallback once per scheduler tick while the squelch agrees.
    const uint32_t now = aprs_ms();
    if (s_modem.lost || now == s_modem.squelch_ms)
        return;
    const bool open = (BK4819_ReadRegister(BK4819_REG_0C) & 2u) != 0u;
    if (open == g_SquelchLost)      /* its name is misleading: true when open */
        s_modem.squelch_ms = now;
    else if (now - s_modem.squelch_ms >= SQUELCH_MS) {
        s_modem.squelch_ms = now;
        g_SquelchLost = open;
        BK4819_ToggleGpioOut(BK4819_GPIO6_PIN2_GREEN, open);
    }
}

/* The squelch without the glitches, see MODEM_REG_58. Level 0 stays always open. */
static void modem_squelch(void)
{
    BK4819_SetSquelchGlitch(255u, 255u);
    if (gEeprom.SQUELCH_LEVEL != 0)
        BK4819_SetSquelchNoise(MIN(gRxVfo->SquelchOpenNoiseThresh, SQUELCH_NOISE_OPEN),
                               MIN(gRxVfo->SquelchCloseNoiseThresh, SQUELCH_NOISE_CLOSE));
}

/* Turning it off and on is what ends a listening. REG_02 is left alone, it also holds the
 * flags of the squelch. */
static void modem_arm(void)
{
    static const uint16_t setup[][2] = {
        { 0x71, MODEM_REG_71 },
        { 0x70, MODEM_REG_70 },
        { 0x72, MODEM_REG_72 },
        { 0x58, MODEM_REG_58 },
        { 0x5A, MODEM_SYNC_WORD },
        { 0x5B, MODEM_SYNC_WORD },
        { 0x5C, 0xAA30 },                  /* no checksum of its own */
        { 0x5D, 0xF9E0 },                  /* the longest listening, 2042 bytes */
        { 0x5E, 0x0200 | FIFO_WORDS },
        { 0x59, MODEM_CLEAR },             /* a sync word of 16 bits */
        { 0x59, MODEM_RX },
        { 0x59, MODEM_CLEAR },             /* twice, or a new sync word may not count */
        { 0x59, MODEM_RX },
    };

    modem_off();
    modem_input();
    modem_squelch();
    for (unsigned i = 0; i < sizeof(setup) / sizeof(setup[0]); i++)
        BK4819_WriteRegister((BK4819_REGISTER_t)setup[i][0], setup[i][1]);
    BK4819_WriteRegister(BK4819_REG_3F, modem_mask());

    s_modem.reg58    = BK4819_ReadRegister(BK4819_REG_58);
    s_modem.reg70    = BK4819_ReadRegister(BK4819_REG_70);
    s_modem.state    = MODEM_WAITS;
    s_modem.lost     = false;
    s_modem.since_ms = s_modem.check_ms = s_modem.squelch_ms = aprs_ms();
    slicers_reset();
    BK_FSK_Start();
}

/* A beep or a tone turns REG_70 off */
static bool modem_is_armed(void)
{
    return !s_modem.lost &&
           BK4819_ReadRegister(BK4819_REG_58) == s_modem.reg58 &&
           BK4819_ReadRegister(BK4819_REG_70) == s_modem.reg70;
}

/* The first byte off the air is in the low half of a word, its first bit on top */
static void modem_read(const uint16_t *words)
{
    for (unsigned i = 0; i < FIFO_WORDS; i++) {
        const uint16_t word = words[i];
        const uint16_t w    = (uint16_t)((word << 8) | (word >> 8));
        for (uint16_t mask = 0x8000u; mask; mask >>= 1) {
            sl_t *const m    = &s_sl[s_modem.phase];
            const uint8_t lv = (w & mask) != 0u;
            s_modem.phase ^= 1u;
            hdlcBit(m, lv == m->last);
            m->last = lv;
        }
    }
}

/* RADIO_SetupRegisters() has set the chip for a channel, and wants these interrupts: it
 * leaves REG_3F to us. A scan would only be slowed down: aprs_drain() arms the modem once
 * the radio stays on a channel. */
void APRS_OnSetup(uint16_t mask)
{
    s_modem.mask     = mask;
    s_modem.lost     = true;
    s_modem.check_ms = aprs_ms();
    if (gAprsRxActive && gScanStateDir == SCAN_OFF && !aprs_busy_elsewhere())
        modem_arm();
    else
        BK4819_WriteRegister(BK4819_REG_3F, mask);
}

/* RADIO_SetModulation() is done, when the squelch opens for one: a frame is coming in */
void APRS_OnModulation(void)
{
    if (gAprsRxActive && !s_modem.lost)
        modem_input();
}

// On a fixed FM channel, the demodulator is already set up. A squelch
// edge should only gate the speaker, as in the APRS app. Even a short
// closure can otherwise discard a frame still reaching the FIFO.
bool APRS_KeepModem(void)
{
#ifdef ENABLE_FMRADIO_EMBEDDED
    if (gFmRadioMode)
        return false;
#endif
    return gAprsRxActive && !s_held && !s_modem.lost && BK_FSK_Running() &&
           gScanStateDir == SCAN_OFF && gEeprom.DUAL_WATCH == DUAL_WATCH_OFF &&
           gRxVfo->Modulation == MODULATION_FM && gRxVfo->pRX->CodeType == CODE_TYPE_OFF;
}

static uint16_t fifo_take(void)
{
    BK_FSK_Event event;
    if (!BK_FSK_Pop(&event))
        return 0;
    const uint16_t flags = event.flags;
    if (flags & BK4819_REG_02_FSK_RX_SYNC) {
        s_modem.state    = MODEM_GIVES;
        s_modem.since_ms = s_modem.data_ms = event.ms;
        slicers_reset();
    }
    /* A gap between captures (e.g. interrupts masked) can mean overwritten
     * words. A gap between calls to the decoder alone is harmless. */
    if (s_modem.state == MODEM_GIVES && event.ms - s_modem.data_ms >= LATE_MS)
        s_modem.state = MODEM_ENDED;
    if ((flags & BK4819_REG_02_FSK_FIFO_ALMOST_FULL) && s_modem.state != MODEM_ENDED) {
        s_modem.state = MODEM_GIVES;
        s_modem.data_ms = event.ms;
        modem_read(event.words);
    }
    if (flags & BK4819_REG_02_FSK_RX_FINISHED)
        s_modem.state = MODEM_ENDED;
    return flags;
}

uint16_t APRS_PollRadio(void)
{
    if (!BK_FSK_Running())
        return BK4819_PollInterrupts();
    if (!gAprsRxActive)
        return 0;       /* the overlay owns the modem */

    /* REG_02 is shared. A masked tail latched alongside FIFO data must
     * not start the radio's 200 ms mute and retune on an uncoded VFO. */
    while (BK_FSK_Pending()) {
        const uint16_t flags = fifo_take() & modem_mask() & ~MODEM_FLAGS;
        if (flags)
            return flags;
    }
    if (BK_FSK_Overrun()) {
        BK_FSK_Stop();
        const uint16_t pending = BK4819_PollInterrupts() & modem_mask() & ~MODEM_FLAGS;
        modem_arm();
        return pending;
    }
    return 0;
}

/* Finish queued data before retuning. At squelch close the last words may
 * still be on the chip, up to 27 ms plus one timer period. */
void APRS_BeforeSetup(void)
{
    if (!gAprsRxActive || !BK_FSK_Running())
        return;
    const uint32_t start = aprs_ms();
    const uint16_t rx    = s_rx;
    while (fifo_take()) {}
    while (s_modem.state == MODEM_GIVES && APRS_IsBusy() && !BK_FSK_Overrun() &&
           s_rx == rx && aprs_ms() - start < END_MS)
        fifo_take();
    BK_FSK_Stop();
    while (fifo_take()) {}                 /* a final tick before IRQ disable */
    s_modem.state = MODEM_WAITS;
}

static bool modem_needs_restart(uint32_t now)
{
    if (s_modem.state == MODEM_ENDED ||
        (s_modem.state == MODEM_GIVES && now - s_modem.data_ms >= LATE_MS))
        return true;
    if (now - s_modem.check_ms < CHECK_MS)
        return false;
    s_modem.check_ms = now;
    return !modem_is_armed() ||
           (now - s_modem.since_ms >= WINDOW_MS && !APRS_IsBusy() &&
            !(BK4819_ReadRegister(BK4819_REG_0C) & 2u));
}

static void aprs_drain(void)
{
    if (s_held && BK_FSK_Running())           /* no CheckRadioInterrupts() under an app */
        while (APRS_PollRadio()) {}

    if (!modem_needs_restart(aprs_ms()))
        return;

    /* A tick during the checks above may have delivered the very batch we
     * were waiting for. Never rearm across unread words or squelch edges. */
    if (BK_FSK_Running()) {
        BK_FSK_Pause();
        if (BK_FSK_Pending() || BK_FSK_Overrun() ||
            (BK4819_ReadRegister(BK4819_REG_0C) & 1u)) {
            NVIC_EnableIRQ(TIMER0_IRQn);
            return;
        }
    }
    modem_arm();
}

/* ---- background RX: start / stop / poll ---- */

/* Continuous RX on the current VFO/channel, whether the squelch is open or not. */
static void aprs_rx_start(void)
{
    if (gAprsRxActive)
        return;
    gAprsRxActive = true;
    s_modem.reg71 = BK4819_ReadRegister(BK4819_REG_71);
    s_modem.reg72 = BK4819_ReadRegister(BK4819_REG_72);
    s_modem.reg73 = BK4819_ReadRegister((BK4819_REGISTER_t)0x73);
    modem_arm();
}

void APRS_RxStart(void)
{
    if (!s_held)
        aprs_rx_start();
}

/* Stop background RX and give the chip back as it was. */
void APRS_RxStop(void)
{
    if (!gAprsRxActive)
        return;
    gAprsRxActive = false;

    modem_off();
    BK4819_WriteRegister(BK4819_REG_70, 0);
    BK4819_WriteRegister(BK4819_REG_71, s_modem.reg71);
    BK4819_WriteRegister(BK4819_REG_72, s_modem.reg72);
    BK4819_WriteRegister((BK4819_REGISTER_t)0x73, s_modem.reg73);
    BK4819_SetSquelchGlitch(gRxVfo->SquelchOpenGlitchThresh, gRxVfo->SquelchCloseGlitchThresh);
    BK4819_SetSquelchNoise(gRxVfo->SquelchOpenNoiseThresh, gRxVfo->SquelchCloseNoiseThresh);
    if (!s_held && !FUNCTION_IsRx())        /* silent again, see modem_input() */
        BK4819_SetAF(BK4819_AF_MUTE);
}

/* An overlay app runs: it may use the modem or the tones itself, and the main loop
 * stops. The APRS app restarts RX itself (aprs_ctl). */
void APRS_Suspend(void)
{
    s_held = true;
    APRS_RxStop();
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
    /* Look the APRS slot up here if it changed, not under the app's stack when
     * a direct message comes in: no slot changes while an app runs. */
    (void)tx_app_slot();
#endif
}

/* The app returned: the main loop re-arms RX if AprsRx is on. RX the APRS RX
 * app started ends with it otherwise. */
void APRS_Resume(bool rearm_beacon)
{
    s_held = false;
    if (!gAprsAutoListen)
        APRS_RxStop();
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
    if (rearm_beacon)
        tx_beacon_rearm();                /* its timer/config may have changed */
#else
    (void)rearm_beacon;
#endif
    gUpdateStatus = true;                   /* APRS RX may have read the unread frames */
}

/* Saved options (SETTINGS_FetchAprsOptions, APRS_SETTING_ADDR): all off
 * when the marker is missing, as listening keeps the radio out of power
 * save. The options live in the settings sector of the active
 * config bank: read at boot, and again when a config bank is applied without
 * a reboot (SetCfg). */
void APRS_LoadSetting(void)
{
    s_options = SETTINGS_FetchAprsOptions();
    gAprsAutoListen = (s_options & APRS_OPT_LISTEN) != 0u;
    if (!gAprsAutoListen)
        APRS_RxStop();    /* ON starts from the main loop (APRS_BgPoll) */
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
    if (!(s_options & APRS_OPT_ACK))
        tx_ack_cancel();
    tx_beacon_rearm();
#endif
}

/* Then find the newest frames in the log. */
void APRS_Init(void)
{
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
    tx_init();
#endif
    APRS_LoadSetting();
    log_open();
}

static void aprs_set_option(uint8_t option, bool on)
{
    const uint8_t next = on ? (uint8_t)(s_options | option)
                            : (uint8_t)(s_options & (uint8_t)~option);
    if (next == s_options)
        return;
    s_options = next;
    SETTINGS_SaveAprsOptions(next);
}

void APRS_SetAutoListen(bool on)
{
    aprs_set_option(APRS_OPT_LISTEN, on);
    gAprsAutoListen = on;
    if (!on) {
        /* Disabling reception in the menu leaves the current channel in
         * place. Deliver any squelch edges already acknowledged by TIMER0. */
        if (gAprsRxActive && BK_FSK_Running() && !s_held) {
            BK_FSK_Pause();
            CheckRadioInterrupts();
        }
        APRS_RxStop();    /* ON starts from the main loop (APRS_BgPoll) */
    }
}

bool APRS_GetAutoAck(void) { return (s_options & APRS_OPT_ACK) != 0u; }
void APRS_SetAutoAck(bool on)
{
    aprs_set_option(APRS_OPT_ACK, on);
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
    if (!on) tx_ack_cancel();
#endif
}

bool APRS_GetBackgroundBeacon(void)
{
    return (s_options & APRS_OPT_BEACON) != 0u;
}

void APRS_SetBackgroundBeacon(bool on)
{
    aprs_set_option(APRS_OPT_BEACON, on);
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
    tx_beacon_rearm();
#endif
}

/* Call once per main loop. */
void APRS_BgPoll(void)
{
    if (s_held)                             /* never grab the modem under an app */
        return;

    /* A saved ON setting can take effect while the radio is already
     * asleep. Wake the receiver once, without touching the backlight. */
    if (gAprsAutoListen && gCurrentFunction == FUNCTION_POWER_SAVE &&
        !gReducedService && !SCANNER_IsScanning()) {
        APRS_RxStop();
        FUNCTION_Select(FUNCTION_FOREGROUND);
        gBatterySaveCountdown_10ms = battery_save_count_10ms;
        gSchedulePowerSave = false;
    }

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
    tx_beacon_tick();
#endif
    if (aprs_busy_elsewhere()) {
        APRS_RxStop();
    } else {
        if (gAprsAutoListen)
            APRS_RxStart();                 /* listen on the current VFO without a key press */
        if (gAprsRxActive) {
            CheckRadioInterrupts();         /* decode queued data before checking timeouts */
            squelch_follow();
            aprs_drain();
        }
    }
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
    tx_poll();
#endif
}

/* A slicer is busy inside a preamble (two back-to-back flags, then 3 bytes) or
 * a frame whose first bytes look like a callsign: noise is busy ~4 % of the time. */
bool APRS_IsBusy(void)
{
    if (!gAprsRxActive || !BK_FSK_Running())
        return false;
    if (BK_FSK_Pending())
        return true;                       /* let the decoder catch up before dual watch hops */
    for (uint8_t k = 0; k < NSL; k++) {
        const sl_t *m = &s_sl[k];
        if ((m->pre && m->bits < PRE_BITS) || (m->inframe && m->n && m->hdr))
            return true;
    }
    return false;
}

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
/* ================= compact resident APRS scheduler ========================
 * Detection, one ACK descriptor, channel access and beacon timing stay in the
 * MCU. The paged APRS app is loaded silently for frame construction and AFSK
 * keying, so its codec and modem are not duplicated in internal flash. */
#define TX_CLEAR_MS        300u
#define TX_SLOT_MS         100u
#define TX_RETRY_MS        5000u
#define TX_CONFIG_POLL_MS  5000u
#define TX_ACK_REPEAT_MS   30000u
#define TX_ACK_EXPIRE_MS   30000u
#define TX_PERSIST         63u       /* one chance in four per clear slot */

static struct {
    uint32_t beacon_due, config_due, channel_due, ack_expires, last_ack_ms;
    uint16_t interval_s, last_ack_fcs, ack_fcs;
    uint8_t  app_slot, app_revision;
    uint8_t  ack_source[7], ack_id[5];
    uint8_t  ack_id_len, worker_kind;
    bool     beacon_armed, beacon_pending, ack_pending;
    bool     worker_taken, worker_sent, power_save_wake;
} s_tx;

_Static_assert(sizeof(s_tx) <= 48u,
               "resident APRS scheduler state exceeded its normal-BSS budget");

static void tx_ack_cancel(void)
{
    s_tx.ack_pending = false;
    s_tx.ack_id_len = 0u;
}

/* A due job may wake only the radio out of power-save. Keep the LCD/backlight
 * state untouched, then put the BK4819 back to sleep after the attempt. User
 * input reloads gBatterySaveCountdown_10ms and thereby cancels our ownership,
 * so we never put the radio back to sleep underneath the operator. */
static void tx_power_save_restore(void)
{
    if (!s_tx.power_save_wake)
        return;
    s_tx.power_save_wake = false;
    if (!gAprsAutoListen && gCurrentFunction == FUNCTION_FOREGROUND)
        FUNCTION_Select(FUNCTION_POWER_SAVE);
}

/* Slot of the installed APRS app, large enough for the station store; 0xFF if
 * none. The headers are read again only after a slot changed. Cached slot
 * number only: profile bytes are always read live, so APRS Edit takes effect
 * when it returns without a resident profile cache. Not inlined: the header
 * stays off the already nested direct-message stack. */
__attribute__((noinline))
static uint8_t tx_app_slot(void)
{
    const uint8_t revision = APP_SlotRevision();
    if (s_tx.app_revision == revision)
        return s_tx.app_slot;

    s_tx.app_revision = revision;
    s_tx.app_slot = 0xFFu;
    for (uint8_t slot = 0; slot < APP_SLOT_COUNT; slot++) {
        app_header_t h;
        if (APP_ValidateSlot(slot, &h) == APP_OK &&
            !memcmp(h.name, APRS_APP_NAME, sizeof(APRS_APP_NAME)) &&
            h.asset_size >= APRS_STORE_ASSET_OFFSET + APRS_STORE_LEN) {
            s_tx.app_slot = slot;
            break;
        }
    }
    return s_tx.app_slot;
}

static bool tx_permitted(void)
{
    if (gPttIsPressed || GPIO_IsPttPressed() ||
        gCurrentFunction != FUNCTION_FOREGROUND ||
        SerialConfigInProgress() || SCANNER_IsScanning() || gScanStateDir != SCAN_OFF)
        return false;
    if (TX_IsRefused(gTxVfo->pTX->Frequency, gTxVfo->TX_LOCK))
        return false;
    if (gBatteryDisplayLevel == 0u || gBatteryDisplayLevel > 6u)
        return false;
    if (gTxVfo->Modulation != MODULATION_FM)
        return false;
    return true;
}

static bool tx_store_config(uint8_t cfg[APRS_TX_CFG_LEN])
{
    const uint8_t slot = tx_app_slot();
    if (slot >= APP_SLOT_COUNT)
        return false;
    const uint32_t store = APP_SLOT_BASE(slot) + APP_ASSET_OFFSET +
                           APRS_STORE_ASSET_OFFSET;
    uint32_t magic;
    PY25Q16_PoolRead(store, &magic, sizeof(magic));
    if (magic != APRS_PROFILE_MAGIC)
        return false;
    PY25Q16_PoolRead(store + APRS_STORE_CONFIG, cfg, APRS_TX_CFG_LEN);
    return cfg[0] == APRS_TX_CFG_MAGIC;
}

/* While an app runs, the main loop does not follow the squelch: read it. */
static bool tx_channel_busy(void)
{
    return (s_held ? (BK4819_ReadRegister(BK4819_REG_0C) & 2u) != 0u : FUNCTION_IsRx()) ||
           APRS_IsBusy();
}

/* Channel access: clear for TX_CLEAR_MS, then one chance in four per slot. */
static bool tx_channel_ready(uint32_t now)
{
    if (tx_channel_busy()) {
        s_tx.channel_due = now + TX_CLEAR_MS;
        return false;
    }
    if ((int32_t)(now - s_tx.channel_due) < 0)
        return false;
    if (((BK4819_ReadRegister(BK4819_REG_67) ^ (uint16_t)now) & 0xFFu) > TX_PERSIST) {
        s_tx.channel_due = now + TX_SLOT_MS;
        return false;
    }
    return true;
}

static void tx_ack_expire(uint32_t now)
{
    if (s_tx.ack_pending && (int32_t)(now - s_tx.ack_expires) >= 0)
        tx_ack_cancel();
}

/* The pending ACK is on the air, or handed to the app that sends it. */
static void tx_ack_done(uint32_t now)
{
    s_tx.ack_pending = false;
    s_tx.last_ack_fcs = s_tx.ack_fcs;
    s_tx.last_ack_ms = now;
}

static int32_t tx_fill_job(app_aprs_tx_job_t *job, uint8_t kind)
{
    memset(job, 0, sizeof(*job));
    job->kind = kind;
    if (kind == APP_APRS_TX_JOB_ACK) {
        job->id_len = s_tx.ack_id_len;
        memcpy(job->source, s_tx.ack_source, sizeof(job->source));
        memcpy(job->id, s_tx.ack_id, sizeof(job->id));
    }
    return (int32_t)sizeof(*job);
}

static void tx_poll(void)
{
    const uint32_t now = aprs_ms();
    tx_ack_expire(now);
    const bool ack = s_tx.ack_pending;
    if (!ack && !s_tx.beacon_pending) {
        tx_power_save_restore();
        return;
    }

    /* Battery-save/SetOff leave the CPU scheduler alive but put the BK4819 in
     * FUNCTION_POWER_SAVE. Wake it just long enough to observe a clear channel
     * and run the worker; unlike a key press this does not wake the display.
     * After a refusal, stay asleep until the retry is due: waking at once would
     * toggle the radio in every main pass and never open its receive window. */
    if (gCurrentFunction == FUNCTION_POWER_SAVE) {
        if ((int32_t)(now - s_tx.channel_due) < 0)
            return;
        s_tx.power_save_wake = true;
        FUNCTION_Select(FUNCTION_FOREGROUND);
        /* FUNCTION_Select(FOREGROUND) deliberately preserves the expired
         * battery-save timer. Keep zero as our wake-ownership marker; a key,
         * PTT or real RX reloads it through the ordinary firmware paths. */
        gBatterySaveCountdown_10ms = 0u;
        gSchedulePowerSave = false;
        s_tx.channel_due = now + TX_CLEAR_MS;
        return;
    }
    if (s_tx.power_save_wake &&
        (gBatterySaveCountdown_10ms || gPttIsPressed || GPIO_IsPttPressed()))
        s_tx.power_save_wake = false;       /* the operator owns this wake now */
    if (s_tx.power_save_wake && FUNCTION_IsRx()) {
        s_tx.channel_due = now + TX_CLEAR_MS;
        return;                             /* receive first, transmit after clear */
    }

    if (!tx_permitted()) {
        tx_power_save_restore();
        s_tx.channel_due = now + TX_RETRY_MS;
        return;
    }
    if (!tx_channel_ready(now))
        return;

    /* The loader refuses an empty slot, and a visible-only build, which would
     * open its UI and wait instead of returning after one frame: nothing was
     * sent then, and the job is retried like any other refusal. */
    s_tx.worker_kind = ack ? APP_APRS_TX_JOB_ACK : APP_APRS_TX_JOB_BEACON;
    s_tx.worker_taken = false;
    s_tx.worker_sent = false;
    const uint8_t rc = APP_RunSilentService(tx_app_slot());
    const bool sent = rc == APP_OK && s_tx.worker_taken && s_tx.worker_sent;
    s_tx.worker_kind = 0u;
    tx_power_save_restore();
    if (!sent) {
        /* CRC/profile/radio refusal: retain the job. ACK expiry and the normal
         * beacon cadence bound retries; never relaunch in every main pass. */
        s_tx.channel_due = aprs_ms() + TX_RETRY_MS;
        return;
    }
    if (ack) {
        tx_ack_done(now);
    } else {
        s_tx.beacon_pending = false;
    }
    s_tx.channel_due = aprs_ms() + TX_CLEAR_MS;
}

static uint16_t tx_beacon_interval(void)
{
    static const uint8_t minutes[APRS_TX_INTERVAL_COUNT] = { 0u, 1u, 5u, 15u, 30u, 60u };
    uint8_t cfg[APRS_TX_CFG_LEN];
    if (!tx_store_config(cfg))
        return 0u;
    const uint8_t index = cfg[APRS_TX_CFG_INTERVAL];
    if (index >= APRS_TX_INTERVAL_COUNT)
        return 0u;
    return (uint16_t)minutes[index] * 60u;
}

static void tx_beacon_rearm(void)
{
    s_tx.beacon_armed = false;
    s_tx.beacon_pending = false;
    s_tx.config_due = aprs_ms();          /* read the interval at the next tick */
}

void APRS_AppSlotsChanged(void)
{
    /* Stay invalid even if the 8-bit slot revision wrapped back to the value
     * cached before a batch update. */
    s_tx.app_revision = (uint8_t)~APP_SlotRevision();
}

static void tx_init(void)
{
    APRS_AppSlotsChanged();                  /* no slot looked up yet */
    tx_beacon_rearm();
}

static void tx_beacon_tick(void)
{
    if (!(s_options & APRS_OPT_BEACON)) {
        tx_beacon_rearm();
        return;
    }

    const uint32_t now = aprs_ms();
    /* Also the pace without an interval or without APRS installed: each read
     * costs flash accesses, up to one header per slot. */
    if ((int32_t)(now - s_tx.config_due) >= 0) {
        const uint16_t interval = tx_beacon_interval();
        s_tx.config_due = now + TX_CONFIG_POLL_MS;
        if (!interval) {
            s_tx.interval_s = 0u;
            s_tx.beacon_armed = false;
            s_tx.beacon_pending = false;
            return;
        }
        if (!s_tx.beacon_armed || interval != s_tx.interval_s) {
            s_tx.interval_s = interval;
            s_tx.beacon_due = now + (uint32_t)interval * 1000u;
            s_tx.beacon_pending = false;
        }
        s_tx.beacon_armed = true;
    }
    if (s_tx.beacon_armed && (int32_t)(now - s_tx.beacon_due) >= 0) {
        s_tx.beacon_due = now + (uint32_t)s_tx.interval_s * 1000u;
        s_tx.beacon_pending = true;
        if ((int32_t)(s_tx.channel_due - now) < 0)
            s_tx.channel_due = now + TX_CLEAR_MS;
    }
}

static bool tx_own_addressee(char out[9])
{
    uint8_t n = 0, ssid = 0;
    const uint8_t slot = tx_app_slot();
    if (slot < APP_SLOT_COUNT) {
        /* The SSID is the APRS profile's; the callsign is MyCall. */
        uint8_t prefix[APRS_PROFILE_ROUTE + 1u];
        uint32_t magic;
        PY25Q16_PoolRead(APP_SLOT_BASE(slot) + APP_ASSET_OFFSET +
                           APRS_STORE_ASSET_OFFSET, prefix, sizeof(prefix));
        memcpy(&magic, prefix, sizeof(magic));
        if (magic == APRS_PROFILE_MAGIC)
            ssid = prefix[APRS_PROFILE_ROUTE] & 15u;
    }
    char call[SETTINGS_MY_CALL_LEN + 1u];
    APP_MyCall(call, sizeof(call));   /* with a MyCall an app staged */
    for (; call[n]; n++) {
        /* An AX.25 source: six characters, no '/' (see APRS_CALL_MAX). */
        if (n >= APRS_CALL_MAX || call[n] == '/')
            return false;
        out[n] = call[n];
    }
    if (!n)
        return false;
    if (ssid) {
        out[n++] = '-';
        if (ssid >= 10u) {
            out[n++] = '1';
            ssid -= 10u;
        }
        out[n++] = (char)('0' + ssid);
    }
    while (n < 9u) out[n++] = ' ';
    return true;
}

/* A direct APRS message for MyCall and the profile SSID. The body already lives
 * in the flash log: RAM keeps only a counter and, for auto-ACK, source + id. */
static void rx_message(const uint8_t *buf, uint16_t n, uint16_t fcs)
{
    uint16_t end = (uint16_t)(n - 2u), address = 13u;
    while (!(buf[address] & 1u) && address + 7u < end) address += 7u;
    const uint16_t info = (uint16_t)(address + 3u);
    if (info + 11u > end || buf[info] != ':' || buf[info + 10u] != ':')
        return;

    char own[9];
    if (!tx_own_addressee(own) || memcmp(buf + info + 1u, own, sizeof(own)) != 0)
        return;

    /* The paged Messages leaf needs only this result, not a second copy and
     * parser for the complete flash-log frame. Keep 0 for malformed IDs. */
    if (info + 16u <= end && buf[info + 11u] == 'a' &&
        buf[info + 12u] == 'c' && buf[info + 13u] == 'k') {
        const uint8_t tens = (uint8_t)(buf[info + 14u] - '0');
        const uint8_t units = (uint8_t)(buf[info + 15u] - '0');
        if (tens < 10u && units < 10u)
            s_message_ack = (uint8_t)(tens * 10u + units);
    }
    s_message_rx = (uint16_t)(s_rx + 1u); /* accept() increments s_rx just after us */
    s_message_unread = true;
    BACKLIGHT_TurnOn();
    gUpdateStatus = true;

    /* An ACK that expired while an app ran must not refuse this one. */
    tx_ack_expire(aprs_ms());
    if (!(s_options & APRS_OPT_ACK) || s_tx.ack_pending ||
        (s_tx.last_ack_ms && fcs == s_tx.last_ack_fcs &&
         aprs_ms() - s_tx.last_ack_ms < TX_ACK_REPEAT_MS))
        return;

    /* APRS message id: 1..5 printable characters after the last '{'. */
    const uint8_t *id = NULL;
    for (uint16_t i = (uint16_t)(info + 11u); i < end; i++)
        if (buf[i] == '{') id = buf + i + 1u;
    if (!id || id >= buf + end)
        return;
    uint8_t id_len = 0;
    while (id + id_len < buf + end && id_len < sizeof(s_tx.ack_id)) {
        const uint8_t c = id[id_len];
        if (c < '!' || c > '~' || c == '}') break;
        s_tx.ack_id[id_len++] = c;
    }
    if (!id_len)
        return;

    memcpy(s_tx.ack_source, buf + 7u, sizeof(s_tx.ack_source));
    s_tx.ack_id_len = id_len;
    s_tx.ack_fcs = fcs;
    s_tx.ack_pending = true;
    const uint32_t now = aprs_ms();
    s_tx.ack_expires = now + TX_ACK_EXPIRE_MS;
    s_tx.channel_due = now + TX_CLEAR_MS;
}


/* Frame `back` of the log (0 the newest) into *out; its length, or
 * APP_APRS_ERROR (out->len 0) past the oldest. */
static int32_t log_read(uint32_t back, app_aprs_frame_t *out)
{
    out->len  = 0;
    out->rssi = 0;
    if (back >= (uint32_t)s_log.count + s_log.count_old)
        return APP_APRS_ERROR;
    /* The newest sector's frames, then the other one's. */
    uint32_t sector = s_log.cur;
    uint32_t i = s_log.count - 1u - back;
    if (back >= s_log.count) {
        sector = log_other(sector);
        i += s_log.count_old;
    }
    uint32_t off;
    log_walk(sector, (uint16_t)i, &off);
    if (off + LOG_TAG > LOG_SECTOR)
        return APP_APRS_ERROR;
    uint32_t tag;
    PY25Q16_PoolRead(sector + off, &tag, sizeof tag);
    const uint32_t n = tag & 0xFFFFu;
    if ((tag >> 24) != LOG_MARK || n < FRAME_MIN || n > FRAME_MAX)
        return APP_APRS_ERROR;
    PY25Q16_PoolRead(sector + off + LOG_TAG, out->buf, n);
    out->len  = (uint16_t)n;
    out->rssi = (int16_t)-(int16_t)((tag >> 16) & 0xFFu);
    return (int32_t)n;
}

/* The aprs_ctl service (API level 5, APP_APRS_* in app_api.h), as on
 * the UV-K10 Pro, one-shot beacon and ACK jobs included. */
int32_t APRS_Ctl(uint8_t op, uint32_t arg, void *out)
{
    switch (op) {
    case APP_APRS_POLL:
        /* The loader suspended RX for the app: this app asks for it. */
        if (arg & APP_APRS_POLL_RESET_RX) {
            /* After the app's own TX (APP_APRS_RX_STOP before it): a clean
             * start, from a fresh demodulator. */
            APRS_RxStop();
            aprs_rx_start();
        }
        if (!aprs_busy_elsewhere()) {
            aprs_rx_start();
            aprs_drain();
        }
        /* A pending ACK cannot load APRS over the APRS RX code currently
         * executing in the shared overlay. The app takes it (TAKE_ACK), or the
         * resident background poll sends it after this app returns. */
        if (!(arg & APP_APRS_POLL_PRESERVE_UNREAD)) {
            s_seen = s_rx;                  /* APRS RX shows them: none unread */
            s_message_unread = false;
        }
        return s_rx;
    case APP_APRS_BUSY:
        return APRS_IsBusy();
    case APP_APRS_COUNT:
        return (int32_t)s_log.count + s_log.count_old;
    case APP_APRS_READ:
        return log_read(arg, out);
    case APP_APRS_CLEAR:
        PY25Q16_PoolErase(LOG_BASE);
        PY25Q16_PoolErase(LOG_BASE + LOG_SECTOR);
        s_log.cur = 0;
        s_log.count = s_log.count_old = 0;
        s_message_ack = 0u;
        s_message_unread = false;
        return 0;
    case APP_APRS_TX_JOB:
        if (!s_tx.worker_kind || s_tx.worker_taken || out == NULL)
            return APP_APRS_ERROR;
        s_tx.worker_taken = true;
        return tx_fill_job(out, s_tx.worker_kind);
    case APP_APRS_TX_GUARD:
        return s_tx.worker_kind && s_tx.worker_taken && tx_permitted() ? 1 : 0;
    case APP_APRS_TX_DONE:
        if (!s_tx.worker_kind || !s_tx.worker_taken)
            return APP_APRS_ERROR;
        s_tx.worker_sent = arg != 0u;
        return 0;
    case APP_APRS_RX_STOP:
        APRS_RxStop();
        return 0;
    case APP_APRS_ACK_ID:
        return s_message_ack;
    case APP_APRS_TAKE_ACK: {
        const uint32_t now = aprs_ms();
        tx_ack_expire(now);
        if (!s_tx.ack_pending || s_tx.worker_kind || out == NULL ||
            !tx_permitted() || !tx_channel_ready(now))
            return APP_APRS_ERROR;
        tx_ack_done(now);
        return tx_fill_job(out, APP_APRS_TX_JOB_ACK);
    }
    default:
        return APP_APRS_ERROR;
    }
}

uint8_t APRS_Unread(void)
{
    uint16_t n = (uint16_t)(s_rx - s_seen);
    /* Only with APRS RX installed: it alone reads them, and clears the count.
     * Looked up after n, so a status redraw with nothing unread costs nothing. */
    if (!n || !APP_OverlayShortcutInstalled(APP_SHORTCUT_APRS))
        return 0;
    /* Only those still in the log: an erase drops the oldest sector to make
     * room, and APRS RX cannot show them any more. The count never exceeds
     * the n of APRS RX's "1/n", and falls with the log when it overflows. */
    const uint16_t held = (uint16_t)(s_log.count + s_log.count_old);
    if (n > held)
        n = held;
    return n > 99u ? 99u : (uint8_t)n;
}

uint8_t APRS_MessageUnread(void)
{
    if (!s_message_unread || !APP_OverlayShortcutInstalled(APP_SHORTCUT_APRS))
        return 0u;
    /* If the two-sector ring has already discarded that frame, the badge must
     * not promise a message APRS RX can no longer display. */
    const uint16_t held = (uint16_t)(s_log.count + s_log.count_old);
    if (!held || (uint16_t)(s_rx - s_message_rx) >= held) {
        s_message_unread = false;
        return 0u;
    }
    return 1u;
}
#endif

#endif /* ENABLE_FEAT_F4HWN_APRS */
