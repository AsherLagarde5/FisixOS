/* FisixOS ARM64 Apple Interrupt Controller (AIC) interface.
 * License: GPLv2 (see ../../LICENSE).
 * Deliberately a safe not-ready interface, not a fake driver:
 * the AIC register map lives in the Linux irq-apple-aic driver
 * and must be implemented against that map with a real AIC base
 * from an Apple device tree. Until then, init() reports
 * not-ready and nothing touches AIC MMIO. See a10_aic.h.
 */
#include "a10_aic.h"

static uint64_t g_base = 0;

void a10_aic_set_base(uint64_t base) { g_base = base; }
uint64_t a10_aic_base(void) { return g_base; }
int a10_aic_ready(void) { return g_base != 0; }

int a10_aic_init(void) {
    /* Not implemented yet: needs the irq-apple-aic register map
     * + a real AIC base from an Apple DT dump. Returning -1 is
     * the correct behaviour until then -- a guessed register
     * write to the interrupt controller on real hardware could
     * mask the very interrupts the kernel needs. */
    if (!g_base) return -1;
    return -1;
}
