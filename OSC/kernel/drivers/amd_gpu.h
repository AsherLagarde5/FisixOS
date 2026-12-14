#ifndef AMD_GPU_H
#define AMD_GPU_H

#include <stdint.h>

/* AMD GPU — Radeon, PCI vendor 0x1002.
   STATUS (2026-10-30): DETECTION + UEFI GOP FRAMEBUFFER FALLBACK ONLY,
   UNTESTED ON REAL AMD GPU HARDWARE.
   This is NOT a full amdgpu driver. No acceleration, no command
   submission, no power management is claimed. What is real:
   - PCI detection of a vendor-1002 display device (class 0x03)
   - BAR0 readout for logging
   - The UEFI GOP framebuffer (boot_info->framebuffer_*, set by
     efi_main.c) is the display path on any UEFI AMD system, Intel
     Iris Xe included. That GOP path works without an AMD GPU driver.
   Full AMD GPU acceleration = TODO, needs real AMD GPU testing.
   Z-series iGPUs (2026-12-14) are named by verified PCI device
   ID: 0x15BF = Phoenix/Hawk Point RDNA 3 (Z1/Z1 Extreme/Z2
   class; the same ID ships in Phoenix/Hawk Point laptops, so
   it names the iGPU class, not the handheld by itself) and
   0x150E = Strix Point RDNA 3.5 (Z2 Extreme class). Display
   stays on the GOP framebuffer; accelerated stays 0. */
typedef struct {
    int present;
    uint16_t device_id;
    uint64_t bar0;
    int gop_fallback;   /* 1: display via UEFI GOP framebuffer */
    int accelerated;    /* always 0 in this version */
    const char *igpu_name; /* named iGPU class, or "AMD display" */
    const char *rdna;      /* "RDNA 3" / "RDNA 3.5" / "" */
    int zseries_class;     /* 1: ID matches a Z-series iGPU class */
} amd_gpu_info_t;

/* Pure device-ID classification, host-testable. Any of the
   out pointers may be NULL. Returns 1 for a Z-series iGPU
   class ID, else 0. */
int amd_gpu_classify_id(uint16_t device_id, const char **name_out,
                        const char **rdna_out);

int amd_gpu_detect(amd_gpu_info_t *out);
int amd_gpu_is_present(void);

#endif
