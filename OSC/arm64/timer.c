/* FisixOS ARM64 generic timer (CNTP, physical timer).
 * License: GPLv2 (see ../../LICENSE).
 * 100 Hz tick via CNTP_TVAL_EL0, re-armed in the IRQ handler.
 * Uptime is read from CNTVCT_EL0, so it keeps running even if
 * an IRQ is missed. No reliance on QEMU-specific timers.
 */
#include "timer.h"

static volatile uint64_t g_ticks = 0;
static volatile uint64_t g_timer_irqs = 0;
static uint64_t g_freq = 0;

static uint64_t read_cntfrq(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, CNTFRQ_EL0" : "=r"(v));
    return v;
}
static uint64_t read_cntvct(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, CNTVCT_EL0" : "=r"(v));
    return v;
}

void timer_init(void) {
    g_freq = read_cntfrq();
    if (g_freq == 0) g_freq = 62500000ULL; /* QEMU virt default */
    __asm__ volatile("msr CNTP_TVAL_EL0, %0" ::"r"(g_freq / TIMER_HZ));
    __asm__ volatile("msr CNTP_CTL_EL0, %0" ::"r"(1ULL)); /* enable, unmasked */
    __asm__ volatile("isb");
}

void timer_irq(void) {
    g_ticks++;
    g_timer_irqs++;
    __asm__ volatile("msr CNTP_TVAL_EL0, %0" ::"r"(g_freq / TIMER_HZ));
    __asm__ volatile("isb");
}

uint64_t timer_ticks(void) { return g_ticks; }
uint64_t timer_freq_hz(void) { return g_freq; }
uint64_t timer_irq_count(void) { return g_timer_irqs; }

uint64_t timer_uptime_ms(void) {
    if (g_freq == 0) return 0;
    return (read_cntvct() * 1000ULL) / g_freq;
}

void timer_delay_ms(uint64_t ms) {
    uint64_t start = timer_uptime_ms();
    /* Spin, do not wfi: on this machine wfi sleeps through a
     * pending-but-not-yet-taken interrupt, so a wfi here hung
     * the boot self-test. Spinning on CNTVCT is always safe. */
    while (timer_uptime_ms() - start < ms) {
        __asm__ volatile("yield");
    }
}
