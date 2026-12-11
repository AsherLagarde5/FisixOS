#ifndef MEM_ARM_H
#define MEM_ARM_H
#include <stdint.h>
/* Bump allocator: one fixed heap in .bss, no free-list. Good
 * enough for a stage-1 kernel; a real allocator is future work. */
void *arm_malloc(uint64_t size);
void arm_free(void *p); /* no-op by design */
uint64_t arm_heap_used(void);
uint64_t arm_heap_total(void);
#endif
