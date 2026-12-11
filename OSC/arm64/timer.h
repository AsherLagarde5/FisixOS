#ifndef TIMER_ARM_H
#define TIMER_ARM_H
#include <stdint.h>
/* ARM generic timer (CNTP, physical), 100 Hz tick. */
#define TIMER_HZ 100u
void timer_init(void);
void timer_irq(void);
uint64_t timer_ticks(void);
uint64_t timer_freq_hz(void);
uint64_t timer_uptime_ms(void);
void timer_delay_ms(uint64_t ms);
uint64_t timer_irq_count(void);
#endif
