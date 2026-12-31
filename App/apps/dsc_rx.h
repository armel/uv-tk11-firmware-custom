/* Receive-only adapter for the unmodified Fusion ATIS RX and DSC RX overlays. */
#ifndef APPS_DSC_RX_H
#define APPS_DSC_RX_H

#include <stdint.h>

void DSC_Open(void);
void DSC_Close(void);
uint16_t DSC_Sample(void);
int16_t DSC_RSSI(void);

#ifdef TK11_DSC_PROBE
#include <stdbool.h>
void DSC_ProbeKey(bool pressed);
void DSC_ProbeLine(char *line);
#endif

#endif
