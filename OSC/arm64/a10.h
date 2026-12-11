#ifndef A10_ARM_H
#define A10_ARM_H
#include <stdint.h>
/* Apple A10 Fusion layer (see a10.c for the full picture).
 * The QEMU-virt drivers in this directory (PL011, GICv2, FDT)
 * do NOT run on A10 hardware. This header is the A10 side:
 * identification, the boot chain that can actually get code
 * running on an iPod touch, and the Apple UART / AIC drivers
 * (a10_uart.c / a10_aic.c), whose MMIO bases must come from a
 * real Apple device tree -- they are never hard-coded here. */
int a10_detect(void); /* 1 if MIDR says Apple, 0 otherwise */
void a10_report(void);
#endif
