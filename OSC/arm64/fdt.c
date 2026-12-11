/* FisixOS ARM64 minimal Flattened Device Tree parser.
 * License: GPLv2 (see ../../LICENSE).
 * Original code written for this port from the Devicetree
 * Specification (public spec, not copied code). Walks the struct
 * block, tracks #address-cells / #size-cells per level, and picks
 * out only what this kernel needs: /memory, the PL011 UART node,
 * the GIC node, CPU count, and virtio-mmio nodes (detection only).
 * This parses Linux-style FDTs (what QEMU -kernel hands us).
 * Apple hardware does NOT use FDT -- it uses Apple's own binary
 * device-tree format, so this parser is not the A10 path (see
 * a10.c). It is the QEMU-virt / generic-ARM64 path.
 */
#include "fdt.h"
#include "gic.h"
#include "uart_pl011.h"

arm_hw_t g_hw;

#define FDT_MAGIC 0xD00DFEEDu
#define FDT_BEGIN_NODE 1u
#define FDT_END_NODE 2u
#define FDT_PROP 3u
#define FDT_NOP 4u
#define FDT_END 9u

static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
static uint64_t be64_cells(const uint8_t *p, uint32_t cells) {
    uint64_t v = 0;
    uint32_t i;
    for (i = 0; i < cells; i++) v = (v << 32) | be32(p + i * 4);
    return v;
}
static int streq(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}
static int starts_with(const char *s, const char *prefix) {
    while (*prefix) {
        if (*s != *prefix) return 0;
        s++;
        prefix++;
    }
    return 1;
}
static int contains(const char *s, const char *sub) {
    if (!*sub) return 1;
    while (*s) {
        const char *a = s, *b = sub;
        while (*a && *b && *a == *b) { a++; b++; }
        if (!*b) return 1;
        s++;
    }
    return 0;
}
static void copy_name(char *dst, uint32_t dst_size, const char *src) {
    uint32_t i = 0;
    while (src[i] && i + 1 < dst_size) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

int fdt_parse(uint64_t dtb_addr) {
    const uint8_t *dtb = (const uint8_t *)(uintptr_t)dtb_addr;
    const uint8_t *sp, *ep, *p;
    uint32_t off_struct, off_strings, size_struct;
    int depth = -1;
    char node_name[16][64];
    uint32_t node_addr_cells[16];
    uint32_t node_size_cells[16];
    uint32_t child_addr_cells[16];
    uint32_t child_size_cells[16];

    g_hw.dtb_addr = dtb_addr;
    g_hw.ram_base = 0x40000000ULL;
    g_hw.ram_size = 0;
    g_hw.uart_base = 0x09000000ULL;
    g_hw.uart_irq = 0;
    g_hw.gic_dist_base = GICD_DEFAULT;
    g_hw.gic_cpu_base = GICC_DEFAULT;
    g_hw.cpu_count = 0;
    g_hw.virtio_mmio_count = 0;
    g_hw.found = 0;
    g_hw.uart_found = 0;
    g_hw.gic_found = 0;
    g_hw.memory_found = 0;

    if (!dtb_addr) return 0;
    if (be32(dtb) != FDT_MAGIC) return 0;
    off_struct = be32(dtb + 8);
    off_strings = be32(dtb + 12);
    size_struct = be32(dtb + 36);
    sp = dtb + off_struct;
    ep = sp + size_struct;
    p = sp;

    while (p + 4 <= ep) {
        uint32_t tok = be32(p);
        p += 4;
        if (tok == FDT_BEGIN_NODE) {
            const char *name = (const char *)p;
            uint32_t len = 0;
            depth++;
            if (depth >= 16) return 0;
            while (p + len < ep && p[len]) len++;
            copy_name(node_name[depth], sizeof(node_name[depth]), name);
            if (depth == 0) {
                node_addr_cells[0] = 2;
                node_size_cells[0] = 1;
            } else {
                node_addr_cells[depth] = child_addr_cells[depth - 1];
                node_size_cells[depth] = child_size_cells[depth - 1];
            }
            child_addr_cells[depth] = node_addr_cells[depth];
            child_size_cells[depth] = node_size_cells[depth];
            /* CPU counting: cpu@N directly under /cpus. */
            if (depth == 2 && streq(node_name[1], "cpus") &&
                starts_with(node_name[2], "cpu@"))
                g_hw.cpu_count++;
            p += (len + 4) & ~3u;
        } else if (tok == FDT_END_NODE) {
            depth--;
            if (depth < -1) return 0;
        } else if (tok == FDT_PROP) {
            uint32_t plen, nameoff;
            const char *pname;
            const uint8_t *data;
            if (p + 8 > ep) return 0;
            plen = be32(p);
            nameoff = be32(p + 4);
            p += 8;
            data = p;
            pname = (const char *)(dtb + off_strings + nameoff);
            if (depth >= 0) {
                if (streq(pname, "#address-cells") && plen >= 4)
                    child_addr_cells[depth] = be32(data);
                else if (streq(pname, "#size-cells") && plen >= 4)
                    child_size_cells[depth] = be32(data);
                else if (streq(pname, "reg")) {
                    uint32_t ac = node_addr_cells[depth];
                    uint32_t sc = node_size_cells[depth];
                    uint32_t stride = (ac + sc) * 4;
                    if (plen >= stride) {
                        uint64_t base = be64_cells(data, ac);
                        uint64_t size = be64_cells(data + ac * 4, sc);
                        const char *n = node_name[depth];
                        if (streq(n, "memory") || starts_with(n, "memory@")) {
                            g_hw.ram_base = base;
                            g_hw.ram_size = size;
                            g_hw.memory_found = 1;
                        } else if (starts_with(n, "uart@") ||
                                   starts_with(n, "serial@") ||
                                   starts_with(n, "pl011@")) {
                            g_hw.uart_base = base;
                            g_hw.uart_found = 1;
                        } else if (contains(n, "virtio_mmio") ||
                                   starts_with(n, "virtio@")) {
                            if (g_hw.virtio_mmio_count < 8)
                                g_hw.virtio_mmio_base[g_hw.virtio_mmio_count] = base;
                            g_hw.virtio_mmio_count++;
                        } else if (starts_with(n, "intc@")) {
                            /* GIC node: reg = distributor, CPU interface. */
                            g_hw.gic_dist_base = base;
                            if (plen >= stride * 2)
                                g_hw.gic_cpu_base =
                                    be64_cells(data + stride, ac);
                            g_hw.gic_found = 1;
                        }
                    }
                } else if (streq(pname, "compatible")) {
                    /* compatible is a NUL-separated string list;
                     * only the first string is checked here. */
                    if (contains((const char *)data, "pl011")) {
                        /* UART node confirmed by compatible; reg
                         * may already have set the base. */
                        g_hw.uart_found = 1;
                    } else if (contains((const char *)data, "virtio,mmio")) {
                        /* virtio nodes are named virtio@... on
                         * QEMU virt and handled by reg above. */
                    }
                } else if (streq(pname, "interrupts")) {
                    const char *n = node_name[depth];
                    if ((starts_with(n, "uart@") ||
                         starts_with(n, "serial@") ||
                         starts_with(n, "pl011@")) &&
                        plen >= 12) {
                        uint32_t type = be32(data);
                        uint32_t num = be32(data + 4);
                        g_hw.uart_irq = (type == 0) ? (32 + num) : (16 + num);
                    }
                }
            }
            p += (plen + 3) & ~3u;
        } else if (tok == FDT_NOP) {
            continue;
        } else if (tok == FDT_END) {
            break;
        } else {
            return 0;
        }
    }
    g_hw.found = 1;
    return 1;
}

void fdt_report(void) {
    uart_pl011_puts("FDT: dtb=");
    uart_pl011_put_hex64(g_hw.dtb_addr);
    uart_pl011_puts(" parsed=");
    uart_pl011_put_hex64(g_hw.found);
    uart_pl011_puts("\nFDT: ram base=");
    uart_pl011_put_hex64(g_hw.ram_base);
    uart_pl011_puts(" size=");
    uart_pl011_put_hex64(g_hw.ram_size);
    uart_pl011_puts(g_hw.memory_found ? " (from DT)\n" : " (default, DT memory not found)\n");
    uart_pl011_puts("FDT: uart base=");
    uart_pl011_put_hex64(g_hw.uart_base);
    uart_pl011_puts(" irq=");
    uart_pl011_put_hex64(g_hw.uart_irq);
    uart_pl011_puts(g_hw.uart_found ? " (from DT)\n" : " (default)\n");
    uart_pl011_puts("FDT: gic dist=");
    uart_pl011_put_hex64(g_hw.gic_dist_base);
    uart_pl011_puts(" cpu=");
    uart_pl011_put_hex64(g_hw.gic_cpu_base);
    uart_pl011_puts(g_hw.gic_found ? " (from DT)\n" : " (default)\n");
    uart_pl011_puts("FDT: cpus=");
    uart_pl011_put_hex64(g_hw.cpu_count);
    uart_pl011_puts(" virtio-mmio nodes=");
    uart_pl011_put_hex64(g_hw.virtio_mmio_count);
    uart_pl011_puts(" (detection only, no virtio driver yet)\n");
}
