/* FisixOS ARM64 kernel main.
 * License: GPLv2 (see ../../LICENSE).
 * Boot order (QEMU virt / generic ARM64):
 *   entry (EL drop, VBAR, BSS, DTB pointer) -> this function
 *   1. Early PL011 UART on the default base, so boot is visible
 *      even if the device tree is missing or broken.
 *   2. CPU report (MIDR, EL). If this is Apple hardware, say so
 *      and refuse the QEMU-virt drivers -- they do not exist on
 *      Apple silicon (see a10.c).
 *   3. Parse the FDT QEMU handed us in x0; re-point the UART
 *      at the discovered base and report what was found.
 *   4. GICv2 init from the discovered bases; enable the UART
 *      IRQ and the physical-timer PPI.
 *   5. Generic timer at 100 Hz.
 *   6. Unmask IRQs (DAIF) and drop into the serial shell.
 * No MMU, no SMP, no display, no storage driver in this stage.
 * See README.md for the full feasibility table.
 */
#include "uart_pl011.h"
#include "cpu_arm.h"
#include "gic.h"
#include "timer.h"
#include "fdt.h"
#include "kprintf.h"
#include "exception.h"
#include "shell_arm.h"
#include "a10.h"
#include "mem_arm.h"

extern uint64_t arm_dtb_ptr;

void arm_kernel_main(void) {
    uart_pl011_init();
    kprintf("\n[FisixOS] ARM64 kernel starting\n");
    kprintf("[FisixOS] DTB pointer = 0x%llx\n", arm_dtb_ptr);
    cpu_arm_report();

    if (a10_detect()) {
        /* Real Apple hardware: the PL011/GICv2/FDT path below
         * would be wrong. Stop here with the A10 status instead
         * of touching hardware that is not there. */
        a10_report();
        kprintf("[FisixOS] Stopping: A10 bring-up needs a loader + Apple DT (see README.md)\n");
        for (;;) __asm__ volatile("wfi");
    }

    if (fdt_parse(arm_dtb_ptr)) {
        uart_pl011_set_base(g_hw.uart_base);
        uart_pl011_init();
        kprintf("[FisixOS] Device tree parsed\n");
    } else {
        kprintf("[FisixOS] No usable device tree, using QEMU virt defaults\n");
    }
    fdt_report();

    gic_init(g_hw.gic_dist_base, g_hw.gic_cpu_base);
    gic_enable_irq(g_hw.uart_irq ? g_hw.uart_irq : GIC_IRQ_UART0);
    gic_enable_irq(GIC_IRQ_TIMER_PHYS);
    kprintf("[FisixOS] GICv2 ready, UART + timer IRQs enabled\n");

    timer_init();
    kprintf("[FisixOS] Generic timer: %llu Hz, 100 Hz tick\n",
            timer_freq_hz());

    /* Sanity: the bump allocator works before the shell needs it. */
    {
        void *p = arm_malloc(64);
        kprintf("[FisixOS] Heap test: malloc(64) = %s\n",
                p ? "ok" : "FAILED");
    }

    /* Unmask IRQ/FIQ, keep SError/Debug masked. DAIF: bit 1 = IRQ. */
    __asm__ volatile("msr DAIFClr, #2");
    kprintf("[FisixOS] IRQs unmasked, entering shell\n");
    /* IRQ self-test: fire SGI 0 at ourselves, wait 300 ms, and
     * report what actually arrived. If this prints irq=0, the
     * GIC/VBAR/DAIF path is broken; if SGI arrives but the timer
     * does not, the timer config is at fault. */
    {
        uint64_t vbar, daif;
        __asm__ volatile("mrs %0, VBAR_EL1" : "=r"(vbar));
        __asm__ volatile("mrs %0, DAIF" : "=r"(daif));
        kprintf("[FisixOS] IRQ self-test: VBAR=0x%llx DAIF=0x%llx\n",
                vbar, daif);
        gic_enable_irq(0);
        kprintf("[FisixOS] IRQ self-test: SGI enabled\n");
        gic_send_sgi(0);
        kprintf("[FisixOS] IRQ self-test: SGI sent, total_irqs=%llu\n",
                exception_irq_count());
        gic_diag();
        /* Spin (no wfi) while watching the counter, so a wfi
         * problem cannot mask a timer problem. */
        {
            uint64_t s = timer_uptime_ms();
            uint64_t last = s;
            int n = 0;
            while (timer_uptime_ms() - s < 300) {
                uint64_t now = timer_uptime_ms();
                if (now - last >= 100) {
                    last = now;
                    n++;
                    kprintf("[FisixOS] IRQ self-test: spin %d, uptime=%llu ms, total_irqs=%llu\n",
                            n, now, exception_irq_count());
                }
            }
        }
        kprintf("[FisixOS] IRQ self-test: delay done\n");
        kprintf("[FisixOS] IRQ self-test: total_irqs=%llu ticks=%llu timer_irqs=%llu\n",
                exception_irq_count(), timer_ticks(),
                timer_irq_count());
    }
    shell_arm_run();
    for (;;) __asm__ volatile("wfi");
}
