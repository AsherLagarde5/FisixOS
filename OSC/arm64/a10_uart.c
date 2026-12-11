/* FisixOS ARM64 Apple S5L UART driver.
 * License: GPLv2 (see ../../LICENSE).
 * Register layout per the Linux samsung_tty Apple-UART support
 * and PongoOS (see a10_uart.h). The base address comes only from
 * a real Apple device tree at runtime; until then this driver
 * refuses to touch hardware. Polled TX/RX only -- interrupt
 * mode needs the AIC wired up first (a10_aic.c).
 */
#include "a10_uart.h"

static uint64_t g_base = 0;
static uint32_t g_irq = 0;
static int g_warned = 0;

static volatile uint32_t *reg(uint32_t off) {
    return (volatile uint32_t *)(g_base + off);
}

void a10_uart_set_base(uint64_t base, uint32_t irq) {
    g_base = base;
    g_irq = irq;
}
uint64_t a10_uart_base(void) { return g_base; }
int a10_uart_ready(void) { return g_base != 0; }

int a10_uart_init(void) {
    if (!g_base) return -1;
    /* 8N1: ULCON = 0x3 (8-bit, no parity, 1 stop). UCON: TX/RX
     * interrupt-or-polling mode, no flow control. UFCON: FIFO
     * reset + enable. Values are the Samsung S3C defaults for
     * this UART family; the bootloader normally already set
     * them, this just makes the state explicit. */
    *reg(A10_UART_ULCON) = 0x3;
    *reg(A10_UART_UCON) = 0x5;
    *reg(A10_UART_UFCON) = 0x7;
    return 0;
}

int a10_uart_putc(char c) {
    if (!g_base) {
        if (!g_warned) {
            g_warned = 1;
            /* Nothing to print to yet -- this is the honest
             * failure mode, not a silent hang. Caller logs it. */
        }
        return -1;
    }
    if (c == '\n') a10_uart_putc('\r');
    while ((*reg(A10_UART_UTRSTAT) & 0x04) == 0) {
        /* UTRSTAT bit 2: transmitter empty. */
    }
    *reg(A10_UART_UTXH) = (uint32_t)c;
    return 0;
}

void a10_uart_puts(const char *s) {
    while (s && *s) {
        if (a10_uart_putc(*s) != 0) return;
        s++;
    }
}
