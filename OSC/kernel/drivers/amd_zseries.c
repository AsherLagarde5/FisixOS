#include "amd_zseries.h"

/* See amd_zseries.h for the identification contract and the
   honesty limits (host/QEMU only, no bare-metal claim). */

static const amd_zseries_profile_t amd_z_profiles[] = {
    { AMD_Z_NONE, "Not a Z-series chip", "", 0, 0, "", 0, 0, 0, 0 },
    { AMD_Z1, "AMD Ryzen Z1", "Zen 4", 6, 12, "RDNA 3", 4, 9, 30, 25 },
    { AMD_Z1_EXTREME, "AMD Ryzen Z1 Extreme", "Zen 4", 8, 16,
      "RDNA 3", 12, 9, 30, 25 },
    { AMD_Z2, "AMD Ryzen Z2", "Zen 4", 8, 16, "RDNA 3", 12, 9, 30, 25 },
    { AMD_Z2_EXTREME, "AMD Ryzen Z2 Extreme", "Zen 5 + Zen 5c", 8, 16,
      "RDNA 3.5", 16, 9, 35, 26 },
};

/* Case-insensitive substring search, bounded by the brand
   string's own NUL. No libc in the kernel, so no strstr. */
static int brand_contains(const char *brand, const char *needle)
{
    int i, j;
    if (!brand || !needle || !needle[0]) return 0;
    for (i = 0; brand[i]; i++) {
        for (j = 0; needle[j]; j++) {
            char a = brand[i + j];
            char b = needle[j];
            if (!a) break;
            if (a >= 'a' && a <= 'z') a = (char)(a - 'a' + 'A');
            if (b >= 'a' && b <= 'z') b = (char)(b - 'a' + 'A');
            if (a != b) break;
        }
        if (!needle[j]) return 1;
    }
    return 0;
}

amd_zseries_chip_t amd_zseries_classify(const char *brand,
                                        uint32_t family,
                                        uint32_t model)
{
    amd_zseries_chip_t chip = AMD_Z_NONE;
    (void)model; /* recorded by caller; not required, see header */
    if (!brand) return AMD_Z_NONE;

    /* Order matters: "Z1 Extreme" contains "Z1", and
       "AI Z2 Extreme" / "Z2 Extreme" contain "Z2". Check the
       longest names first. "Z2 Go" and "Z2 A" are different
       chips and deliberately do not match "Z2" alone below:
       the plain-Z2 test requires the brand to end the chip
       name there, which the checks after this enforce. */
    if (brand_contains(brand, "Z2 EXTREME"))
        chip = AMD_Z2_EXTREME;
    else if (brand_contains(brand, "Z1 EXTREME"))
        chip = AMD_Z1_EXTREME;
    else if (brand_contains(brand, "Z2 GO") ||
             brand_contains(brand, "Z2 A"))
        chip = AMD_Z_NONE; /* real chips, not in this profile set */
    else if (brand_contains(brand, "Z1"))
        chip = AMD_Z1;
    else if (brand_contains(brand, "Z2"))
        chip = AMD_Z2;

    if (chip == AMD_Z_NONE) return AMD_Z_NONE;
    /* Family corroboration: a Z brand on the wrong family is
       not trusted as a handheld. */
    if (family != amd_z_profiles[chip].expected_family)
        return AMD_Z_NONE;
    return chip;
}

const amd_zseries_profile_t *amd_zseries_profile(amd_zseries_chip_t chip)
{
    if (chip < AMD_Z_NONE || chip > AMD_Z2_EXTREME)
        return &amd_z_profiles[AMD_Z_NONE];
    return &amd_z_profiles[chip];
}

int amd_zseries_is_handheld(amd_zseries_chip_t chip)
{
    return chip != AMD_Z_NONE &&
           amd_zseries_profile(chip)->expected_family != 0;
}

int amd_zseries_gaming_auto_enter(amd_zseries_chip_t chip)
{
    return amd_zseries_is_handheld(chip);
}

int amd_zseries_gop_mode_score(uint32_t width, uint32_t height)
{
    uint32_t pixels;
    if (width == 0 || height == 0) return -1000000;
    /* Native handheld panels first. */
    if (width == 1920 && height == 1080) return 100000;
    if (width == 1920 && height == 1200) return 99900;
    if (width == 2560 && height == 1600) return 90000;
    if (width == 1280 && height == 800) return 80000;
    if (width == 1280 && height == 720) return 79000;
    pixels = width * height;
    /* Portrait / tiny modes are last resorts on a handheld. */
    if (height > width) return -500000 + (int)(pixels / 10000);
    if (width < 800 || height < 480) return -400000 + (int)(pixels / 10000);
    /* Other landscape modes: prefer 16:9 / 16:10 near 1080p.
       Score falls with distance from 1920x1080 in pixels. */
    {
        uint32_t target = 1920u * 1080u;
        uint32_t dist = pixels > target ? pixels - target
                                        : target - pixels;
        int score = 50000 - (int)(dist / 10000);
        /* Aspect bonus: 16:9 is w*9 == h*16, 16:10 is w*5 == h*8.
           Allow 1% slack with integer cross-multiplication. */
        uint32_t lhs = width * 9, rhs = height * 16;
        uint32_t adist = lhs > rhs ? lhs - rhs : rhs - lhs;
        if (adist * 100 <= rhs) score += 5000;
        lhs = width * 5; rhs = height * 8;
        adist = lhs > rhs ? lhs - rhs : rhs - lhs;
        if (adist * 100 <= rhs) score += 4000;
        return score;
    }
}

int amd_zseries_gop_best_mode(const uint32_t *widths,
                              const uint32_t *heights,
                              int count)
{
    int i, best = -1, best_score = 0;
    if (!widths || !heights || count <= 0) return -1;
    for (i = 0; i < count; i++) {
        int score = amd_zseries_gop_mode_score(widths[i], heights[i]);
        if (best < 0 || score > best_score) {
            best = i;
            best_score = score;
        }
    }
    return best;
}
