/* TK11 BK4829 receive FIFO. The foreground assigns the modem to one
 * receiver at a time. Stop acquisition before changing its registers. */
#ifndef DRIVER_BK_FSK_H
#define DRIVER_BK_FSK_H

#include <stdbool.h>
#include <stdint.h>

#define FIFO_WORDS      4u                 /* "almost full": 4 words of 8, 27 ms at 2400 bit/s */
#define FIFO_EVENTS     32u                /* up to 128 words, less when other IRQs share the queue */
#define FIFO_POLL_US    5000u

#ifdef TK11_POCSAG_PROBE
extern volatile uint8_t gFskPollCount;
#endif

/* TIMER0 is the only reader of REG_02 while the modem runs. Keep each batch
 * with its flags: a SYNC resets the slicers before its words, FINISHED follows
 * them, and squelch edges must reach the radio in order. Only the foreground
 * decodes, writes the flash or changes the modem configuration. */
typedef struct {
    uint32_t ms;
    uint16_t flags;
    uint16_t words[FIFO_WORDS];
} BK_FSK_Event;

void BK_FSK_Init(void);
void BK_FSK_Start(void);
void BK_FSK_Pause(void);
void BK_FSK_Stop(void);
bool BK_FSK_Running(void);
bool BK_FSK_Pending(void);
bool BK_FSK_Overrun(void);
bool BK_FSK_Pop(BK_FSK_Event *event);

#endif
