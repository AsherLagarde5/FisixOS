/*
 * install_image.c -- see install_image.h.
 *
 * Freestanding-compatible: only <stdint.h>/<stddef.h> via the header,
 * own byte helpers, no malloc, no printf, no libc string calls.
 */
#include "install_image.h"

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static void ii_memcpy(void *dst, const void *src, size_t len)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    size_t i;
    for (i = 0; i < len; i++)
        d[i] = s[i];
}

static void ii_memset(void *dst, uint8_t value, size_t len)
{
    uint8_t *d = (uint8_t *)dst;
    size_t i;
    for (i = 0; i < len; i++)
        d[i] = value;
}

static int ii_memcmp(const void *a, const void *b, size_t len)
{
    const uint8_t *x = (const uint8_t *)a;
    const uint8_t *y = (const uint8_t *)b;
    size_t i;
    for (i = 0; i < len; i++) {
        if (x[i] != y[i])
            return x[i] < y[i] ? -1 : 1;
    }
    return 0;
}

static uint32_t ii_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t ii_rd64(const uint8_t *p)
{
    return (uint64_t)ii_rd32(p) | ((uint64_t)ii_rd32(p + 4) << 32);
}

static void ii_wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void ii_wr64(uint8_t *p, uint64_t v)
{
    ii_wr32(p, (uint32_t)v);
    ii_wr32(p + 4, (uint32_t)(v >> 32));
}

static size_t ii_strlen(const char *s, size_t cap)
{
    size_t i = 0;
    while (i < cap && s[i] != '\0')
        i++;
    return i;
}

/* ------------------------------------------------------------------ */
/* CRC-32 (IEEE, reflected)                                            */
/* ------------------------------------------------------------------ */

uint32_t ii_crc32(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;
    int bit;
    if (data == NULL)
        return 0;
    for (i = 0; i < len; i++) {
        crc ^= data[i];
        for (bit = 0; bit < 8; bit++)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
    }
    return crc ^ 0xFFFFFFFFu;
}

/* ------------------------------------------------------------------ */
/* SHA-256                                                             */
/* ------------------------------------------------------------------ */

static const uint32_t ii_sha256_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

#define II_ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void ii_sha256_block(ii_sha256_t *ctx, const uint8_t *block)
{
    uint32_t w[64];
    uint32_t a, b, c, d, e, f, g, h;
    int i;

    for (i = 0; i < 16; i++)
        w[i] = ((uint32_t)block[i * 4] << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) |
               (uint32_t)block[i * 4 + 3];
    for (i = 16; i < 64; i++) {
        uint32_t s0 = II_ROR(w[i - 15], 7) ^ II_ROR(w[i - 15], 18) ^
                      (w[i - 15] >> 3);
        uint32_t s1 = II_ROR(w[i - 2], 17) ^ II_ROR(w[i - 2], 19) ^
                      (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    a = ctx->h[0]; b = ctx->h[1]; c = ctx->h[2]; d = ctx->h[3];
    e = ctx->h[4]; f = ctx->h[5]; g = ctx->h[6]; h = ctx->h[7];
    for (i = 0; i < 64; i++) {
        uint32_t s1 = II_ROR(e, 6) ^ II_ROR(e, 11) ^ II_ROR(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + s1 + ch + ii_sha256_k[i] + w[i];
        uint32_t s0 = II_ROR(a, 2) ^ II_ROR(a, 13) ^ II_ROR(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    ctx->h[0] += a; ctx->h[1] += b; ctx->h[2] += c; ctx->h[3] += d;
    ctx->h[4] += e; ctx->h[5] += f; ctx->h[6] += g; ctx->h[7] += h;
}

void ii_sha256_init(ii_sha256_t *ctx)
{
    static const uint32_t h0[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    int i;
    if (ctx == NULL)
        return;
    for (i = 0; i < 8; i++)
        ctx->h[i] = h0[i];
    ctx->len = 0;
    ctx->buf_len = 0;
}

void ii_sha256_update(ii_sha256_t *ctx, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    if (ctx == NULL || (p == NULL && len > 0))
        return;
    ctx->len += len;
    while (len > 0) {
        size_t take = 64 - ctx->buf_len;
        if (take > len)
            take = len;
        ii_memcpy(ctx->buf + ctx->buf_len, p, take);
        ctx->buf_len += take;
        p += take;
        len -= take;
        if (ctx->buf_len == 64) {
            ii_sha256_block(ctx, ctx->buf);
            ctx->buf_len = 0;
        }
    }
}

void ii_sha256_final(ii_sha256_t *ctx, uint8_t out[32])
{
    uint64_t bit_len;
    int i;
    if (ctx == NULL || out == NULL)
        return;
    bit_len = ctx->len * 8;
    ctx->buf[ctx->buf_len++] = 0x80;
    if (ctx->buf_len > 56) {
        while (ctx->buf_len < 64)
            ctx->buf[ctx->buf_len++] = 0;
        ii_sha256_block(ctx, ctx->buf);
        ctx->buf_len = 0;
    }
    while (ctx->buf_len < 56)
        ctx->buf[ctx->buf_len++] = 0;
    for (i = 0; i < 8; i++)
        ctx->buf[56 + i] = (uint8_t)(bit_len >> (56 - 8 * i));
    ii_sha256_block(ctx, ctx->buf);
    for (i = 0; i < 8; i++) {
        out[i * 4] = (uint8_t)(ctx->h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(ctx->h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(ctx->h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)ctx->h[i];
    }
}

void ii_sha256(const void *data, size_t len, uint8_t out[32])
{
    ii_sha256_t ctx;
    ii_sha256_init(&ctx);
    ii_sha256_update(&ctx, data, len);
    ii_sha256_final(&ctx, out);
}

static int ii_hex_digit(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

int ii_sha256_hex_parse(const char *hex, uint8_t out[32])
{
    int i;
    if (hex == NULL || out == NULL)
        return II_ERR_NULL;
    while (*hex == ' ' || *hex == '\t' || *hex == '\r' || *hex == '\n')
        hex++;
    for (i = 0; i < 32; i++) {
        int hi = ii_hex_digit(hex[i * 2]);
        int lo = ii_hex_digit(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0)
            return II_ERR_HEX;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return II_OK;
}

/* ------------------------------------------------------------------ */
/* GPT validation                                                      */
/* ------------------------------------------------------------------ */

#define II_SECTOR 512u

/* ESP type GUID C12A7328-F81F-11D2-BA4B-00A0C93EC93B in GPT on-disk
 * (mixed-endian) byte order. */
static const uint8_t ii_esp_type_guid[16] = {
    0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
    0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B
};

static int ii_gpt_check_header(const uint8_t *img, uint64_t total_sectors,
                               uint64_t header_lba,
                               const uint8_t **entries_out,
                               uint32_t *count_out, uint32_t *entry_size_out,
                               uint64_t *alternate_out)
{
    const uint8_t *header;
    uint8_t scratch[II_SECTOR];
    uint32_t header_size, stored_crc;
    uint64_t entries_lba;
    uint32_t count, entry_size, entries_crc;
    uint64_t entries_bytes;

    if (header_lba >= total_sectors)
        return II_ERR_BOUNDS;
    header = img + header_lba * II_SECTOR;
    if (ii_memcmp(header, "EFI PART", 8) != 0)
        return II_ERR_GPT_SIGNATURE;
    if (ii_rd32(header + 8) != 0x00010000u)         /* revision 1.0 */
        return II_ERR_GPT_SIGNATURE;
    header_size = ii_rd32(header + 12);
    if (header_size < 92 || header_size > II_SECTOR)
        return II_ERR_GPT_SIGNATURE;
    stored_crc = ii_rd32(header + 16);
    ii_memcpy(scratch, header, header_size);
    ii_wr32(scratch + 16, 0);
    if (ii_crc32(scratch, header_size) != stored_crc)
        return II_ERR_GPT_CRC;
    if (ii_rd64(header + 24) != header_lba)         /* my LBA */
        return II_ERR_BOUNDS;

    entries_lba = ii_rd64(header + 72);
    count = ii_rd32(header + 80);
    entry_size = ii_rd32(header + 84);
    entries_crc = ii_rd32(header + 88);
    if (entry_size < 128 || count == 0 || count > 1048576u)
        return II_ERR_BOUNDS;
    entries_bytes = (uint64_t)count * entry_size;
    if (entries_lba >= total_sectors ||
        entries_bytes > (total_sectors - entries_lba) * II_SECTOR)
        return II_ERR_BOUNDS;
    if (ii_crc32(img + entries_lba * II_SECTOR, (size_t)entries_bytes) !=
        entries_crc)
        return II_ERR_ENTRIES_CRC;

    if (entries_out != NULL)
        *entries_out = img + entries_lba * II_SECTOR;
    if (count_out != NULL)
        *count_out = count;
    if (entry_size_out != NULL)
        *entry_size_out = entry_size;
    if (alternate_out != NULL)
        *alternate_out = ii_rd64(header + 32);
    return II_OK;
}

int ii_gpt_validate(const uint8_t *img, size_t len, ii_gpt_info_t *out)
{
    uint64_t total_sectors, alternate = 0;
    const uint8_t *entries = NULL;
    uint32_t count = 0, entry_size = 0, i;
    int have_protective = 0;
    int rc;

    if (img == NULL)
        return II_ERR_NULL;
    if (len < 34u * II_SECTOR || (len % II_SECTOR) != 0)
        return II_ERR_TOO_SMALL;
    total_sectors = len / II_SECTOR;

    if (img[510] != 0x55 || img[511] != 0xAA)
        return II_ERR_MBR;
    for (i = 0; i < 4; i++) {
        if (img[446 + 16 * i + 4] == 0xEE)
            have_protective = 1;
    }
    if (!have_protective)
        return II_ERR_MBR;

    rc = ii_gpt_check_header(img, total_sectors, 1, &entries, &count,
                             &entry_size, &alternate);
    if (rc != II_OK)
        return rc;
    if (alternate != total_sectors - 1)
        return II_ERR_BOUNDS;
    rc = ii_gpt_check_header(img, total_sectors, alternate,
                             NULL, NULL, NULL, NULL);
    if (rc != II_OK)
        return rc;

    for (i = 0; i < count; i++) {
        const uint8_t *entry = entries + (size_t)i * entry_size;
        uint64_t first, last;
        if (ii_memcmp(entry, ii_esp_type_guid, 16) != 0)
            continue;
        first = ii_rd64(entry + 32);
        last = ii_rd64(entry + 40);
        if (first == 0 || first > last || last >= total_sectors)
            return II_ERR_BOUNDS;
        if (out != NULL) {
            out->image_bytes = len;
            out->esp_first_lba = first;
            out->esp_last_lba = last;
            out->sector_size = II_SECTOR;
        }
        return II_OK;
    }
    return II_ERR_NO_ESP;
}

int ii_image_check(const uint8_t *img, size_t len,
                   const uint8_t expected_sha256[32], ii_gpt_info_t *out)
{
    uint8_t digest[32];
    if (img == NULL || expected_sha256 == NULL)
        return II_ERR_NULL;
    ii_sha256(img, len, digest);
    if (ii_memcmp(digest, expected_sha256, 32) != 0)
        return II_ERR_HASH_MISMATCH;
    return ii_gpt_validate(img, len, out);
}

/* ------------------------------------------------------------------ */
/* Target eligibility                                                  */
/* ------------------------------------------------------------------ */

int ii_target_ok(uint64_t image_bytes, uint64_t target_bytes,
                 int is_boot_disk, int is_install_media)
{
    if (is_boot_disk || is_install_media)
        return 0;
    if (image_bytes == 0 || target_bytes < image_bytes)
        return 0;
    return 1;
}

int ii_partition_range_ok(uint64_t image_bytes, uint64_t part_first_lba,
                          uint64_t part_sectors, uint32_t sector_size,
                          int is_running_os, int is_install_media,
                          int is_esp, int esp_only_mode)
{
    uint64_t part_bytes;
    if (is_running_os || is_install_media)
        return 0;
    if (is_esp && !esp_only_mode)
        return 0;
    if (esp_only_mode && !is_esp)
        return 0;
    if (image_bytes == 0 || part_sectors == 0 || sector_size == 0)
        return 0;
    if ((sector_size & (sector_size - 1)) != 0)
        return 0;
    if (part_first_lba > UINT64_MAX - part_sectors)
        return 0;
    if (part_sectors > UINT64_MAX / sector_size)
        return 0;
    part_bytes = part_sectors * sector_size;
    if (image_bytes > part_bytes)
        return 0;
    return 1;
}

/* ------------------------------------------------------------------ */
/* GPT backup relocation                                               */
/* ------------------------------------------------------------------ */

int ii_gpt_make_relocated(const uint8_t *primary_header,
                          const uint8_t *entries, size_t entries_len,
                          uint64_t target_sectors,
                          uint8_t *out_primary_header,
                          uint8_t *out_backup_header,
                          uint8_t *out_backup_entries)
{
    uint8_t primary[II_SECTOR];
    uint8_t backup[II_SECTOR];
    uint32_t header_size, count, entry_size;
    uint64_t entries_sectors, backup_entries_lba, last_usable;
    uint32_t i;

    if (primary_header == NULL || entries == NULL ||
        out_primary_header == NULL || out_backup_header == NULL ||
        out_backup_entries == NULL)
        return II_ERR_NULL;
    if (entries_len == 0 || (entries_len % II_SECTOR) != 0)
        return II_ERR_TOO_SMALL;
    if (ii_memcmp(primary_header, "EFI PART", 8) != 0)
        return II_ERR_GPT_SIGNATURE;
    header_size = ii_rd32(primary_header + 12);
    if (header_size < 92 || header_size > II_SECTOR)
        return II_ERR_GPT_SIGNATURE;
    ii_memcpy(primary, primary_header, II_SECTOR);
    ii_wr32(primary + 16, 0);
    if (ii_crc32(primary, header_size) != ii_rd32(primary_header + 16))
        return II_ERR_GPT_CRC;
    if (ii_crc32(entries, entries_len) != ii_rd32(primary_header + 88))
        return II_ERR_ENTRIES_CRC;
    count = ii_rd32(primary_header + 80);
    entry_size = ii_rd32(primary_header + 84);
    if (entry_size < 128 || (uint64_t)count * entry_size != entries_len)
        return II_ERR_BOUNDS;

    entries_sectors = entries_len / II_SECTOR;
    /* Need room for: MBR + primary header + entries at the front, and
     * backup entries + backup header at the end, without overlap. */
    if (target_sectors < 2 + 2 * entries_sectors + 2)
        return II_ERR_TARGET;
    backup_entries_lba = target_sectors - 1 - entries_sectors;
    last_usable = backup_entries_lba - 1;
    if (last_usable <= ii_rd64(primary_header + 40))   /* first usable */
        return II_ERR_TARGET;
    for (i = 0; i < count; i++) {
        const uint8_t *entry = entries + (size_t)i * entry_size;
        static const uint8_t zero_guid[16] = {0};
        if (ii_memcmp(entry, zero_guid, 16) == 0)
            continue;
        if (ii_rd64(entry + 40) > last_usable)
            return II_ERR_TARGET;   /* backup would clobber a partition */
    }

    /* Updated primary header.  The partition is not grown; only the
     * alternate LBA and last usable LBA move to the target's end. */
    ii_memcpy(primary, primary_header, II_SECTOR);
    ii_wr64(primary + 32, target_sectors - 1);          /* alternate */
    ii_wr64(primary + 48, last_usable);
    ii_wr32(primary + 16, 0);
    ii_wr32(primary + 16, ii_crc32(primary, header_size));

    /* Backup header: same fields, my/alternate swapped, entries at
     * the end of the target disk. */
    ii_memcpy(backup, primary, II_SECTOR);
    ii_wr64(backup + 24, target_sectors - 1);           /* my LBA */
    ii_wr64(backup + 32, 1);                            /* alternate */
    ii_wr64(backup + 72, backup_entries_lba);
    ii_wr32(backup + 16, 0);
    ii_wr32(backup + 16, ii_crc32(backup, header_size));

    ii_memcpy(out_primary_header, primary, II_SECTOR);
    ii_memcpy(out_backup_header, backup, II_SECTOR);
    ii_memcpy(out_backup_entries, entries, entries_len);
    return II_OK;
}

/* ------------------------------------------------------------------ */
/* BootOrder prepend                                                   */
/* ------------------------------------------------------------------ */

int ii_bootorder_prepend(const uint16_t *existing, size_t count,
                         uint16_t new_entry, uint16_t *out,
                         size_t out_cap, size_t *out_count)
{
    size_t i, present_at, needed, pos;

    if (out == NULL || out_count == NULL || (existing == NULL && count > 0))
        return II_ERR_NULL;
    present_at = count;                     /* count == "not present" */
    for (i = 0; i < count; i++) {
        if (existing[i] == new_entry) {
            present_at = i;
            break;
        }
    }
    needed = (present_at < count) ? count : count + 1;
    if (out_cap < needed)
        return II_ERR_OVERFLOW;

    if (out == existing) {
        /* Shift the entries before new_entry (or all of them) one
         * slot right, from the back, then put new_entry first. */
        size_t shift = (present_at < count) ? present_at : count;
        for (i = shift; i > 0; i--)
            out[i] = out[i - 1];
        out[0] = new_entry;
    } else {
        pos = 0;
        out[pos++] = new_entry;
        for (i = 0; i < count; i++) {
            if (i != present_at)
                out[pos++] = existing[i];
        }
    }
    *out_count = needed;
    return II_OK;
}

int ii_boot_entry_name(uint16_t n, char *out, size_t cap)
{
    static const char hex[] = "0123456789ABCDEF";
    if (out == NULL)
        return II_ERR_NULL;
    if (cap < 9)
        return II_ERR_OVERFLOW;
    out[0] = 'B';
    out[1] = 'o';
    out[2] = 'o';
    out[3] = 't';
    out[4] = hex[(n >> 12) & 0xF];
    out[5] = hex[(n >> 8) & 0xF];
    out[6] = hex[(n >> 4) & 0xF];
    out[7] = hex[n & 0xF];
    out[8] = '\0';
    return II_OK;
}

/* ------------------------------------------------------------------ */
/* FISIXOS.JSON                                                        */
/* ------------------------------------------------------------------ */

static int ii_guid_canonical(const char *s, size_t len)
{
    size_t i;
    if (len != 36)
        return 0;
    for (i = 0; i < 36; i++) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (s[i] != '-')
                return 0;
        } else if (ii_hex_digit(s[i]) < 0) {
            return 0;
        }
    }
    return 1;
}

static int ii_kernel_path_ok(const char *s, size_t len)
{
    size_t i;
    if (len < 2 || s[0] != '\\')
        return 0;
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7F || c == '"')
            return 0;
    }
    return 1;
}

struct ii_writer {
    char *out;
    size_t cap;
    size_t len;      /* would-be length, even past cap */
};

static void ii_write_char(struct ii_writer *w, char c)
{
    if (w->len < w->cap)
        w->out[w->len] = c;
    w->len++;
}

static void ii_write_str(struct ii_writer *w, const char *s)
{
    while (*s != '\0')
        ii_write_char(w, *s++);
}

static void ii_write_json_string(struct ii_writer *w, const char *s,
                                 size_t len)
{
    static const char hex[] = "0123456789abcdef";
    size_t i;
    ii_write_char(w, '"');
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') {
            ii_write_char(w, '\\');
            ii_write_char(w, (char)c);
        } else if (c < 0x20) {
            ii_write_str(w, "\\u00");
            ii_write_char(w, hex[(c >> 4) & 0xF]);
            ii_write_char(w, hex[c & 0xF]);
        } else {
            ii_write_char(w, (char)c);
        }
    }
    ii_write_char(w, '"');
}

int ii_fisixcfg_serialize(const ii_fisixcfg_t *cfg, char *out, size_t cap,
                          size_t *out_len)
{
    struct ii_writer w;
    size_t guid_len, path_len;

    if (cfg == NULL || out == NULL)
        return II_ERR_NULL;
    guid_len = ii_strlen(cfg->partition_guid, sizeof(cfg->partition_guid));
    path_len = ii_strlen(cfg->kernel_path, sizeof(cfg->kernel_path));
    if (guid_len >= sizeof(cfg->partition_guid) ||
        path_len >= sizeof(cfg->kernel_path))
        return II_ERR_FORMAT;
    if (!ii_guid_canonical(cfg->partition_guid, guid_len) ||
        !ii_kernel_path_ok(cfg->kernel_path, path_len))
        return II_ERR_FORMAT;

    w.out = out;
    w.cap = cap;
    w.len = 0;
    ii_write_str(&w, "{\"version\":1,\"partition_guid\":");
    ii_write_json_string(&w, cfg->partition_guid, guid_len);
    ii_write_str(&w, ",\"kernel_path\":");
    ii_write_json_string(&w, cfg->kernel_path, path_len);
    ii_write_char(&w, '}');
    if (out_len != NULL)
        *out_len = w.len;
    if (w.len + 1 > cap)
        return II_ERR_OVERFLOW;
    out[w.len] = '\0';
    return II_OK;
}

struct ii_parser {
    const char *text;
    size_t len;
    size_t pos;
};

static void ii_skip_ws(struct ii_parser *p)
{
    while (p->pos < p->len &&
           (p->text[p->pos] == ' ' || p->text[p->pos] == '\t' ||
            p->text[p->pos] == '\r' || p->text[p->pos] == '\n'))
        p->pos++;
}

static int ii_expect(struct ii_parser *p, char c)
{
    ii_skip_ws(p);
    if (p->pos >= p->len || p->text[p->pos] != c)
        return 0;
    p->pos++;
    return 1;
}

/* Parse a JSON string into out (cap includes the NUL). */
static int ii_parse_string(struct ii_parser *p, char *out, size_t cap)
{
    size_t n = 0;
    ii_skip_ws(p);
    if (p->pos >= p->len || p->text[p->pos] != '"')
        return 0;
    p->pos++;
    while (p->pos < p->len) {
        unsigned char c = (unsigned char)p->text[p->pos++];
        if (c == '"') {
            if (n >= cap)
                return 0;
            out[n] = '\0';
            return 1;
        }
        if (c == '\\') {
            char esc;
            if (p->pos >= p->len)
                return 0;
            esc = p->text[p->pos++];
            switch (esc) {
            case '"':  c = '"';  break;
            case '\\': c = '\\'; break;
            case '/':  c = '/';  break;
            case 'b':  c = '\b'; break;
            case 'f':  c = '\f'; break;
            case 'n':  c = '\n'; break;
            case 'r':  c = '\r'; break;
            case 't':  c = '\t'; break;
            case 'u': {
                int v = 0, i, d;
                if (p->pos + 4 > p->len)
                    return 0;
                for (i = 0; i < 4; i++) {
                    d = ii_hex_digit(p->text[p->pos++]);
                    if (d < 0)
                        return 0;
                    v = (v << 4) | d;
                }
                if (v == 0 || v >= 0x80)
                    return 0;   /* ASCII only, no embedded NUL */
                c = (unsigned char)v;
                break;
            }
            default:
                return 0;
            }
        } else if (c < 0x20) {
            return 0;
        }
        if (n + 1 >= cap)
            return 0;
        out[n++] = (char)c;
    }
    return 0;
}

int ii_fisixcfg_parse(const char *text, size_t len, ii_fisixcfg_t *out)
{
    struct ii_parser p;
    ii_fisixcfg_t result;
    int seen_version = 0, seen_guid = 0, seen_path = 0;

    if (text == NULL || out == NULL)
        return II_ERR_NULL;
    if (len == 0 || len > 1024)
        return II_ERR_FORMAT;
    ii_memset(&result, 0, sizeof(result));
    p.text = text;
    p.len = len;
    p.pos = 0;

    if (!ii_expect(&p, '{'))
        return II_ERR_FORMAT;
    for (;;) {
        char key[32];
        if (!ii_parse_string(&p, key, sizeof(key)))
            return II_ERR_FORMAT;
        if (!ii_expect(&p, ':'))
            return II_ERR_FORMAT;
        if (ii_memcmp(key, "version", 8) == 0) {
            long value = 0;
            int digits = 0;
            if (seen_version)
                return II_ERR_FORMAT;
            seen_version = 1;
            ii_skip_ws(&p);
            while (p.pos < p.len && p.text[p.pos] >= '0' &&
                   p.text[p.pos] <= '9') {
                value = value * 10 + (p.text[p.pos] - '0');
                if (value > 1000000)
                    return II_ERR_FORMAT;
                p.pos++;
                digits++;
            }
            if (digits == 0 || value != 1)
                return II_ERR_FORMAT;
        } else if (ii_memcmp(key, "partition_guid", 15) == 0) {
            if (seen_guid)
                return II_ERR_FORMAT;
            seen_guid = 1;
            if (!ii_parse_string(&p, result.partition_guid,
                                 sizeof(result.partition_guid)))
                return II_ERR_FORMAT;
        } else if (ii_memcmp(key, "kernel_path", 12) == 0) {
            if (seen_path)
                return II_ERR_FORMAT;
            seen_path = 1;
            if (!ii_parse_string(&p, result.kernel_path,
                                 sizeof(result.kernel_path)))
                return II_ERR_FORMAT;
        } else {
            return II_ERR_FORMAT;   /* unknown key */
        }
        ii_skip_ws(&p);
        if (p.pos < p.len && p.text[p.pos] == ',') {
            p.pos++;
            continue;
        }
        break;
    }
    if (!ii_expect(&p, '}'))
        return II_ERR_FORMAT;
    ii_skip_ws(&p);
    if (p.pos != p.len)
        return II_ERR_FORMAT;       /* trailing garbage */
    if (!seen_version || !seen_guid || !seen_path)
        return II_ERR_FORMAT;
    if (!ii_guid_canonical(result.partition_guid,
                           ii_strlen(result.partition_guid,
                                     sizeof(result.partition_guid))) ||
        !ii_kernel_path_ok(result.kernel_path,
                           ii_strlen(result.kernel_path,
                                     sizeof(result.kernel_path))))
        return II_ERR_FORMAT;
    *out = result;
    return II_OK;
}
