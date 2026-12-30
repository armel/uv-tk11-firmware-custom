#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#define __COMPILER_BARRIER() __asm volatile("" ::: "memory")
static inline void NVIC_SystemReset(void) { exit(9); }
typedef struct __attribute__((packed)) { uint8_t Mid; uint16_t Did; uint8_t a, b; uint32_t Capacity; uint8_t r[5]; } SPI_FLASH_INFO;
#define IOCTL_FLASH_UNPROTECT 2u
void SpiFlashInfoInit(void); int32_t SpiFlashGetInfo(SPI_FLASH_INFO *);
int32_t SpiFlashRead(uint32_t, uint8_t *, uint32_t); int32_t SpiFlashWrite(uint32_t, uint8_t *, uint32_t);
int32_t SpiFlashErase(uint32_t, uint32_t); int32_t SpiFlashIOCtl(uint32_t, ...);
enum { GPIO_A_IN = 0x00, GPIO_A_OUT, GPIO_A_IE, GPIO_A_OE, GPIO_A_DS, GPIO_A_OUTDS, GPIO_A_PU, GPIO_A_PD,
GPIO_B_IN = 0x0A, GPIO_B_OUT, GPIO_B_IE, GPIO_B_OE, GPIO_B_DS, GPIO_B_OUTDS, GPIO_B_PU, GPIO_B_PD,
GPIO_C_IN = 0x14, GPIO_C_OUT, GPIO_C_IE, GPIO_C_OE, GPIO_C_DS, GPIO_C_OUTDS, GPIO_C_PU, GPIO_C_PD };
extern volatile uint32_t fake_gpio;
#define AP8048_GPIO_BIT_ADDR(Index, Bit) (Index)
#define AP8048_GPIO_BIT(Index, Bit) fake_gpio
#define SCnSCB_ACTLR_DISDEFWBUF_Msk 2u
typedef struct { uint32_t ACTLR; } FakeSCB; extern FakeSCB fakeScb; 
#define SCnSCB (&fakeScb)
#define __DSB() ((void)0)
