#ifndef KPRINTF_ARM_H
#define KPRINTF_ARM_H
/* Formatted output over the PL011 UART, using FisixOS's own
 * freestanding fisix_vsnprintf from ../kernel/lib (no libc). */
void kprintf(const char *fmt, ...);
#endif
