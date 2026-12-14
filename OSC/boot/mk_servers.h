/* FisixOS bootloader microkernel server tasks.
 *
 * Stage A (UEFI shim in efi_main.c) scans/classifies boot entries,
 * collects GOP/ACPI/memory-map/runtime-services, then calls
 * mk_bootloader_run() after ExitBootServices. From that point no
 * UEFI boot-services call is made anywhere in this file: only the
 * runtime ResetSystem pointer handed over by Stage A, direct
 * framebuffer writes, PS/2 + serial polling, and the existing
 * post-ExitBootServices NVMe + FAT drivers.
 *
 * Structure is genuinely microkernel-shaped: microkernel.c holds
 * only scheduler/IPC/capabilities/frame allocator. Everything
 * useful is a separate server task talking over IPC:
 *   console server  - GOP framebuffer text + serial mirror
 *   input server    - PS/2 keyboard + COM1 serial input polling
 *   storage server  - NVMe + FAT32, writes \FISIXOS\BOOTNEXT.JSON
 *   menu/terminal   - entry list, commands, boot-next requests
 * A crashed server is reported by the supervisor loop in
 * mk_bootloader_run() and restarted; the core keeps running.
 *
 * External OSes cannot be chainloaded after ExitBootServices
 * (they expect UEFI boot services). Picking one writes
 * BOOTNEXT.JSON via the storage server, verifies it by reading
 * the ESP back, then warm-resets through runtime services.
 * Stage A on the next boot deletes the JSON and only then boots
 * what it named (see bootnext.h). FisixOS itself is not booted
 * from here in v1: the menu says to reboot and pick FisixOS in
 * the UEFI menu, where direct handoff happens without JSON.
 *
 * Honest v1 limits: input is PS/2 + serial only (xHCI USB HID
 * and I2C HID reuse is future work; many laptops have no PS/2,
 * so serial may be the only input there). Storage is NVMe only
 * (no AHCI driver exists in tree). ESP volume must fit the
 * scratch buffer Stage A allocated (64 MiB) to be written.
 */
#ifndef FISIX_BOOT_MK_SERVERS_H
#define FISIX_BOOT_MK_SERVERS_H

#include <stddef.h>
#include <stdint.h>

#include "bootdetect.h"
#include "microkernel.h"

/* Runtime ResetSystem, EFIAPI (ms_abi) on x86_64. Reset types:
 * 0 cold, 1 warm, 2 shutdown. */
typedef void (__attribute__((ms_abi)) *mk_reset_system_fn)(
    uint32_t reset_type, uint64_t reset_status,
    uint64_t data_size, void *reset_data);

typedef struct {
    /* GOP framebuffer (0 base = serial-only console). */
    uint64_t fb_base;
    uint32_t fb_width;
    uint32_t fb_height;
    uint32_t fb_pitch; /* pixels per scan line */
    void *rsdp;
    void *runtime_services;
    mk_reset_system_fn reset_system;
    /* Memory map regions mapped to mk_mem_type by Stage A. */
    const mk_mem_region_t *mem_regions;
    int mem_region_count;
    /* Classified entries from Stage A scan (copied by caller
     * into memory that survives ExitBootServices). */
    const bd_entry_t *entries;
    int entry_count;
    /* Scratch RAM for the storage server ESP volume image,
     * allocated by Stage A before ExitBootServices. */
    uint8_t *scratch;
    size_t scratch_size;
} mk_handoff_t;

/* Runs the microkernel + servers. Never returns in normal
 * operation (reboot/shutdown via runtime services, or the
 * panic terminal). Returns only if the handoff is unusable. */
int mk_bootloader_run(const mk_handoff_t *handoff);

#endif
