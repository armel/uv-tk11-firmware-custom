/* Included before every file of the firmware when it is compiled for radio.c: the program
 * runs as an ordinary one, without the right to mask interrupts or to reset a chip. */
#include "driver/ap8048.h"
#define __get_PRIMASK()     0u
#define __set_PRIMASK(x)    ((void)(x))
#define __disable_irq()     ((void)0)
#define __enable_irq()      ((void)0)
extern void RADIO_Restart(void);
#define NVIC_SystemReset()  RADIO_Restart()
