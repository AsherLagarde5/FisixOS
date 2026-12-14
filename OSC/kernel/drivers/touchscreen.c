#include "touchscreen.h"
#include "gui.h"

/* Touch layer: see touchscreen.h. The I2C HID driver exists and
 * is wired in (i2c_hid.c, multi-device); what is not yet proven
 * is any specific laptop panel on bare metal, and this file
 * does not claim otherwise. */

static int g_touch_expected = 1;
static int g_touch_x = 0, g_touch_y = 0, g_touch_down = 0;
static int g_touch_contacts = 0;
static touchscreen_state_t g_i2c_state[I2C_HID_MAX_DEVICES];

void touchscreen_init(void)
{
    int i;
    g_touch_expected = 1;
    g_touch_x = 0; g_touch_y = 0; g_touch_down = 0;
    g_touch_contacts = 0;
    for (i = 0; i < I2C_HID_MAX_DEVICES; i++)
        touchscreen_state_init(&g_i2c_state[i]);
}

int touchscreen_is_hid_over_i2c_expected(void)
{
    return g_touch_expected;
}

void touchscreen_update_absolute(int x, int y, int down)
{
    /* Touch coordinates are screen positions: never negative, and
       down is a boolean. Clamp a bad report instead of letting a
       negative coordinate reach GUI hit-testing. */
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    g_touch_x = x; g_touch_y = y; g_touch_down = down ? 1 : 0;
}

int touchscreen_last_x(void) { return g_touch_x; }
int touchscreen_last_y(void) { return g_touch_y; }
int touchscreen_is_down(void) { return g_touch_down; }
int touchscreen_contact_count(void) { return g_touch_contacts; }

int touchscreen_scale_axis(int32_t value, int32_t logical_min,
                           int32_t logical_max, uint32_t out_size)
{
    int64_t span, pos;
    if (out_size == 0) return 0;
    if (logical_max <= logical_min) return 0;
    if (value < logical_min) value = logical_min;
    if (value > logical_max) value = logical_max;
    span = (int64_t)logical_max - (int64_t)logical_min;
    pos = (int64_t)value - (int64_t)logical_min;
    /* pos * (out_size - 1) overflows 32 bits for large logical
       ranges (a 4K panel, or a digitizer reporting up to
       0x7FFFFFFF); the 64-bit intermediate is the point. */
    return (int)((pos * (int64_t)(out_size - 1)) / span);
}

void touchscreen_state_init(touchscreen_state_t *st)
{
    if (!st) return;
    st->down = 0;
    st->has_primary = 0;
    st->primary_id = 0;
    st->last_x = 0;
    st->last_y = 0;
}

int touchscreen_state_apply(touchscreen_state_t *st,
                            const i2c_hid_report_t *rep,
                            uint32_t fb_width, uint32_t fb_height,
                            int *out_x, int *out_y, int *out_down)
{
    int i, pick = -1, pick_down = 0;
    if (!st || !rep || !out_x || !out_y || !out_down) return 0;
    if (fb_width == 0 || fb_height == 0) return 0;

    /* Stick to the current primary contact while it stays down:
       a second finger landing must not yank the cursor. Only
       when the primary lifts do we fall to the next down
       contact. */
    if (st->has_primary) {
        for (i = 0; i < rep->num_contacts; i++) {
            const i2c_hid_contact_t *c = &rep->contacts[i];
            if (c->valid && c->tip && c->id == st->primary_id) {
                pick = i; pick_down = 1; break;
            }
        }
    }
    if (pick < 0) {
        for (i = 0; i < rep->num_contacts; i++) {
            const i2c_hid_contact_t *c = &rep->contacts[i];
            if (c->valid && c->tip) { pick = i; pick_down = 1; break; }
        }
    }
    if (pick < 0 && rep->kind != I2C_HID_KIND_TOUCHSCREEN) {
        /* Touchpad / pen hover: in-range with the tip up moves
           the cursor without a click. A touchscreen gets no
           hover treatment: its up coordinates are often stale
           or (0,0). */
        for (i = 0; i < rep->num_contacts; i++) {
            const i2c_hid_contact_t *c = &rep->contacts[i];
            if (c->valid && c->in_range) { pick = i; pick_down = 0; break; }
        }
    }

    if (pick >= 0) {
        const i2c_hid_contact_t *c = &rep->contacts[pick];
        int sx = touchscreen_scale_axis(c->x, rep->logical_min_x,
                                        (int32_t)rep->logical_max_x,
                                        fb_width);
        int sy = touchscreen_scale_axis(c->y, rep->logical_min_y,
                                        (int32_t)rep->logical_max_y,
                                        fb_height);
        st->has_primary = pick_down;
        st->primary_id = c->id;
        st->last_x = sx; st->last_y = sy;
        st->down = pick_down;
        *out_x = sx; *out_y = sy; *out_down = pick_down;
        return 1;
    }

    /* Nothing down (and no hover we honour): emit exactly one
       up edge, at the last down position. Repeated all-up
       reports emit nothing, so the cursor never snaps to the
       release coordinates a panel reports. */
    if (st->down) {
        st->down = 0;
        st->has_primary = 0;
        *out_x = st->last_x; *out_y = st->last_y; *out_down = 0;
        return 1;
    }
    st->has_primary = 0;
    return 0;
}

int touchscreen_dispatch_i2c(int device_index,
                             const i2c_hid_report_t *rep,
                             uint32_t fb_width, uint32_t fb_height)
{
    int sx, sy, down, i, contacts = 0;
    if (!rep) return 0;
    if (device_index < 0 || device_index >= I2C_HID_MAX_DEVICES)
        device_index = 0;
    for (i = 0; i < rep->num_contacts; i++)
        if (rep->contacts[i].valid && rep->contacts[i].tip) contacts++;
    g_touch_contacts = contacts;
    if (!touchscreen_state_apply(&g_i2c_state[device_index], rep,
                                 fb_width, fb_height, &sx, &sy, &down))
        return 0;
    touchscreen_update_absolute(sx, sy, down);
    gui_touch_set(sx, sy, down);
    return 1;
}
