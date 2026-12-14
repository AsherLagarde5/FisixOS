/* i2c_hid_touch_host_test.c - host test for the generic
 * HID-over-I2C touchscreen/touchpad driver
 * (kernel/drivers/i2c_hid.c) and the touch layer
 * (kernel/drivers/touchscreen.c).
 *
 * Builds synthetic HID report descriptors (ELAN-style
 * multitouch touchscreen with a pen collection alongside, a
 * touchpad with a mouse-fallback collection, a relative mouse,
 * and a no-finger-collection panel with 32-bit coordinates)
 * and synthetic input reports, and runs the real parser,
 * decoder, primary-contact selection, framebuffer scaling and
 * down/up edge logic over them. gui_touch_set is stubbed here
 * and records every dispatch.
 *
 * Build from OSC/:
 *   gcc -O1 -g -Wall -Wextra -DFISIX_HOST_TEST -Ikernel/drivers \
 *       tools/i2c_hid_touch_host_test.c \
 *       kernel/drivers/i2c_hid.c kernel/drivers/touchscreen.c \
 *       -o /tmp/i2c_hid_touch_host_test
 * Run: /tmp/i2c_hid_touch_host_test   (exit 0 = all checks pass)
 *
 * What it proves: HID descriptor field offsets (vendor/product
 * at 20/22, command register at 16), SET_POWER/RESET command
 * encoding, collection/Report-ID selection, multitouch contact
 * parsing (tip, in-range, confidence, contact ID, X/Y, contact
 * count), primary-contact stickiness, clean single up edge at
 * the last position, touchpad hover, relative mouse decoding,
 * and 64-bit scaling onto a 3840x2160 framebuffer including a
 * 0x7FFFFFFF logical maximum.
 * What it does NOT prove: any real panel. The DesignWare
 * transfer, probe scan and SET_POWER/RESET sequence need a
 * bare-metal boot (Latitude 5410/5420/5430/5440, Spectre x360)
 * with the boot-log lines the kernel prints per device.
 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "i2c_hid.h"
#include "touchscreen.h"

static int failures, checks;
#define CHECK(cond, ...) do { \
    checks++; \
    if (cond) { printf("PASS: "); printf(__VA_ARGS__); printf("\n"); } \
    else { failures++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

/* gui_touch_set stub: records dispatches from the touch layer. */
static int gui_calls, gui_x, gui_y, gui_down;
void gui_touch_set(int x, int y, int down)
{
    gui_calls++; gui_x = x; gui_y = y; gui_down = down;
}

/* ---- HID report-descriptor builder --------------------------- */
static uint8_t desc[1024];
static int desc_len;
static void item(int type, int tag, uint32_t val, int size)
{
    int i;
    desc[desc_len++] = (uint8_t)((tag << 4) | (type << 2) |
                                 (size == 4 ? 3 : size));
    for (i = 0; i < size; i++) desc[desc_len++] = (uint8_t)(val >> (8 * i));
}
static void usage_page(uint32_t p) { item(1, 0, p, p > 0xFF ? 2 : 1); }
static void usage(uint32_t u) { item(2, 0, u, u > 0xFF ? 2 : 1); }
static void usage_min(uint32_t u) { item(2, 1, u, 1); }
static void usage_max(uint32_t u) { item(2, 2, u, 1); }
static void logical_min(int32_t v, int size)
{ item(1, 1, (uint32_t)v, size); }
static void logical_max(int32_t v, int size)
{ item(1, 2, (uint32_t)v, size); }
static void report_size(uint32_t s) { item(1, 7, s, 1); }
static void report_count(uint32_t c) { item(1, 9, c, 1); }
static void report_id(uint32_t id) { item(1, 8, id, 1); }
static void input_item(uint32_t flags) { item(0, 8, flags, 1); }
static void collection(uint32_t type) { item(0, 10, type, 1); }
static void end_collection(void) { item(0, 12, 0, 0); }
#define IN_ABS 0x02  /* Data, Variable, Absolute */
#define IN_CONST 0x03 /* Constant, Variable, Absolute (padding) */
#define IN_REL 0x06  /* Data, Variable, Relative */

/* One finger: tip/in-range[/confidence] + padding, contact ID,
 * X (16-bit), Y (16-bit) = 6 bytes. */
static void finger(int with_confidence, int32_t lmax_x, int32_t lmax_y)
{
    usage_page(0x0D); usage(0x22); collection(2); /* Finger */
    usage_page(0x0D);
    usage(0x42); usage(0x32); /* Tip Switch, In Range */
    if (with_confidence) usage(0x47); /* Confidence */
    logical_min(0, 1); logical_max(1, 1);
    report_size(1); report_count(with_confidence ? 3 : 2);
    input_item(IN_ABS);
    report_size(with_confidence ? 5 : 6); report_count(1);
    input_item(IN_CONST);
    usage(0x51); /* Contact Identifier */
    logical_min(0, 1); logical_max(10, 1);
    report_size(8); report_count(1); input_item(IN_ABS);
    usage_page(0x01); usage(0x30); /* X */
    logical_min(0, 1); logical_max(lmax_x, 2);
    report_size(16); report_count(1); input_item(IN_ABS);
    usage(0x31); /* Y */
    logical_min(0, 1); logical_max(lmax_y, 2);
    report_size(16); report_count(1); input_item(IN_ABS);
    end_collection();
}

static void set_contact(uint8_t *rep, int base, int tip, int in_range,
                        int confidence, int id, int x, int y)
{
    rep[base] = (uint8_t)((tip ? 1 : 0) | (in_range ? 2 : 0) |
                          (confidence ? 4 : 0));
    rep[base + 1] = (uint8_t)id;
    rep[base + 2] = (uint8_t)x; rep[base + 3] = (uint8_t)(x >> 8);
    rep[base + 4] = (uint8_t)y; rep[base + 5] = (uint8_t)(y >> 8);
}

int main(void)
{
    i2c_hid_layout_t layout;
    i2c_hid_report_t rep;
    touchscreen_state_t st;
    int sx, sy, down, i;

    /* ---- HID descriptor + command encoding ---- */
    {
        uint8_t hid[30];
        i2c_hid_descriptor_t d;
        uint8_t cmd[4];
        memset(hid, 0, sizeof(hid));
        hid[0] = 30;                    /* wHIDDescLength */
        hid[2] = 0x00; hid[3] = 0x01;   /* bcdVersion 0x0100 */
        hid[4] = 0x40; hid[5] = 0x01;   /* report desc len 0x140 */
        hid[6] = 0x02;                  /* report desc register */
        hid[8] = 0x03;                  /* input register */
        hid[10] = 64;                   /* max input length */
        hid[16] = 0x05;                 /* command register */
        hid[18] = 0x06;                 /* data register */
        hid[20] = 0xF3; hid[21] = 0x04; /* vendor 0x04F3 (ELAN) */
        hid[22] = 0x2A; hid[23] = 0x2C; /* product 0x2C2A */
        hid[24] = 0x01;                 /* version */
        CHECK(i2c_hid_parse_hid_descriptor(hid, 30, &d),
              "HID descriptor parses");
        CHECK(d.vendor_id == 0x04F3 && d.product_id == 0x2C2A &&
              d.command_reg == 0x0005 && d.input_reg == 0x0003 &&
              d.max_input_len == 64 && d.report_desc_len == 0x140,
              "HID descriptor offsets: vendor/product/command/input");
        CHECK(!i2c_hid_parse_hid_descriptor(hid, 29, &d),
              "short HID descriptor rejected");
        hid[0] = 0;
        CHECK(!i2c_hid_parse_hid_descriptor(hid, 30, &d),
              "zero-length HID descriptor rejected");
        i2c_hid_encode_command(cmd, 0x0005, 0x08, 0x00);
        CHECK(cmd[0] == 0x05 && cmd[1] == 0 && cmd[2] == 0 &&
              cmd[3] == 0x08, "SET_POWER ON encoding");
        i2c_hid_encode_command(cmd, 0x0005, 0x01, 0x00);
        CHECK(cmd[2] == 0 && cmd[3] == 0x01, "RESET encoding");
        i2c_hid_encode_command(cmd, 0x1234, 0x08, 0x01);
        CHECK(cmd[0] == 0x34 && cmd[1] == 0x12 && cmd[2] == 0x01,
              "SET_POWER SLEEP encoding, 16-bit register");
    }

    /* ---- ELAN-style multitouch touchscreen + pen collection -- */
    desc_len = 0;
    usage_page(0x0D); usage(0x04); collection(1); /* Touch Screen */
    report_id(6);
    for (i = 0; i < 5; i++) finger(1, 3840, 2160);
    usage_page(0x0D); usage(0x54); /* Contact Count */
    logical_min(0, 1); logical_max(5, 1);
    report_size(8); report_count(1); input_item(IN_ABS);
    usage(0x56); /* Scan Time */
    logical_min(0, 1); logical_max(65535, 4);
    report_size(16); report_count(1); input_item(IN_ABS);
    end_collection();
    usage_page(0x0D); usage(0x02); collection(1); /* Pen */
    report_id(7);
    usage_page(0x0D); usage(0x42);
    logical_min(0, 1); logical_max(1, 1);
    report_size(1); report_count(1); input_item(IN_ABS);
    report_size(7); report_count(1); input_item(IN_CONST);
    usage_page(0x01); usage(0x30); usage(0x31);
    logical_min(0, 1); logical_max(10000, 2);
    report_size(16); report_count(2); input_item(IN_ABS);
    end_collection();

    CHECK(i2c_hid_parse_report_descriptor(desc, desc_len, &layout),
          "ELAN-style descriptor parses");
    CHECK(layout.kind == I2C_HID_KIND_TOUCHSCREEN,
          "touchscreen collection wins over pen");
    CHECK(layout.has_report_id && layout.report_id == 6,
          "touch Report ID 6 selected, not pen 7");
    CHECK(layout.num_contacts == 5, "5 contact slots");
    CHECK(layout.contact_count_off == 240 &&
          layout.contact_count_size == 8, "contact count at bit 240");
    CHECK(layout.input_bits == 264, "input report is 264 bits");
    CHECK(layout.contacts[0].logical_max_x == 3840 &&
          layout.contacts[0].logical_max_y == 2160,
          "4K-panel logical maxima kept per axis");

    {
        uint8_t r[34];
        memset(r, 0, sizeof(r));
        r[0] = 6;
        set_contact(r, 1, 1, 1, 1, 7, 1920, 1080);
        set_contact(r, 7, 1, 1, 1, 9, 3840, 2160);
        r[31] = 2; /* contact count */
        CHECK(i2c_hid_decode_report(&layout, r, sizeof(r), &rep),
              "multitouch report decodes");
        CHECK(rep.contact_count == 2 && rep.primary_index == 0 &&
              rep.contacts[0].id == 7 && rep.contacts[1].id == 9 &&
              rep.abs_x == 1920 && rep.abs_y == 1080 && rep.down == 1,
              "primary contact is first tip-down, extras tracked");
        r[0] = 7;
        CHECK(!i2c_hid_decode_report(&layout, r, sizeof(r), &rep),
              "pen Report ID rejected by touch layout");
        r[0] = 6;
        CHECK(!i2c_hid_decode_report(&layout, r, 10, &rep),
              "truncated report rejected");

        /* Primary stickiness + edges on a 3840x2160 framebuffer. */
        touchscreen_state_init(&st);
        memset(r, 0, sizeof(r)); r[0] = 6;
        set_contact(r, 7, 1, 1, 1, 9, 3840, 2160); /* only id 9 */
        r[31] = 1;
        i2c_hid_decode_report(&layout, r, sizeof(r), &rep);
        CHECK(touchscreen_state_apply(&st, &rep, 3840, 2160,
                                      &sx, &sy, &down) &&
              sx == 3839 && sy == 2159 && down == 1,
              "max logical maps to last 4K pixel (%d,%d)", sx, sy);
        set_contact(r, 1, 1, 1, 1, 7, 0, 0);       /* id 7 lands */
        set_contact(r, 7, 1, 1, 1, 9, 1920, 1080); /* id 9 moves */
        r[31] = 2;
        i2c_hid_decode_report(&layout, r, sizeof(r), &rep);
        CHECK(touchscreen_state_apply(&st, &rep, 3840, 2160,
                                      &sx, &sy, &down) &&
              sx == 1919 && sy == 1079 && down == 1,
              "second finger does not yank cursor from id 9");
        set_contact(r, 1, 1, 1, 1, 7, 960, 540);
        set_contact(r, 7, 0, 0, 1, 9, 0, 0);       /* id 9 lifts */
        r[31] = 1;
        i2c_hid_decode_report(&layout, r, sizeof(r), &rep);
        CHECK(touchscreen_state_apply(&st, &rep, 3840, 2160,
                                      &sx, &sy, &down) &&
              sx == 959 && sy == 539 && down == 1,
              "primary falls to remaining finger id 7");
        memset(r, 0, sizeof(r)); r[0] = 6;         /* all up, 0,0 */
        i2c_hid_decode_report(&layout, r, sizeof(r), &rep);
        CHECK(touchscreen_state_apply(&st, &rep, 3840, 2160,
                                      &sx, &sy, &down) &&
              sx == 959 && sy == 539 && down == 0,
              "single up edge at last position, not release 0,0");
        CHECK(!touchscreen_state_apply(&st, &rep, 3840, 2160,
                                       &sx, &sy, &down),
              "repeated all-up report emits nothing");

        /* Confidence-rejected (palm) contact never presses. */
        touchscreen_state_init(&st);
        memset(r, 0, sizeof(r)); r[0] = 6;
        set_contact(r, 1, 1, 1, 0, 3, 100, 100);
        r[31] = 1;
        i2c_hid_decode_report(&layout, r, sizeof(r), &rep);
        CHECK(rep.contacts[0].valid == 0 && rep.contacts[0].tip == 0,
              "confidence-clear contact rejected");
        CHECK(!touchscreen_state_apply(&st, &rep, 3840, 2160,
                                       &sx, &sy, &down),
              "rejected contact emits no press");

        /* Dispatch path into gui_touch_set. */
        touchscreen_init();
        gui_calls = 0;
        memset(r, 0, sizeof(r)); r[0] = 6;
        set_contact(r, 1, 1, 1, 1, 1, 1920, 1080);
        r[31] = 1;
        i2c_hid_decode_report(&layout, r, sizeof(r), &rep);
        CHECK(touchscreen_dispatch_i2c(0, &rep, 1920, 1080) &&
              gui_calls == 1 && gui_down == 1 &&
              gui_x == 959 && gui_y == 539,
              "dispatch scales to 1920x1080 and presses");
        memset(r, 0, sizeof(r)); r[0] = 6;
        i2c_hid_decode_report(&layout, r, sizeof(r), &rep);
        CHECK(touchscreen_dispatch_i2c(0, &rep, 1920, 1080) &&
              gui_calls == 2 && gui_down == 0 && gui_x == 959,
              "dispatch emits one up edge");
        CHECK(!touchscreen_dispatch_i2c(0, &rep, 1920, 1080) &&
              gui_calls == 2, "dispatch stays quiet while up");
        CHECK(touchscreen_contact_count() == 0,
              "contact count tracked through dispatch");
    }

    /* ---- Touchpad with mouse-fallback collection ------------- */
    desc_len = 0;
    usage_page(0x01); usage(0x02); collection(1); /* Mouse */
    report_id(1);
    usage_page(0x09); usage_min(1); usage_max(3);
    logical_min(0, 1); logical_max(1, 1);
    report_size(1); report_count(3); input_item(IN_ABS);
    report_size(5); report_count(1); input_item(IN_CONST);
    usage_page(0x01); usage(0x30); usage(0x31);
    logical_min(-127, 1); logical_max(127, 1);
    report_size(8); report_count(2); input_item(IN_REL);
    end_collection();
    usage_page(0x0D); usage(0x05); collection(1); /* Touch Pad */
    report_id(2);
    usage_page(0x09); usage_min(1); usage_max(3);
    logical_min(0, 1); logical_max(1, 1);
    report_size(1); report_count(3); input_item(IN_ABS);
    report_size(5); report_count(1); input_item(IN_CONST);
    finger(0, 3000, 2000);
    finger(0, 3000, 2000);
    usage_page(0x0D); usage(0x54);
    logical_min(0, 1); logical_max(2, 1);
    report_size(8); report_count(1); input_item(IN_ABS);
    end_collection();

    CHECK(i2c_hid_parse_report_descriptor(desc, desc_len, &layout),
          "touchpad descriptor parses");
    CHECK(layout.kind == I2C_HID_KIND_TOUCHPAD &&
          layout.report_id == 2 && layout.num_contacts == 2 &&
          layout.btn_off == 0 && layout.btn_size == 3,
          "touchpad collection wins over mouse fallback");
    {
        uint8_t r[15];
        memset(r, 0, sizeof(r));
        r[0] = 2; r[1] = 1; /* button 1 */
        set_contact(r, 2, 1, 1, 0, 0, 1500, 1000);
        r[14] = 1;
        CHECK(i2c_hid_decode_report(&layout, r, sizeof(r), &rep) &&
              rep.buttons == 1 && rep.down == 1 &&
              rep.abs_x == 1500 && rep.abs_y == 1000,
              "touchpad report decodes with buttons");
        /* Hover: tip up, in range, moves without a click. */
        touchscreen_state_init(&st);
        memset(r, 0, sizeof(r)); r[0] = 2;
        set_contact(r, 2, 0, 1, 0, 0, 1500, 1000);
        i2c_hid_decode_report(&layout, r, sizeof(r), &rep);
        CHECK(touchscreen_state_apply(&st, &rep, 1920, 1080,
                                      &sx, &sy, &down) &&
              sx == 959 && sy == 539 && down == 0,
              "touchpad hover moves cursor, no click");
    }

    /* ---- Relative mouse -------------------------------------- */
    desc_len = 0;
    usage_page(0x01); usage(0x02); collection(1); /* Mouse */
    usage(0x01); collection(0);                   /* Pointer */
    usage_page(0x09); usage_min(1); usage_max(3);
    logical_min(0, 1); logical_max(1, 1);
    report_size(1); report_count(3); input_item(IN_ABS);
    report_size(5); report_count(1); input_item(IN_CONST);
    usage_page(0x01); usage(0x30); usage(0x31);
    logical_min(-127, 1); logical_max(127, 1);
    report_size(8); report_count(2); input_item(IN_REL);
    end_collection();
    end_collection();
    CHECK(i2c_hid_parse_report_descriptor(desc, desc_len, &layout) &&
          layout.kind == I2C_HID_KIND_RELATIVE && layout.relative &&
          !layout.has_report_id,
          "relative mouse descriptor parses");
    {
        uint8_t r[3] = { 0x05, 0xFE, 0x03 }; /* buttons 1+3, -2, +3 */
        CHECK(i2c_hid_decode_report(&layout, r, sizeof(r), &rep) &&
              rep.dx == -2 && rep.dy == 3 && rep.buttons == 5 &&
              rep.down == 1, "relative mouse report decodes");
    }

    /* ---- No finger collections, 32-bit coordinates ----------- */
    desc_len = 0;
    usage_page(0x0D); usage(0x04); collection(1); /* Touch Screen */
    for (i = 0; i < 2; i++) {
        usage_page(0x0D); usage(0x42);
        logical_min(0, 1); logical_max(1, 1);
        report_size(1); report_count(1); input_item(IN_ABS);
        report_size(7); report_count(1); input_item(IN_CONST);
        usage(0x51);
        logical_min(0, 1); logical_max(10, 1);
        report_size(8); report_count(1); input_item(IN_ABS);
        usage_page(0x01); usage(0x30);
        logical_min(0, 1); logical_max(0x7FFFFFFF, 4);
        report_size(32); report_count(1); input_item(IN_ABS);
        usage(0x31);
        logical_min(0, 1); logical_max(0x7FFFFFFF, 4);
        report_size(32); report_count(1); input_item(IN_ABS);
    }
    usage_page(0x0D); usage(0x54);
    logical_min(0, 1); logical_max(2, 1);
    report_size(8); report_count(1); input_item(IN_ABS);
    end_collection();
    CHECK(i2c_hid_parse_report_descriptor(desc, desc_len, &layout) &&
          layout.kind == I2C_HID_KIND_TOUCHSCREEN &&
          layout.num_contacts == 2 && !layout.has_report_id,
          "repeated contact groups without finger collections parse");
    {
        uint8_t r[21];
        memset(r, 0, sizeof(r));
        r[10] = 1; r[11] = 4; /* contact 1: tip, id 4 */
        r[12] = 0xFF; r[13] = 0xFF; r[14] = 0xFF; r[15] = 0x7F;
        r[20] = 1;            /* contact count */
        CHECK(i2c_hid_decode_report(&layout, r, sizeof(r), &rep) &&
              rep.primary_index == 1 &&
              rep.abs_x == 0x7FFFFFFF && rep.abs_y == 0,
              "32-bit coordinate decodes without truncation");
        touchscreen_state_init(&st);
        CHECK(touchscreen_state_apply(&st, &rep, 3840, 2160,
                                      &sx, &sy, &down) &&
              sx == 3839 && sy == 0 && down == 1,
              "huge logical max scales to 4K edge, no 32-bit overflow");
    }

    /* ---- Scaling axis, directly ------------------------------ */
    CHECK(touchscreen_scale_axis(0x7FFFFFFF, 0, 0x7FFFFFFF, 3840) == 3839,
          "scale: max of huge range");
    CHECK(touchscreen_scale_axis(0x40000000, 0, 0x7FFFFFFF, 3840) == 1919,
          "scale: mid of huge range");
    CHECK(touchscreen_scale_axis(-1000, -1000, 1000, 1920) == 0 &&
          touchscreen_scale_axis(0, -1000, 1000, 1920) == 959 &&
          touchscreen_scale_axis(5000, -1000, 1000, 1920) == 1919,
          "scale: negative logical min and clamping");
    CHECK(touchscreen_scale_axis(10, 0, 100, 0) == 0 &&
          touchscreen_scale_axis(10, 100, 100, 1920) == 0,
          "scale: degenerate ranges return 0");

    /* ---- Parser rejection ------------------------------------ */
    CHECK(!i2c_hid_parse_report_descriptor(desc, 10, &layout),
          "truncated descriptor rejected");
    desc_len = 0;
    usage_page(0x01); usage(0x06); collection(1); /* Keyboard */
    usage_page(0x07); usage_min(0); usage_max(1);
    logical_min(0, 1); logical_max(1, 1);
    report_size(1); report_count(8); input_item(IN_ABS);
    end_collection();
    CHECK(!i2c_hid_parse_report_descriptor(desc, desc_len, &layout),
          "descriptor with no X/Y rejected");

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
