/* FisixOS ARM64 exception handlers.
 * License: GPLv2 (see ../../LICENSE).
 * Synchronous exceptions: decode ESR_EL1, print ELR/FAR, and
 * recover only for the two deliberate test cases (BRK and SVC
 * from the shell) by skipping the faulting instruction. Any other
 * synchronous fault halts with the fault printed -- it is a real
 * kernel bug, not something to paper over.
 * IRQ: acknowledge via the GIC, dispatch timer (PPI 30) and UART
 * (IRQ 33, or the DT-discovered UART IRQ), EOI, count everything.
 */
#include "exception.h"
#include "uart_pl011.h"
#include "gic.h"
#include "timer.h"
#include "fdt.h"

static volatile uint64_t g_irq_count = 0;
static volatile uint64_t g_sync_count = 0;
static volatile uint64_t g_serror_count = 0;

uint64_t exception_irq_count(void) { return g_irq_count; }
uint64_t exception_sync_count(void) { return g_sync_count; }
uint64_t exception_serror_count(void) { return g_serror_count; }

static uint64_t read_esr(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, ESR_EL1" : "=r"(v));
    return v;
}
static uint64_t read_elr(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, ELR_EL1" : "=r"(v));
    return v;
}
static uint64_t read_far(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, FAR_EL1" : "=r"(v));
    return v;
}
static void write_elr(uint64_t v) {
    __asm__ volatile("msr ELR_EL1, %0" ::"r"(v));
}

void exception_sync(void) {
    uint64_t esr = read_esr();
    uint64_t elr = read_elr();
    uint64_t far = read_far();
    uint64_t ec = (esr >> 26) & 0x3F;
    g_sync_count++;
    uart_pl011_puts("\nEXCEPTION sync: ESR=");
    uart_pl011_put_hex64(esr);
    uart_pl011_puts(" EC=");
    uart_pl011_put_hex64(ec);
    uart_pl011_puts(" ELR=");
    uart_pl011_put_hex64(elr);
    uart_pl011_puts(" FAR=");
    uart_pl011_put_hex64(far);
    uart_pl011_puts("\n");
    if (ec == 0x3C) {
        /* BRK: ELR points AT the BRK instruction, so skip it. */
        uart_pl011_puts("EXCEPTION: test fault, resuming after instruction\n");
        write_elr(elr + 4);
        return;
    }
    if (ec == 0x15) {
        /* SVC: ELR already points at the instruction AFTER the
         * SVC (it is a call), so do NOT advance it -- advancing
         * it skips the first instruction of the caller, which is
         * what the first version did. */
        uart_pl011_puts("EXCEPTION: test fault, resuming after instruction\n");
        return;
    }
    uart_pl011_puts("EXCEPTION: unrecoverable, halting\n");
    for (;;) __asm__ volatile("wfi");
}

void exception_irq(void) {
    uint32_t id;
    g_irq_count++;
    id = gic_ack();
    if (id >= 1020) return; /* spurious */
    if (id == GIC_IRQ_TIMER_PHYS || id == GIC_IRQ_TIMER_VIRT) {
        timer_irq();
    } else if (id == GIC_IRQ_UART0 ||
               (g_hw.uart_irq && id == g_hw.uart_irq)) {
        uart_pl011_irq();
    } else {
        uart_pl011_puts("IRQ: unhandled id=");
        uart_pl011_put_hex64(id);
        uart_pl011_puts("\n");
    }
    gic_eoi(id);
}

void exception_fiq(void) {
    uart_pl011_puts("\nEXCEPTION FIQ: not used, halting\n");
    for (;;) __asm__ volatile("wfi");
}

void exception_serror(void) {
    g_serror_count++;
    uart_pl011_puts("\nEXCEPTION SError: ESR=");
    uart_pl011_put_hex64(read_esr());
    uart_pl011_puts(" halting\n");
    for (;;) __asm__ volatile("wfi");
}
