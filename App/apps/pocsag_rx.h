/* Receive-only adapter for the unmodified Fusion POCSAG RX overlay. */
#ifndef APPS_POCSAG_RX_H
#define APPS_POCSAG_RX_H

#include <stdint.h>

void POCSAG_Open(void);
void POCSAG_Close(void);
void POCSAG_KeyPoll(void);
uint32_t POCSAG_Clock(uint32_t cycles);
uint16_t POCSAG_Sample(void);
int16_t POCSAG_RSSI(void);

#ifdef TK11_POCSAG_PROBE
#include <stdbool.h>
void POCSAG_ProbeKey(bool pressed);
void POCSAG_ProbeLine(char *line);
#endif

#endif
