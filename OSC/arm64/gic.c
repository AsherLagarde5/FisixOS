/* FisixOS ARM64 GICv2 driver (QEMU virt).
 * License: GPLv2 (see ../../LICENSE).
 * Original code written for this port from the ARM GICv2
 * architecture spec register layout (public spec, not copied
 * driver code). Distributor + CPU interface, CPU0 only, SPI/PPI
 * enable, acknowledge / end-of-interrupt. No GICv3, no redistributor.
 */
#include "gic.h"
#include "uart_pl011.h"

static uint64_t g_dist = GICD_DEFAULT;
static uint64_t g_cpu = GICC_DEFAULT;

static volatile uint32_t *dreg(uint32_t off) {
    return (volatile uint32_t *)(g_dist + off);
}
static volatile uint32_t *creg(uint32_t off) {
    return (volatile uint32_t *)(g_cpu + off);
}

uint64_t gic_dist_base(void) { return g_dist; }
uint64_t gic_cpu_base(void) { return g_cpu; }

void gic_init(uint64_t dist_base, uint64_t cpu_base) {
    uint32_t i, n;
    if (dist_base) g_dist = dist_base;
    if (cpu_base) g_cpu = cpu_base;

    /* Distributor off while configuring. */
    *dreg(0x000) = 0;
    /* How many interrupts does this GIC implement? TYPER ITLinesNumber. */
    n = (*dreg(0x004) & 0x1F) * 32;
    if (n < 32) n = 32;
    if (n > 1020) n = 1020;

    /* All SPIs: level-sensitive, priority 0xA0, target CPU0. */
    for (i = 32; i < n; i += 4) *dreg(0x400 + i) = 0xA0A0A0A0u;
    for (i = 32; i < n; i += 16) *dreg(0xC00 + i / 4) = 0;
    for (i = 32; i < n; i += 4) *dreg(0x800 + i) = 0x01010101u;
    /* PPIs: priority 0xA0 as well (first 32 IPRIORITYR entries). */
    for (i = 0; i < 32; i += 4) *dreg(0x400 + i) = 0xA0A0A0A0u;
    /* Group 0 for everything: the reset default, and the setup
     * proven by the standalone minimal GIC test in this stage.
     * (On real Apple hardware there is no GIC at all -- AIC --
     * so this choice has no bearing on the A10 port.) */
    for (i = 0; i < n; i += 32) *dreg(0x080 + i / 8) = 0;
    /* Clear any pending / active state, disable everything first.
     * Offsets (GICv2 distributor): ICENABLER 0x180, ICPENDR 0x280,
     * ICACTIVER 0x380. The first version of this file wrote the
     * active-clear to 0x300 -- but 0x300 is ISACTIVER (set-active),
     * so it marked every interrupt active, and an active interrupt
     * is never delivered again. That one wrong offset is why no
     * IRQ ever reached the CPU (HPPIR/IAR stayed 1023) even
     * though ISPENDR showed interrupts pending. */
    for (i = 0; i < n; i += 32) {
        *dreg(0x180 + i / 8) = 0xFFFFFFFFu; /* ICENABLER */
        *dreg(0x280 + i / 8) = 0xFFFFFFFFu; /* ICPENDR */
        *dreg(0x380 + i / 8) = 0xFFFFFFFFu; /* ICACTIVER */
    }
    /* Distributor on: Group 0 forwarding (see IGROUPR note). */
    *dreg(0x000) = 1;
    /* CPU interface: accept all priorities, binary point 0,
     * enable Group 0 (the group that reaches EL1 on this
     * machine; see IGROUPR note). */
    *creg(0x004) = 0xFF; /* PMR */
    *creg(0x008) = 0;    /* BPR */
    *creg(0x000) = 1;    /* CTLR: enable Grp0 */
    uart_pl011_puts("GICv2: dist=");
    uart_pl011_put_hex64(g_dist);
    uart_pl011_puts(" cpu=");
    uart_pl011_put_hex64(g_cpu);
    uart_pl011_puts(" irqs=");
    uart_pl011_put_hex64(n);
    uart_pl011_puts("\n");
}

void gic_enable_irq(uint32_t irq) {
    *dreg(0x100 + (irq / 32) * 4) = (1u << (irq % 32));
}

void gic_disable_irq(uint32_t irq) {
    *dreg(0x180 + (irq / 32) * 4) = (1u << (irq % 32));
}

uint32_t gic_ack(void) { return *creg(0x00C) & 0x3FFu; }

void gic_eoi(uint32_t irq) { *creg(0x010) = irq; }

void gic_send_sgi(uint32_t id) {
    /* SGIR: target-list filter 0 (use target list), CPU0, SGI id. */
    *dreg(0xF00) = (1u << 16) | (id & 0xFu);
}

void gic_diag(void) {
    uart_pl011_puts("GIC diag: D_CTLR=");
    uart_pl011_put_hex64(*dreg(0x000));
    uart_pl011_puts(" C_CTLR=");
    uart_pl011_put_hex64(*creg(0x000));
    uart_pl011_puts(" PMR=");
    uart_pl011_put_hex64(*creg(0x004));
    uart_pl011_puts(" ISENABLER0=");
    uart_pl011_put_hex64(*dreg(0x100));
    uart_pl011_puts(" ISPENDR0=");
    uart_pl011_put_hex64(*dreg(0x200));
    uart_pl011_puts(" HPPIR=");
    uart_pl011_put_hex64(*creg(0x018));
    uart_pl011_puts(" IGROUPR0=");
    uart_pl011_put_hex64(*dreg(0x080));
    uart_pl011_puts(" RPR=");
    uart_pl011_put_hex64(*creg(0x014));
    /* IAR is a consuming read: it acks the highest pending
     * interrupt. We print it (and EOI it back) as the decisive
     * test of whether the CPU interface can see the interrupt
     * at all. */
    {
        uint32_t iar = *creg(0x00C) & 0x3FFu;
        uart_pl011_puts(" IAR=");
        uart_pl011_put_hex64(iar);
        if (iar < 1020) *creg(0x010) = iar;
    }
    uart_pl011_puts("\n");
}
