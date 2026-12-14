/* Generic HID-over-I2C driver, multi-device revision 2026-12-14.
 * See i2c_hid.h for the generic design and target machines.
 * All operations are bounded: every wait loop has a timeout,
 * every transfer checks TX abort, and a failed controller /
 * address / descriptor just returns 0 for that candidate,
 * never hangs the boot.
 *
 * The report-descriptor parser and report decoder below are
 * pure functions (no hardware), exercised on the host by
 * OSC/tools/i2c_hid_touch_host_test.c with synthetic ELAN-style
 * multitouch, touchpad and mouse descriptors. The hardware
 * half (DesignWare master + probe + poll) is compiled out
 * under FISIX_HOST_TEST.
 *
 * DesignWare registers (offsets from BAR0):
 *  IC_CON 0x00, IC_TAR 0x04, IC_DATA_CMD 0x10,
 *  IC_SS_SCL_HCNT 0x14, IC_SS_SCL_LCNT 0x18,
 *  IC_FS_SCL_HCNT 0x1C, IC_FS_SCL_LCNT 0x20,
 *  IC_INTR_STAT 0x2C, IC_INTR_MASK 0x30,
 *  IC_CLR_TX_ABRT 0x54, IC_ENABLE 0x6C,
 *  IC_STATUS 0x70, IC_TXFLR 0x74, IC_RXFLR 0x78,
 *  IC_TX_ABRT_SOURCE 0x80, IC_ENABLE_STATUS 0x9C
 * IC_STATUS bits: 1 = TX FIFO not full, 3 = RX FIFO not empty.
 * (v1 tested bit 0 for RX, which is ACTIVITY; that alone could
 * keep a real panel from ever delivering a report.)
 * Intel LPSS controllers also have private registers at 0x800+,
 * but the standard DesignWare path is tried first; if the
 * controller is in reset / clock-gated, enable will time out
 * and that controller is skipped, not crashed on.
 */
#include "i2c_hid.h"
#ifndef FISIX_HOST_TEST
#include "pci.h"
#endif

static uint16_t rd16le(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

int i2c_hid_parse_hid_descriptor(const uint8_t *hid, uint32_t len,
                                 i2c_hid_descriptor_t *out)
{
    if (!hid || !out || len < 30) return 0;
    /* wHIDDescLength must be exactly the 30-byte descriptor and
       bcdVersion must look like a version, not bus garbage from
       a non-HID device that happens to ACK at a scanned
       address. */
    if (rd16le(hid + 0) != 30) return 0;
    if (rd16le(hid + 2) == 0 || rd16le(hid + 2) == 0xFFFF) return 0;
    out->report_desc_len = rd16le(hid + 4);
    out->report_desc_reg = rd16le(hid + 6);
    out->input_reg = rd16le(hid + 8);
    out->max_input_len = rd16le(hid + 10);
    out->output_reg = rd16le(hid + 12);
    out->max_output_len = rd16le(hid + 14);
    out->command_reg = rd16le(hid + 16);
    out->data_reg = rd16le(hid + 18);
    out->vendor_id = rd16le(hid + 20);
    out->product_id = rd16le(hid + 22);
    out->version_id = rd16le(hid + 24);
    if (out->report_desc_len < 16 || out->report_desc_len > 4096)
        return 0;
    if (!out->report_desc_reg || !out->input_reg) return 0;
    if (out->max_input_len < 4 || out->max_input_len > 512) return 0;
    if (out->vendor_id == 0xFFFF && out->product_id == 0xFFFF)
        return 0;
    return 1;
}

int i2c_hid_encode_command(uint8_t buf[4], uint16_t command_reg,
                           uint8_t opcode, uint8_t arg)
{
    if (!buf) return 0;
    buf[0] = (uint8_t)(command_reg & 0xFF);
    buf[1] = (uint8_t)(command_reg >> 8);
    buf[2] = arg;
    buf[3] = opcode;
    return 4;
}

/* ---- HID report-descriptor parser ---------------------------- */

typedef struct {
    uint32_t usage_page;
    int32_t logical_min;
    int32_t logical_max;
    uint32_t report_size;
    uint32_t report_count;
    int report_id;
    int has_report_id;
} hid_globals_t;

#define HID_MAX_LOCAL_USAGES 32
#define HID_MAX_COLLECTIONS 16

typedef struct {
    uint32_t page[HID_MAX_LOCAL_USAGES];
    uint32_t usage[HID_MAX_LOCAL_USAGES];
    int count;
    uint32_t usage_min, usage_max;
    int has_usage_min, has_usage_max;
} hid_locals_t;

typedef struct {
    uint32_t page;
    uint32_t usage;
    int app_kind;  /* kind of the enclosing application collection */
    int is_finger; /* digitizer Finger collection */
} hid_collection_t;

static int32_t hid_sign_extend_item(uint32_t val, uint32_t size)
{
    if (size == 1 && (val & 0x80)) return (int32_t)(int8_t)val;
    if (size == 2 && (val & 0x8000)) return (int32_t)(int16_t)val;
    return (int32_t)val;
}

static int hid_app_kind(uint32_t page, uint32_t usage)
{
    if (page == 0x0D) { /* Digitizer */
        if (usage == 0x04) return I2C_HID_KIND_TOUCHSCREEN;
        if (usage == 0x05) return I2C_HID_KIND_TOUCHPAD;
        if (usage == 0x02 || usage == 0x01) return I2C_HID_KIND_TABLET;
    }
    if (page == 0x01 && usage == 0x02) return I2C_HID_KIND_RELATIVE;
    return 0;
}

static int hid_kind_priority(int kind)
{
    /* When one device offers several application collections
       (touch + pen, touchpad + mouse fallback), the collection
       the GUI can use best wins. Separate physical devices are
       separate entries and never compete. */
    if (kind == I2C_HID_KIND_TOUCHSCREEN) return 40;
    if (kind == I2C_HID_KIND_TOUCHPAD) return 30;
    if (kind == I2C_HID_KIND_RELATIVE) return 20;
    if (kind == I2C_HID_KIND_TABLET) return 10;
    return 0;
}

static void hid_layout_clear(i2c_hid_layout_t *l)
{
    int i;
    l->kind = 0; l->relative = 0;
    l->has_report_id = 0; l->report_id = 0;
    l->input_bits = 0;
    l->btn_off = -1; l->btn_size = 0;
    l->contact_count_off = -1; l->contact_count_size = 0;
    l->num_contacts = 0;
    for (i = 0; i < I2C_HID_MAX_CONTACTS; i++) {
        i2c_hid_contact_layout_t *c = &l->contacts[i];
        c->tip_off = -1; c->in_range_off = -1; c->confidence_off = -1;
        c->id_off = -1; c->id_size = 0;
        c->x_off = -1; c->x_size = 0;
        c->y_off = -1; c->y_size = 0;
        c->logical_min_x = 0; c->logical_max_x = 0;
        c->logical_min_y = 0; c->logical_max_y = 0;
    }
}

static int hid_contact_has_field(const i2c_hid_contact_layout_t *c,
                                 int field)
{
    /* field: 0 tip, 1 in-range, 2 confidence, 3 id, 4 x, 5 y */
    if (field == 0) return c->tip_off >= 0;
    if (field == 1) return c->in_range_off >= 0;
    if (field == 2) return c->confidence_off >= 0;
    if (field == 3) return c->id_off >= 0;
    if (field == 4) return c->x_off >= 0;
    return c->y_off >= 0;
}

static int hid_contact_any_field(const i2c_hid_contact_layout_t *c)
{
    return c->tip_off >= 0 || c->in_range_off >= 0 ||
           c->id_off >= 0 || c->x_off >= 0 || c->y_off >= 0;
}

/* One pass over the descriptor. With layout == 0 this only
 * finds the best application collection (kind + Report ID that
 * carries X/Y). With a layout, only fields belonging to the
 * chosen kind / Report ID are recorded, and bit offsets count
 * only that report's input fields (padding included). */
static int hid_parse_pass(const uint8_t *d, uint32_t len,
                          i2c_hid_layout_t *layout,
                          int chosen_kind, int chosen_has_rid,
                          int chosen_rid,
                          int *found_kind, int *found_has_rid,
                          int *found_rid)
{
    hid_globals_t g, stack[4];
    hid_locals_t loc;
    hid_collection_t coll[HID_MAX_COLLECTIONS];
    int depth = 0, stack_depth = 0;
    int bitpos = 0, cur_contact = 0;
    int best_prio = -1;
    uint32_t i = 0;
    int k;

    g.usage_page = 0; g.logical_min = 0; g.logical_max = 0;
    g.report_size = 0; g.report_count = 1;
    g.report_id = 0; g.has_report_id = 0;
    loc.count = 0; loc.has_usage_min = 0; loc.has_usage_max = 0;
    loc.usage_min = 0; loc.usage_max = 0;
    if (found_kind) *found_kind = 0;
    if (found_has_rid) *found_has_rid = 0;
    if (found_rid) *found_rid = 0;

    while (i < len) {
        uint8_t b = d[i];
        uint32_t size, type, tag, val = 0;
        if (b == 0xFE) { /* long item: size byte, tag byte, data */
            if (i + 2 >= len) break;
            i += 3u + d[i + 1];
            continue;
        }
        size = b & 3; if (size == 3) size = 4;
        type = (b >> 2) & 3;
        tag = (b >> 4) & 15;
        if (i + 1 + size > len) return 0; /* truncated descriptor */
        for (k = 0; k < (int)size; k++)
            val |= (uint32_t)d[i + 1 + k] << (8 * k);
        i += 1 + size;

        if (type == 1) { /* Global */
            switch (tag) {
            case 0: g.usage_page = val; break;
            case 1: g.logical_min = hid_sign_extend_item(val, size); break;
            case 2: g.logical_max = hid_sign_extend_item(val, size); break;
            case 7: g.report_size = val; break;
            case 8: g.has_report_id = 1; g.report_id = (int)val; break;
            case 9: g.report_count = val ? val : 1; break;
            case 10: /* Push */
                if (stack_depth < 4) stack[stack_depth++] = g;
                break;
            case 11: /* Pop */
                if (stack_depth > 0) g = stack[--stack_depth];
                break;
            default: break;
            }
            continue;
        }
        if (type == 2) { /* Local */
            if (tag == 0) { /* Usage */
                if (loc.count < HID_MAX_LOCAL_USAGES) {
                    if (size == 4) { /* extended usage */
                        loc.page[loc.count] = val >> 16;
                        loc.usage[loc.count] = val & 0xFFFF;
                    } else {
                        loc.page[loc.count] = g.usage_page;
                        loc.usage[loc.count] = val;
                    }
                    loc.count++;
                }
            } else if (tag == 1) {
                loc.usage_min = val; loc.has_usage_min = 1;
            } else if (tag == 2) {
                loc.usage_max = val; loc.has_usage_max = 1;
            }
            continue;
        }
        if (type != 0) continue; /* reserved */

        /* Main items clear the local state when done. */
        if (tag == 10) { /* Collection */
            if (depth < HID_MAX_COLLECTIONS) {
                hid_collection_t *c = &coll[depth];
                int parent_kind = depth ? coll[depth - 1].app_kind : 0;
                c->page = loc.count ? loc.page[0] : g.usage_page;
                c->usage = loc.count ? loc.usage[0] : 0;
                c->app_kind = parent_kind;
                if (val == 1) { /* Application collection */
                    int ak = hid_app_kind(c->page, c->usage);
                    if (ak) c->app_kind = ak;
                }
                c->is_finger = (c->page == 0x0D && c->usage == 0x22);
                depth++;
                if (layout && c->is_finger) {
                    /* A new finger collection starts a new
                       contact slot when the current one already
                       holds fields. */
                    if (cur_contact < I2C_HID_MAX_CONTACTS - 1 &&
                        hid_contact_any_field(
                            &layout->contacts[cur_contact]))
                        cur_contact++;
                }
            }
        } else if (tag == 12) { /* End Collection */
            if (depth > 0) depth--;
        } else if (tag == 8 || tag == 9 || tag == 11) {
            /* Input (8) is the only one that advances the input
               report; Output (9) and Feature (11) have their
               own reports and are ignored here. */
            if (tag == 8) {
                int app_kind = depth ? coll[depth - 1].app_kind : 0;
                int in_finger = 0, dd;
                uint32_t count = g.report_count;
                uint32_t fsize = g.report_size;
                int is_const = (val & 1) != 0;
                int is_relative = (val & 4) != 0;
                uint32_t cidx;
                for (dd = 0; dd < depth; dd++)
                    if (coll[dd].is_finger) in_finger = 1;
                if (fsize > 32 || count > 256) return 0;
                if (!layout) {
                    /* Discovery pass: an X field names the
                       candidate collection. */
                    for (cidx = 0; cidx < count; cidx++) {
                        uint32_t page, usage;
                        if (loc.count) {
                            uint32_t ui = cidx < (uint32_t)loc.count
                                              ? cidx
                                              : (uint32_t)loc.count - 1;
                            page = loc.page[ui];
                            usage = loc.usage[ui];
                        } else if (loc.has_usage_min) {
                            page = g.usage_page;
                            usage = loc.usage_min + cidx;
                        } else break;
                        if (!is_const && page == 0x01 && usage == 0x30) {
                            int kind = app_kind;
                            int prio;
                            if (!kind)
                                kind = is_relative
                                    ? I2C_HID_KIND_RELATIVE
                                    : (g.logical_max > 255
                                           ? I2C_HID_KIND_TOUCHSCREEN
                                           : I2C_HID_KIND_RELATIVE);
                            prio = hid_kind_priority(kind);
                            if (prio > best_prio) {
                                best_prio = prio;
                                if (found_kind) *found_kind = kind;
                                if (found_has_rid)
                                    *found_has_rid = g.has_report_id;
                                if (found_rid) *found_rid = g.report_id;
                            }
                        }
                    }
                } else {
                    int belongs =
                        (app_kind == chosen_kind || app_kind == 0) &&
                        (!chosen_has_rid ||
                         (g.has_report_id && g.report_id == chosen_rid) ||
                         !g.has_report_id);
                    /* Without a Report ID to separate them, fields
                       from a different application collection
                       cannot be told apart on the wire; real
                       multi-collection devices use Report IDs,
                       which the check above handles. */
                    if (!chosen_has_rid && app_kind != 0 &&
                        app_kind != chosen_kind)
                        belongs = 0;
                    if (belongs) {
                        for (cidx = 0; cidx < count; cidx++) {
                            uint32_t page, usage;
                            int field = -1, slot;
                            i2c_hid_contact_layout_t *cl;
                            if (bitpos > 4096) return 0;
                            if (is_const) { bitpos += (int)fsize; continue; }
                            if (loc.count) {
                                uint32_t ui =
                                    cidx < (uint32_t)loc.count
                                        ? cidx
                                        : (uint32_t)loc.count - 1;
                                page = loc.page[ui];
                                usage = loc.usage[ui];
                            } else if (loc.has_usage_min &&
                                       loc.has_usage_max) {
                                page = g.usage_page;
                                usage = loc.usage_min + cidx;
                                if (usage > loc.usage_max)
                                    usage = loc.usage_max;
                            } else {
                                bitpos += (int)fsize;
                                continue;
                            }
                            if (page == 0x0D && usage == 0x54) {
                                /* Contact Count: report-wide. */
                                if (layout->contact_count_off < 0) {
                                    layout->contact_count_off = bitpos;
                                    layout->contact_count_size = (int)fsize;
                                }
                                bitpos += (int)fsize;
                                continue;
                            }
                            if (page == 0x09) { /* Button page */
                                if (layout->btn_off < 0) {
                                    layout->btn_off = bitpos;
                                    layout->btn_size = (int)fsize;
                                } else if (layout->btn_off +
                                               layout->btn_size == bitpos &&
                                           layout->btn_size < 16) {
                                    layout->btn_size += (int)fsize;
                                }
                                bitpos += (int)fsize;
                                continue;
                            }
                            if (page == 0x01 && usage == 0x30) field = 4;
                            else if (page == 0x01 && usage == 0x31) field = 5;
                            else if (page == 0x0D && usage == 0x42) field = 0;
                            else if (page == 0x0D && usage == 0x32) field = 1;
                            else if (page == 0x0D && usage == 0x47) field = 2;
                            else if (page == 0x0D && usage == 0x51) field = 3;
                            if (field < 0) {
                                /* Width/height, scan time, pen
                                   barrel/eraser and friends: real
                                   fields, just not cursor fields. */
                                bitpos += (int)fsize;
                                continue;
                            }
                            slot = cur_contact;
                            if (is_relative) slot = 0;
                            if (!in_finger && !is_relative) {
                                /* No finger collections: repeated
                                   tip/id/X/Y groups are the
                                   contacts, so advance past slots
                                   that already hold this field. */
                                while (slot < I2C_HID_MAX_CONTACTS - 1 &&
                                       hid_contact_has_field(
                                           &layout->contacts[slot],
                                           field))
                                    slot++;
                                cur_contact = slot;
                            }
                            cl = &layout->contacts[slot];
                            if (!hid_contact_has_field(cl, field)) {
                                if (field == 0) cl->tip_off = bitpos;
                                else if (field == 1) cl->in_range_off = bitpos;
                                else if (field == 2) cl->confidence_off = bitpos;
                                else if (field == 3) {
                                    cl->id_off = bitpos;
                                    cl->id_size = (int)fsize;
                                } else if (field == 4) {
                                    cl->x_off = bitpos;
                                    cl->x_size = (int)fsize;
                                    cl->logical_min_x = g.logical_min;
                                    cl->logical_max_x = g.logical_max;
                                    if (is_relative) layout->relative = 1;
                                } else {
                                    cl->y_off = bitpos;
                                    cl->y_size = (int)fsize;
                                    cl->logical_min_y = g.logical_min;
                                    cl->logical_max_y = g.logical_max;
                                    if (is_relative) layout->relative = 1;
                                }
                            }
                            bitpos += (int)fsize;
                        }
                    }
                }
            }
        }
        loc.count = 0;
        loc.has_usage_min = 0;
        loc.has_usage_max = 0;
    }
    if (layout) layout->input_bits = bitpos;
    return 1;
}

int i2c_hid_parse_report_descriptor(const uint8_t *desc, uint32_t len,
                                    i2c_hid_layout_t *out)
{
    int kind = 0, has_rid = 0, rid = 0, i, n = 0;
    if (!desc || !out || len < 8) return 0;
    if (!hid_parse_pass(desc, len, 0, 0, 0, 0, &kind, &has_rid, &rid))
        return 0;
    if (!kind) return 0;
    hid_layout_clear(out);
    out->kind = kind;
    out->has_report_id = has_rid;
    out->report_id = rid;
    if (!hid_parse_pass(desc, len, out, kind, has_rid, rid, 0, 0, 0))
        return 0;
    for (i = 0; i < I2C_HID_MAX_CONTACTS; i++) {
        if (out->contacts[i].x_off >= 0 && out->contacts[i].y_off >= 0)
            n = i + 1;
    }
    out->num_contacts = n;
    if (n == 0) return 0;
    if (out->input_bits <= 0 || out->input_bits > 4096) return 0;
    return 1;
}

static uint32_t hid_extract_bits(const uint8_t *data, uint32_t len,
                                 int bit_off, int size, int *ok)
{
    uint32_t v = 0;
    int i;
    if (bit_off < 0 || size <= 0 || size > 32) { *ok = 0; return 0; }
    if ((uint32_t)(bit_off + size) > len * 8u) { *ok = 0; return 0; }
    for (i = 0; i < size; i++) {
        int bit = bit_off + i;
        if (data[bit / 8] & (1u << (bit % 8))) v |= (1u << i);
    }
    return v;
}

static int32_t hid_sign_extend_bits(uint32_t v, int size)
{
    if (size <= 0 || size >= 32) return (int32_t)v;
    if (v & (1u << (size - 1))) return (int32_t)(v | (~0u << size));
    return (int32_t)v;
}

int i2c_hid_decode_report(const i2c_hid_layout_t *layout,
                          const uint8_t *data, uint32_t len,
                          i2c_hid_report_t *rep)
{
    int i, ok = 1;
    if (!layout || !data || !rep) return 0;
    for (i = 0; i < (int)sizeof(*rep); i++)
        ((uint8_t *)rep)[i] = 0;
    rep->kind = layout->kind;
    rep->device_index = -1;
    rep->contact_count = -1;
    rep->primary_index = -1;
    rep->num_contacts = layout->num_contacts;
    if (layout->num_contacts > 0) {
        const i2c_hid_contact_layout_t *c0 = &layout->contacts[0];
        rep->logical_min_x = c0->logical_min_x;
        rep->logical_min_y = c0->logical_min_y;
        rep->logical_max_x = c0->logical_max_x > 0
                                 ? (uint32_t)c0->logical_max_x : 0;
        rep->logical_max_y = c0->logical_max_y > 0
                                 ? (uint32_t)c0->logical_max_y : 0;
    }
    if (layout->has_report_id) {
        if (len < 1 || data[0] != (uint8_t)layout->report_id)
            return 0; /* another report (e.g. pen), not an error */
        data++;
        len--;
    }
    if (layout->btn_off >= 0)
        rep->buttons = (int)hid_extract_bits(data, len, layout->btn_off,
                                             layout->btn_size, &ok);
    if (layout->contact_count_off >= 0)
        rep->contact_count = (int)hid_extract_bits(
            data, len, layout->contact_count_off,
            layout->contact_count_size, &ok);
    for (i = 0; i < layout->num_contacts; i++) {
        const i2c_hid_contact_layout_t *cl = &layout->contacts[i];
        i2c_hid_contact_t *c = &rep->contacts[i];
        uint32_t raw;
        c->id = i;
        if (cl->id_off >= 0)
            c->id = (int)hid_extract_bits(data, len, cl->id_off,
                                          cl->id_size, &ok);
        raw = hid_extract_bits(data, len, cl->x_off, cl->x_size, &ok);
        c->x = cl->logical_min_x < 0
                   ? hid_sign_extend_bits(raw, cl->x_size)
                   : (raw > 0x7FFFFFFFu ? 0x7FFFFFFF : (int32_t)raw);
        raw = hid_extract_bits(data, len, cl->y_off, cl->y_size, &ok);
        c->y = cl->logical_min_y < 0
                   ? hid_sign_extend_bits(raw, cl->y_size)
                   : (raw > 0x7FFFFFFFu ? 0x7FFFFFFF : (int32_t)raw);
        if (cl->tip_off >= 0)
            c->tip = hid_extract_bits(data, len, cl->tip_off, 1, &ok) ? 1 : 0;
        else
            c->tip = (rep->buttons & 1) ? 1 : 0;
        if (cl->in_range_off >= 0)
            c->in_range = hid_extract_bits(data, len, cl->in_range_off,
                                           1, &ok) ? 1 : 0;
        else
            c->in_range = c->tip;
        c->valid = 1;
        if (cl->confidence_off >= 0 &&
            !hid_extract_bits(data, len, cl->confidence_off, 1, &ok)) {
            /* Confidence clear = palm / rejected contact. */
            c->valid = 0;
            c->tip = 0;
        }
    }
    if (!ok) return 0; /* truncated report */
    for (i = 0; i < rep->num_contacts; i++) {
        if (rep->contacts[i].valid && rep->contacts[i].tip) {
            rep->primary_index = i;
            break;
        }
    }
    if (rep->primary_index < 0) {
        for (i = 0; i < rep->num_contacts; i++) {
            if (rep->contacts[i].valid) {
                rep->primary_index = i;
                break;
            }
        }
    }
    if (rep->primary_index >= 0) {
        const i2c_hid_contact_t *p = &rep->contacts[rep->primary_index];
        rep->abs_x = p->x;
        rep->abs_y = p->y;
        rep->down = p->tip ? 1 : 0;
    }
    if (layout->relative && rep->num_contacts > 0) {
        rep->dx = rep->contacts[0].x;
        rep->dy = rep->contacts[0].y;
        rep->down = (rep->buttons & 1) ? 1 : 0;
    }
    return 1;
}

/* ---- Hardware half (DesignWare master, probe, poll) ---------- */
#ifndef FISIX_HOST_TEST

typedef struct {
    int ready;
    uint64_t bar;
    uint8_t slave;
    int controller_index;
    uint16_t hid_desc_reg;
    i2c_hid_descriptor_t desc;
    i2c_hid_layout_t layout;
    int power_ok;
    int reset_ok;
    uint8_t buf[512];
} i2c_hid_device_t;

static i2c_hid_device_t g_devices[I2C_HID_MAX_DEVICES];
static int g_device_count = 0;
static volatile uint32_t *g_bar = 0;

static uint32_t dw_rd(uint32_t off) { return g_bar ? g_bar[off / 4] : 0; }
static void dw_wr(uint32_t off, uint32_t v) { if (g_bar) g_bar[off / 4] = v; }
static void dw_delay(void)
{
    volatile int i;
    for (i = 0; i < 1000; i++) __asm__ volatile ("pause");
}

static int dw_wait_enable(int want)
{
    uint32_t t;
    for (t = 0; t < 100000; t++) {
        if (((dw_rd(0x9C) & 1u) != 0) == (want != 0)) return 1;
        dw_delay();
    }
    return 0;
}

static int dw_init_controller(uint64_t bar)
{
    g_bar = (volatile uint32_t *)(uintptr_t)bar;
    if (!g_bar) return 0;
    dw_wr(0x6C, 0);
    if (!dw_wait_enable(0)) return 0;
    /* Master, standard speed, 7-bit addressing, restart enabled,
       slave disabled. Standard speed (100 kHz) is slower than
       the 400 kHz most panels also accept, but every
       HID-over-I2C device must work at standard speed, and
       polling a few dozen bytes does not need more. */
    dw_wr(0x00, (1u << 0) | (1u << 1) | (1u << 5) | (1u << 6));
    dw_wr(0x14, 400); dw_wr(0x18, 470);
    dw_wr(0x1C, 60);  dw_wr(0x20, 130);
    dw_wr(0x38, 0); dw_wr(0x3C, 0); dw_wr(0x30, 0);
    (void)dw_rd(0x54); /* clear any stale TX abort */
    dw_wr(0x6C, 1);
    if (!dw_wait_enable(1)) return 0;
    return 1;
}

/* One I2C transaction on the current controller: write wlen
 * bytes (may be 0), then read rlen bytes with a repeated start,
 * STOP on the last byte. Returns bytes read, or -1 on abort /
 * timeout. Bounded everywhere. */
static int dw_transfer(uint8_t slave, const uint8_t *wbuf, uint32_t wlen,
                       uint8_t *rbuf, uint32_t rlen)
{
    uint32_t wi = 0, queued = 0, ri = 0, guard = 0;
    if (!g_bar) return -1;
    dw_wr(0x6C, 0);
    if (!dw_wait_enable(0)) return -1;
    dw_wr(0x04, slave); /* IC_TAR: 7-bit target address */
    dw_wr(0x6C, 1);
    if (!dw_wait_enable(1)) return -1;
    (void)dw_rd(0x54); /* IC_CLR_TX_ABRT */
    while (wi < wlen || ri < rlen) {
        uint32_t status = dw_rd(0x70); /* IC_STATUS */
        if (dw_rd(0x80) != 0) {        /* IC_TX_ABRT_SOURCE */
            (void)dw_rd(0x54);
            return -1;
        }
        if ((status & (1u << 3)) && ri < rlen) {
            /* RX FIFO not empty. */
            rbuf[ri++] = (uint8_t)(dw_rd(0x10) & 0xFF);
            continue;
        }
        if (status & (1u << 1)) { /* TX FIFO not full */
            if (wi < wlen) {
                uint32_t cmd = wbuf[wi];
                if (wi == wlen - 1 && rlen == 0) cmd |= (1u << 9);
                dw_wr(0x10, cmd);
                wi++;
                continue;
            }
            if (queued < rlen) {
                uint32_t cmd = (1u << 8); /* read byte */
                if (wlen > 0 && queued == 0) cmd |= (1u << 10);
                if (queued == rlen - 1) cmd |= (1u << 9); /* STOP */
                dw_wr(0x10, cmd);
                queued++;
                continue;
            }
        }
        if (++guard > 400000) return -1;
        dw_delay();
    }
    return (int)ri;
}

static int dw_read_register(uint8_t slave, uint16_t reg,
                            uint8_t *buf, uint32_t len)
{
    uint8_t w[2];
    w[0] = (uint8_t)(reg & 0xFF);
    w[1] = (uint8_t)(reg >> 8);
    return dw_transfer(slave, w, 2, buf, len) == (int)len;
}

static int hid_send_command(i2c_hid_device_t *dev,
                            uint8_t opcode, uint8_t arg)
{
    uint8_t buf[4];
    if (!dev->desc.command_reg) return 0;
    i2c_hid_encode_command(buf, dev->desc.command_reg, opcode, arg);
    return dw_transfer(dev->slave, buf, 4, 0, 0) == 0;
}

/* Proper HID-over-I2C bring-up: SET_POWER ON, then RESET and a
 * bounded wait for the device to answer again (it writes the
 * 0x0000 length sentinel to the input register when reset
 * completes), then SET_POWER ON once more. A device that does
 * not advertise a command register, or that refuses a command,
 * is still kept if its descriptors validated -- v1 talked to
 * panels with no commands at all, and dropping a working panel
 * over a refused RESET would be a regression. The outcome is
 * recorded in power_ok / reset_ok for the boot log. */
static void hid_bring_up(i2c_hid_device_t *dev)
{
    int attempt;
    dev->power_ok = 0;
    dev->reset_ok = 0;
    if (!dev->desc.command_reg) return;
    dev->power_ok = hid_send_command(dev, 0x08, 0x00); /* SET_POWER ON */
    if (!hid_send_command(dev, 0x01, 0x00))            /* RESET */
        return;
    for (attempt = 0; attempt < 50; attempt++) {
        uint32_t len = dev->desc.max_input_len;
        int got;
        if (len > sizeof(dev->buf)) len = sizeof(dev->buf);
        got = dw_transfer(dev->slave,
                          (const uint8_t[]){(uint8_t)dev->desc.input_reg,
                                            (uint8_t)(dev->desc.input_reg >> 8)},
                          2, dev->buf, len);
        if (got >= 2) {
            /* Length 0 is the reset-complete sentinel; a real
               report also proves the device is back. */
            dev->reset_ok = 1;
            break;
        }
        dw_delay();
    }
    if (hid_send_command(dev, 0x08, 0x00))
        dev->power_ok = 1;
}

/* Try one slave address on the current controller. Fills *dev
 * and returns 1 only when the HID descriptor and the report
 * descriptor both validate as a usable digitizer/mouse. */
static int hid_try_slave(uint8_t slave, int controller_index,
                         uint64_t bar, i2c_hid_device_t *dev)
{
    uint8_t addr2[2];
    uint8_t hid[30];
    uint16_t candidates[2];
    int ncand = 0, ci;
    static uint8_t repbuf[4096];

    /* Without ACPI _DSM the HID descriptor register address is
       not handed to us. Most devices answer a plain 2-byte read
       with that address, and 0x0001 is the common fixed value
       (ELAN, Goodix, Wacom class panels); try both, and let
       strict descriptor validation reject anything else. */
    if (dw_transfer(slave, 0, 0, addr2, 2) == 2) {
        uint16_t a = rd16le(addr2);
        if (a && a < 0xFF00 && a != 0xFFFF) candidates[ncand++] = a;
    }
    if (ncand == 0 || candidates[0] != 0x0001)
        candidates[ncand++] = 0x0001;

    for (ci = 0; ci < ncand; ci++) {
        int i;
        for (i = 0; i < (int)sizeof(*dev); i++)
            ((uint8_t *)dev)[i] = 0;
        dev->bar = bar;
        dev->slave = slave;
        dev->controller_index = controller_index;
        dev->hid_desc_reg = candidates[ci];
        if (!dw_read_register(slave, candidates[ci], hid, 30))
            continue;
        if (!i2c_hid_parse_hid_descriptor(hid, 30, &dev->desc))
            continue;
        /* SET_POWER ON before reading the report descriptor:
           some panels keep the report descriptor behind the
           power gate. Failure is recorded, not fatal. */
        if (dev->desc.command_reg)
            dev->power_ok = hid_send_command(dev, 0x08, 0x00);
        if (!dw_read_register(slave, dev->desc.report_desc_reg,
                              repbuf, dev->desc.report_desc_len))
            continue;
        if (!i2c_hid_parse_report_descriptor(
                repbuf, dev->desc.report_desc_len, &dev->layout))
            continue;
        /* The descriptor's report must fit the input register
           the device advertises (length prefix + Report ID +
           fields). A mismatch means we parsed garbage. */
        if (dev->layout.input_bits >
            (int)(dev->desc.max_input_len - 2) * 8)
            continue;
        hid_bring_up(dev);
        dev->ready = 1;
        return 1;
    }
    return 0;
}

int i2c_hid_init(i2c_hid_info_t *out)
{
    pci_device_t list[64];
    int count = 0, ci;
    /* Common HID-over-I2C slave addresses: ELAN 0x15,
       Synaptics 0x2C, ALPS 0x2E, Goodix 0x5D/0x14, Atmel 0x4B,
       Wacom 0x09, plus generic 0x20/0x27/0x49 and a bounded
       extra range. The scan stays bounded so boot time does
       too; ACPI enumeration would replace it, not extend it. */
    static const uint8_t addrs[] = {
        0x15, 0x2C, 0x2E, 0x5D, 0x14, 0x4B, 0x09, 0x20,
        0x27, 0x49, 0x2A, 0x38, 0x40, 0x41, 0x42, 0x43,
        0x44, 0x45, 0x46, 0x47, 0x48, 0x5A
    };
    g_device_count = 0;
    pci_scan_all(list, 64, &count);
    for (ci = 0; ci < count; ci++) {
        uint64_t bar;
        uint32_t ai;
        if (list[ci].class_code != 0x0C || list[ci].subclass != 0x80)
            continue;
        bar = pci_read_bar64(&list[ci], 0);
        /* pci_read_bar64() masks the low 4 bits off, so an
           IO-space BAR comes back with bit 0 already clear:
           test the raw BAR0 instead. */
        if (!bar || (pci_read_bar(&list[ci], 0) & 1)) continue;
        if (!dw_init_controller(bar)) continue;
        for (ai = 0; ai < sizeof(addrs); ai++) {
            i2c_hid_device_t dev;
            int dup = 0, di;
            if (g_device_count >= I2C_HID_MAX_DEVICES) break;
            if (!hid_try_slave(addrs[ai], ci, bar, &dev)) continue;
            for (di = 0; di < g_device_count; di++) {
                if (g_devices[di].bar == dev.bar &&
                    g_devices[di].slave == dev.slave)
                    dup = 1;
            }
            if (dup) continue;
            g_devices[g_device_count++] = dev;
            /* Keep scanning this controller and the rest: the
               touchpad and the touchscreen are usually on
               different controllers or different addresses,
               and both must stay live. */
        }
        if (g_device_count >= I2C_HID_MAX_DEVICES) break;
    }
    if (out && g_device_count > 0)
        i2c_hid_device_info(0, out);
    return g_device_count > 0;
}

int i2c_hid_device_count(void) { return g_device_count; }
int i2c_hid_is_ready(void) { return g_device_count > 0; }

int i2c_hid_device_info(int index, i2c_hid_info_t *out)
{
    const i2c_hid_device_t *dev;
    const i2c_hid_contact_layout_t *c0;
    if (!out || index < 0 || index >= g_device_count) return 0;
    dev = &g_devices[index];
    c0 = &dev->layout.contacts[0];
    out->vendor_id = dev->desc.vendor_id;
    out->product_id = dev->desc.product_id;
    out->version_id = dev->desc.version_id;
    out->controller_index = (uint8_t)dev->controller_index;
    out->slave_addr = dev->slave;
    out->device_index = index;
    out->kind = dev->layout.kind;
    out->logical_max_x = c0->logical_max_x > 0
                             ? (uint32_t)c0->logical_max_x : 0;
    out->logical_max_y = c0->logical_max_y > 0
                             ? (uint32_t)c0->logical_max_y : 0;
    out->logical_min_x = c0->logical_min_x;
    out->logical_min_y = c0->logical_min_y;
    out->num_contacts = dev->layout.num_contacts;
    out->report_id = dev->layout.has_report_id
                         ? dev->layout.report_id : -1;
    out->power_ok = dev->power_ok;
    out->reset_ok = dev->reset_ok;
    return 1;
}

int i2c_hid_poll_device(int index, i2c_hid_report_t *rep)
{
    i2c_hid_device_t *dev;
    uint8_t w[2];
    uint32_t read_len, rlen;
    int got;
    if (index < 0 || index >= g_device_count) return 0;
    dev = &g_devices[index];
    if (!dev->ready) return 0;
    g_bar = (volatile uint32_t *)(uintptr_t)dev->bar;
    read_len = dev->desc.max_input_len;
    if (read_len > sizeof(dev->buf)) read_len = sizeof(dev->buf);
    w[0] = (uint8_t)(dev->desc.input_reg & 0xFF);
    w[1] = (uint8_t)(dev->desc.input_reg >> 8);
    got = dw_transfer(dev->slave, w, 2, dev->buf, read_len);
    if (got < 2) return 0;
    rlen = (uint32_t)(dev->buf[0] | (dev->buf[1] << 8));
    /* Length 0 is the reset sentinel / no new report; a length
       past what was read (including the 0xFFFF some panels
       return when idle) is not a report. */
    if (rlen < 2 || rlen > (uint32_t)got) return 0;
    if (!rep) return 1;
    if (!i2c_hid_decode_report(&dev->layout, dev->buf + 2,
                               rlen - 2, rep))
        return 0;
    rep->device_index = index;
    return 1;
}

int i2c_hid_poll(i2c_hid_report_t *rep)
{
    return i2c_hid_poll_device(0, rep);
}

#endif /* FISIX_HOST_TEST */
