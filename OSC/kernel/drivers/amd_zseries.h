#ifndef AMD_ZSERIES_H
#define AMD_ZSERIES_H

#include <stdint.h>

/* AMD Ryzen Z-series handheld profile (2026-12-14).
 *
 * FisixOS's first Z-series-compatible build. Host/QEMU-tested
 * only: no ROG Ally / Legion Go hardware was available, so
 * nothing here is bare-metal verified yet.
 *
 * Identification is primarily by CPUID brand string, with the
 * CPU family as corroboration:
 *   Z1 / Z1 Extreme / Z2  -> family 25 (Zen 4, Phoenix /
 *                            Hawk Point class)
 *   Z2 Extreme (incl. "Ryzen AI Z2 Extreme")
 *                         -> family 26 (Zen 5 / Zen 5c,
 *                            Strix Point class)
 * A brand string that names a Z chip but reports the wrong
 * family is NOT classified as that chip: a spoofed or garbled
 * brand must not turn a desktop part into a handheld profile.
 * Exact model numbers are recorded by the caller but are not
 * required here, because only the Z1 Extreme model (family 25,
 * model 116) and the Z2 Extreme family/model class were
 * verified from public CPUID records during this work; the
 * other model values were not verified, so they are not
 * guessed in code. Brand string + family is the contract.
 *
 * This file is pure logic: no CPUID, no PCI, no hardware
 * access, so the host test can exercise every chip with
 * synthetic brand strings. */

typedef enum {
    AMD_Z_NONE = 0,
    AMD_Z1,
    AMD_Z1_EXTREME,
    AMD_Z2,
    AMD_Z2_EXTREME
} amd_zseries_chip_t;

typedef struct {
    amd_zseries_chip_t chip;
    const char *name;          /* "AMD Ryzen Z1 Extreme" */
    const char *zen;           /* "Zen 4" / "Zen 5 + Zen 5c" */
    uint32_t cores;
    uint32_t threads;
    const char *rdna;          /* "RDNA 3" / "RDNA 3.5" */
    uint32_t gpu_cus;
    /* Configurable TDP class in watts, as published for the
       chip class. FisixOS does not program TDP; this is shown
       in Gaming mode as the performance profile label only. */
    uint32_t tdp_min_w;
    uint32_t tdp_max_w;
    uint32_t expected_family;  /* 25 or 26, 0 for none */
} amd_zseries_profile_t;

/* Classify from brand string + decoded family/model.
   Model is accepted for logging/future corroboration and is
   deliberately not required (see header note). Returns
   AMD_Z_NONE for anything that is not a verified-shape
   Z-series brand/family pair. */
amd_zseries_chip_t amd_zseries_classify(const char *brand,
                                        uint32_t family,
                                        uint32_t model);

/* Static profile for a chip; AMD_Z_NONE yields an all-zero
   profile with name "Not a Z-series chip". Never NULL. */
const amd_zseries_profile_t *amd_zseries_profile(amd_zseries_chip_t chip);

int amd_zseries_is_handheld(amd_zseries_chip_t chip);

/* Gaming mode auto-enters by default on Z-series hardware.
   Manual entry on other hardware is a separate path and is
   not gated by this. */
int amd_zseries_gaming_auto_enter(amd_zseries_chip_t chip);

/* Handheld GOP mode preference. Higher score wins; a mode
   that cannot be a handheld panel scores below every real
   candidate. Native 1920x1080 (Ally class) and 1920x1200
   (Legion Go class) are preferred; other 16:9 / 16:10 modes
   rank by closeness to those, portrait and tiny modes rank
   last. Pure function so the loader policy is host-tested
   even though the current loader keeps the firmware's
   already-selected mode (firmware normally selects the
   native panel mode on these handhelds). */
int amd_zseries_gop_mode_score(uint32_t width, uint32_t height);

/* Index of the best mode in parallel width/height arrays,
   or -1 when count is 0 / arrays are NULL. Ties keep the
   earliest index, so firmware order breaks ties. */
int amd_zseries_gop_best_mode(const uint32_t *widths,
                              const uint32_t *heights,
                              int count);

#endif
