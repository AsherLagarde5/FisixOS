/*
 * FisixOS BOOTNEXT.JSON serializer, strict bounded parser, and the
 * delete-before-boot state machine.  See bootnext.h for the schema and
 * the ordering contract.  Freestanding: no libc string functions, no
 * allocation.
 */
#include "bootnext.h"

/* ---- tiny local helpers (no libc) ---------------------------------- */

static void bn_zero(void *dst, size_t len)
{
    unsigned char *d = (unsigned char *)dst;
    size_t i;
    for (i = 0; i < len; i++) {
        d[i] = 0;
    }
}

static size_t bn_bounded_len(const char *s, size_t max)
{
    size_t i;
    for (i = 0; i < max; i++) {
        if (s[i] == '\0') {
            return i;
        }
    }
    return max; /* no terminator within the field */
}

static int bn_streq(const char *a, const char *b)
{
    size_t i = 0;
    while (a[i] != '\0' && b[i] != '\0') {
        if (a[i] != b[i]) {
            return 0;
        }
        i++;
    }
    return a[i] == b[i];
}

static void bn_set_err(char *err, size_t err_cap, const char *msg)
{
    size_t i;
    if (err == NULL || err_cap == 0) {
        return;
    }
    for (i = 0; i + 1 < err_cap && msg[i] != '\0'; i++) {
        err[i] = msg[i];
    }
    err[i] = '\0';
}

/* A field is valid when NUL-terminated inside its bound and free of
 * control characters (which strict JSON would have to escape and this
 * schema never needs). */
static int field_valid(const char *s, size_t max)
{
    size_t len = bn_bounded_len(s, max);
    size_t i;
    if (len >= max) {
        return 0;
    }
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7f) {
            return 0;
        }
    }
    return 1;
}

static int bootnext_valid(const bootnext_t *bn)
{
    int i;
    if (bn == NULL || bn->version != 1) {
        return 0;
    }
    if (bn->action != BN_ACTION_CHAINLOAD &&
        bn->action != BN_ACTION_LINUX_DIRECT) {
        return 0;
    }
    if (!field_valid(bn->label, BN_LABEL_MAX) ||
        !field_valid(bn->vendor, BN_VENDOR_MAX) ||
        !field_valid(bn->esp_guid, BN_GUID_MAX) ||
        !field_valid(bn->volume_label, BN_VENDOR_MAX) ||
        !field_valid(bn->loader, BN_PATH_MAX) ||
        !field_valid(bn->cmdline, BN_CMDLINE_MAX)) {
        return 0;
    }
    if (bn->loader[0] != '\\') {
        return 0;
    }
    if (bn->initrd_count < 0 || bn->initrd_count > BN_MAX_INITRD) {
        return 0;
    }
    for (i = 0; i < bn->initrd_count; i++) {
        if (!field_valid(bn->initrd[i], BN_PATH_MAX) ||
            bn->initrd[i][0] != '\\') {
            return 0;
        }
    }
    return 1;
}

/* ---- serializer ----------------------------------------------------- */

typedef struct {
    char *out;
    size_t cap;
    size_t len;
    int overflow;
} bn_writer_t;

static void wr_char(bn_writer_t *w, char c)
{
    if (w->len + 1 >= w->cap) { /* always keep room for the NUL */
        w->overflow = 1;
        return;
    }
    w->out[w->len++] = c;
}

static void wr_str(bn_writer_t *w, const char *s)
{
    size_t i;
    for (i = 0; s[i] != '\0'; i++) {
        wr_char(w, s[i]);
    }
}

/* Write a JSON string literal, escaping quote and backslash.  Control
 * characters were already rejected by validation. */
static void wr_json_string(bn_writer_t *w, const char *s)
{
    size_t i;
    wr_char(w, '"');
    for (i = 0; s[i] != '\0'; i++) {
        if (s[i] == '"' || s[i] == '\\') {
            wr_char(w, '\\');
        }
        wr_char(w, s[i]);
    }
    wr_char(w, '"');
}

int bn_serialize(const bootnext_t *bn, char *out, size_t cap,
                 size_t *out_len)
{
    bn_writer_t w;
    int i;

    if (out == NULL || cap == 0) {
        return BN_EINVAL;
    }
    if (!bootnext_valid(bn)) {
        return BN_EINVAL;
    }
    w.out = out;
    w.cap = cap;
    w.len = 0;
    w.overflow = 0;

    wr_str(&w, "{\"version\":1,\"action\":");
    wr_json_string(&w, bn->action == BN_ACTION_LINUX_DIRECT
                           ? "linux-direct"
                           : "chainload");
    wr_str(&w, ",\"label\":");
    wr_json_string(&w, bn->label);
    wr_str(&w, ",\"vendor\":");
    wr_json_string(&w, bn->vendor);
    wr_str(&w, ",\"esp_guid\":");
    wr_json_string(&w, bn->esp_guid);
    wr_str(&w, ",\"volume_label\":");
    wr_json_string(&w, bn->volume_label);
    wr_str(&w, ",\"loader\":");
    wr_json_string(&w, bn->loader);
    wr_str(&w, ",\"cmdline\":");
    wr_json_string(&w, bn->cmdline);
    wr_str(&w, ",\"initrd\":[");
    for (i = 0; i < bn->initrd_count; i++) {
        if (i > 0) {
            wr_char(&w, ',');
        }
        wr_json_string(&w, bn->initrd[i]);
    }
    wr_str(&w, "]}");

    if (w.overflow || w.len > BN_MAX_JSON) {
        return BN_ENOSPC;
    }
    out[w.len] = '\0';
    if (out_len != NULL) {
        *out_len = w.len;
    }
    return BN_OK;
}

/* ---- parser --------------------------------------------------------- */

typedef struct {
    const char *s;
    size_t len;
    size_t pos;
} bn_parser_t;

static void skip_ws(bn_parser_t *p)
{
    while (p->pos < p->len) {
        char c = p->s[p->pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            p->pos++;
        } else {
            break;
        }
    }
}

static int expect_char(bn_parser_t *p, char want)
{
    skip_ws(p);
    if (p->pos < p->len && p->s[p->pos] == want) {
        p->pos++;
        return 1;
    }
    return 0;
}

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/*
 * Parse one JSON string into dst (capacity max, including terminator).
 * Strict: unescaped control characters, malformed escapes, lone
 * surrogates, \u0000 and overlong fields are all rejected.  Decoded
 * control characters are rejected too, matching the serializer.
 */
static int parse_string(bn_parser_t *p, char *dst, size_t max)
{
    size_t out = 0;

    skip_ws(p);
    if (p->pos >= p->len || p->s[p->pos] != '"') {
        return 0;
    }
    p->pos++;
    for (;;) {
        unsigned char c;
        unsigned long cp;

        if (p->pos >= p->len) {
            return 0; /* unterminated string */
        }
        c = (unsigned char)p->s[p->pos++];
        if (c == '"') {
            break;
        }
        if (c < 0x20) {
            return 0; /* unescaped control character */
        }
        if (c == '\\') {
            char esc;
            if (p->pos >= p->len) {
                return 0;
            }
            esc = p->s[p->pos++];
            switch (esc) {
            case '"': cp = '"'; break;
            case '\\': cp = '\\'; break;
            case '/': cp = '/'; break;
            case 'b': cp = '\b'; break;
            case 'f': cp = '\f'; break;
            case 'n': cp = '\n'; break;
            case 'r': cp = '\r'; break;
            case 't': cp = '\t'; break;
            case 'u': {
                int j;
                cp = 0;
                for (j = 0; j < 4; j++) {
                    int hv;
                    if (p->pos >= p->len) {
                        return 0;
                    }
                    hv = hex_value(p->s[p->pos++]);
                    if (hv < 0) {
                        return 0;
                    }
                    cp = (cp << 4) | (unsigned long)hv;
                }
                if (cp >= 0xd800 && cp <= 0xdfff) {
                    return 0; /* lone surrogate: strict v1 rejects */
                }
                break;
            }
            default:
                return 0; /* malformed escape */
            }
        } else {
            cp = c;
        }
        if (cp < 0x20 || cp == 0x7f) {
            return 0; /* decoded control character */
        }
        /* Encode the code point as UTF-8 (raw input bytes >= 0x80 pass
         * through unchanged one at a time, preserving UTF-8 text). */
        if (cp < 0x80) {
            if (out + 1 >= max) {
                return 0; /* oversized field */
            }
            dst[out++] = (char)cp;
        } else if (cp < 0x800) {
            if (out + 2 >= max) {
                return 0;
            }
            dst[out++] = (char)(0xc0 | (cp >> 6));
            dst[out++] = (char)(0x80 | (cp & 0x3f));
        } else {
            if (out + 3 >= max) {
                return 0;
            }
            dst[out++] = (char)(0xe0 | (cp >> 12));
            dst[out++] = (char)(0x80 | ((cp >> 6) & 0x3f));
            dst[out++] = (char)(0x80 | (cp & 0x3f));
        }
    }
    dst[out] = '\0';
    return 1;
}

/* Parse the version number: a plain non-negative integer, no sign, no
 * fraction/exponent, no leading zeros. */
static int parse_version(bn_parser_t *p, int *out_version)
{
    long value = 0;
    int digits = 0;

    skip_ws(p);
    if (p->pos < p->len && p->s[p->pos] == '0') {
        p->pos++;
        digits = 1;
        if (p->pos < p->len && p->s[p->pos] >= '0' &&
            p->s[p->pos] <= '9') {
            return 0; /* leading zero */
        }
    } else {
        while (p->pos < p->len && p->s[p->pos] >= '0' &&
               p->s[p->pos] <= '9') {
            value = value * 10 + (p->s[p->pos] - '0');
            if (value > 1000000L) {
                return 0;
            }
            p->pos++;
            digits++;
        }
    }
    if (digits == 0) {
        return 0;
    }
    *out_version = (int)value;
    return 1;
}

enum bn_key {
    KEY_VERSION = 1 << 0,
    KEY_ACTION = 1 << 1,
    KEY_LABEL = 1 << 2,
    KEY_VENDOR = 1 << 3,
    KEY_ESP_GUID = 1 << 4,
    KEY_VOLUME_LABEL = 1 << 5,
    KEY_LOADER = 1 << 6,
    KEY_CMDLINE = 1 << 7,
    KEY_INITRD = 1 << 8
};

int bn_parse(const char *json, size_t len, bootnext_t *out)
{
    bn_parser_t p;
    int seen = 0;
    int first = 1;

    if (json == NULL || out == NULL) {
        return BN_EINVAL;
    }
    bn_zero(out, sizeof(*out));
    if (len == 0 || len > BN_MAX_JSON) {
        return BN_EPARSE;
    }
    p.s = json;
    p.len = len;
    p.pos = 0;

    if (!expect_char(&p, '{')) {
        return BN_EPARSE;
    }
    for (;;) {
        char key[32];
        int key_bit = 0;

        skip_ws(&p);
        if (first && p.pos < p.len && p.s[p.pos] == '}') {
            p.pos++;
            break; /* empty object: required-key check rejects it */
        }
        first = 0;
        if (!parse_string(&p, key, sizeof(key))) {
            return BN_EPARSE;
        }
        if (!expect_char(&p, ':')) {
            return BN_EPARSE;
        }

        if (bn_streq(key, "version")) {
            key_bit = KEY_VERSION;
            if ((seen & key_bit) != 0 ||
                !parse_version(&p, &out->version)) {
                return BN_EPARSE;
            }
        } else if (bn_streq(key, "action")) {
            char action[32];
            key_bit = KEY_ACTION;
            if ((seen & key_bit) != 0 ||
                !parse_string(&p, action, sizeof(action))) {
                return BN_EPARSE;
            }
            if (bn_streq(action, "chainload")) {
                out->action = BN_ACTION_CHAINLOAD;
            } else if (bn_streq(action, "linux-direct")) {
                out->action = BN_ACTION_LINUX_DIRECT;
            } else {
                return BN_EPARSE; /* unknown action */
            }
        } else if (bn_streq(key, "label")) {
            key_bit = KEY_LABEL;
            if ((seen & key_bit) != 0 ||
                !parse_string(&p, out->label, BN_LABEL_MAX)) {
                return BN_EPARSE;
            }
        } else if (bn_streq(key, "vendor")) {
            key_bit = KEY_VENDOR;
            if ((seen & key_bit) != 0 ||
                !parse_string(&p, out->vendor, BN_VENDOR_MAX)) {
                return BN_EPARSE;
            }
        } else if (bn_streq(key, "esp_guid")) {
            key_bit = KEY_ESP_GUID;
            if ((seen & key_bit) != 0 ||
                !parse_string(&p, out->esp_guid, BN_GUID_MAX)) {
                return BN_EPARSE;
            }
        } else if (bn_streq(key, "volume_label")) {
            key_bit = KEY_VOLUME_LABEL;
            if ((seen & key_bit) != 0 ||
                !parse_string(&p, out->volume_label, BN_VENDOR_MAX)) {
                return BN_EPARSE;
            }
        } else if (bn_streq(key, "loader")) {
            key_bit = KEY_LOADER;
            if ((seen & key_bit) != 0 ||
                !parse_string(&p, out->loader, BN_PATH_MAX)) {
                return BN_EPARSE;
            }
        } else if (bn_streq(key, "cmdline")) {
            key_bit = KEY_CMDLINE;
            if ((seen & key_bit) != 0 ||
                !parse_string(&p, out->cmdline, BN_CMDLINE_MAX)) {
                return BN_EPARSE;
            }
        } else if (bn_streq(key, "initrd")) {
            key_bit = KEY_INITRD;
            if ((seen & key_bit) != 0) {
                return BN_EPARSE;
            }
            if (!expect_char(&p, '[')) {
                return BN_EPARSE;
            }
            skip_ws(&p);
            if (p.pos < p.len && p.s[p.pos] == ']') {
                p.pos++;
            } else {
                for (;;) {
                    if (out->initrd_count >= BN_MAX_INITRD) {
                        return BN_EPARSE;
                    }
                    if (!parse_string(
                            &p, out->initrd[out->initrd_count],
                            BN_PATH_MAX)) {
                        return BN_EPARSE;
                    }
                    out->initrd_count++;
                    if (expect_char(&p, ',')) {
                        continue;
                    }
                    if (expect_char(&p, ']')) {
                        break;
                    }
                    return BN_EPARSE;
                }
            }
        } else {
            return BN_EPARSE; /* unknown key: strict v1 */
        }
        seen |= key_bit;

        if (expect_char(&p, ',')) {
            continue;
        }
        if (expect_char(&p, '}')) {
            break;
        }
        return BN_EPARSE;
    }

    skip_ws(&p);
    if (p.pos != p.len) {
        return BN_EPARSE; /* trailing garbage */
    }
    if ((seen & (KEY_VERSION | KEY_ACTION | KEY_LOADER)) !=
        (KEY_VERSION | KEY_ACTION | KEY_LOADER)) {
        return BN_EPARSE; /* missing required key */
    }
    if (!bootnext_valid(out)) {
        return BN_EPARSE; /* unknown version, bad path, ... */
    }
    return BN_OK;
}

/* ---- delete-before-boot state machine ------------------------------- */

int bn_process(void *ctx, const bn_ops_t *ops, bootnext_t *out_parsed,
               char *err, size_t err_cap)
{
    /* One byte past the cap so an exactly-oversized file is seen. */
    char buf[BN_MAX_JSON + 1];
    size_t file_len = 0;
    bootnext_t parsed;
    int rc;

    if (out_parsed != NULL) {
        bn_zero(out_parsed, sizeof(*out_parsed));
    }
    bn_set_err(err, err_cap, "");
    if (ops == NULL || ops->read_file == NULL ||
        ops->delete_file == NULL || ops->verify_deleted == NULL ||
        ops->boot == NULL) {
        bn_set_err(err, err_cap, "BOOTNEXT: missing file operations");
        return BN_READ_ERROR;
    }

    rc = ops->read_file(ctx, buf, sizeof(buf), &file_len);
    if (rc == 1) {
        return BN_NONE; /* no file: normal menu */
    }
    if (rc != 0) {
        bn_set_err(err, err_cap, "BOOTNEXT.JSON could not be read");
        return BN_READ_ERROR;
    }

    if (file_len > BN_MAX_JSON ||
        bn_parse(buf, file_len, &parsed) != BN_OK) {
        /* Invalid or oversized: delete it, never guess, never boot. */
        if (ops->delete_file(ctx) != 0 ||
            ops->verify_deleted(ctx) != 0) {
            bn_set_err(err, err_cap,
                       "Invalid BOOTNEXT.JSON could not be deleted");
            return BN_DELETE_FAILED;
        }
        bn_set_err(err, err_cap, "Invalid BOOTNEXT.JSON was deleted");
        return BN_INVALID_DELETED;
    }
    if (out_parsed != NULL) {
        *out_parsed = parsed;
    }

    /* Delete, verify gone, and only then boot: exactly this order, so
     * a failing entry can never reboot-loop. */
    if (ops->delete_file(ctx) != 0) {
        bn_set_err(err, err_cap,
                   "BOOTNEXT.JSON could not be deleted; not booting it");
        return BN_DELETE_FAILED;
    }
    if (ops->verify_deleted(ctx) != 0) {
        bn_set_err(err, err_cap,
                   "BOOTNEXT.JSON still present after delete; "
                   "not booting it");
        return BN_DELETE_FAILED;
    }
    if (ops->boot(ctx, &parsed) != 0) {
        bn_set_err(err, err_cap,
                   "BOOTNEXT entry failed to boot; file already deleted");
        return BN_BOOT_FAILED;
    }
    return BN_BOOTED;
}
