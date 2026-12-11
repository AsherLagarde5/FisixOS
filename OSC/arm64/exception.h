#ifndef EXCEPTION_ARM_H
#define EXCEPTION_ARM_H
#include <stdint.h>
void exception_sync(void);
void exception_irq(void);
void exception_fiq(void);
void exception_serror(void);
uint64_t exception_irq_count(void);
uint64_t exception_sync_count(void);
uint64_t exception_serror_count(void);
#endif
