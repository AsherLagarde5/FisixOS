/* acpi_host_test.c - host test for the FisixOS ACPI parser and
 * poweroff/reset sequencing (kernel/drivers/acpi.c).
 *
 * Builds fake firmware tables (RSDP, XSDT/RSDT, FADT, DSDT) in
 * memory and runs the real parser over them. In the host build,
 * register writes go to a fake register file with a write log
 * (acpi_host_io_log), so the exact PM1a/PM1b write sequence is
 * checked without touching hardware.
 *
 * Build from OSC/:
 *   gcc -O1 -g -Wall -Wextra -DFISIX_HOST_TEST -Ikernel/drivers \
 *       tools/acpi_host_test.c kernel/drivers/acpi.c \
 *       -o /tmp/acpi_host_test
 * Run: /tmp/acpi_host_test   (exit 0 = all checks pass)
 *
 * What it proves: RSDP rev 0 (RSDT, 32-bit table pointers via
 * MAP_32BIT memory) and rev 2 (XSDT) walks; signature/checksum
 * rejection at each level; FADT legacy vs X_* GAS register
 * resolution; \_S5_ decoding past decoys (a string mention and an
 * out-of-range sleep type) including ZeroOp/OneOp elements;
 * hardware-reduced and PM1_CNT_LEN=1 refusal; the two-phase
 * SLP_TYP-then-SLP_EN write order and values; SMI_CMD ACPI-enable
 * when SCI_EN is clear; reset-register write; and that every
 * refusal path writes nothing at all.
 * What it does NOT prove: real firmware tables or real hardware
 * poweroff. Those need QEMU/a real machine; no caller invokes
 * acpi_poweroff() yet, so nothing changes at runtime until a
 * shutdown path is wired to it.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <sys/mman.h>
#include "acpi.h"

static int failures, checks;
#define CHECK(cond, ...) do { \
    checks++; \
    if (cond) { printf("PASS: "); printf(__VA_ARGS__); printf("\n"); } \
    else { failures++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

static void put32(uint8_t *p, uint32_t v)
{ p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void put64(uint8_t *p, uint64_t v)
{ put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }
static void fix_checksum(uint8_t *p, uint32_t len, uint32_t at)
{
    uint32_t i, sum = 0;
    p[at] = 0;
    for (i = 0; i < len; i++) sum += p[i];
    p[at] = (uint8_t)(0u - sum);
}
static void sdt_header(uint8_t *p, const char *sig, uint32_t len)
{
    memset(p, 0, len);
    memcpy(p, sig, 4);
    put32(p + 4, len);
    p[8] = 2; /* revision */
    memcpy(p + 10, "FISIX ", 6);
    fix_checksum(p, len, 9);
}

/* DSDT AML variants. Real definition: Name(\_S5_, Package(4){
 * Byte 5, Word 6, Zero, Zero }). Decoys before it: "_S5_" inside
 * a string, and a Name(_S5_, ...) whose sleep type 9 cannot fit
 * the 3-bit SLP_TYP field. */
static const uint8_t aml_s5[] = {
    0x0D, '"', '_', 'S', '5', '_', '"', 0x00,
    0x08, '_', 'S', '5', '_', 0x12, 0x06, 0x02, 0x0A, 0x09, 0x00,
    0x08, 0x5C, '_', 'S', '5', '_', 0x12, 0x09, 0x04,
    0x0A, 0x05, 0x0B, 0x06, 0x00, 0x00, 0x00
};
static const uint8_t aml_s5_zero_one[] = {
    0x08, '_', 'S', '5', '_', 0x12, 0x04, 0x02, 0x00, 0x01
};
static const uint8_t aml_no_s5[] = { 0x08, '_', 'S', '3', '_', 0x00 };

static uint8_t rsdp[36], xsdt[36 + 16], fadt[244], dsdt[36 + 64];
static uint8_t apic[44];

static void build_dsdt(const uint8_t *aml, uint32_t aml_len)
{
    sdt_header(dsdt, "DSDT", 36 + aml_len);
    memcpy(dsdt + 36, aml, aml_len);
    fix_checksum(dsdt, 36 + aml_len, 9);
}

/* flags/cnt_len vary per case; X_DSDT and X_PM1* GAS are set, the
 * legacy fields hold decoy values that must lose. */
static void build_fadt(uint32_t flags, uint8_t cnt_len)
{
    sdt_header(fadt, "FACP", sizeof fadt);
    put32(fadt + 40, 0xDEADBEEF);          /* legacy DSDT decoy */
    put32(fadt + 48, 0xB2);                /* SMI_CMD */
    fadt[52] = 0xA0;                       /* ACPI_ENABLE */
    put32(fadt + 64, 0x1234);              /* legacy PM1a decoy */
    put32(fadt + 68, 0x5678);              /* legacy PM1b decoy */
    fadt[89] = cnt_len;                    /* PM1_CNT_LEN */
    put32(fadt + 112, flags);
    fadt[116] = 1; fadt[117] = 8;          /* RESET_REG: I/O, 8-bit */
    put64(fadt + 120, 0xCF9);
    fadt[128] = 0x06;                      /* RESET_VALUE */
    put64(fadt + 140, (uint64_t)(uintptr_t)dsdt);   /* X_DSDT */
    fadt[172] = 1; fadt[173] = 16;         /* X_PM1a_CNT: I/O 0x604 */
    put64(fadt + 176, 0x604);
    fadt[184] = 0; fadt[185] = 16;         /* X_PM1b_CNT: MMIO */
    put64(fadt + 188, 0xFED00404ull);
    fix_checksum(fadt, sizeof fadt, 9);
}

static void build_xsdt_rsdp(void)
{
    sdt_header(apic, "APIC", sizeof apic);
    sdt_header(xsdt, "XSDT", sizeof xsdt);
    put64(xsdt + 36, (uint64_t)(uintptr_t)apic); /* skipped, not FACP */
    put64(xsdt + 44, (uint64_t)(uintptr_t)fadt);
    fix_checksum(xsdt, sizeof xsdt, 9);
    memset(rsdp, 0, sizeof rsdp);
    memcpy(rsdp, "RSD PTR ", 8);
    memcpy(rsdp + 9, "FISIX ", 6);
    rsdp[15] = 2;
    put32(rsdp + 20, 36);
    put64(rsdp + 24, (uint64_t)(uintptr_t)xsdt);
    fix_checksum(rsdp, 20, 8);
    fix_checksum(rsdp, 36, 32);
}

int main(void)
{
    acpi_info_t info;
    const acpi_host_io_t *log;
    int n;

    /* No RSDP at all: parse fails, poweroff/reset write nothing. */
    CHECK(acpi_parse(0, &info) == 0, "NULL RSDP rejected");
    acpi_set_rsdp(0); acpi_init(); acpi_host_io_reset(0, 0);
    CHECK(!acpi_is_available() && acpi_poweroff() == 0 &&
          acpi_reset() == 0, "no RSDP: unavailable, poweroff/reset refuse");
    log = acpi_host_io_log(&n);
    CHECK(n == 0, "no RSDP: zero register writes");

    /* Full ACPI 2.0 walk. */
    build_dsdt(aml_s5, sizeof aml_s5);
    build_fadt(1u << 10, 2);               /* RESET_REG_SUP */
    build_xsdt_rsdp();
    CHECK(acpi_parse(rsdp, &info) == 1 && info.rsdp_valid &&
          info.rsdp_revision == 2, "rev2 RSDP valid");
    CHECK(info.fadt_found && info.dsdt_found && info.s5_found,
          "FADT and DSDT found, \\_S5_ decoded past decoys");
    CHECK(info.slp_typ_a == 5 && info.slp_typ_b == 6,
          "SLP_TYPa=5 SLP_TYPb=6 (got %u/%u)",
          info.slp_typ_a, info.slp_typ_b);
    CHECK(info.pm1a_cnt_addr == 0x604 && info.pm1a_cnt_space == 1 &&
          info.pm1b_cnt_addr == 0xFED00404ull && info.pm1b_cnt_space == 0,
          "X_PM1 GAS wins over legacy decoy ports");
    CHECK(info.smi_cmd == 0xB2 && info.acpi_enable == 0xA0,
          "SMI_CMD/ACPI_ENABLE extracted");
    CHECK(info.reset_supported && info.reset_addr == 0xCF9 &&
          info.reset_width == 8 && info.reset_value == 0x06,
          "reset register extracted");

    /* Poweroff sequence, SCI_EN already set (PM1a = 0x0401: SCI_EN
     * plus a stale SLP_TYP that must be replaced, other bits kept). */
    acpi_set_rsdp(rsdp); acpi_init();
    CHECK(acpi_is_available() && acpi_info()->s5_found,
          "acpi_init caches parsed state");
    acpi_host_io_reset(0x0401, 0x0000);
    CHECK(acpi_poweroff() == 1, "poweroff issues writes");
    log = acpi_host_io_log(&n);
    CHECK(n == 4 &&
          log[0].addr == 0x604 && log[0].value == 0x1401 &&
          log[1].addr == 0xFED00404ull && log[1].value == 0x1800 &&
          log[2].addr == 0x604 && log[2].value == 0x3401 &&
          log[3].addr == 0xFED00404ull && log[3].value == 0x3800,
          "two-phase SLP_TYP then SLP_EN, PM1a+PM1b, bits preserved");

    /* SCI_EN clear: SMI enable first, then the same sequence. */
    acpi_host_io_reset(0x0000, 0x0000);
    CHECK(acpi_poweroff() == 1, "poweroff enables ACPI mode via SMI");
    log = acpi_host_io_log(&n);
    CHECK(n == 5 && log[0].addr == 0xB2 && log[0].value == 0xA0 &&
          log[0].width == 8 && log[4].value == 0x3800,
          "SMI_CMD write precedes sleep writes");

    acpi_host_io_reset(1, 0);
    CHECK(acpi_reset() == 1, "reset issues write");
    log = acpi_host_io_log(&n);
    CHECK(n == 1 && log[0].addr == 0xCF9 && log[0].value == 0x06 &&
          log[0].width == 8, "reset value written at reset width");

    CHECK(acpi_pm1_control_value(0xFFFF, 0, 0) == 0xC3FF &&
          acpi_pm1_control_value(0x0000, 7, 1) == 0x3C00,
          "PM1 control value masks SLP_TYP/SLP_EN only");

    /* Corruption at each level is rejected, never guessed past. */
    rsdp[9] ^= 0xFF;
    CHECK(acpi_parse(rsdp, &info) == 0, "bad RSDP checksum rejected");
    build_xsdt_rsdp(); xsdt[40] ^= 0xFF;
    CHECK(acpi_parse(rsdp, &info) == 1 && !info.fadt_found,
          "bad XSDT checksum: no FADT walk");
    build_xsdt_rsdp(); fadt[50] ^= 0xFF;
    CHECK(acpi_parse(rsdp, &info) == 1 && !info.fadt_found,
          "bad FADT checksum: FADT not trusted");
    build_fadt(1u << 10, 2); build_xsdt_rsdp();

    /* No \_S5_: parsed fine, poweroff refuses and writes nothing. */
    build_dsdt(aml_no_s5, sizeof aml_no_s5);
    build_fadt(1u << 10, 2); build_xsdt_rsdp();
    acpi_set_rsdp(rsdp); acpi_init(); acpi_host_io_reset(1, 0);
    CHECK(acpi_info()->dsdt_found && !acpi_info()->s5_found &&
          acpi_poweroff() == 0, "no \\_S5_: poweroff refuses");
    log = acpi_host_io_log(&n);
    CHECK(n == 0, "no \\_S5_: zero register writes");

    /* Hardware-reduced ACPI has no PM1 registers to write. */
    build_dsdt(aml_s5, sizeof aml_s5);
    build_fadt((1u << 10) | (1u << 20), 2); build_xsdt_rsdp();
    acpi_set_rsdp(rsdp); acpi_init(); acpi_host_io_reset(1, 0);
    CHECK(acpi_info()->hw_reduced && acpi_info()->pm1a_cnt_addr == 0 &&
          acpi_poweroff() == 0, "hardware-reduced: poweroff refuses");
    log = acpi_host_io_log(&n);
    CHECK(n == 0, "hardware-reduced: zero register writes");

    /* PM1_CNT_LEN=1 cannot hold SLP_EN. */
    build_fadt(1u << 10, 1); build_xsdt_rsdp();
    CHECK(acpi_parse(rsdp, &info) == 1 && info.pm1a_cnt_addr == 0,
          "PM1_CNT_LEN=1: PM1 registers not usable");

    /* ACPI 1.0: RSDT with 32-bit pointers, legacy FADT fields,
     * ZeroOp/OneOp sleep types. Tables in MAP_32BIT memory so the
     * 32-bit addresses are real. */
    {
        uint8_t *low = mmap(0, 65536, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
        uint8_t *l_rsdp = low, *l_rsdt = low + 4096;
        uint8_t *l_fadt = low + 8192, *l_dsdt = low + 12288;
        CHECK(low != MAP_FAILED, "MAP_32BIT table memory");
        if (low != MAP_FAILED) {
            uint32_t dlen = 36 + sizeof aml_s5_zero_one;
            sdt_header(l_dsdt, "DSDT", dlen);
            memcpy(l_dsdt + 36, aml_s5_zero_one, sizeof aml_s5_zero_one);
            fix_checksum(l_dsdt, dlen, 9);
            sdt_header(l_fadt, "FACP", 116); /* ACPI 1.0 FADT length */
            put32(l_fadt + 40, (uint32_t)(uintptr_t)l_dsdt);
            put32(l_fadt + 64, 0x604);
            l_fadt[89] = 2;
            fix_checksum(l_fadt, 116, 9);
            sdt_header(l_rsdt, "RSDT", 40);
            put32(l_rsdt + 36, (uint32_t)(uintptr_t)l_fadt);
            fix_checksum(l_rsdt, 40, 9);
            memset(l_rsdp, 0, 20);
            memcpy(l_rsdp, "RSD PTR ", 8);
            l_rsdp[15] = 0;
            put32(l_rsdp + 16, (uint32_t)(uintptr_t)l_rsdt);
            fix_checksum(l_rsdp, 20, 8);
            CHECK(acpi_parse(l_rsdp, &info) == 1 &&
                  info.rsdp_revision == 0 && info.fadt_found &&
                  info.s5_found && info.slp_typ_a == 0 &&
                  info.slp_typ_b == 1 && info.pm1a_cnt_addr == 0x604 &&
                  info.pm1b_cnt_addr == 0 && !info.reset_supported,
                  "rev0 RSDT walk, legacy fields, ZeroOp/OneOp S5");
            munmap(low, 65536);
        }
    }

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
