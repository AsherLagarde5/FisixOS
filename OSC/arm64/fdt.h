#ifndef FDT_ARM_H
#define FDT_ARM_H
#include <stdint.h>
typedef struct {
    uint64_t dtb_addr;
    uint64_t ram_base;
    uint64_t ram_size;
    uint64_t uart_base;
    uint32_t uart_irq;      /* GIC ID, 0 = not found */
    uint64_t gic_dist_base;
    uint64_t gic_cpu_base;
    uint32_t cpu_count;
    uint32_t virtio_mmio_count;
    uint64_t virtio_mmio_base[8];
    int found;              /* 1 if a valid FDT was parsed */
    int uart_found;
    int gic_found;
    int memory_found;
} arm_hw_t;
extern arm_hw_t g_hw;
int fdt_parse(uint64_t dtb_addr);
void fdt_report(void);
#endif
