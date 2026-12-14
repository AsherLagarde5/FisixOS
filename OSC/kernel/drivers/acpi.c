#include "acpi.h"

/* See acpi.h. Table layout references are ACPI spec offsets; all
 * multi-byte fields are read byte-wise so unaligned firmware
 * tables cannot fault, and every length is checked before use. */

#define SDT_HEADER_LEN   36u
#define TABLE_MAX_LEN    (16u * 1024u * 1024u)
#define SDT_MAX_ENTRIES  256u

#define FADT_FLAG_RESET_REG_SUP  (1u << 10)
#define FADT_FLAG_HW_REDUCED     (1u << 20)

#define PM1_SCI_EN   (1u << 0)
#define PM1_SLP_TYP  (7u << 10)
#define PM1_SLP_EN   (1u << 13)

static void *rsdp_address;
static acpi_info_t g_info;

static uint16_t rd16(const uint8_t *p)
{ return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static uint32_t rd32(const uint8_t *p)
{ return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint64_t rd64(const uint8_t *p)
{ return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32); }

static int sig_eq(const uint8_t *p, const char *sig)
{ return p[0] == (uint8_t)sig[0] && p[1] == (uint8_t)sig[1] &&
         p[2] == (uint8_t)sig[2] && p[3] == (uint8_t)sig[3]; }

/* ACPI checksum: all bytes of the structure sum to 0 mod 256. */
static int checksum_ok(const uint8_t *p, uint32_t len)
{
    uint32_t i, sum = 0;
    for (i = 0; i < len; i++) sum += p[i];
    return (sum & 0xFFu) == 0;
}

/* The kernel identity-maps 0..4 GiB (ring3.h), so a table address
 * at or above 4 GiB is not dereferenceable here. Host-test tables
 * live at ordinary host pointers, so the cap is kernel-only. */
static int addr_usable(uint64_t addr)
{
    if (addr == 0) return 0;
#ifndef FISIX_HOST_TEST
    if (addr >= 0x100000000ull) return 0;
#endif
    return 1;
}

/* Validate an SDT header; return its length, or 0 if unusable. */
static uint32_t sdt_len(const uint8_t *t, const char *sig)
{
    uint32_t len;
    if (!t || !sig_eq(t, sig)) return 0;
    len = rd32(t + 4);
    if (len < SDT_HEADER_LEN || len > TABLE_MAX_LEN) return 0;
    if (!checksum_ok(t, len)) return 0;
    return len;
}

/* One AML integer constant at p (bounded by end). Returns bytes
 * consumed, or 0 if this is not a plain integer constant. */
static uint32_t aml_integer(const uint8_t *p, const uint8_t *end,
                            uint64_t *value)
{
    if (p >= end) return 0;
    switch (p[0]) {
    case 0x00: *value = 0; return 1;                    /* ZeroOp */
    case 0x01: *value = 1; return 1;                    /* OneOp */
    case 0x0A: if (end - p < 2) return 0;               /* BytePrefix */
               *value = p[1]; return 2;
    case 0x0B: if (end - p < 3) return 0;               /* WordPrefix */
               *value = rd16(p + 1); return 3;
    case 0x0C: if (end - p < 5) return 0;               /* DWordPrefix */
               *value = rd32(p + 1); return 5;
    case 0x0E: if (end - p < 9) return 0;               /* QWordPrefix */
               *value = rd64(p + 1); return 9;
    default:   return 0;
    }
}

/* Find Name(\_S5_, Package(...)) in the DSDT AML and decode the
 * first two elements (SLP_TYPa, SLP_TYPb). The NameOp/root-prefix
 * byte before "_S5_" and the PackageOp after it must both match,
 * so "_S5_" appearing inside a string or a longer name is ignored,
 * and a candidate whose sleep types do not fit the 3-bit SLP_TYP
 * field is skipped in favour of a later real definition. */
static int parse_s5(const uint8_t *dsdt, uint32_t len, acpi_info_t *out)
{
    const uint8_t *aml = dsdt + SDT_HEADER_LEN;
    const uint8_t *end = dsdt + len;
    const uint8_t *p;
    for (p = aml; p + 5 <= end; p++) {
        const uint8_t *q;
        uint64_t a, b;
        uint32_t used;
        if (!(p[0] == '_' && p[1] == 'S' && p[2] == '5' && p[3] == '_'))
            continue;
        if (p == aml || (p[-1] != 0x08 && p[-1] != 0x5C)) continue;
        if (p[4] != 0x12) continue;                    /* PackageOp */
        q = p + 5;
        if (q >= end) continue;
        q += 1u + (uint32_t)(q[0] >> 6);               /* PkgLength */
        if (q >= end || q[0] < 1) continue;            /* NumElements */
        q++;
        used = aml_integer(q, end, &a);
        if (!used || a > 7) continue;
        q += used;
        b = a; /* one-element packages reuse SLP_TYPa for PM1b */
        if (q < end && (used = aml_integer(q, end, &b)) != 0 && b > 7)
            continue;
        out->slp_typ_a = (uint8_t)a;
        out->slp_typ_b = (uint8_t)b;
        out->s5_found = 1;
        return 1;
    }
    return 0;
}

/* Resolve one PM1 control register: X_* GAS if present and sane
 * (16-bit, no bit offset, memory or I/O space), else legacy port. */
static void resolve_pm1(const uint8_t *fadt, uint32_t len,
                        uint32_t legacy_off, uint32_t gas_off,
                        uint64_t *addr, uint8_t *space)
{
    *addr = 0; *space = 1;
    if (len >= gas_off + 12) {
        const uint8_t *gas = fadt + gas_off;
        uint64_t a = rd64(gas + 4);
        if (a != 0 && gas[1] == 16 && gas[2] == 0 &&
            (gas[0] == 0 || gas[0] == 1)) {
            *addr = a; *space = gas[0];
            return;
        }
    }
    if (len >= legacy_off + 4 && rd32(fadt + legacy_off) != 0)
        *addr = rd32(fadt + legacy_off);
}

static void parse_fadt(const uint8_t *fadt, uint32_t len, acpi_info_t *out)
{
    uint64_t dsdt_addr = 0;
    uint32_t flags = 0;
    out->fadt_found = 1;
    if (len >= 72) { /* through PM1b_CNT_BLK */
        out->smi_cmd = rd32(fadt + 48);
        out->acpi_enable = fadt[52];
        dsdt_addr = rd32(fadt + 40);
    }
    if (len >= 148 && rd64(fadt + 140) != 0) /* X_DSDT wins */
        dsdt_addr = rd64(fadt + 140);
    if (len >= 116) flags = rd32(fadt + 112);
    out->hw_reduced = (flags & FADT_FLAG_HW_REDUCED) != 0;

    /* PM1_CNT_LEN (offset 89) of 1 could not hold SLP_EN (bit 13);
     * 0 means the field is absent and the legacy port is trusted. */
    if (!out->hw_reduced && !(len > 89 && fadt[89] == 1)) {
        resolve_pm1(fadt, len, 64, 172,
                    &out->pm1a_cnt_addr, &out->pm1a_cnt_space);
        resolve_pm1(fadt, len, 68, 184,
                    &out->pm1b_cnt_addr, &out->pm1b_cnt_space);
    }

    if ((flags & FADT_FLAG_RESET_REG_SUP) && len >= 129) {
        const uint8_t *gas = fadt + 116; /* RESET_REG */
        uint64_t a = rd64(gas + 4);
        if (a != 0 && gas[2] == 0 && (gas[0] == 0 || gas[0] == 1) &&
            (gas[1] == 8 || gas[1] == 16 || gas[1] == 32)) {
            out->reset_supported = 1;
            out->reset_addr = a;
            out->reset_space = gas[0];
            out->reset_width = gas[1];
            out->reset_value = fadt[128];
        }
    }

    if (addr_usable(dsdt_addr)) {
        const uint8_t *dsdt = (const uint8_t *)(uintptr_t)dsdt_addr;
        uint32_t dlen = sdt_len(dsdt, "DSDT");
        if (dlen) {
            out->dsdt_found = 1;
            parse_s5(dsdt, dlen, out);
        }
    }
}

int acpi_parse(const void *rsdp_ptr, acpi_info_t *out)
{
    const uint8_t *rsdp = (const uint8_t *)rsdp_ptr;
    const uint8_t *sdt;
    uint32_t sdt_length, entries, i;
    int is_xsdt;
    uint64_t sdt_addr;

    if (!out) return 0;
    *out = (acpi_info_t){0};
    if (!rsdp) return 0;
    if (!(rsdp[0] == 'R' && rsdp[1] == 'S' && rsdp[2] == 'D' &&
          rsdp[3] == ' ' && rsdp[4] == 'P' && rsdp[5] == 'T' &&
          rsdp[6] == 'R' && rsdp[7] == ' '))
        return 0;
    if (!checksum_ok(rsdp, 20)) return 0;
    out->rsdp_revision = rsdp[15];
    if (out->rsdp_revision >= 2) {
        uint32_t len = rd32(rsdp + 20);
        if (len < 36 || len > TABLE_MAX_LEN) return 0;
        if (!checksum_ok(rsdp, len)) return 0;
        sdt_addr = rd64(rsdp + 24); /* XsdtAddress */
        is_xsdt = 1;
        if (sdt_addr == 0) { sdt_addr = rd32(rsdp + 16); is_xsdt = 0; }
    } else {
        sdt_addr = rd32(rsdp + 16); /* RsdtAddress */
        is_xsdt = 0;
    }
    out->rsdp_valid = 1;
    if (!addr_usable(sdt_addr)) return 1;
    sdt = (const uint8_t *)(uintptr_t)sdt_addr;
    sdt_length = sdt_len(sdt, is_xsdt ? "XSDT" : "RSDT");
    if (!sdt_length) return 1;

    entries = (sdt_length - SDT_HEADER_LEN) / (is_xsdt ? 8u : 4u);
    if (entries > SDT_MAX_ENTRIES) entries = SDT_MAX_ENTRIES;
    for (i = 0; i < entries; i++) {
        uint64_t addr = is_xsdt
            ? rd64(sdt + SDT_HEADER_LEN + i * 8u)
            : rd32(sdt + SDT_HEADER_LEN + i * 4u);
        const uint8_t *table;
        uint32_t tlen;
        if (!addr_usable(addr)) continue;
        table = (const uint8_t *)(uintptr_t)addr;
        if (!sig_eq(table, "FACP")) continue;
        tlen = sdt_len(table, "FACP");
        if (tlen >= 72) parse_fadt(table, tlen, out);
        break; /* first FADT wins, usable or not */
    }
    return 1;
}

void acpi_set_rsdp(void *rsdp) { rsdp_address = rsdp; }

void acpi_init(void) { acpi_parse(rsdp_address, &g_info); }

int acpi_is_available(void) { return g_info.rsdp_valid; }

const acpi_info_t *acpi_info(void) { return &g_info; }

uint16_t acpi_pm1_control_value(uint16_t current, uint8_t slp_typ,
                                int slp_en)
{
    uint16_t v = (uint16_t)(current & ~(PM1_SLP_TYP | PM1_SLP_EN));
    v = (uint16_t)(v | ((uint16_t)(slp_typ & 7u) << 10));
    if (slp_en) v = (uint16_t)(v | PM1_SLP_EN);
    return v;
}

/* ---- hardware access (the only part that writes anywhere) ---- */
#ifdef FISIX_HOST_TEST
static acpi_host_io_t io_log[16];
static int io_count;
static uint16_t fake_pm1a, fake_pm1b;
const acpi_host_io_t *acpi_host_io_log(int *count)
{ *count = io_count; return io_log; }
void acpi_host_io_reset(uint16_t a, uint16_t b)
{ io_count = 0; fake_pm1a = a; fake_pm1b = b; }
static uint16_t reg_read16(uint64_t addr, uint8_t space)
{ (void)space; return addr == g_info.pm1b_cnt_addr && addr != 0
                       ? fake_pm1b : fake_pm1a; }
static void reg_write(uint64_t addr, uint8_t space, uint32_t value,
                      int width)
{
    if (io_count < 16) {
        io_log[io_count].addr = addr; io_log[io_count].space = space;
        io_log[io_count].value = value; io_log[io_count].width = width;
        io_count++;
    }
    if (width == 8 && addr == g_info.smi_cmd && addr != 0)
        fake_pm1a = (uint16_t)(fake_pm1a | PM1_SCI_EN); /* SMI handler */
    if (width == 16 && addr == g_info.pm1a_cnt_addr)
        fake_pm1a = (uint16_t)value;
    if (width == 16 && addr == g_info.pm1b_cnt_addr && addr != 0)
        fake_pm1b = (uint16_t)value;
}
#else
static uint16_t reg_read16(uint64_t addr, uint8_t space)
{
    if (space == 1) {
        uint16_t v;
        __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"((uint16_t)addr));
        return v;
    }
    return *(volatile uint16_t *)(uintptr_t)addr;
}
static void reg_write(uint64_t addr, uint8_t space, uint32_t value,
                      int width)
{
    if (space == 1) {
        if (width == 8)
            __asm__ volatile("outb %0, %1" :: "a"((uint8_t)value),
                             "Nd"((uint16_t)addr));
        else if (width == 16)
            __asm__ volatile("outw %0, %1" :: "a"((uint16_t)value),
                             "Nd"((uint16_t)addr));
        else
            __asm__ volatile("outl %0, %1" :: "a"(value),
                             "Nd"((uint16_t)addr));
    } else if (width == 8) {
        *(volatile uint8_t *)(uintptr_t)addr = (uint8_t)value;
    } else if (width == 16) {
        *(volatile uint16_t *)(uintptr_t)addr = (uint16_t)value;
    } else {
        *(volatile uint32_t *)(uintptr_t)addr = value;
    }
}
#endif

int acpi_poweroff(void)
{
    const acpi_info_t *in = &g_info;
    uint16_t a, b = 0;
    if (!in->s5_found || in->hw_reduced || in->pm1a_cnt_addr == 0)
        return 0;
    a = reg_read16(in->pm1a_cnt_addr, in->pm1a_cnt_space);
    if (!(a & PM1_SCI_EN)) {
        /* Legacy mode: ask the SMI handler to enable ACPI mode and
         * wait (bounded) for SCI_EN. Without SMI_CMD/ACPI_ENABLE, or
         * if SCI_EN never sets, do not guess: write nothing. */
        uint32_t tries = 1000000;
        if (in->smi_cmd == 0 || in->acpi_enable == 0) return 0;
        reg_write(in->smi_cmd, 1, in->acpi_enable, 8);
        while (tries-- &&
               !((a = reg_read16(in->pm1a_cnt_addr,
                                 in->pm1a_cnt_space)) & PM1_SCI_EN)) { }
        if (!(a & PM1_SCI_EN)) return 0;
    }
    if (in->pm1b_cnt_addr != 0)
        b = reg_read16(in->pm1b_cnt_addr, in->pm1b_cnt_space);
    /* Two phases per the ACPI spec sequence: set both SLP_TYP
     * fields first, then set SLP_EN, so a PM1a write cannot start
     * the transition before PM1b carries its sleep type. */
    reg_write(in->pm1a_cnt_addr, in->pm1a_cnt_space,
              acpi_pm1_control_value(a, in->slp_typ_a, 0), 16);
    if (in->pm1b_cnt_addr != 0)
        reg_write(in->pm1b_cnt_addr, in->pm1b_cnt_space,
                  acpi_pm1_control_value(b, in->slp_typ_b, 0), 16);
    reg_write(in->pm1a_cnt_addr, in->pm1a_cnt_space,
              acpi_pm1_control_value(a, in->slp_typ_a, 1), 16);
    if (in->pm1b_cnt_addr != 0)
        reg_write(in->pm1b_cnt_addr, in->pm1b_cnt_space,
                  acpi_pm1_control_value(b, in->slp_typ_b, 1), 16);
    return 1;
}

int acpi_reset(void)
{
    if (!g_info.reset_supported || g_info.reset_addr == 0) return 0;
    reg_write(g_info.reset_addr, g_info.reset_space,
              g_info.reset_value, g_info.reset_width);
    return 1;
}
