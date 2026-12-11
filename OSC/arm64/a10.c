/* FisixOS ARM64 Apple A10 Fusion layer.
 * License: GPLv2 (see ../../LICENSE).
 *
 * What this file is: identification + the honest state of the
 * A10 port. What it is not: a claim that FisixOS boots on an
 * iPod touch. It does not -- not yet. See README.md.
 *
 * Verified facts used here (public sources, checked 2026-11-10):
 * - iPod touch (7th generation) runs Apple A10 Fusion. The A10
 *   family is CPID 0x8010 (T8010, iPhone 7/7 Plus) / 0x8011
 *   (T8011, iPad 6th/7th gen and iPod touch 7th gen per the
 *   ipwndfu device table; some sources list T8010 for the iPod
 *   touch as well, so this file says "A10 family" and does not
 *   assert a single CPID for the iPod touch).
 * - A10 = 2x Hurricane (performance) + 2x Zephyr (efficiency),
 *   ARMv8-A, 2 GB RAM in the iPod touch 7th gen, 4-inch
 *   1136x640 display, max iOS 15.8.x.
 * - checkm8 (axi0mX, 2019) is an unpatchable BootROM
 *   use-after-free in DFU mode affecting A5-A11, including A10.
 *   It is the only public way to run unsigned code at the
 *   earliest boot stage on this hardware. Tools built on it:
 *   ipwndfu, checkra1n, palera1n, PongoOS.
 * - PongoOS is the pre-boot environment that runs on top of
 *   checkm8; its Linux-boot support is primarily aimed at
 *   iPhone 7 / A10 devices. PongoOS discovers peripherals from
 *   Apple's own binary device tree and its UART IRQ comes from
 *   the "debug-console" or "uart0" node.
 * - A10 has NO GIC and NO PL011. Interrupts go through the
 *   Apple Interrupt Controller (AIC, compatible "apple,aic",
 *   no fast IPI on A7-A10). Serial goes through the Apple S5L
 *   UART (compatible "apple,s5l-uart", Samsung-derived layout,
 *   see a10_uart.h). Apple's device tree is NOT a Linux FDT;
 *   it is Apple's own binary format, so fdt.c cannot parse it.
 * - Linux mainline work for A7-A11 AIC landed in 2024
 *   (irq-apple-aic, apple,aic bindings). There is no mainline
 *   A10 device tree for the iPod touch yet.
 *
 * Boot chain that would be needed for a real iPod touch boot:
 *   DFU -> checkm8 exploit -> PongoOS (or equivalent loader)
 *   -> FisixOS kernel image placed in RAM with the Apple
 *   device tree -> kernel switches its console to the S5L
 *   UART, its interrupts to the AIC, and never touches PL011
 *   or GIC addresses (those do not exist on A10 and writing
 *   to them is at best a no-op, at worst a fault).
 * That chain is NOT built in this stage: it needs a physical
 * iPod touch in DFU mode, a host with USB access running
 * ipwndfu/checkra1n, and a loader that can hand our kernel
 * image + Apple DT to the device. None of that is available
 * on this VM, and no step of it has been run.
 */
#include "a10.h"
#include "cpu_arm.h"
#include "uart_pl011.h"
#include "kprintf.h"

int a10_detect(void) {
    if (!cpu_arm_is_apple()) return 0;
    kprintf("A10: Apple MIDR implementer detected (0x61)\n");
    kprintf("A10: QEMU-virt drivers (PL011/GICv2/FDT) are DISABLED on Apple hardware\n");
    return 1;
}

void a10_report(void) {
    kprintf("=== Apple A10 Fusion (target: iPod touch 7th gen) ===\n");
    kprintf("SoC: A10 Fusion, T8010/T8011 family, 2x Hurricane + 2x Zephyr, ARMv8-A\n");
    kprintf("Device: iPod touch 7th gen, 2 GB RAM, 1136x640 display, max iOS 15.8.x\n");
    kprintf("Also A10: iPhone 7/7 Plus, iPad 6th/7th gen\n");
    kprintf("Boot path: DFU -> checkm8 (unpatchable BootROM, A5-A11) -> PongoOS -> kernel\n");
    kprintf("Console: Apple S5L UART (apple,s5l-uart), base from Apple device tree\n");
    kprintf("Interrupts: Apple AIC (apple,aic), no fast IPI on A7-A10, NOT a GIC\n");
    kprintf("Device tree: Apple binary format, NOT Linux FDT (fdt.c does not parse it)\n");
    kprintf("Status: NOT BOOTED on real A10 hardware. See arm64/README.md.\n");
    kprintf("Missing for real boot: checkm8 host run, PongoOS-style loader,\n");
    kprintf("  Apple-DT parser, S5L UART base + AIC base from a real DT dump,\n");
    kprintf("  display (DCP), NAND storage, touchscreen, USB, Wi-Fi drivers.\n");
}
