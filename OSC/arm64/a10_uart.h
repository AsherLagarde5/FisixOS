#ifndef A10_UART_H
#define A10_UART_H
#include <stdint.h>
/* Apple S5L UART driver (NOT a PL011).
 * Register layout is the Samsung-derived S5L layout used by the
 * Linux samsung_tty Apple-UART support (drivers/tty/serial/
 * samsung_tty.c, PORT_APPLE) and by PongoOS (rULCON0/rUCON0/
 * rUTRSTAT0/rUTXH0/rURXH0): ULCON 0x00, UCON 0x04, UFCON 0x08,
 * UTRSTAT 0x10, UTXH 0x20, URXH 0x24; UTRSTAT bit 2 (0x04) =
 * transmitter empty, bit 0 (0x01) = RX data ready.
 * The MMIO base is NOT in this file: on A10 it differs per device
 * and must be read from the Apple device tree (uart0 /
 * debug-console node) at runtime. Until a base is set, every
 * function refuses to touch hardware and returns an error.
 * Base/IRQ for reference only, from public Linux DTs for OTHER
 * Apple SoCs (not A10): A9X serial0 is at 0x20a0c0000. Do not use
 * that address for A10. */
#define A10_UART_ULCON 0x00u
#define A10_UART_UCON 0x04u
#define A10_UART_UFCON 0x08u
#define A10_UART_UTRSTAT 0x10u
#define A10_UART_UTXH 0x20u
#define A10_UART_URXH 0x24u
void a10_uart_set_base(uint64_t base, uint32_t irq);
uint64_t a10_uart_base(void);
int a10_uart_ready(void);
int a10_uart_init(void); /* 0 ok, -1 no base yet */
int a10_uart_putc(char c); /* 0 ok, -1 not ready */
void a10_uart_puts(const char *s);
#endif
