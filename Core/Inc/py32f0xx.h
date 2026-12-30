/* The application code of the UV-K1/UV-K5 V3 firmware includes the PY32 device
 * header for NVIC_SystemReset(), the SysTick interrupt and the like. On the
 * TK11 the same core services come from the AP8048 header, which keeps those
 * files identical to the original ones. */
#ifndef COMPAT_PY32F0XX_H
#define COMPAT_PY32F0XX_H

#include "driver/ap8048.h"

#endif
