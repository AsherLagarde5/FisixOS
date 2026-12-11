/* FisixOS ARM64 serial shell.
 * License: GPLv2 (see ../../LICENSE).
 * Line editor + commands over the PL011 UART (QEMU virt).
 * Input is interrupt-driven (UART RX ring, drained in the IRQ
 * handler); the shell itself just reads the ring. Commands are
 * deliberately small and testable: every one of them proves one
 * subsystem (timer, GIC, exceptions, DT, PSCI).
 */
#include "shell_arm.h"
#include "uart_pl011.h"
#include "kprintf.h"
#include "cpu_arm.h"
#include "gic.h"
#include "timer.h"
#include "fdt.h"
#include "mem_arm.h"
#include "exception.h"
#include "a10.h"
#include "a10_uart.h"
#include "a10_aic.h"

static int streq(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}
static uint64_t parse_u64(const char *s) {
    uint64_t v = 0;
    while (*s >= '0' && *s <= '9') { v = v * 10 + (uint64_t)(*s - '0'); s++; }
    return v;
}

static uint64_t psci_call(uint64_t fn) {
    uint64_t ret;
    __asm__ volatile("hvc #0"
                     : "=r"(ret)
                     : "r"(fn)
                     : "memory");
    return ret;
}

static void cmd_help(void) {
    kprintf("FisixOS ARM64 shell commands:\n");
    kprintf("  help        this list\n");
    kprintf("  info        CPU, EL, RAM, UART, GIC, timer summary\n");
    kprintf("  dt          device-tree discovery report\n");
    kprintf("  a10         Apple A10 target status (not booted on HW)\n");
    kprintf("  ticks       timer ticks + uptime + IRQ counts\n");
    kprintf("  mem         bump-allocator heap usage\n");
    kprintf("  echo <txt>  print text back\n");
    kprintf("  delay <ms>  wait using the generic timer\n");
    kprintf("  fault       trigger BRK (tests exception recovery)\n");
    kprintf("  svc         trigger SVC #0 (tests sync exception path)\n");
    kprintf("  clear       clear the terminal\n");
    kprintf("  reboot      PSCI SYSTEM_RESET (QEMU exits)\n");
    kprintf("  launcher    Rebound launcher pages (GUI not on ARM yet)\n");
    kprintf("  poweroff    PSCI SYSTEM_OFF (QEMU exits)\n");
}

static void cmd_launcher(void) {
    /* Rebound OS launcher, ARM stub: the launcher shell is LVGL
     * (x86-only for now). The ARM64 port has no framebuffer /
     * display driver and no LVGL port yet, so the launcher cannot
     * draw here. This command lists what the launcher would show,
     * so the mobile shell is at least inspectable on ARM. */
    kprintf("Rebound OS launcher (ARM stub -- no GUI on ARM yet)\n");
    kprintf("  Home: search, clock, weather, favourites, dock\n");
    kprintf("  Feed (Glance): calendar, tasks, recent, news\n");
    kprintf("  Drawer: all apps A-Z, search with on-screen keyboard\n");
    kprintf("  Apps: Terminal Files NTFS Nano Calc Games Pong Mines\n");
    kprintf("        Snake Browsy ReTerm Z Pathify Settings Power\n");
    kprintf("        Clipong XCalc Notepad Clock MS-DOS Paint All Apps\n");
    kprintf("  Blocker: ARM64 has no framebuffer driver and no LVGL\n");
    kprintf("  port (see docs/REBOUND-OS.md). On x86, ./build.sh\n");
    kprintf("  --mobile --x86 draws the real launcher.\n");
}

static void cmd_info(void) {
    uint64_t midr = cpu_arm_read_midr();
    kprintf("CPU: MIDR=0x%llx implementer=0x%llx part=0x%llx EL=%llu\n",
            midr, (midr >> 24) & 0xFF, (midr >> 4) & 0xFFF,
            cpu_arm_current_el());
    kprintf("RAM: base=0x%llx size=0x%llx (%llu MB)\n", g_hw.ram_base,
            g_hw.ram_size, g_hw.ram_size / (1024 * 1024));
    kprintf("UART: PL011 base=0x%llx irq=%u rx_irqs=%llu\n",
            uart_pl011_base(), g_hw.uart_irq,
            uart_pl011_rx_irq_count());
    kprintf("GICv2: dist=0x%llx cpu=0x%llx\n", gic_dist_base(),
            gic_cpu_base());
    kprintf("Timer: freq=%llu Hz ticks=%llu uptime=%llu ms\n",
            timer_freq_hz(), timer_ticks(), timer_uptime_ms());
    kprintf("IRQs total=%llu sync=%llu serror=%llu\n",
            exception_irq_count(), exception_sync_count(),
            exception_serror_count());
    kprintf("Apple UART (S5L): %s  AIC: %s\n",
            a10_uart_ready() ? "base set" : "no base (expected on QEMU)",
            a10_aic_ready() ? "base set" : "no base (expected on QEMU)");
}

static void run_command(char *line) {
    /* Split off the first word. */
    char *arg = line;
    while (*arg && *arg != ' ') arg++;
    if (*arg == ' ') {
        *arg = '\0';
        arg++;
        while (*arg == ' ') arg++;
    }
    if (streq(line, "help")) cmd_help();
    else if (streq(line, "launcher")) cmd_launcher();
    else if (streq(line, "info")) cmd_info();
    else if (streq(line, "dt")) fdt_report();
    else if (streq(line, "a10")) a10_report();
    else if (streq(line, "ticks"))
        kprintf("ticks=%llu timer_irqs=%llu uptime=%llu ms uart_rx_irqs=%llu total_irqs=%llu\n",
                timer_ticks(), timer_irq_count(), timer_uptime_ms(),
                uart_pl011_rx_irq_count(), exception_irq_count());
    else if (streq(line, "mem"))
        kprintf("heap used=%llu / total=%llu bytes\n", arm_heap_used(),
                arm_heap_total());
    else if (streq(line, "echo")) kprintf("%s\n", arg);
    else if (streq(line, "delay")) {
        uint64_t ms = parse_u64(arg);
        kprintf("delaying %llu ms...\n", ms);
        timer_delay_ms(ms);
        kprintf("done, uptime=%llu ms\n", timer_uptime_ms());
    } else if (streq(line, "fault")) {
        kprintf("triggering BRK...\n");
        __asm__ volatile("brk #0");
        kprintf("back from BRK, exception handler resumed us\n");
    } else if (streq(line, "svc")) {
        kprintf("triggering SVC #0...\n");
        __asm__ volatile("svc #0");
        kprintf("back from SVC, exception handler resumed us\n");
    } else if (streq(line, "clear")) {
        uart_pl011_puts("\033[2J\033[H");
    } else if (streq(line, "reboot")) {
        kprintf("PSCI SYSTEM_RESET\n");
        psci_call(0x84000009ULL);
        kprintf("PSCI reset returned (not supported?), halting\n");
        for (;;) __asm__ volatile("wfi");
    } else if (streq(line, "poweroff")) {
        kprintf("PSCI SYSTEM_OFF\n");
        psci_call(0x84000008ULL);
        kprintf("PSCI off returned (not supported?), halting\n");
        for (;;) __asm__ volatile("wfi");
    } else if (line[0] == '\0') {
        /* Empty line: just re-prompt. */
    } else {
        kprintf("unknown command: %s (try help)\n", line);
    }
}

void shell_arm_run(void) {
    char line[128];
    int len = 0;
    kprintf("FisixOS ARM64 shell. Type 'help'.\n");
    for (;;) {
        kprintf("fisix> ");
        len = 0;
        for (;;) {
            int c = uart_pl011_getc_blocking();
            if (c == '\r' || c == '\n') {
                uart_pl011_puts("\n");
                break;
            } else if (c == 0x7F || c == 0x08) {
                if (len > 0) {
                    len--;
                    uart_pl011_puts("\b \b");
                }
            } else if (c >= 32 && c < 127 && len < (int)sizeof(line) - 1) {
                line[len++] = (char)c;
                uart_pl011_putc((char)c);
            }
        }
        line[len] = '\0';
        run_command(line);
    }
}
