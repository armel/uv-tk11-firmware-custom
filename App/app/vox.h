/* Copyright 2026
 *
 * Licensed under the Apache License, Version 2.0.
 */

#ifndef APP_VOX_H
#define APP_VOX_H

#include <stdbool.h>
#include <stdint.h>

void VOX_Tick10ms(bool inputBlocked);
void VOX_OnKeyPress(void);
void VOX_OnTxEnd(void);
bool VOX_IsTransmitting(void);
uint16_t VOX_GetTrigger(void);
uint16_t VOX_GetMenuPeak(void);

#endif
