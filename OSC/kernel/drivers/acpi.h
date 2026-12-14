#ifndef ACPI_H
#define ACPI_H

#include <stdint.h>

/* ACPI table parsing and power control.
 *
 * The UEFI loader hands the kernel the RSDP (boot_info->rsdp).
 * acpi_init() walks RSDP -> XSDT/RSDT -> FADT ("FACP") -> DSDT,
 * validating signatures and checksums at every step, and extracts
 * what poweroff/reset need: the PM1a/PM1b control registers, the
 * \_S5_ sleep types from the DSDT, SMI_CMD/ACPI_ENABLE, and the
 * FADT reset register. Parsing does no port or MMIO writes; only
 * acpi_poweroff()/acpi_reset() touch hardware, and only when the
 * parsed tables actually describe a usable register. Anything
 * missing, corrupt, or hardware-reduced ACPI makes them return 0
 * without writing anywhere, so callers can fall back to halt.
 *
 * Register addresses below are resolved: the FADT X_* Generic
 * Address Structure fields win over the legacy 32-bit I/O-port
 * fields when present and sane. space is the GAS address-space ID:
 * 0 = system memory (MMIO), 1 = system I/O (port).
 */

typedef struct {
    int      rsdp_valid;      /* signature + checksum(s) checked out */
    uint8_t  rsdp_revision;   /* 0 = ACPI 1.0, >=2 = ACPI 2.0+ */
    int      fadt_found;
    int      dsdt_found;
    int      s5_found;        /* \_S5_ package decoded from the DSDT */
    int      hw_reduced;      /* FADT HW_REDUCED_ACPI flag: no PM1 regs */
    uint8_t  slp_typ_a;       /* \_S5_ element 0, 0..7 */
    uint8_t  slp_typ_b;       /* \_S5_ element 1, 0..7 */
    uint32_t smi_cmd;         /* SMI command port, 0 = none */
    uint8_t  acpi_enable;     /* value to write to smi_cmd, 0 = none */
    uint64_t pm1a_cnt_addr;   /* 0 = no usable PM1a control register */
    uint8_t  pm1a_cnt_space;
    uint64_t pm1b_cnt_addr;   /* 0 = no PM1b (normal on most systems) */
    uint8_t  pm1b_cnt_space;
    int      reset_supported; /* FADT RESET_REG_SUP flag + usable GAS */
    uint64_t reset_addr;
    uint8_t  reset_space;
    uint8_t  reset_width;     /* register width in bits: 8, 16, or 32 */
    uint8_t  reset_value;
} acpi_info_t;

void acpi_set_rsdp(void *rsdp);
void acpi_init(void);
/* 1 when a checksum-valid RSDP was supplied and parsed. */
int acpi_is_available(void);
/* Parsed state from acpi_init(), for diagnostics/shell display. */
const acpi_info_t *acpi_info(void);

/* Pure parser, no hardware access: fills *out from the tables
 * reachable from rsdp. Returns 1 if the RSDP itself is valid
 * (out then says how far the walk got), 0 if it is not. This is
 * what tools/acpi_host_test.c exercises with fake firmware tables. */
int acpi_parse(const void *rsdp, acpi_info_t *out);

/* PM1_CNT value for a sleep type: SLP_TYP in bits 10..12, SLP_EN
 * in bit 13, every other bit preserved from current. */
uint16_t acpi_pm1_control_value(uint16_t current, uint8_t slp_typ,
                                int slp_en);

/* Enter S5 (soft off). Returns 1 if the sleep writes were issued
 * (the machine should power off; if it does not, halt), 0 if the
 * tables do not describe a safe poweroff path and nothing was
 * written. Callers must fall back to halt either way. */
int acpi_poweroff(void);
/* Write the FADT reset register. Same return contract as above. */
int acpi_reset(void);

#ifdef FISIX_HOST_TEST
/* Host-test build only: port/MMIO writes go to a fake register
 * file and are logged here instead of touching real hardware. */
typedef struct { uint64_t addr; uint8_t space; uint32_t value; int width; }
    acpi_host_io_t;
const acpi_host_io_t *acpi_host_io_log(int *count);
void acpi_host_io_reset(uint16_t pm1a_initial, uint16_t pm1b_initial);
#endif

#endif
