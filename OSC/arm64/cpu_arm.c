/* FisixOS ARM64 CPU identification.
 * License: GPLv2 (see ../../LICENSE).
 */
#include "cpu_arm.h"
#include "uart_pl011.h"

uint64_t cpu_arm_read_midr(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, MIDR_EL1" : "=r"(v));
    return v;
}

uint64_t cpu_arm_current_el(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, CurrentEL" : "=r"(v));
    return (v >> 2) & 0x3;
}

int cpu_arm_is_apple(void) {
    return ((cpu_arm_read_midr() >> 24) & 0xFF) == 0x61;
}

void cpu_arm_report(void) {
    uint64_t midr = cpu_arm_read_midr();
    uint32_t implementer = (uint32_t)((midr >> 24) & 0xFF);
    uint32_t part = (uint32_t)((midr >> 4) & 0xFFF);
    uint64_t el = cpu_arm_current_el();
    uart_pl011_puts("ARM64 MIDR_EL1 = ");
    uart_pl011_put_hex64(midr);
    uart_pl011_puts("\nARM64 implementer = ");
    uart_pl011_put_hex64(implementer);
    uart_pl011_puts(" part = ");
    uart_pl011_put_hex64(part);
    uart_pl011_puts(" EL = ");
    uart_pl011_put_hex64(el);
    uart_pl011_puts("\n");
    if (implementer == 0x61)
        uart_pl011_puts("ARM64: Apple implementer (0x61) -- A-series SoC\n");
    else if (implementer == 0x41)
        uart_pl011_puts("ARM64: ARM Ltd implementer (0x41)\n");
}
