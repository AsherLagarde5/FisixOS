#include "hid_gamepad.h"

/* HID short-item parser. Global state (usage page, logical
   min/max, report size/count, report ID) persists across
   items; local state (usages, usage min/max) clears after
   each main item. Bit offset advances only on Input items
   for the report ID currently selected, which is the common
   single-report gamepad shape; fields under a different
   report ID than the first gamepad report are ignored. */

static int32_t sign_extend(uint32_t val, uint32_t size_bytes)
{
    if (size_bytes == 1 && (val & 0x80u)) return (int32_t)val - 0x100;
    if (size_bytes == 2 && (val & 0x8000u)) return (int32_t)val - 0x10000;
    return (int32_t)val;
}

int hid_gamepad_parse(const uint8_t *desc, uint32_t len,
                      hid_gamepad_layout_t *out)
{
    uint32_t i;
    uint32_t usage_page = 0, report_size = 0, report_count = 0;
    int32_t logical_min = 0, logical_max = 0;
    uint32_t usages[32];
    uint32_t usage_pages[32];
    uint32_t n_usages = 0;
    int has_usage_minmax = 0;
    uint32_t usage_min = 0, usage_max = 0;
    int bit_offset = 0;
    int seen_report_id = 0;
    uint8_t cur_report_id = 0;

    if (!out) return 0;
    out->is_gamepad = 0;
    out->has_report_id = 0;
    out->report_id = 0;
    out->x_bit = out->y_bit = out->hat_bit = -1;
    out->x_size = out->y_size = out->hat_size = 0;
    out->x_logical_min = out->x_logical_max = 0;
    out->y_logical_min = out->y_logical_max = 0;
    out->button_count = 0;
    for (i = 0; i < 16; i++) out->button_bit[i] = -1;
    if (!desc || len == 0) return 0;

    for (i = 0; i < len;) {
        uint8_t b = desc[i];
        uint32_t sz, type, tag, val = 0, k;
        if (b == 0xFE) { /* long item: skip size + tag + data */
            if (i + 2 >= len) break;
            i += 3u + desc[i + 1];
            continue;
        }
        sz = b & 3u;
        if (sz == 3) sz = 4;
        type = (b >> 2) & 3u;
        tag = (b >> 4) & 0xFu;
        if (i + 1 + sz > len) break;
        for (k = 0; k < sz; k++)
            val |= (uint32_t)desc[i + 1 + k] << (8 * k);
        i += 1 + sz;

        if (type == 1) { /* global */
            switch (tag) {
            case 0: usage_page = val; break;
            case 1: logical_min = sign_extend(val, sz); break;
            case 2: logical_max = sign_extend(val, sz); break;
            case 7: report_size = val; break;
            case 8: /* Report ID */
                cur_report_id = (uint8_t)val;
                if (!seen_report_id) {
                    seen_report_id = 1;
                    out->has_report_id = 1;
                    out->report_id = cur_report_id;
                    bit_offset = 8; /* byte 0 carries the ID */
                }
                break;
            case 9: report_count = val; break;
            default: break;
            }
        } else if (type == 2) { /* local */
            switch (tag) {
            case 0: /* Usage */
                if (usage_page == 1 && (val == 0x04 || val == 0x05))
                    out->is_gamepad = 1;
                if (n_usages < 32) {
                    usages[n_usages] = val;
                    usage_pages[n_usages] = usage_page;
                    n_usages++;
                }
                break;
            case 1: usage_min = val; has_usage_minmax = 1; break;
            case 2: usage_max = val; has_usage_minmax = 1; break;
            default: break;
            }
        } else if (type == 0) { /* main */
            if (tag == 8) { /* Input */
                int this_report = !out->has_report_id ||
                                  cur_report_id == out->report_id;
                uint32_t field;
                for (field = 0; field < report_count; field++) {
                    uint32_t page, usage;
                    int have_usage = 0;
                    if (field < n_usages) {
                        page = usage_pages[field];
                        usage = usages[field];
                        have_usage = 1;
                    } else if (has_usage_minmax &&
                               usage_min + field <= usage_max) {
                        page = usage_page;
                        usage = usage_min + field;
                        have_usage = 1;
                    } else {
                        page = 0; usage = 0;
                    }
                    if (this_report && have_usage && !(val & 1u)) {
                        /* val bit 0 = Constant; skip constants. */
                        if (page == 1 && usage == 0x30 && out->x_bit < 0) {
                            out->x_bit = bit_offset;
                            out->x_size = report_size;
                            out->x_logical_min = logical_min;
                            out->x_logical_max = logical_max;
                        } else if (page == 1 && usage == 0x31 &&
                                   out->y_bit < 0) {
                            out->y_bit = bit_offset;
                            out->y_size = report_size;
                            out->y_logical_min = logical_min;
                            out->y_logical_max = logical_max;
                        } else if (page == 1 && usage == 0x39 &&
                                   out->hat_bit < 0) {
                            out->hat_bit = bit_offset;
                            out->hat_size = report_size;
                        } else if (page == 9 && usage >= 1 && usage <= 16) {
                            if (out->button_bit[usage - 1] < 0) {
                                out->button_bit[usage - 1] = bit_offset;
                                out->button_count++;
                            }
                        }
                    }
                    if (this_report)
                        bit_offset += (int)report_size;
                }
            }
            /* Local state clears after every main item. */
            n_usages = 0;
            has_usage_minmax = 0;
        }
    }
    return out->is_gamepad;
}

static int read_bits(const uint8_t *report, uint32_t len,
                     int bit, uint32_t size, uint32_t *out)
{
    uint32_t v = 0, k;
    if (bit < 0 || size == 0 || size > 32) return 0;
    if ((uint32_t)bit + size > len * 8u) return 0;
    for (k = 0; k < size; k++) {
        uint32_t pos = (uint32_t)bit + k;
        if (report[pos / 8] & (1u << (pos % 8)))
            v |= 1u << k;
    }
    *out = v;
    return 1;
}

static int32_t axis_value(uint32_t raw, uint32_t size,
                          int32_t logical_min)
{
    /* Signed axes declare a negative logical minimum; the raw
       field is two's complement at its declared size. */
    if (logical_min < 0 && size > 0 && size < 32 &&
        (raw & (1u << (size - 1))))
        return (int32_t)raw - (int32_t)(1u << size);
    return (int32_t)raw;
}

int hid_gamepad_decode(const hid_gamepad_layout_t *layout,
                       const uint8_t *report, uint32_t len,
                       hid_gamepad_state_t *out)
{
    uint32_t raw;
    int i;
    if (!layout || !report || !out || len == 0) return 0;
    if (layout->has_report_id && report[0] != layout->report_id)
        return 0;
    out->x = 0; out->y = 0;
    out->has_x = 0; out->has_y = 0;
    out->hat = -1;
    out->buttons = 0;
    if (read_bits(report, len, layout->x_bit, layout->x_size, &raw)) {
        out->x = axis_value(raw, layout->x_size, layout->x_logical_min);
        out->has_x = 1;
    }
    if (read_bits(report, len, layout->y_bit, layout->y_size, &raw)) {
        out->y = axis_value(raw, layout->y_size, layout->y_logical_min);
        out->has_y = 1;
    }
    if (read_bits(report, len, layout->hat_bit, layout->hat_size, &raw)) {
        /* Hat values 0..7 are directions; 8+ (or the logical
           max on some pads) means centred. */
        out->hat = raw <= 7 ? (int)raw : -1;
    }
    for (i = 0; i < 16; i++) {
        if (read_bits(report, len, layout->button_bit[i], 1, &raw) && raw)
            out->buttons |= 1u << i;
    }
    return 1;
}

int hid_gamepad_axis_percent(int32_t value, int32_t logical_min,
                             int32_t logical_max)
{
    int32_t range, centred, half;
    if (logical_max <= logical_min) return 0;
    if (value < logical_min) value = logical_min;
    if (value > logical_max) value = logical_max;
    range = logical_max - logical_min;
    centred = value - logical_min;          /* 0..range */
    half = range / 2;
    if (half == 0) return 0;
    return (int)((centred - half) * 100 / half);
}
