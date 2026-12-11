#ifndef A10_AIC_H
#define A10_AIC_H
#include <stdint.h>
/* Apple Interrupt Controller (AIC) driver interface.
 * A7-A10 use the base "apple,aic" feature level: no fast IPI
 * (fast IPI is A11 global-only, M1 global+local). The AIC register
 * map is defined by the Linux irq-apple-aic driver; this file
 * deliberately does NOT invent register offsets from memory.
 * What is implemented: base/IRQ bookkeeping from the Apple device
 * tree and a safe not-ready state. Programming the AIC (mask/unmask,
 * acknowledge) is future work that must be done against the
 * irq-apple-aic register map and verified on real hardware.
 * Never point the GICv2 driver at Apple hardware: A10 has no GIC. */
void a10_aic_set_base(uint64_t base);
uint64_t a10_aic_base(void);
int a10_aic_ready(void);
int a10_aic_init(void); /* 0 ok, -1 no base yet */
#endif
