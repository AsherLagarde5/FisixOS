#ifndef I2C_HID_H
#define I2C_HID_H
#include <stdint.h>
/* Generic HID-over-I2C driver, multi-device revision 2026-12-14.
 * NOT vendor-specific: it uses only public, standard pieces:
 *  - PCI Serial IO I2C controllers (class 0x0C, subclass 0x80),
 *    any vendor, DesignWare I2C register set (the register set
 *    Intel LPSS and most other laptop I2C controllers use)
 *  - HID-over-I2C (Microsoft HID-over-I2C spec): HID descriptor,
 *    report descriptor, SET_POWER / RESET commands through the
 *    command register, input reports with a 2-byte length prefix
 *  - Generic HID report-descriptor parsing: collections, usages,
 *    logical ranges, Report IDs, per-contact tip / contact ID /
 *    X / Y for multitouch, by bit offset, never a fixed vendor
 *    layout and never vendor-proprietary protocol code.
 *
 * Target machines are the Dell Latitude 5410 first, then the
 * 5420 / 5430 / 5440 and the HP Spectre x360 15.6-inch
 * (15-bl / 15-ch class, often a 3840x2160 touch panel) and
 * 13.3-inch (13-aw class). All of them expose the touch panel
 * (and usually the touchpad) as HID-over-I2C digitizers behind
 * Intel Serial IO, so one generic path serves all of them; there
 * are no model-specific hacks in here.
 *
 * Multi-device: every Serial IO controller is enumerated and up
 * to I2C_HID_MAX_DEVICES devices stay live at the same time, so
 * a touchscreen never loses selection to a touchpad (the v1
 * driver kept only one device and preferred the touchpad, which
 * meant a Latitude touchscreen was never selected at all).
 *
 * Enumeration is a bounded scan of common HID-over-I2C slave
 * addresses (ELAN, Synaptics, ALPS, Goodix, Atmel, Wacom and a
 * few generic ones); there is no ACPI _DSM / GPIO interrupt
 * support yet, so the driver polls the input register (length
 * 0 = no new report / reset sentinel). A candidate only counts
 * as a device after its HID descriptor and report descriptor
 * both validate, and every wait is bounded, so a failed
 * candidate never hangs the boot. If nothing is found, init
 * returns 0 and the kernel keeps using PS/2, USB and keyboard.
 *
 * Honest limit: this is host-test and build verified only. It
 * has NOT been proven on bare metal yet; a real Latitude /
 * Spectre boot log is the proof (see tools host test header).
 */
#define I2C_HID_MAX_DEVICES 4
#define I2C_HID_MAX_CONTACTS 10

/* Device kinds (numeric values kept from v1). */
#define I2C_HID_KIND_RELATIVE    1 /* relative mouse */
#define I2C_HID_KIND_TOUCHPAD    2 /* absolute touchpad */
#define I2C_HID_KIND_TOUCHSCREEN 3 /* absolute touchscreen */
#define I2C_HID_KIND_TABLET      4 /* absolute pen / tablet */

typedef struct {
    uint16_t vendor_id;
    uint16_t product_id;
    uint16_t version_id;
    uint8_t controller_index; /* index into the PCI scan list */
    uint8_t slave_addr;
    int device_index;         /* 0..i2c_hid_device_count()-1 */
    int kind;                 /* I2C_HID_KIND_* */
    uint32_t logical_max_x;
    uint32_t logical_max_y;
    int32_t logical_min_x;
    int32_t logical_min_y;
    int num_contacts;         /* contact slots in the descriptor */
    int report_id;            /* -1 when the report has no ID byte */
    int power_ok;             /* SET_POWER ON was accepted */
    int reset_ok;             /* RESET completed / device answered */
} i2c_hid_info_t;

typedef struct {
    int id;       /* contact identifier, or slot index if none */
    int tip;      /* tip switch: finger/pen is down */
    int in_range; /* in-range / hover, defaults to tip */
    int valid;    /* X/Y present and not confidence-rejected */
    int32_t x;
    int32_t y;
} i2c_hid_contact_t;

typedef struct {
    int kind;
    int device_index;
    int dx;           /* relative kind only */
    int dy;
    int32_t abs_x;    /* primary contact, absolute kinds */
    int32_t abs_y;
    int buttons;
    int down;         /* primary contact tip, or button 1 */
    uint32_t logical_max_x;
    uint32_t logical_max_y;
    int32_t logical_min_x;
    int32_t logical_min_y;
    int contact_count; /* device-reported count, -1 if absent */
    int num_contacts;  /* contact slots decoded */
    int primary_index; /* first tip-down contact, else first valid */
    i2c_hid_contact_t contacts[I2C_HID_MAX_CONTACTS];
} i2c_hid_report_t;

/* Parsed HID descriptor (30 bytes on the wire). Field offsets
 * follow the HID-over-I2C spec: wCommandRegister at 16,
 * wDataRegister at 18, wVendorID at 20, wProductID at 22,
 * wVersionID at 24. (v1 read vendor/product/version two bytes
 * early, which reported the data register as the vendor.) */
typedef struct {
    uint16_t report_desc_len;
    uint16_t report_desc_reg;
    uint16_t input_reg;
    uint16_t max_input_len;
    uint16_t output_reg;
    uint16_t max_output_len;
    uint16_t command_reg;
    uint16_t data_reg;
    uint16_t vendor_id;
    uint16_t product_id;
    uint16_t version_id;
} i2c_hid_descriptor_t;

/* One contact slot in a parsed report layout. Bit offsets are
 * into the report data after the 2-byte length prefix and after
 * the Report ID byte when present. -1 = field not present. */
typedef struct {
    int tip_off;
    int in_range_off;
    int confidence_off;
    int id_off;
    int id_size;
    int x_off;
    int x_size;
    int y_off;
    int y_size;
    int32_t logical_min_x;
    int32_t logical_max_x;
    int32_t logical_min_y;
    int32_t logical_max_y;
} i2c_hid_contact_layout_t;

typedef struct {
    int kind;
    int relative;      /* X/Y are relative (mouse) */
    int has_report_id;
    int report_id;
    int input_bits;    /* total input-report size in bits */
    int btn_off;
    int btn_size;
    int contact_count_off;
    int contact_count_size;
    int num_contacts;
    i2c_hid_contact_layout_t contacts[I2C_HID_MAX_CONTACTS];
} i2c_hid_layout_t;

/* Pure helpers (no hardware): exercised by
 * OSC/tools/i2c_hid_touch_host_test.c. */
/* Validate + decode a 30-byte HID descriptor. 1 = plausible. */
int i2c_hid_parse_hid_descriptor(const uint8_t *hid, uint32_t len,
                                 i2c_hid_descriptor_t *out);
/* Encode a command-register write: [reg lo, reg hi, arg, opcode].
 * RESET is opcode 0x01 arg 0; SET_POWER is opcode 0x08 arg
 * 0x00 = ON, 0x01 = SLEEP. Returns 4. */
int i2c_hid_encode_command(uint8_t buf[4], uint16_t command_reg,
                           uint8_t opcode, uint8_t arg);
/* Parse a HID report descriptor into a layout. When several
 * application collections exist (touch + pen, touchpad + mouse
 * fallback) the best one wins: touchscreen, then touchpad,
 * then mouse, then pen/tablet. 1 = usable X/Y layout found. */
int i2c_hid_parse_report_descriptor(const uint8_t *desc, uint32_t len,
                                    i2c_hid_layout_t *out);
/* Decode one input report (data after the length prefix, Report
 * ID byte included when the layout has one). Returns 0 for a
 * truncated report or a Report ID that is not this layout's. */
int i2c_hid_decode_report(const i2c_hid_layout_t *layout,
                          const uint8_t *data, uint32_t len,
                          i2c_hid_report_t *rep);

/* Hardware entry points. i2c_hid_init probes every controller
 * and keeps every device found live; *out (if given) receives
 * the first device for older callers. Returns 1 if at least one
 * device is ready. Poll each device with i2c_hid_poll_device;
 * i2c_hid_poll polls device 0 for compatibility. */
int i2c_hid_init(i2c_hid_info_t *out);
int i2c_hid_device_count(void);
int i2c_hid_device_info(int index, i2c_hid_info_t *out);
int i2c_hid_poll_device(int index, i2c_hid_report_t *rep);
int i2c_hid_poll(i2c_hid_report_t *rep);
int i2c_hid_is_ready(void);
#endif
