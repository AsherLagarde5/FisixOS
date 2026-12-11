#ifndef CPU_ARM_H
#define CPU_ARM_H
#include <stdint.h>
uint64_t cpu_arm_read_midr(void);
uint64_t cpu_arm_current_el(void);
void cpu_arm_report(void);
int cpu_arm_is_apple(void); /* MIDR implementer 0x61 = Apple */
#endif
