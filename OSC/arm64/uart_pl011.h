#ifndef UART_PL011_H
#define UART_PL011_H
#include <stdint.h>
/* PL011 UART. QEMU virt default base 0x09000000; the real base is
 * taken from the device tree when available (see fdt.c). This is
 * a QEMU-virt / SBSA-style UART only. Apple A10 hardware does NOT
 * have a PL011; its UART is a different Apple S5L block, handled
 * (as a stub) in a10_uart.c, never by this file. */
void uart_pl011_set_base(uint64_t base);
uint64_t uart_pl011_base(void);
void uart_pl011_init(void);
void uart_pl011_putc(char c);
void uart_pl011_puts(const char *s);
void uart_pl011_put_hex64(uint64_t v);
int uart_pl011_getc(void);          /* -1 if no char available */
int uart_pl011_getc_blocking(void); /* waits (wfi) for a char */
void uart_pl011_irq(void);          /* called from the IRQ handler */
uint64_t uart_pl011_rx_irq_count(void);
#endif
