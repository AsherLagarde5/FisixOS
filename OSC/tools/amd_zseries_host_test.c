/* Host test: AMD Z-series classification, iGPU naming, GOP
 * mode preference, Gaming-mode navigation/auto-enter, and
 * USB HID gamepad descriptor parsing/decoding.
 *
 * Build:
 *   gcc -std=c99 -Wall -Wextra -I kernel/drivers \
 *     tools/amd_zseries_host_test.c \
 *     kernel/drivers/amd_zseries.c kernel/drivers/amd_gpu.c \
 *     kernel/drivers/gaming_mode.c kernel/drivers/hid_gamepad.c \
 *     -o /tmp/amd_zseries_host_test
 * amd_gpu.c also references pci_scan_all/pci_read_bar64, so
 * this file stubs those two symbols; only the pure
 * amd_gpu_classify_id() is exercised.
 *
 * Synthetic inputs only: no Ally/Legion Go hardware exists in
 * this environment, so a pass proves logic, not bare metal. */
#include <stdio.h>
#include <string.h>
#include "amd_zseries.h"
#include "amd_gpu.h"
#include "gaming_mode.h"
#include "hid_gamepad.h"
#include "pci.h"

/* Stubs for the two pci symbols amd_gpu.c links against. */
int pci_scan_all(pci_device_t *out, int max, int *count)
{
    (void)out; (void)max;
    if (count) *count = 0;
    return 0;
}
uint64_t pci_read_bar64(pci_device_t *dev, int bar)
{
    (void)dev; (void)bar;
    return 0;
}

static int failures = 0;
static int checks = 0;
#define CHECK(cond) do { \
    checks++; \
    if (!(cond)) { \
        failures++; \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

static void test_classify(void)
{
    /* All four chips, brand + family. Z1 Extreme model 116
       is the verified public CPUID value; other models are
       passed as 0 because classification must not require
       an unverified model number. */
    CHECK(amd_zseries_classify("AMD Ryzen Z1", 25, 0) == AMD_Z1);
    CHECK(amd_zseries_classify("AMD Ryzen Z1 Extreme", 25, 116)
          == AMD_Z1_EXTREME);
    CHECK(amd_zseries_classify("AMD Ryzen Z2", 25, 0) == AMD_Z2);
    CHECK(amd_zseries_classify("AMD Ryzen Z2 Extreme", 26, 0x24)
          == AMD_Z2_EXTREME);
    CHECK(amd_zseries_classify("AMD Ryzen AI Z2 Extreme", 26, 0)
          == AMD_Z2_EXTREME);
    /* Wrong family: brand alone is not trusted. */
    CHECK(amd_zseries_classify("AMD Ryzen Z1 Extreme", 26, 116)
          == AMD_Z_NONE);
    CHECK(amd_zseries_classify("AMD Ryzen Z2 Extreme", 25, 0)
          == AMD_Z_NONE);
    /* Different chips / non-Z parts do not classify. */
    CHECK(amd_zseries_classify("AMD Ryzen Z2 Go", 23, 0) == AMD_Z_NONE);
    CHECK(amd_zseries_classify("AMD Ryzen 7 7840U", 25, 116)
          == AMD_Z_NONE);
    CHECK(amd_zseries_classify("Intel(R) Core(TM) i5-1145G7", 6, 140)
          == AMD_Z_NONE);
    CHECK(amd_zseries_classify(0, 25, 0) == AMD_Z_NONE);
    CHECK(amd_zseries_classify("", 25, 0) == AMD_Z_NONE);

    /* Profiles. */
    CHECK(amd_zseries_profile(AMD_Z1)->cores == 6);
    CHECK(amd_zseries_profile(AMD_Z1)->gpu_cus == 4);
    CHECK(amd_zseries_profile(AMD_Z1_EXTREME)->cores == 8);
    CHECK(amd_zseries_profile(AMD_Z1_EXTREME)->gpu_cus == 12);
    CHECK(amd_zseries_profile(AMD_Z2)->gpu_cus == 12);
    CHECK(amd_zseries_profile(AMD_Z2_EXTREME)->gpu_cus == 16);
    CHECK(strcmp(amd_zseries_profile(AMD_Z2_EXTREME)->rdna,
                 "RDNA 3.5") == 0);
    CHECK(amd_zseries_profile(AMD_Z_NONE)->expected_family == 0);

    /* Gaming auto-enter: Z only. */
    CHECK(gaming_should_auto_enter(AMD_Z1) == 1);
    CHECK(gaming_should_auto_enter(AMD_Z2_EXTREME) == 1);
    CHECK(gaming_should_auto_enter(AMD_Z_NONE) == 0);
}

static void test_gpu_ids(void)
{
    const char *name = 0, *rdna = 0;
    CHECK(amd_gpu_classify_id(0x15BF, &name, &rdna) == 1);
    CHECK(strcmp(rdna, "RDNA 3") == 0);
    CHECK(amd_gpu_classify_id(0x150E, &name, &rdna) == 1);
    CHECK(strcmp(rdna, "RDNA 3.5") == 0);
    CHECK(amd_gpu_classify_id(0x1234, &name, &rdna) == 0);
    CHECK(amd_gpu_classify_id(0x15BF, 0, 0) == 1);
}

static void test_gop(void)
{
    uint32_t w[] = { 1280, 1920, 800, 1920, 1024 };
    uint32_t h[] = { 720, 1200, 1280, 1080, 768 };
    /* 1920x1080 beats 1920x1200 beats the rest; portrait last. */
    CHECK(amd_zseries_gop_best_mode(w, h, 5) == 3);
    CHECK(amd_zseries_gop_mode_score(1920, 1080) >
          amd_zseries_gop_mode_score(1920, 1200));
    CHECK(amd_zseries_gop_mode_score(1920, 1200) >
          amd_zseries_gop_mode_score(1280, 720));
    CHECK(amd_zseries_gop_mode_score(800, 1280) <
          amd_zseries_gop_mode_score(1024, 768));
    CHECK(amd_zseries_gop_best_mode(w, h, 0) == -1);
    CHECK(amd_zseries_gop_best_mode(0, h, 5) == -1);
}

static void test_gaming(void)
{
    gaming_state_t st;
    gaming_enter(&st, AMD_Z1_EXTREME);
    CHECK(st.active == 1 && st.selected == 0);
    /* D-pad right (hat 2), then down (hat 4). */
    CHECK(gaming_gamepad(&st, 0, 2, 0, 0) == GAMING_ACTION_NONE);
    CHECK(st.selected == 1);
    /* Holding the same hat direction does not repeat. */
    gaming_gamepad(&st, 0, 2, 0, 0);
    CHECK(st.selected == 1);
    gaming_gamepad(&st, 0, -1, 0, 0);
    gaming_gamepad(&st, 0, 4, 0, 0);
    CHECK(st.selected == 1 + GAMING_COLUMNS);
    /* Edge clamp: left past column 0 stays. */
    gaming_move(&st, -5, 0);
    CHECK(st.selected == GAMING_COLUMNS);
    /* A launches the selected tile. */
    CHECK(gaming_gamepad(&st, 0x1, -1, 0, 0) == GAMING_ACTION_LAUNCH);
    /* Holding A does not relaunch. */
    CHECK(gaming_gamepad(&st, 0x1, -1, 0, 0) == GAMING_ACTION_NONE);
    gaming_gamepad(&st, 0, -1, 0, 0);
    /* B exits. */
    CHECK(gaming_gamepad(&st, 0x2, -1, 0, 0) == GAMING_ACTION_EXIT);
    /* Stick: past threshold moves once, recentre re-arms. */
    gaming_enter(&st, AMD_Z_NONE); /* manual entry */
    gaming_gamepad(&st, 0, -1, 90, 0);
    CHECK(st.selected == 1);
    gaming_gamepad(&st, 0, -1, 90, 0);
    CHECK(st.selected == 1);
    gaming_gamepad(&st, 0, -1, 0, 0);
    gaming_gamepad(&st, 0, -1, 90, 0);
    CHECK(st.selected == 2);
    /* Keyboard fallback + Desktop tile exits. */
    CHECK(gaming_key(&st, GAMING_KEY_ESC) == GAMING_ACTION_EXIT);
    CHECK(gaming_activate_tile(&st, GAMING_TILE_COUNT - 1)
          == GAMING_ACTION_EXIT);
    CHECK(gaming_activate_tile(&st, 99) == GAMING_ACTION_NONE);
    gaming_exit(&st);
    CHECK(gaming_gamepad(&st, 0x1, -1, 0, 0) == GAMING_ACTION_NONE);
}

/* Synthetic gamepad descriptor: report ID 1, X/Y 8-bit
   (0..255), hat 4-bit + 4-bit padding, 8 buttons. */
static const uint8_t pad_desc[] = {
    0x05, 0x01,        /* Usage Page (Generic Desktop) */
    0x09, 0x05,        /* Usage (Game Pad) */
    0xA1, 0x01,        /* Collection (Application) */
    0x85, 0x01,        /*   Report ID (1) */
    0x09, 0x30,        /*   Usage (X) */
    0x09, 0x31,        /*   Usage (Y) */
    0x15, 0x00,        /*   Logical Minimum (0) */
    0x26, 0xFF, 0x00,  /*   Logical Maximum (255) */
    0x75, 0x08,        /*   Report Size (8) */
    0x95, 0x02,        /*   Report Count (2) */
    0x81, 0x02,        /*   Input (Data,Var,Abs) */
    0x09, 0x39,        /*   Usage (Hat Switch) */
    0x15, 0x00,        /*   Logical Minimum (0) */
    0x25, 0x07,        /*   Logical Maximum (7) */
    0x75, 0x04,        /*   Report Size (4) */
    0x95, 0x01,        /*   Report Count (1) */
    0x81, 0x02,        /*   Input (Data,Var,Abs) */
    0x75, 0x04,        /*   Report Size (4) padding */
    0x95, 0x01,
    0x81, 0x03,        /*   Input (Const,Var,Abs) */
    0x05, 0x09,        /*   Usage Page (Button) */
    0x19, 0x01,        /*   Usage Minimum (1) */
    0x29, 0x08,        /*   Usage Maximum (8) */
    0x15, 0x00,
    0x25, 0x01,
    0x75, 0x01,
    0x95, 0x08,
    0x81, 0x02,        /*   Input (Data,Var,Abs) */
    0xC0               /* End Collection */
};

static void test_gamepad(void)
{
    hid_gamepad_layout_t layout;
    hid_gamepad_state_t state;
    /* ID=1, X=255, Y=0, hat=2 (right), buttons A+B (bits 0,1) */
    uint8_t report[] = { 0x01, 0xFF, 0x00, 0x02, 0x03 };
    uint8_t centred[] = { 0x01, 0x80, 0x80, 0x08, 0x00 };
    uint8_t wrong_id[] = { 0x02, 0xFF, 0x00, 0x02, 0x03 };

    CHECK(hid_gamepad_parse(pad_desc, sizeof(pad_desc), &layout) == 1);
    CHECK(layout.is_gamepad == 1);
    CHECK(layout.has_report_id == 1 && layout.report_id == 1);
    CHECK(layout.button_count == 8);
    CHECK(hid_gamepad_decode(&layout, report, sizeof(report),
                             &state) == 1);
    CHECK(state.has_x && state.x == 255);
    CHECK(state.has_y && state.y == 0);
    CHECK(state.hat == 2);
    CHECK(state.buttons == 0x03);
    CHECK(hid_gamepad_axis_percent(state.x, layout.x_logical_min,
                                   layout.x_logical_max) > 90);
    CHECK(hid_gamepad_decode(&layout, centred, sizeof(centred),
                             &state) == 1);
    CHECK(state.hat == -1);
    CHECK(state.buttons == 0);
    CHECK(hid_gamepad_decode(&layout, wrong_id, sizeof(wrong_id),
                             &state) == 0);
    CHECK(hid_gamepad_decode(&layout, report, 2, &state) == 1);
    CHECK(hid_gamepad_axis_percent(0, 0, 0) == 0);

    /* A mouse descriptor is not a gamepad. */
    {
        static const uint8_t mouse_desc[] = {
            0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0xC0
        };
        CHECK(hid_gamepad_parse(mouse_desc, sizeof(mouse_desc),
                                &layout) == 0);
    }
}

int main(void)
{
    test_classify();
    test_gpu_ids();
    test_gop();
    test_gaming();
    test_gamepad();
    printf("amd_zseries_host_test: %d checks, %d failures\n",
           checks, failures);
    return failures ? 1 : 0;
}
