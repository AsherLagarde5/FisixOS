/* fx86 PE32+ loader: load an x86_64 PE file (the format of Windows
 * bootmgfw.efi / winload.efi) into guest RAM. See docs/WINDOWS.md
 * Stage 1. Only what a small UEFI app needs is supported: PE32+
 * (magic 0x20B), Machine 0x8664, section copy, DIR64/HIGHLOW
 * relocations. No imports (UEFI apps link statically against the
 * SystemTable they are handed), no TLS, no exceptions, no signing. */
#include "fx86.h"

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v |= (uint64_t)p[i] << (8 * i);
    return v;
}

static void wr64(fx_cpu *cpu, uint64_t addr, uint64_t v) {
    if (addr + 8 > cpu->mem_size) return;
    for (int i = 0; i < 8; i++) cpu->mem[addr + i] = (uint8_t)(v >> (8 * i));
}
static void wr32(fx_cpu *cpu, uint64_t addr, uint32_t v) {
    if (addr + 4 > cpu->mem_size) return;
    for (int i = 0; i < 4; i++) cpu->mem[addr + i] = (uint8_t)(v >> (8 * i));
}

int fx_pe_load(fx_cpu *cpu, const uint8_t *pe, size_t len,
               uint64_t load_base, uint64_t *entry_out) {
    if (len < 64 || pe[0] != 'M' || pe[1] != 'Z') {
        fx_log("fx86: not a PE file (no MZ header)\n");
        return -1;
    }
    uint32_t pe_off = rd32(pe + 0x3C);
    if (pe_off + 24 > len || pe[pe_off] != 'P' || pe[pe_off + 1] != 'E' ||
        pe[pe_off + 2] != 0 || pe[pe_off + 3] != 0) {
        fx_log("fx86: bad PE signature\n");
        return -1;
    }
    const uint8_t *coff = pe + pe_off + 4;
    uint16_t machine = rd16(coff);
    uint16_t nsec = rd16(coff + 2);
    uint16_t opt_size = rd16(coff + 16);
    if (machine != 0x8664) {
        fx_log("fx86: PE machine 0x%04x is not x86_64\n", machine);
        return -1;
    }
    if (opt_size < 112) {
        fx_log("fx86: PE optional header too small (%u)\n", opt_size);
        return -1;
    }
    const uint8_t *opt = coff + 20;
    if (rd16(opt) != 0x20B) {
        fx_log("fx86: not a PE32+ file (magic 0x%04x)\n", rd16(opt));
        return -1;
    }
    uint32_t entry_rva = rd32(opt + 16);
    uint64_t image_base = rd64(opt + 24);
    uint32_t section_align = rd32(opt + 32);
    uint32_t file_align = rd32(opt + 36);
    uint32_t size_of_image = rd32(opt + 56);
    uint32_t size_of_headers = rd32(opt + 60);
    uint32_t num_dirs = rd32(opt + 108);
    uint32_t reloc_rva = 0, reloc_size = 0;
    if (num_dirs > 5) {
        const uint8_t *dir = opt + 112 + 5 * 8;
        reloc_rva = rd32(dir);
        reloc_size = rd32(dir + 4);
    }
    (void)section_align; (void)file_align;
    if (size_of_image == 0 || size_of_image > cpu->mem_size ||
        load_base + size_of_image > cpu->mem_size) {
        fx_log("fx86: PE image size 0x%x does not fit guest RAM\n",
               size_of_image);
        return -1;
    }
    if (nsec == 0 || nsec > 96) {
        fx_log("fx86: PE section count %u out of range\n", nsec);
        return -1;
    }
    const uint8_t *sec = opt + opt_size;
    if ((size_t)(sec - pe) + (size_t)nsec * 40 > len) {
        fx_log("fx86: PE section table runs past end of file\n");
        return -1;
    }
    /* Zero the whole image area (covers .bss: VirtualSize > raw size). */
    for (uint32_t i = 0; i < size_of_image; i++)
        cpu->mem[load_base + i] = 0;
    /* Copy headers. */
    uint32_t hdr = size_of_headers < len ? size_of_headers : (uint32_t)len;
    for (uint32_t i = 0; i < hdr; i++)
        cpu->mem[load_base + i] = pe[i];
    /* Copy sections. */
    for (int s = 0; s < nsec; s++) {
        const uint8_t *sh = sec + s * 40;
        uint32_t vsize = rd32(sh + 8);
        uint32_t vaddr = rd32(sh + 12);
        uint32_t raw_size = rd32(sh + 16);
        uint32_t raw_ptr = rd32(sh + 20);
        uint32_t copy = raw_size < vsize ? raw_size : vsize;
        if (vaddr + copy > size_of_image) {
            fx_log("fx86: PE section %d runs past SizeOfImage\n", s);
            return -1;
        }
        if (raw_ptr + copy > len) {
            fx_log("fx86: PE section %d raw data runs past end of file\n", s);
            return -1;
        }
        for (uint32_t i = 0; i < copy; i++)
            cpu->mem[load_base + vaddr + i] = pe[raw_ptr + i];
    }
    /* Apply base relocations (delta = where we loaded - preferred base). */
    int64_t delta = (int64_t)(load_base - image_base);
    if (reloc_size > 0) {
        if (reloc_rva + reloc_size > size_of_image) {
            fx_log("fx86: PE reloc directory runs past SizeOfImage\n");
            return -1;
        }
        uint32_t off = 0;
        while (off + 8 <= reloc_size) {
            uint32_t page_rva = rd32(cpu->mem + load_base + reloc_rva + off);
            uint32_t block_size = rd32(cpu->mem + load_base + reloc_rva + off + 4);
            if (block_size < 8 || off + block_size > reloc_size) {
                fx_log("fx86: bad PE reloc block (size %u)\n", block_size);
                return -1;
            }
            for (uint32_t i = 8; i + 2 <= block_size; i += 2) {
                uint16_t e = rd16(cpu->mem + load_base + reloc_rva + off + i);
                int type = e >> 12;
                uint32_t field = page_rva + (e & 0xFFF);
                if (type == 0) continue; /* padding */
                if (type == 10) { /* DIR64 */
                    uint64_t v = fx_read_mem64(cpu, load_base + field);
                    wr64(cpu, load_base + field, v + (uint64_t)delta);
                } else if (type == 3) { /* HIGHLOW */
                    uint32_t v = fx_read_mem32(cpu, load_base + field);
                    wr32(cpu, load_base + field, v + (uint32_t)delta);
                } else {
                    fx_log("fx86: unsupported PE reloc type %d\n", type);
                    return -1;
                }
            }
            off += block_size;
        }
    }
    *entry_out = load_base + entry_rva;
    fx_log("fx86: PE loaded: %u sections, image 0x%x bytes at 0x%llx, "
           "entry 0x%llx (delta 0x%llx)\n",
           nsec, size_of_image, (unsigned long long)load_base,
           (unsigned long long)*entry_out, (unsigned long long)delta);
    return 0;
}
