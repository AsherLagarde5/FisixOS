/* FisixOS ARM64 bump allocator.
 * License: GPLv2 (see ../../LICENSE).
 */
#include "mem_arm.h"

#define ARM_HEAP_SIZE (256 * 1024)
static uint8_t g_heap[ARM_HEAP_SIZE];
static uint64_t g_heap_off = 0;

void *arm_malloc(uint64_t size) {
    uint64_t off;
    size = (size + 15) & ~15ULL;
    if (g_heap_off + size > ARM_HEAP_SIZE) return 0;
    off = g_heap_off;
    g_heap_off += size;
    return &g_heap[off];
}

void arm_free(void *p) {
    (void)p; /* bump allocator: free is a no-op by design */
}

uint64_t arm_heap_used(void) { return g_heap_off; }
uint64_t arm_heap_total(void) { return ARM_HEAP_SIZE; }
