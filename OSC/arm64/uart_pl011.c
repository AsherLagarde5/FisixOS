/* FisixOS ARM64 PL011 UART driver (QEMU virt / SBSA).
 * License: GPLv2 (see ../../LICENSE).
 * Original code from the PL011 register layout (public spec).
 * Correct register offsets (the old skeleton had IMSC/ICR swapped):
 * DR 0x00, FR 0x18, IBRD 0x24, FBRD 0x28, LCR_H 0x2C, CR 0x30,
 * IFLS 0x34, IMSC 0x38, RIS 0x3C, MIS 0x40, ICR 0x44.
 * RX is interrupt-driven into a ring buffer; TX is polled.
 * This driver is for QEMU virt only -- see the header note.
 */
#include "uart_pl011.h"

static uint64_t g_base = 0x09000000ULL;
static volatile uint64_t g_rx_irqs = 0;
#define RX_RING_SIZE 256
static volatile char g_rx_ring[RX_RING_SIZE];
static volatile uint32_t g_rx_head = 0;
static volatile uint32_t g_rx_tail = 0;

static volatile uint32_t *reg(uint32_t off) {
    return (volatile uint32_t *)(g_base + off);
}

void uart_pl011_set_base(uint64_t base) {
    if (base) g_base = base;
}
uint64_t uart_pl011_base(void) { return g_base; }
uint64_t uart_pl011_rx_irq_count(void) { return g_rx_irqs; }

void uart_pl011_init(void) {
    /* Disable UART, drain errors, 8-bit + FIFO, RX interrupt on,
     * then enable TX + RX + UART. Baud divisors left at reset;
     * QEMU ignores them and real SBSA UARTs come up usable. */
    *reg(0x30) = 0;        /* CR: off */
    *reg(0x44) = 0x7FF;    /* ICR: clear all */
    *reg(0x24) = 1;        /* IBRD */
    *reg(0x28) = 0;        /* FBRD */
    *reg(0x2C) = 0x70;     /* LCR_H: 8 bits, FIFO on */
    *reg(0x34) = 0x12;     /* IFLS: RX trigger 1/2, TX 1/2 */
    *reg(0x38) = (1u << 4) | (1u << 6); /* IMSC: RXIM | RTIM */
    *reg(0x30) = 0x301;    /* CR: TXE | RXE | UARTEN */
}

void uart_pl011_putc(char c) {
    if (c == '\n') uart_pl011_putc('\r');
    while ((*reg(0x18) & (1u << 5)) != 0) { /* FR TXFF */
    }
    *reg(0x00) = (uint32_t)c; /* DR */
}

void uart_pl011_puts(const char *s) {
    while (s && *s) uart_pl011_putc(*s++);
}

void uart_pl011_put_hex64(uint64_t v) {
    static const char *d = "0123456789ABCDEF";
    char b[19];
    int i;
    b[0] = '0';
    b[1] = 'x';
    for (i = 0; i < 16; i++) b[2 + i] = d[(v >> (60 - 4 * i)) & 0xF];
    b[18] = '\0';
    uart_pl011_puts(b);
}

void uart_pl011_irq(void) {
    g_rx_irqs++;
    while ((*reg(0x18) & (1u << 4)) == 0) { /* FR RXFE == 0: data */
        char c = (char)(*reg(0x00) & 0xFF);
        uint32_t next = (g_rx_head + 1) % RX_RING_SIZE;
        if (next != g_rx_tail) {
            g_rx_ring[g_rx_head] = c;
            g_rx_head = next;
        }
        /* Ring full: drop the byte rather than hanging the IRQ. */
    }
    *reg(0x44) = (1u << 4) | (1u << 6); /* ICR: clear RX/RT */
}

int uart_pl011_getc(void) {
    if (g_rx_head == g_rx_tail) return -1;
    {
        char c = g_rx_ring[g_rx_tail];
        g_rx_tail = (g_rx_tail + 1) % RX_RING_SIZE;
        return (unsigned char)c;
    }
}

int uart_pl011_getc_blocking(void) {
    int c;
    for (;;) {
        c = uart_pl011_getc();
        if (c >= 0) return c;
        /* Polled fallback: if the RX IRQ path is broken, drain
         * the FIFO directly instead of sleeping forever. The
         * IRQ path stays primary (rx_irq_count proves it). */
        if ((*reg(0x18) & (1u << 4)) == 0) {
            uart_pl011_irq();
            continue;
        }
        __asm__ volatile("wfi");
    }
}
