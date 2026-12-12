/* apk.c - Android APK inspector for Rebound OS.
 *
 * Parses an APK (ZIP + binary AndroidManifest.xml) and reports
 * what Rebound OS needs to know about an Android 13 app. See
 * apk.h for the honest scope: inspection only, no app executes
 * yet (no ART, no framework, no Binder — docs/ANDROID13.md).
 *
 * Freestanding: no libc, no heap. All state is static. String
 * and memory helpers are local (the kernel has no libc string.h),
 * the same pattern as deb.c. The ZIP DEFLATE path reuses the
 * existing RFC 1951 decoder (deb_inflate.c).
 *
 * Formats (public, clean-room from the documented formats):
 * - ZIP: End Of Central Directory record, central directory,
 *   local file headers. Method 0 = stored, 8 = deflated.
 * - AXML: 0x0003 file magic, 0x0001 string pool (UTF-8 or
 *   UTF-16), 0x0102 start element / 0x0103 end element chunks.
 *   Element attrExt: ns @16, name @20, attributeStart @24,
 *   attributeSize @26, attributeCount @28; attributes start at
 *   chunk+16+attributeStart. Attribute entry (16 bytes): ns,
 *   name, rawValue, Res_value(size, res0, dataType, data).
 */
#include "apk.h"
#include "deb_inflate.h"

/* ---------- local helpers (no libc) ---------- */
static uint32_t a_strlen(const char *s)
{
    uint32_t n = 0;
    while (s[n]) n++;
    return n;
}

static int a_strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static int a_strncmp(const char *a, const char *b, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        if (a[i] != b[i] || !a[i]) return (int)(unsigned char)a[i] - (int)(unsigned char)b[i];
    }
    return 0;
}

static void a_memcpy(uint8_t *d, const uint8_t *s, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) d[i] = s[i];
}

static void a_memset(uint8_t *d, uint8_t v, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) d[i] = v;
}

static char *a_strstr(const char *hay, const char *needle)
{
    uint32_t nl = a_strlen(needle), hl = a_strlen(hay), i;
    uint32_t j;
    if (!nl) return (char *)hay;
    if (nl > hl) return 0;
    for (i = 0; i + nl <= hl; i++) {
        for (j = 0; j < nl; j++) if (hay[i + j] != needle[j]) break;
        if (j == nl) return (char *)(hay + i);
    }
    return 0;
}

static void a_strcpy_cap(char *d, const char *s, uint32_t cap)
{
    uint32_t i = 0;
    if (!cap) return;
    while (i + 1 < cap && s[i]) { d[i] = s[i]; i++; }
    d[i] = 0;
}

static void a_strcat_cap(char *d, const char *s, uint32_t cap)
{
    uint32_t dl = a_strlen(d), i = 0;
    while (dl + i + 1 < cap && s[i]) { d[dl + i] = s[i]; i++; }
    d[dl + i] = 0;
}

/* decimal itoa, returns chars written (no NUL) */
static uint32_t a_itoa(int32_t v, char *buf)
{
    char tmp[16];
    uint32_t n = 0, i = 0;
    int neg = 0;
    if (v < 0) { neg = 1; v = -v; }
    if (v == 0) tmp[n++] = '0';
    while (v > 0) { tmp[n++] = (char)('0' + (v % 10)); v /= 10; }
    if (neg) buf[i++] = '-';
    while (n > 0) buf[i++] = tmp[--n];
    buf[i] = 0;
    return i;
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static int32_t rd32s(const uint8_t *p) { return (int32_t)rd32(p); }

/* ---------- static work buffers ----------
 * Strings live in one flat buffer with an offset table, not one
 * fixed slot per string: real manifests have 400+ strings
 * (Cortana: 470) and a fixed 128-byte slot each would waste BSS.
 * Total manifest string text is small (tens of KiB); 64 KiB of
 * flat storage plus 1024 offsets covers every APK seen so far. */
static uint8_t g_manifest[APK_MANIFEST_MAX];
static char g_str_data[APK_STRING_DATA_SIZE];
static uint32_t g_str_off[APK_MAX_STRINGS];
static uint32_t g_str_used;
static int g_string_count;

/* ---------- string pool ---------- */
/* Decode one length-prefixed length (AXML varint): 1 byte, or 2
 * bytes when the high bit is set. Returns value, advances *p. */
static uint32_t axml_read_len(const uint8_t *d, uint32_t *p, uint32_t end)
{
    uint32_t b;
    if (*p >= end) return 0;
    b = d[*p]; (*p)++;
    if (b & 0x80) {
        if (*p >= end) return 0;
        b = ((b & 0x7F) << 8) | d[*p]; (*p)++;
    }
    return b;
}

static int axml_parse_strings(const uint8_t *d, uint32_t off, uint32_t chunk_end)
{
    uint32_t count, flags, strings_start, i;
    int is_utf8;
    if (off + 28 > chunk_end) return APK_ERR_BAD_MANIFEST;
    count = rd32(d + off + 8);
    flags = rd32(d + off + 16);
    strings_start = rd32(d + off + 20);
    is_utf8 = (flags & 0x100) != 0;
    if (count > APK_MAX_STRINGS) count = APK_MAX_STRINGS;
    g_string_count = (int)count;
    g_str_used = 0;
    for (i = 0; i < count; i++) {
        uint32_t so, p, n = 0;
        char tmp[APK_MAX_STRING_LEN];
        if (off + 28 + 4 * i + 4 > chunk_end) return APK_ERR_BAD_MANIFEST;
        so = off + strings_start + rd32(d + off + 28 + 4 * i);
        tmp[0] = 0;
        if (so < chunk_end) {
            p = so;
            if (is_utf8) {
                uint32_t blen;
                (void)axml_read_len(d, &p, chunk_end); /* char count */
                blen = axml_read_len(d, &p, chunk_end); /* byte count */
                while (n + 1 < APK_MAX_STRING_LEN && n < blen && p < chunk_end) {
                    tmp[n++] = (char)d[p++];
                }
            } else {
                uint32_t clen;
                if (p + 2 <= chunk_end) {
                    clen = rd16(d + p); p += 2;
                    if (clen & 0x8000) {
                        if (p + 2 <= chunk_end) {
                            clen = ((clen & 0x7FFF) << 16) | rd16(d + p); p += 2;
                        } else {
                            clen = 0;
                        }
                    }
                    /* UTF-16 -> ASCII: low byte of each unit.
                     * Non-ASCII becomes '?' (manifest strings are
                     * ASCII in practice). */
                    while (n + 1 < APK_MAX_STRING_LEN && n < clen && p + 2 <= chunk_end) {
                        uint16_t ch = rd16(d + p); p += 2;
                        tmp[n++] = (char)((ch < 0x80) ? ch : '?');
                    }
                }
            }
        }
        tmp[n] = 0;
        /* Store into the flat buffer (truncate the whole string
         * if the buffer is nearly full — the tail is lost, but
         * parsing continues). */
        g_str_off[i] = g_str_used;
        if (g_str_used + n + 1 <= APK_STRING_DATA_SIZE) {
            a_memcpy((uint8_t *)g_str_data + g_str_used, (const uint8_t *)tmp, n + 1);
            g_str_used += n + 1;
        } else if (g_str_used < APK_STRING_DATA_SIZE) {
            g_str_data[g_str_used] = 0;
        }
    }
    return APK_OK;
}

static const char *axml_str(int32_t idx)
{
    if (idx < 0 || idx >= g_string_count) return "";
    return g_str_data + g_str_off[idx];
}

/* Resolve a typed attribute value to text. */
static void axml_value_text(const uint8_t *attr, char *buf, uint32_t cap)
{
    uint8_t dtype = attr[15];
    uint32_t data = rd32(attr + 16);
    int32_t raw = rd32s(attr + 8);
    buf[0] = 0;
    if (dtype == 0x03) { /* TYPE_STRING: index into string pool */
        a_strcpy_cap(buf, axml_str((int32_t)data), cap);
    } else if (dtype == 0x10 || dtype == 0x11) { /* INT_DEC / INT_HEX */
        a_itoa((int32_t)data, buf);
    } else if (dtype == 0x12) { /* INT_BOOLEAN */
        a_strcpy_cap(buf, data ? "true" : "false", cap);
    } else if (raw >= 0 && raw < g_string_count) {
        a_strcpy_cap(buf, axml_str(raw), cap);
    }
}

/* ---------- AXML element walk ---------- */
static int axml_parse(const uint8_t *d, uint32_t len, apk_info_t *out)
{
    uint32_t off = 8;
    int in_filter = 0;
    if (len < 8 || rd16(d) != 0x0003) return APK_ERR_BAD_MANIFEST;
    g_string_count = 0;
    while (off + 8 <= len) {
        uint16_t ctype = rd16(d + off);
        uint32_t size = rd32(d + off + 4);
        if (size < 8 || off + size > len) break;
        if (ctype == 0x0001) {
            int rc = axml_parse_strings(d, off, off + size);
            if (rc != APK_OK) return rc;
        } else if (ctype == 0x0102) { /* start element */
            int32_t name_idx = rd32s(d + off + 20);
            uint16_t attr_start = rd16(d + off + 24);
            uint16_t attr_size = rd16(d + off + 26);
            uint16_t attr_count = rd16(d + off + 28);
            const char *ename = axml_str(name_idx);
            uint32_t aoff = off + 16 + attr_start;
            uint16_t i;
            /* Collect the attributes we care about into locals. */
            char pkg[128] = {0}, vc[32] = {0}, vn[32] = {0};
            char ms[32] = {0}, ts[32] = {0}, aname[128] = {0};
            for (i = 0; i < attr_count; i++) {
                const uint8_t *at = d + aoff + (uint32_t)i * attr_size;
                int32_t a_ns, a_name_idx;
                char key[160], val[128];
                const char *ns_str;
                if (aoff + (uint32_t)i * attr_size + 20 > off + size) break;
                a_ns = rd32s(at);
                a_name_idx = rd32s(at + 4);
                axml_value_text(at, val, sizeof(val));
                if (a_ns >= 0 && a_ns < g_string_count) {
                    ns_str = axml_str(a_ns);
                    if (a_strcmp(ns_str, "http://schemas.android.com/apk/res/android") == 0)
                        ns_str = "android";
                    a_strcpy_cap(key, ns_str, sizeof(key));
                    a_strcat_cap(key, ":", sizeof(key));
                    a_strcat_cap(key, axml_str(a_name_idx), sizeof(key));
                } else {
                    a_strcpy_cap(key, axml_str(a_name_idx), sizeof(key));
                }
                if (a_strcmp(key, "package") == 0) a_strcpy_cap(pkg, val, sizeof(pkg));
                else if (a_strcmp(key, "android:versionCode") == 0) a_strcpy_cap(vc, val, sizeof(vc));
                else if (a_strcmp(key, "android:versionName") == 0) a_strcpy_cap(vn, val, sizeof(vn));
                else if (a_strcmp(key, "android:minSdkVersion") == 0) a_strcpy_cap(ms, val, sizeof(ms));
                else if (a_strcmp(key, "android:targetSdkVersion") == 0) a_strcpy_cap(ts, val, sizeof(ts));
                else if (a_strcmp(key, "android:name") == 0) a_strcpy_cap(aname, val, sizeof(aname));
            }
            if (a_strcmp(ename, "manifest") == 0) {
                int32_t v = 0, neg = 0;
                const char *p;
                a_strcpy_cap(out->package, pkg, sizeof(out->package));
                a_strcpy_cap(out->version_name, vn, sizeof(out->version_name));
                out->version_code = -1;
                if (vc[0]) {
                    p = vc; if (*p == '-') { neg = 1; p++; }
                    /* Saturate: a long digit run from a crafted
                       manifest must not overflow int and wrap. */
                    while (*p >= '0' && *p <= '9') { if (v < 100000000) v = v * 10 + (*p - '0'); p++; }
                    out->version_code = neg ? -v : v;
                }
            } else if (a_strcmp(ename, "uses-sdk") == 0) {
                int32_t v = 0;
                const char *p;
                out->min_sdk = -1; out->target_sdk = -1;
                if (ms[0]) {
                    p = ms; v = 0;
                    while (*p >= '0' && *p <= '9') { if (v < 100000000) v = v * 10 + (*p - '0'); p++; }
                    out->min_sdk = v;
                }
                if (ts[0]) {
                    p = ts; v = 0;
                    while (*p >= '0' && *p <= '9') { if (v < 100000000) v = v * 10 + (*p - '0'); p++; }
                    out->target_sdk = v;
                }
            } else if (a_strcmp(ename, "uses-permission") == 0) {
                if (aname[0] && out->perm_count < APK_MAX_PERMISSIONS)
                    a_strcpy_cap(out->permissions[out->perm_count++], aname, 96);
            } else if (a_strcmp(ename, "uses-feature") == 0) {
                if (aname[0] && out->feature_count < APK_MAX_FEATURES)
                    a_strcpy_cap(out->features[out->feature_count++], aname, 96);
            } else if (a_strcmp(ename, "uses-library") == 0) {
                if (aname[0] && out->lib_count < APK_MAX_LIBRARIES)
                    a_strcpy_cap(out->libraries[out->lib_count++], aname, 96);
            } else if (a_strcmp(ename, "activity") == 0 ||
                       a_strcmp(ename, "activity-alias") == 0) {
                if (aname[0] && out->activity_count < APK_MAX_ACTIVITIES) {
                    char *dst = out->activities[out->activity_count];
                    if (aname[0] == '.') {
                        a_strcpy_cap(dst, out->package, 128);
                        a_strcat_cap(dst, aname, 128);
                    } else {
                        a_strcpy_cap(dst, aname, 128);
                    }
                    out->activity_launcher[out->activity_count] = 0;
                    out->activity_count++;
                }
            } else if (a_strcmp(ename, "intent-filter") == 0) {
                in_filter = 1;
            } else if (a_strcmp(ename, "category") == 0 && in_filter) {
                if (a_strcmp(aname, "android.intent.category.LAUNCHER") == 0 &&
                    out->activity_count > 0)
                    out->activity_launcher[out->activity_count - 1] = 1;
            }
        } else if (ctype == 0x0103) { /* end element */
            int32_t name_idx = rd32s(d + off + 20);
            if (a_strcmp(axml_str(name_idx), "intent-filter") == 0)
                in_filter = 0;
        }
        off += size;
    }
    /* Play Services: any manifest string mentions GMS. */
    {
        int i;
        for (i = 0; i < g_string_count; i++) {
            if (a_strstr(axml_str(i), "com.google.android.gms")) {
                out->needs_play_services = 1;
                break;
            }
        }
    }
    return APK_OK;
}

/* ---------- ZIP ---------- */
typedef struct {
    uint32_t local_off;
    uint32_t comp_size;
    uint32_t uncomp_size;
    uint16_t method;
} apk_zip_entry_t;

/* Find an entry by exact name in the central directory. */
static int apk_zip_find(const uint8_t *data, uint32_t len, const char *name,
                        apk_zip_entry_t *ent, int *found_dex, int *found_manifest,
                        apk_info_t *out)
{
    uint32_t i, cd_off, cd_end, scan_start, eocd = 0;
    uint16_t cd_count = 0;
    int eocd_found = 0;
    if (len < 22) return APK_ERR_BAD_ZIP;
    scan_start = len > 65557 ? len - 65557 : 0;
    for (i = len - 22 + 1; i-- > scan_start;) {
        if (rd32(data + i) == 0x06054b50) { eocd = i; eocd_found = 1; break; }
        if (i == scan_start) break;
    }
    if (!eocd_found) return APK_ERR_BAD_ZIP;
    cd_count = rd16(data + eocd + 10);
    cd_off = rd32(data + eocd + 16);
    cd_end = cd_off + rd32(data + eocd + 12);
    if (cd_end > len) cd_end = len;
    *found_dex = 0; *found_manifest = 0;
    a_memset((uint8_t *)ent, 0, sizeof(*ent));
    i = cd_off;
    while (i + 46 <= cd_end) {
        uint32_t name_len, extra_len, comment_len, rec_len;
        const uint8_t *nm;
        if (rd32(data + i) != 0x02014b50) break;
        name_len = rd16(data + i + 28);
        extra_len = rd16(data + i + 30);
        comment_len = rd16(data + i + 32);
        rec_len = 46 + name_len + extra_len + comment_len;
        nm = data + i + 46;
        if (i + rec_len > cd_end) break;
        /* .dex anywhere in the archive */
        if (name_len >= 4 && a_strncmp((const char *)nm + name_len - 4, ".dex", 4) == 0)
            *found_dex = 1;
        /* native libs: lib/<abi>/xxx.so */
        if (name_len > 4 && a_strncmp((const char *)nm, "lib/", 4) == 0 &&
            a_strncmp((const char *)nm + name_len - 3, ".so", 3) == 0) {
            uint32_t j = 4, abi_len = 0;
            char abi[16];
            while (j < name_len && nm[j] != '/' && abi_len < 15)
                abi[abi_len++] = (char)nm[j++];
            abi[abi_len] = 0;
            if (abi_len > 0 && out->abi_count < APK_MAX_ABIS) {
                int k, dup = 0;
                for (k = 0; k < out->abi_count; k++)
                    if (a_strcmp(out->abis[k], abi) == 0) dup = 1;
                if (!dup) a_strcpy_cap(out->abis[out->abi_count++], abi, 16);
            }
        }
        if (name_len == 19 && a_strncmp((const char *)nm, "AndroidManifest.xml", 19) == 0) {
            *found_manifest = 1;
            ent->method = rd16(data + i + 10);
            ent->comp_size = rd32(data + i + 20);
            ent->uncomp_size = rd32(data + i + 24);
            ent->local_off = rd32(data + i + 42);
        }
        (void)name;
        i += rec_len;
    }
    (void)cd_count;
    return APK_OK;
}

/* Extract the manifest entry into g_manifest. Returns APK_OK or error. */
static int apk_extract_entry(const uint8_t *data, uint32_t len,
                             const apk_zip_entry_t *ent,
                             uint8_t *out, uint32_t cap, uint32_t *out_len)
{
    uint32_t lh = ent->local_off;
    uint32_t name_len, extra_len, data_off;
    if (lh + 30 > len || rd32(data + lh) != 0x04034b50) return APK_ERR_BAD_ZIP;
    name_len = rd16(data + lh + 26);
    extra_len = rd16(data + lh + 28);
    data_off = lh + 30 + name_len + extra_len;
    if (data_off + ent->comp_size > len) return APK_ERR_BAD_ZIP;
    if (ent->uncomp_size > cap) return APK_ERR_TOO_BIG;
    if (ent->method == 0) {
        a_memcpy(out, data + data_off, ent->comp_size);
        *out_len = ent->comp_size;
        return APK_OK;
    }
    if (ent->method == 8) {
        uint32_t got = 0;
        int rc = deb_inflate(data + data_off, ent->comp_size,
                             out, cap, &got);
        if (rc != 0) return APK_ERR_BAD_MANIFEST;
        *out_len = got;
        return APK_OK;
    }
    return APK_ERR_BAD_MANIFEST; /* unknown compression method */
}

static int apk_extract_manifest(const uint8_t *data, uint32_t len,
                                const apk_zip_entry_t *ent, uint32_t *out_len)
{
    return apk_extract_entry(data, len, ent, g_manifest,
                             APK_MANIFEST_MAX, out_len);
}

/* Find any entry by exact name in the central directory. */
static int apk_zip_find_named(const uint8_t *data, uint32_t len,
                              const char *name, apk_zip_entry_t *ent)
{
    uint32_t i, cd_off, cd_end, scan_start, eocd = 0;
    uint32_t name_len_want = a_strlen(name);
    int eocd_found = 0;
    if (len < 22 || !name) return APK_ERR_BAD_ZIP;
    scan_start = len > 65557 ? len - 65557 : 0;
    for (i = len - 22 + 1; i-- > scan_start;) {
        if (rd32(data + i) == 0x06054b50) { eocd = i; eocd_found = 1; break; }
        if (i == scan_start) break;
    }
    if (!eocd_found) return APK_ERR_BAD_ZIP;
    cd_off = rd32(data + eocd + 16);
    cd_end = cd_off + rd32(data + eocd + 12);
    if (cd_end > len) cd_end = len;
    i = cd_off;
    while (i + 46 <= cd_end) {
        uint32_t name_len, extra_len, comment_len, rec_len;
        const uint8_t *nm;
        if (rd32(data + i) != 0x02014b50) break;
        name_len = rd16(data + i + 28);
        extra_len = rd16(data + i + 30);
        comment_len = rd16(data + i + 32);
        rec_len = 46 + name_len + extra_len + comment_len;
        nm = data + i + 46;
        if (i + rec_len > cd_end) break;
        if (name_len == name_len_want &&
            a_strncmp((const char *)nm, name, name_len) == 0) {
            ent->method = rd16(data + i + 10);
            ent->comp_size = rd32(data + i + 20);
            ent->uncomp_size = rd32(data + i + 24);
            ent->local_off = rd32(data + i + 42);
            return APK_OK;
        }
        i += rec_len;
    }
    return APK_ERR_NO_FILE;
}

int apk_extract_file(const uint8_t *data, uint32_t len, const char *name,
                     uint8_t *out, uint32_t cap, uint32_t *out_len)
{
    apk_zip_entry_t ent;
    int rc;
    if (!data || !len || !name || !out || !cap || !out_len)
        return APK_ERR_BAD_ARG;
    a_memset((uint8_t *)&ent, 0, sizeof(ent));
    rc = apk_zip_find_named(data, len, name, &ent);
    if (rc != APK_OK) return rc;
    return apk_extract_entry(data, len, &ent, out, cap, out_len);
}

/* ---------- public API ---------- */
int apk_parse(const uint8_t *data, uint32_t len, apk_info_t *out)
{
    apk_zip_entry_t ent;
    int found_dex = 0, found_manifest = 0, rc;
    uint32_t mlen = 0;
    if (!data || !len || !out) return APK_ERR_BAD_ARG;
    a_memset((uint8_t *)out, 0, sizeof(*out));
    out->version_code = -1;
    out->min_sdk = -1;
    out->target_sdk = -1;
    rc = apk_zip_find(data, len, "AndroidManifest.xml", &ent,
                      &found_dex, &found_manifest, out);
    if (rc != APK_OK) return rc;
    out->has_dex = found_dex;
    out->has_manifest = found_manifest;
    if (!found_manifest) return APK_ERR_NO_MANIFEST;
    rc = apk_extract_manifest(data, len, &ent, &mlen);
    if (rc != APK_OK) return rc;
    return axml_parse(g_manifest, mlen, out);
}

apk_verdict_t apk_assess(const apk_info_t *info)
{
    if (!info || !info->has_manifest) return APK_VERDICT_BAD;
    if (info->min_sdk > APK_ANDROID13_API) return APK_VERDICT_TOO_NEW;
    if (info->needs_play_services) return APK_VERDICT_NEEDS_PLAY_SERVICES;
    if (info->abi_count > 0) return APK_VERDICT_NEEDS_NATIVE_ABI;
    if (!info->has_dex) return APK_VERDICT_NO_DEX;
    return APK_VERDICT_CANDIDATE;
}

const char *apk_verdict_str(apk_verdict_t v)
{
    switch (v) {
    case APK_VERDICT_CANDIDATE: return "CANDIDATE";
    case APK_VERDICT_NEEDS_PLAY_SERVICES: return "NEEDS_PLAY_SERVICES";
    case APK_VERDICT_NEEDS_NATIVE_ABI: return "NEEDS_NATIVE_ABI";
    case APK_VERDICT_TOO_NEW: return "TOO_NEW";
    case APK_VERDICT_NO_DEX: return "NO_DEX";
    case APK_VERDICT_PLAYEMU_COVERED: return "PLAYEMU_COVERED";
    default: return "BAD";
    }
}

void apk_describe(const apk_info_t *info, char *buf, uint32_t cap)
{
    char num[16];
    if (!info || !buf || !cap) return;
    buf[0] = 0;
    a_strcpy_cap(buf, info->package[0] ? info->package : "(no package)", cap);
    a_strcat_cap(buf, " v", cap);
    a_strcat_cap(buf, info->version_name[0] ? info->version_name : "?", cap);
    a_strcat_cap(buf, " (code ", cap);
    a_itoa(info->version_code, num); a_strcat_cap(buf, num, cap);
    a_strcat_cap(buf, ") minSdk ", cap);
    a_itoa(info->min_sdk, num); a_strcat_cap(buf, num, cap);
    a_strcat_cap(buf, " targetSdk ", cap);
    a_itoa(info->target_sdk, num); a_strcat_cap(buf, num, cap);
    if (info->has_dex) a_strcat_cap(buf, " [dex]", cap);
    if (info->abi_count > 0) {
        int i;
        a_strcat_cap(buf, " [native:", cap);
        for (i = 0; i < info->abi_count; i++) {
            if (i) a_strcat_cap(buf, ",", cap);
            a_strcat_cap(buf, info->abis[i], cap);
        }
        a_strcat_cap(buf, "]", cap);
    }
    if (info->needs_play_services) a_strcat_cap(buf, " [gms]", cap);
    a_strcat_cap(buf, " -> ", cap);
    a_strcat_cap(buf, apk_verdict_str(apk_assess(info)), cap);
}
