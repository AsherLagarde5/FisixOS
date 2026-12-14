#ifndef TOUCHSCREEN_H
#define TOUCHSCREEN_H
#include <stdint.h>
#include "i2c_hid.h"
/* Touch layer, 2026-12-14.
 *
 * Two real touch paths feed this layer:
 *  1. HID-over-I2C digitizers on laptops (Intel Serial IO,
 *     generic driver in i2c_hid.c): touchscreen and touchpad
 *     are separate live devices, each polled by the kernel and
 *     dispatched through touchscreen_dispatch_i2c() below.
 *  2. USB HID digitizer/tablet via xHCI (xhci_hid_init, kind
 *     XHCI_HID_TOUCH / XHCI_HID_TABLET): absolute reports wired
 *     into the GUI in kernel_startup, recorded here through
 *     touchscreen_update_absolute().
 * PS/2 is not a touch path.
 *
 * This layer owns the parts that must not be improvised at each
 * call site: scaling a contact's logical coordinates onto the
 * framebuffer (64-bit intermediate math, so a 3840x2160 Spectre
 * panel or a large logical maximum cannot overflow 32-bit
 * scaling), primary-contact selection that sticks to one
 * contact ID while it is down (extra fingers are tracked and
 * counted, they never yank the cursor), and clean down/up
 * edges into gui_touch_set() -- the up edge is emitted once,
 * at the last down position, never at the (0,0) many panels
 * report on release.
 */
void touchscreen_init(void);
int touchscreen_is_hid_over_i2c_expected(void);
void touchscreen_update_absolute(int x, int y, int down);
int touchscreen_last_x(void);
int touchscreen_last_y(void);
int touchscreen_is_down(void);
int touchscreen_contact_count(void);

/* Scale one axis: value in [logical_min, logical_max] onto
 * [0, out_size-1], clamped. 64-bit intermediates throughout. */
int touchscreen_scale_axis(int32_t value, int32_t logical_min,
                           int32_t logical_max, uint32_t out_size);

/* Per-device primary-contact state. One instance per I2C
 * device so touchpad and touchscreen never share edge state. */
typedef struct {
    int down;
    int has_primary;
    int primary_id;
    int last_x;
    int last_y;
} touchscreen_state_t;

void touchscreen_state_init(touchscreen_state_t *st);
/* Apply one decoded absolute report. Returns 1 when the GUI
 * should be updated, with the framebuffer position and down
 * state in *out_x / *out_y / *out_down. Touchpad/tablet hover
 * (in-range, tip up) moves the cursor without a click;
 * touchscreen hover is ignored and only the single up edge is
 * emitted. */
int touchscreen_state_apply(touchscreen_state_t *st,
                            const i2c_hid_report_t *rep,
                            uint32_t fb_width, uint32_t fb_height,
                            int *out_x, int *out_y, int *out_down);

/* Kernel path: apply + gui_touch_set() for one I2C device.
 * Returns 1 when an update was dispatched. */
int touchscreen_dispatch_i2c(int device_index,
                             const i2c_hid_report_t *rep,
                             uint32_t fb_width, uint32_t fb_height);
#endif
