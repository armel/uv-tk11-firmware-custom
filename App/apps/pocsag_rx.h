/* Receive-only adapter for the unmodified Fusion POCSAG RX overlay. */
#ifndef APPS_POCSAG_RX_H
#define APPS_POCSAG_RX_H

#include <stdint.h>

void POCSAG_Open(void);
void POCSAG_Close(void);
void POCSAG_KeyPoll(void);
uint16_t POCSAG_Sample(uint32_t cycles);
int16_t POCSAG_RSSI(void);

#endif
