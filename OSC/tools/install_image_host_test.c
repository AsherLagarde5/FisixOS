/*
 * install_image_host_test.c -- host tests for OSC/boot/install_image.c.
 *
 * Build/run:
 *   gcc -std=c99 -Wall -Wextra -Werror \
 *       install_image_host_test.c ../boot/install_image.c -o /tmp/ii_test
 *   /tmp/ii_test
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../boot/install_image.h"

static int checks_run = 0;
static int checks_failed = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        checks_run++;                                                   \
        if (!(cond)) {                                                  \
            checks_failed++;                                            \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                               \
    } while (0)

static int digest_equals(const uint8_t digest[32], const char *hex)
{
    uint8_t expected[32];
    if (ii_sha256_hex_parse(hex, expected) != II_OK)
        return 0;
    return memcmp(digest, expected, 32) == 0;
}

/* ------------------------------------------------------------------ */
/* SHA-256 / CRC32 / hex                                               */
/* ------------------------------------------------------------------ */

static void test_sha256(void)
{
    uint8_t digest[32];
    ii_sha256_t ctx;
    static uint8_t chunk[999];
    size_t remaining;

    ii_sha256("", 0, digest);
    CHECK(digest_equals(digest,
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    ii_sha256("abc", 3, digest);
    CHECK(digest_equals(digest,
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));

    /* 1,000,000 x 'a', streamed in odd-sized chunks. */
    memset(chunk, 'a', sizeof(chunk));
    ii_sha256_init(&ctx);
    remaining = 1000000;
    while (remaining > 0) {
        size_t take = remaining < sizeof(chunk) ? remaining : sizeof(chunk);
        ii_sha256_update(&ctx, chunk, take);
        remaining -= take;
    }
    ii_sha256_final(&ctx, digest);
    CHECK(digest_equals(digest,
        "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));

    /* Byte-at-a-time streaming agrees with one-shot. */
    ii_sha256_init(&ctx);
    ii_sha256_update(&ctx, "a", 1);
    ii_sha256_update(&ctx, "b", 1);
    ii_sha256_update(&ctx, "c", 1);
    ii_sha256_final(&ctx, digest);
    CHECK(digest_equals(digest,
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
}

static void test_crc32_and_hex(void)
{
    uint8_t out[32];

    CHECK(ii_crc32((const uint8_t *)"123456789", 9) == 0xCBF43926u);
    CHECK(ii_crc32((const uint8_t *)"", 0) == 0u);

    /* Sidecar format: "<hex>  INSTALL.IMG\n". */
    CHECK(ii_sha256_hex_parse(
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
        "  INSTALL.IMG\n", out) == II_OK);
    CHECK(out[0] == 0xBA && out[31] == 0xAD);
    /* Uppercase and leading whitespace. */
    CHECK(ii_sha256_hex_parse(
        "  BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD",
        out) == II_OK);
    CHECK(ii_sha256_hex_parse("xyz", out) == II_ERR_HEX);
    CHECK(ii_sha256_hex_parse(
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015a",
        out) == II_ERR_HEX);            /* 63 digits: too short */
    CHECK(ii_sha256_hex_parse(NULL, out) == II_ERR_NULL);
}

/* ------------------------------------------------------------------ */
/* Synthetic GPT image                                                 */
/* ------------------------------------------------------------------ */

#define TEST_SECTORS 256u
#define TEST_ESP_FIRST 2048u

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void wr64(uint8_t *p, uint64_t v)
{
    wr32(p, (uint32_t)v);
    wr32(p + 4, (uint32_t)(v >> 32));
}

static void make_header(uint8_t *header, uint64_t my_lba, uint64_t alternate,
                        uint64_t entries_lba, uint32_t entries_crc,
                        uint64_t last_usable)
{
    memset(header, 0, 512);
    memcpy(header, "EFI PART", 8);
    wr32(header + 8, 0x00010000u);
    wr32(header + 12, 92);
    wr64(header + 24, my_lba);
    wr64(header + 32, alternate);
    wr64(header + 40, 34);
    wr64(header + 48, last_usable);
    memset(header + 56, 0xA5, 16);              /* disk GUID */
    wr64(header + 72, entries_lba);
    wr32(header + 80, 128);
    wr32(header + 84, 128);
    wr32(header + 88, entries_crc);
    wr32(header + 16, ii_crc32(header, 92));
}

/* Build a minimal valid GPT disk image of total_sectors with one ESP
 * from esp_first to the last usable LBA.  Returns malloc'd buffer. */
static uint8_t *make_gpt_image(uint64_t total_sectors, uint64_t esp_first)
{
    static const uint8_t esp_guid[16] = {
        0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
        0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B
    };
    uint8_t *img = calloc((size_t)total_sectors, 512);
    uint8_t *entries;
    uint32_t entries_crc;
    uint64_t last_usable = total_sectors - 34;
    uint64_t backup_entries = total_sectors - 33;

    if (img == NULL)
        exit(2);
    img[446 + 4] = 0xEE;
    wr32(img + 446 + 8, 1);
    wr32(img + 446 + 12, (uint32_t)(total_sectors - 1));
    img[510] = 0x55;
    img[511] = 0xAA;

    entries = img + 2 * 512;
    memcpy(entries, esp_guid, 16);
    memset(entries + 16, 0x5A, 16);             /* unique GUID */
    wr64(entries + 32, esp_first);
    wr64(entries + 40, last_usable);
    entries_crc = ii_crc32(entries, 128 * 128);
    memcpy(img + backup_entries * 512, entries, 128 * 128);

    make_header(img + 512, 1, total_sectors - 1, 2, entries_crc,
                last_usable);
    make_header(img + (total_sectors - 1) * 512, total_sectors - 1, 1,
                backup_entries, entries_crc, last_usable);
    return img;
}

static void test_gpt_validate(void)
{
    uint8_t *img = make_gpt_image(4096, TEST_ESP_FIRST);
    size_t len = 4096u * 512u;
    ii_gpt_info_t info;
    uint8_t digest[32], wrong[32];

    CHECK(ii_gpt_validate(img, len, &info) == II_OK);
    CHECK(info.image_bytes == len);
    CHECK(info.esp_first_lba == TEST_ESP_FIRST);
    CHECK(info.esp_last_lba == 4096u - 34u);
    CHECK(info.sector_size == 512u);

    /* Hash-first check: correct digest passes, flipped digest fails. */
    ii_sha256(img, len, digest);
    CHECK(ii_image_check(img, len, digest, &info) == II_OK);
    memcpy(wrong, digest, 32);
    wrong[0] ^= 0xFF;
    CHECK(ii_image_check(img, len, wrong, &info) == II_ERR_HASH_MISMATCH);

    /* Corrupted primary header CRC. */
    img[512 + 40] ^= 0x01;
    CHECK(ii_gpt_validate(img, len, &info) == II_ERR_GPT_CRC);
    img[512 + 40] ^= 0x01;

    /* Corrupted entries (CRC no longer matches). */
    img[2 * 512 + 100] ^= 0x01;
    CHECK(ii_gpt_validate(img, len, &info) == II_ERR_ENTRIES_CRC);
    img[2 * 512 + 100] ^= 0x01;

    /* Corrupted backup header. */
    img[(4096u - 1u) * 512u + 40] ^= 0x01;
    CHECK(ii_gpt_validate(img, len, &info) == II_ERR_GPT_CRC);
    img[(4096u - 1u) * 512u + 40] ^= 0x01;

    /* Missing protective MBR / GPT signature / truncation / NULL. */
    img[446 + 4] = 0x83;
    CHECK(ii_gpt_validate(img, len, &info) == II_ERR_MBR);
    img[446 + 4] = 0xEE;
    img[512] = 'X';
    CHECK(ii_gpt_validate(img, len, &info) == II_ERR_GPT_SIGNATURE);
    img[512] = 'E';
    CHECK(ii_gpt_validate(img, 1000, &info) == II_ERR_TOO_SMALL);
    CHECK(ii_gpt_validate(NULL, len, &info) == II_ERR_NULL);
    CHECK(ii_gpt_validate(img, len, &info) == II_OK);
    free(img);
}

static void test_target_ok(void)
{
    CHECK(ii_target_ok(100, 100, 0, 0) == 1);
    CHECK(ii_target_ok(100, 200, 0, 0) == 1);
    CHECK(ii_target_ok(100, 99, 0, 0) == 0);     /* smaller target */
    CHECK(ii_target_ok(100, 200, 1, 0) == 0);    /* boot disk      */
    CHECK(ii_target_ok(100, 200, 0, 1) == 0);    /* install media  */
    CHECK(ii_target_ok(0, 200, 0, 0) == 0);
}

static void test_partition_range_ok(void)
{
    /* 64 MiB image into a 128 MiB partition at LBA 4096. */
    uint64_t image = 64ull * 1024 * 1024;
    uint64_t sectors = 128ull * 1024 * 1024 / 512;

    CHECK(ii_partition_range_ok(image, 4096, sectors, 512,
                                0, 0, 0, 0) == 1);
    CHECK(ii_partition_range_ok(image, 4096, sectors, 512,
                                1, 0, 0, 0) == 0);   /* running OS    */
    CHECK(ii_partition_range_ok(image, 4096, sectors, 512,
                                0, 1, 0, 0) == 0);   /* install media */
    CHECK(ii_partition_range_ok(image, 4096, sectors, 512,
                                0, 0, 1, 0) == 0);   /* ESP, normal   */
    CHECK(ii_partition_range_ok(image, 4096, sectors, 512,
                                0, 0, 1, 1) == 1);   /* ESP-only mode */
    CHECK(ii_partition_range_ok(image, 4096, sectors, 512,
                                0, 0, 0, 1) == 0);   /* ESP-only, not ESP */
    CHECK(ii_partition_range_ok(image, 4096, sectors / 4, 512,
                                0, 0, 0, 0) == 0);   /* image too big */
    CHECK(ii_partition_range_ok(image, 4096, sectors, 512,
                                0, 0, 0, 0) == 1);
    /* Exact fit and 4Kn sector size. */
    CHECK(ii_partition_range_ok(image, 0, image / 4096, 4096,
                                0, 0, 0, 0) == 1);
    /* Overflow / degenerate inputs. */
    CHECK(ii_partition_range_ok(image, UINT64_MAX - 10, 100, 512,
                                0, 0, 0, 0) == 0);
    CHECK(ii_partition_range_ok(image, 0, UINT64_MAX / 256, 512,
                                0, 0, 0, 0) == 0);
    CHECK(ii_partition_range_ok(0, 0, sectors, 512, 0, 0, 0, 0) == 0);
    CHECK(ii_partition_range_ok(image, 0, 0, 512, 0, 0, 0, 0) == 0);
    CHECK(ii_partition_range_ok(image, 0, sectors, 0, 0, 0, 0, 0) == 0);
    CHECK(ii_partition_range_ok(image, 0, sectors, 1000, 0, 0, 0, 0) == 0);
}

static void test_relocate(void)
{
    uint8_t *img = make_gpt_image(4096, TEST_ESP_FIRST);
    uint8_t primary[512], backup[512];
    static uint8_t backup_entries[128 * 128];
    uint8_t *big;
    ii_gpt_info_t info;

    CHECK(ii_gpt_make_relocated(img + 512, img + 2 * 512, 128 * 128,
                                16384, primary, backup,
                                backup_entries) == II_OK);
    /* Primary: alternate + last usable moved, CRC valid, entries CRC
     * unchanged. */
    CHECK(memcmp(primary, "EFI PART", 8) == 0);
    {
        uint8_t scratch[512];
        uint64_t alternate, last_usable;
        memcpy(&alternate, primary + 32, 8);
        memcpy(&last_usable, primary + 48, 8);
        /* Little-endian host assumption is fine for the host test. */
        CHECK(alternate == 16383u);
        CHECK(last_usable == 16384u - 34u);
        CHECK(memcmp(primary + 88, img + 512 + 88, 4) == 0);
        memcpy(scratch, backup, 92);
        memset(scratch + 16, 0, 4);
        {
            uint32_t stored;
            memcpy(&stored, backup + 16, 4);
            CHECK(ii_crc32(scratch, 92) == stored);
            memcpy(&stored, primary + 16, 4);
            memcpy(scratch, primary, 92);
            memset(scratch + 16, 0, 4);
            CHECK(ii_crc32(scratch, 92) == stored);
        }
    }
    /* Backup entries identical to the original entries. */
    CHECK(memcmp(backup_entries, img + 2 * 512, 128 * 128) == 0);

    /* Assemble the relocated disk and validate it end to end: the ESP
     * keeps its original range, the rest is unallocated. */
    big = calloc(16384, 512);
    if (big == NULL)
        exit(2);
    memcpy(big, img, 4096u * 512u);
    memcpy(big + 512, primary, 512);
    memcpy(big + (16384u - 33u) * 512u, backup_entries, 128 * 128);
    memcpy(big + (16384u - 1u) * 512u, backup, 512);
    CHECK(ii_gpt_validate(big, 16384u * 512u, &info) == II_OK);
    CHECK(info.esp_first_lba == TEST_ESP_FIRST);
    CHECK(info.esp_last_lba == 4096u - 34u);    /* not grown */
    free(big);

    /* Target too small: backup would clobber the ESP. */
    CHECK(ii_gpt_make_relocated(img + 512, img + 2 * 512, 128 * 128,
                                3000, primary, backup,
                                backup_entries) == II_ERR_TARGET);
    /* Corrupt inputs are rejected. */
    img[512 + 40] ^= 0x01;
    CHECK(ii_gpt_make_relocated(img + 512, img + 2 * 512, 128 * 128,
                                16384, primary, backup,
                                backup_entries) == II_ERR_GPT_CRC);
    img[512 + 40] ^= 0x01;
    free(img);
}

/* ------------------------------------------------------------------ */
/* BootOrder / Boot####                                                */
/* ------------------------------------------------------------------ */

static void test_bootorder(void)
{
    uint16_t existing[4] = {0x0001, 0x0003, 0x0002, 0x0000};
    uint16_t out[8];
    size_t count = 0;
    char name[16];

    /* New entry first, everything else preserved in order. */
    CHECK(ii_bootorder_prepend(existing, 4, 0x0007, out, 8, &count)
          == II_OK);
    CHECK(count == 5);
    CHECK(out[0] == 0x0007 && out[1] == 0x0001 && out[2] == 0x0003 &&
          out[3] == 0x0002 && out[4] == 0x0000);

    /* Already present: moved to front, no duplicate. */
    CHECK(ii_bootorder_prepend(existing, 4, 0x0002, out, 8, &count)
          == II_OK);
    CHECK(count == 4);
    CHECK(out[0] == 0x0002 && out[1] == 0x0001 && out[2] == 0x0003 &&
          out[3] == 0x0000);

    /* Already first: unchanged. */
    CHECK(ii_bootorder_prepend(existing, 4, 0x0001, out, 8, &count)
          == II_OK);
    CHECK(count == 4 && memcmp(out, existing, sizeof(existing)) == 0);

    /* Empty existing order. */
    CHECK(ii_bootorder_prepend(NULL, 0, 0x0005, out, 8, &count) == II_OK);
    CHECK(count == 1 && out[0] == 0x0005);

    /* Overflow refused, nothing written. */
    out[0] = 0xBEEF;
    CHECK(ii_bootorder_prepend(existing, 4, 0x0007, out, 4, &count)
          == II_ERR_OVERFLOW);
    CHECK(out[0] == 0xBEEF);

    /* In-place (out aliases existing), both cases. */
    {
        uint16_t buf[5] = {0x0001, 0x0003, 0x0002, 0x0000, 0xFFFF};
        CHECK(ii_bootorder_prepend(buf, 4, 0x0002, buf, 5, &count)
              == II_OK);
        CHECK(count == 4);
        CHECK(buf[0] == 0x0002 && buf[1] == 0x0001 && buf[2] == 0x0003 &&
              buf[3] == 0x0000);
        CHECK(ii_bootorder_prepend(buf, 4, 0x0009, buf, 5, &count)
              == II_OK);
        CHECK(count == 5);
        CHECK(buf[0] == 0x0009 && buf[1] == 0x0002 && buf[4] == 0x0000);
    }

    CHECK(ii_boot_entry_name(0x0007, name, sizeof(name)) == II_OK);
    CHECK(strcmp(name, "Boot0007") == 0);
    CHECK(ii_boot_entry_name(0x00AB, name, sizeof(name)) == II_OK);
    CHECK(strcmp(name, "Boot00AB") == 0);
    CHECK(ii_boot_entry_name(0xFFFF, name, sizeof(name)) == II_OK);
    CHECK(strcmp(name, "BootFFFF") == 0);
    CHECK(ii_boot_entry_name(0x0007, name, 8) == II_ERR_OVERFLOW);
    CHECK(ii_boot_entry_name(0x0007, NULL, 16) == II_ERR_NULL);
}

/* ------------------------------------------------------------------ */
/* FISIXOS.JSON                                                        */
/* ------------------------------------------------------------------ */

static void test_fisixcfg(void)
{
    ii_fisixcfg_t cfg, parsed;
    char buf[512];
    size_t len = 0;

    strcpy(cfg.partition_guid, "12345678-9abc-def0-1234-56789abcdef0");
    strcpy(cfg.kernel_path, "\\KERNEL.BIN");
    CHECK(ii_fisixcfg_serialize(&cfg, buf, sizeof(buf), &len) == II_OK);
    CHECK(len == strlen(buf));
    CHECK(strcmp(buf,
        "{\"version\":1,\"partition_guid\":"
        "\"12345678-9abc-def0-1234-56789abcdef0\","
        "\"kernel_path\":\"\\\\KERNEL.BIN\"}") == 0);

    memset(&parsed, 0, sizeof(parsed));
    CHECK(ii_fisixcfg_parse(buf, strlen(buf), &parsed) == II_OK);
    CHECK(strcmp(parsed.partition_guid, cfg.partition_guid) == 0);
    CHECK(strcmp(parsed.kernel_path, cfg.kernel_path) == 0);

    /* Keys in another order, with whitespace. */
    {
        const char *text =
            " { \"kernel_path\" : \"\\\\EFI\\\\FISIXOS\\\\KERNEL.BIN\" ,"
            " \"version\" : 1 ,"
            " \"partition_guid\" : "
            "\"12345678-9ABC-DEF0-1234-56789ABCDEF0\" } ";
        CHECK(ii_fisixcfg_parse(text, strlen(text), &parsed) == II_OK);
        CHECK(strcmp(parsed.kernel_path,
                     "\\EFI\\FISIXOS\\KERNEL.BIN") == 0);
    }

    /* Malformed inputs are rejected. */
    {
        static const char *bad[] = {
            "",
            "not json",
            "{\"version\":2,\"partition_guid\":"
                "\"12345678-9abc-def0-1234-56789abcdef0\","
                "\"kernel_path\":\"\\\\KERNEL.BIN\"}",
            "{\"version\":1,\"partition_guid\":\"not-a-guid\","
                "\"kernel_path\":\"\\\\KERNEL.BIN\"}",
            "{\"version\":1,\"partition_guid\":"
                "\"12345678-9abc-def0-1234-56789abcdef0\"}",
            "{\"version\":1,\"partition_guid\":"
                "\"12345678-9abc-def0-1234-56789abcdef0\","
                "\"kernel_path\":\"KERNEL.BIN\"}",
            "{\"version\":1,\"version\":1,\"partition_guid\":"
                "\"12345678-9abc-def0-1234-56789abcdef0\","
                "\"kernel_path\":\"\\\\KERNEL.BIN\"}",
            "{\"version\":1,\"extra\":true,\"partition_guid\":"
                "\"12345678-9abc-def0-1234-56789abcdef0\","
                "\"kernel_path\":\"\\\\KERNEL.BIN\"}",
            "{\"version\":1,\"partition_guid\":"
                "\"12345678-9abc-def0-1234-56789abcdef0\","
                "\"kernel_path\":\"\\\\KERNEL.BIN\"} trailing",
            "{\"version\":1,\"partition_guid\":"
                "\"12345678-9abc-def0-1234-56789abcdef0\","
                "\"kernel_path\":\"\\\\KERNEL.BIN\"",
        };
        size_t i;
        for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
            CHECK(ii_fisixcfg_parse(bad[i], strlen(bad[i]), &parsed)
                  == II_ERR_FORMAT);
    }

    /* Serialize validation + overflow. */
    strcpy(cfg.partition_guid, "nope");
    CHECK(ii_fisixcfg_serialize(&cfg, buf, sizeof(buf), &len)
          == II_ERR_FORMAT);
    strcpy(cfg.partition_guid, "12345678-9abc-def0-1234-56789abcdef0");
    CHECK(ii_fisixcfg_serialize(&cfg, buf, 16, &len) == II_ERR_OVERFLOW);
    CHECK(len > 16);    /* would-be length still reported */
}

int main(void)
{
    test_sha256();
    test_crc32_and_hex();
    test_gpt_validate();
    test_target_ok();
    test_partition_range_ok();
    test_relocate();
    test_bootorder();
    test_fisixcfg();

    printf("install_image_host_test: %d checks, %d failed\n",
           checks_run, checks_failed);
    return checks_failed == 0 ? 0 : 1;
}
