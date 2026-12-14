#ifndef HID_GAMEPAD_H
#define HID_GAMEPAD_H

#include <stdint.h>

/* USB HID gamepad report-descriptor parsing + report decode.
 *
 * Pure logic, no hardware access: xhci.c feeds it the report
 * descriptor it already fetches, and each interrupt-IN report.
 * The host test exercises it with synthetic descriptors.
 *
 * Why parse the descriptor instead of assuming a byte layout:
 * handheld controllers (ROG Ally / Legion Go class) and
 * generic USB gamepads do not share one fixed report format.
 * Field offsets come from the descriptor's own Usage / Report
 * Size / Report Count / Input items, so X, Y, hat switch and
 * buttons are found where the device says they are.
 *
 * Recognised: Generic Desktop page (0x01) usages Joystick
 * (0x04) / Game Pad (0x05) as the top-level collection, X
 * (0x30), Y (0x31), Hat Switch (0x39); Button page (0x09)
 * usages 1..16. Report IDs are honoured: when the descriptor
 * declares one, reports carry it as byte 0 and fields shift
 * by 8 bits. */

typedef struct {
    int is_gamepad;      /* top-level Joystick/Game Pad usage seen */
    int has_report_id;
    uint8_t report_id;
    /* Bit offsets into the report (including the report-ID
       byte when present), -1 when the field is absent. */
    int x_bit, y_bit, hat_bit;
    uint32_t x_size, y_size, hat_size;
    int32_t x_logical_min, x_logical_max;
    int32_t y_logical_min, y_logical_max;
    int button_bit[16];  /* bit offset per button 1..16, -1 absent */
    uint32_t button_count;
} hid_gamepad_layout_t;

typedef struct {
    int32_t x;           /* raw axis value, logical range as declared */
    int32_t y;
    int has_x, has_y;
    int hat;             /* 0..7 clockwise from up, -1 = centred/absent */
    uint32_t buttons;    /* bit n = button n+1 down */
} hid_gamepad_state_t;

/* Parse a HID report descriptor. Returns 1 when a gamepad /
   joystick top-level usage was found, else 0. Layout is
   always fully initialised. */
int hid_gamepad_parse(const uint8_t *desc, uint32_t len,
                      hid_gamepad_layout_t *out);

/* Decode one input report against a parsed layout.
   Returns 1 on success, 0 on a short report or a report ID
   that does not match the layout. */
int hid_gamepad_decode(const hid_gamepad_layout_t *layout,
                       const uint8_t *report, uint32_t len,
                       hid_gamepad_state_t *out);

/* Normalise an axis to -100..100 using its logical range.
   A degenerate range yields 0 (centred), never a divide by
   zero. */
int hid_gamepad_axis_percent(int32_t value, int32_t logical_min,
                             int32_t logical_max);

#endif
