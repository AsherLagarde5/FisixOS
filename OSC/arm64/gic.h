#ifndef GIC_ARM_H
#define GIC_ARM_H
#include <stdint.h>
/* GICv2 (QEMU virt default). Bases are discovered from the device
 * tree when present, otherwise the QEMU virt defaults are used. */
#define GICD_DEFAULT 0x08000000ULL
#define GICC_DEFAULT 0x08010000ULL
/* QEMU virt interrupt numbers (GIC IDs): PL011 UART0 = 33 (SPI 1),
 * ARM generic-timer physical PPI = 30, virtual PPI = 27. */
#define GIC_IRQ_UART0 33u
#define GIC_IRQ_TIMER_PHYS 30u
#define GIC_IRQ_TIMER_VIRT 27u
void gic_init(uint64_t dist_base, uint64_t cpu_base);
void gic_enable_irq(uint32_t irq);
void gic_disable_irq(uint32_t irq);
uint32_t gic_ack(void);
void gic_eoi(uint32_t irq);
void gic_send_sgi(uint32_t id); /* software-generated interrupt to CPU0 */
void gic_diag(void);            /* print GIC distributor/CPU state */
uint64_t gic_dist_base(void);
uint64_t gic_cpu_base(void);
#endif
