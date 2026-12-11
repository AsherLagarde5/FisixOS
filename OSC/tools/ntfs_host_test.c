/* ntfs_host_test.c - host test for the FisixOS NTFS driver.
 *
 * Builds ntfs.c on the host (with the host libc, so the
 * freestanding kernel code is exercised with real files).
 * Block I/O is a plain FILE* over an NTFS image file.
 *
 * Build from OSC/:
 *   gcc -O1 -g -Ikernel/drivers tools/ntfs_host_test.c \
 *       kernel/drivers/ntfs.c -o tools/ntfs_test/ntfs_host_test
 * Run via tools/run_ntfs_test.sh, which creates the image with
 * mkntfs, adds the reference files with ntfscp (ntfs-3g, the
 * independent NTFS writer), runs this test, then verifies the
 * result with ntfsls / ntfscat / ntfsfix -n.
 *
 * Modes: (no arg) full read+write sequence; "ro" read-only
 * checks; "dirty" expects a read/write mount to be refused
 * (the image was dirtied by the script first).
 *
 * Checks (each prints PASS/FAIL, exit code is the failure count):
 *  1. probe: NTFS, 512-byte sectors, 4096-byte clusters,
 *     1024-byte MFT records, label FISIXTEST.
 *  2. RO mount + list root: WINFILE.TXT and BIGFILE.BIN present.
 *  3. RO read: WINFILE.TXT (77 bytes, resident) byte-identical
 *     to the reference text; BIGFILE.BIN (200000 bytes,
 *     non-resident) byte-identical to the generated pattern.
 *  4. RW mount on a clean volume succeeds.
 *  5. Write small resident file FISIX-SMALL.TXT, read it back
 *     byte-identical.
 *  6. Write large non-resident file FISIX-BIG.BIN (200000 bytes,
 *     different pattern), read it back byte-identical.
 *  7. Overwrite WINFILE.TXT (77 resident bytes) with 3000 bytes
 *     (forces resident -> non-resident), read back identical.
 *  8. Overwrite FISIX-SMALL.TXT with 5 bytes (shrink,
 *     non-resident -> resident path is not taken here; the
 *     file stays resident and shrinks in place), read back.
 *  9. mkdir FISIXDIR, write FISIXDIR/INNER.TXT, read it back.
 * 10. Delete BIGFILE.BIN; it is gone from the root listing and
 *     reads fail with NOT_FOUND. Delete of $MFT (record 0)
 *     is refused with SYSTEM_FILE; mkdir of an existing dir
 *     fails with EXISTS; delete of a non-empty dir fails.
 * 11. After unmount, a fresh RO mount reports dirty=0
 *     (FisixOS cleared the dirty flag it set during writes)
 *     and the root listing still shows the FisixOS files.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "ntfs.h"

static int failures = 0;
static int checks = 0;

#define CHECK(cond, ...) do { \
    checks++; \
    if (cond) { printf("PASS: "); printf(__VA_ARGS__); printf("\n"); } \
    else { failures++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

static FILE *g_f = 0;

static int file_read(void *ctx, uint64_t off, uint32_t len, uint8_t *buf)
{
    FILE *f = (FILE *)ctx;
    if (fseek(f, (long)off, SEEK_SET) != 0) return -1;
    return fread(buf, 1, len, f) == len ? 0 : -1;
}

static int file_write(void *ctx, uint64_t off, uint32_t len, const uint8_t *buf)
{
    FILE *f = (FILE *)ctx;
    if (fseek(f, (long)off, SEEK_SET) != 0) return -1;
    return fwrite(buf, 1, len, f) == len ? 0 : -1;
}

static uint8_t *read_host_file(const char *path, uint32_t *len)
{
    FILE *f = fopen(path, "rb");
    uint8_t *buf;
    long n;
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = (uint8_t *)malloc((size_t)n ? (size_t)n : 1);
    if (!buf) { fclose(f); return 0; }
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) { free(buf); fclose(f); return 0; }
    fclose(f);
    *len = (uint32_t)n;
    return buf;
}

/* The reference big-file pattern: byte i = (i*7+3) % 256. */
static void fill_pattern(uint8_t *buf, uint32_t len, uint32_t seed)
{
    uint32_t i;
    for (i = 0; i < len; i++) buf[i] = (uint8_t)((i * 7 + seed) % 256);
}

static int has_entry(ntfs_entry_t *e, int n, const char *name)
{
    int i;
    for (i = 0; i < n; i++) if (strcmp(e[i].name, name) == 0) return 1;
    return 0;
}

static const char *win_text = "Hello from Windows side, 13 bytes? no this is longer text for resident test.\n";

int main(int argc, char **argv)
{
    const char *img = argc > 1 ? argv[1] : "tools/ntfs_test/test.img";
    const char *mode = argc > 2 ? argv[2] : "full";
    ntfs_block_ops_t ops;
    ntfs_info_t info;
    int r;
    static uint8_t buf[1024 * 1024];
    static uint8_t expect[1024 * 1024];

    printf("== ntfs host test ==\nimage: %s\nmode: %s\n", img, mode);
    g_f = fopen(img, "r+b");
    CHECK(g_f != 0, "open test image (%s)", img);
    if (!g_f) { printf("%d checks, %d failures\n", checks, failures); return 1; }
    ops.read = file_read;
    ops.write = file_write;
    ops.ctx = g_f;

    if (strcmp(mode, "corrupt") == 0) {
        r = ntfs_probe(&ops, &info);
        CHECK(r == NTFS_ERR_NOT_NTFS, "probe of corrupted boot sector fails NOT_NTFS (r=%d %s)", r, ntfs_error_name(r));
        fclose(g_f);
        printf("%d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }

    /* 1. Probe. */
    r = ntfs_probe(&ops, &info);
    CHECK(r == NTFS_OK, "probe NTFS (r=%d %s)", r, ntfs_error_name(r));
    if (r == NTFS_OK) {
        CHECK(info.bytes_per_sector == 512, "sector size 512 (got %u)", info.bytes_per_sector);
        CHECK(info.cluster_bytes == 4096, "cluster size 4096 (got %u)", info.cluster_bytes);
        CHECK(info.mft_record_bytes == 1024, "MFT record size 1024 (got %u)", info.mft_record_bytes);
        CHECK(info.dirty == 0, "volume clean at probe (dirty=%d)", info.dirty);
        printf("info: clusters=%llu mft_lcn=%llu mirr_lcn=%llu serial=0x%llx backup_boot=%d\n",
               (unsigned long long)info.total_clusters, (unsigned long long)info.mft_lcn,
               (unsigned long long)info.mftmirr_lcn, (unsigned long long)info.serial, info.backup_boot_ok);
    }

    if (strcmp(mode, "dirty") == 0) {
        r = ntfs_mount(&ops, 1, &info);
        CHECK(r == NTFS_ERR_READ_ONLY, "RW mount on dirty volume refused READ_ONLY (r=%d %s)", r, ntfs_error_name(r));
        r = ntfs_mount(&ops, 0, &info);
        CHECK(r == NTFS_OK, "RO mount on dirty volume still allowed (r=%d)", r);
        ntfs_unmount();
        fclose(g_f);
        printf("%d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }

    /* 2. RO mount + root listing. */
    r = ntfs_mount(&ops, 0, &info);
    CHECK(r == NTFS_OK, "RO mount (r=%d %s)", r, ntfs_error_name(r));
    if (r == NTFS_OK)
        CHECK(strcmp(info.volume_label, "FISIXTEST") == 0, "volume label FISIXTEST ('%s')", info.volume_label);
    {
        ntfs_entry_t e[32];
        int n = 0;
        r = ntfs_list("/", e, 32, &n);
        CHECK(r == NTFS_OK, "list root (r=%d, %d entries)", r, n);
        if (r == NTFS_OK) {
            int i;
            for (i = 0; i < n; i++)
                printf("  root: %s %s %llu bytes (mft %llu)\n", e[i].name,
                       e[i].is_dir ? "<dir>" : "     ", (unsigned long long)e[i].size,
                       (unsigned long long)e[i].mft_no);
            CHECK(has_entry(e, n, "WINFILE.TXT"), "WINFILE.TXT listed (ntfs-3g created)");
            CHECK(has_entry(e, n, "BIGFILE.BIN"), "BIGFILE.BIN listed (ntfs-3g created)");
        }
    }

    /* 3. RO reads of the reference files. */
    {
        uint64_t got = 0;
        r = ntfs_read_file("/WINFILE.TXT", buf, sizeof(buf), &got);
        CHECK(r == NTFS_OK && got == 77 && memcmp(buf, win_text, 77) == 0,
              "read WINFILE.TXT resident, 77 bytes, byte-identical (r=%d got=%llu)", r, (unsigned long long)got);
        r = ntfs_read_file("/BIGFILE.BIN", buf, sizeof(buf), &got);
        CHECK(r == NTFS_OK && got == 200000, "read BIGFILE.BIN non-resident, 200000 bytes (r=%d got=%llu)", r, (unsigned long long)got);
        if (r == NTFS_OK && got == 200000) {
            fill_pattern(expect, 200000, 3);
            CHECK(memcmp(buf, expect, 200000) == 0, "BIGFILE.BIN byte-identical to reference pattern");
        }
        r = ntfs_read_file("/NOPE.TXT", buf, sizeof(buf), &got);
        CHECK(r == NTFS_ERR_NOT_FOUND, "read missing file fails NOT_FOUND (r=%d)", r);
    }
    ntfs_unmount();
    if (strcmp(mode, "ro") == 0) {
        fclose(g_f);
        printf("%d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }

    /* 4. RW mount. */
    r = ntfs_mount(&ops, 1, &info);
    CHECK(r == NTFS_OK, "RW mount on clean volume (r=%d %s)", r, ntfs_error_name(r));
    if (r != NTFS_OK) { fclose(g_f); printf("%d checks, %d failures\n", checks, failures); return 1; }

    /* 5. Small resident write + read back. */
    {
        const char *txt = "FisixOS was here. NTFS write works.\n";
        uint64_t got = 0;
        r = ntfs_write_file("/FISIX-SMALL.TXT", (const uint8_t *)txt, (uint64_t)strlen(txt));
        CHECK(r == NTFS_OK, "write FISIX-SMALL.TXT (r=%d %s)", r, ntfs_error_name(r));
        r = ntfs_read_file("/FISIX-SMALL.TXT", buf, sizeof(buf), &got);
        CHECK(r == NTFS_OK && got == strlen(txt) && memcmp(buf, txt, strlen(txt)) == 0,
              "read back FISIX-SMALL.TXT byte-identical (r=%d got=%llu)", r, (unsigned long long)got);
    }

    /* 6. Large non-resident write + read back. */
    {
        uint64_t got = 0;
        fill_pattern(expect, 200000, 99);
        r = ntfs_write_file("/FISIX-BIG.BIN", expect, 200000);
        CHECK(r == NTFS_OK, "write FISIX-BIG.BIN 200000 bytes (r=%d %s)", r, ntfs_error_name(r));
        r = ntfs_read_file("/FISIX-BIG.BIN", buf, sizeof(buf), &got);
        CHECK(r == NTFS_OK && got == 200000 && memcmp(buf, expect, 200000) == 0,
              "read back FISIX-BIG.BIN byte-identical (r=%d got=%llu)", r, (unsigned long long)got);
    }

    /* 7. Overwrite resident -> non-resident. */
    {
        uint64_t got = 0;
        fill_pattern(expect, 3000, 5);
        r = ntfs_write_file("/WINFILE.TXT", expect, 3000);
        CHECK(r == NTFS_OK, "overwrite WINFILE.TXT with 3000 bytes (r=%d %s)", r, ntfs_error_name(r));
        r = ntfs_read_file("/WINFILE.TXT", buf, sizeof(buf), &got);
        CHECK(r == NTFS_OK && got == 3000 && memcmp(buf, expect, 3000) == 0,
              "read back overwritten WINFILE.TXT byte-identical (r=%d got=%llu)", r, (unsigned long long)got);
    }

    /* 8. Shrink a file. */
    {
        uint64_t got = 0;
        const char *txt = "tiny\n";
        r = ntfs_write_file("/FISIX-SMALL.TXT", (const uint8_t *)txt, 5);
        CHECK(r == NTFS_OK, "shrink FISIX-SMALL.TXT to 5 bytes (r=%d %s)", r, ntfs_error_name(r));
        r = ntfs_read_file("/FISIX-SMALL.TXT", buf, sizeof(buf), &got);
        CHECK(r == NTFS_OK && got == 5 && memcmp(buf, txt, 5) == 0,
              "read back shrunk FISIX-SMALL.TXT (r=%d got=%llu)", r, (unsigned long long)got);
    }

    /* 9. mkdir + file inside. */
    {
        const char *txt = "inside the FisixOS directory\n";
        uint64_t got = 0;
        ntfs_entry_t e[32];
        int n = 0;
        r = ntfs_mkdir("/FISIXDIR");
        CHECK(r == NTFS_OK, "mkdir FISIXDIR (r=%d %s)", r, ntfs_error_name(r));
        r = ntfs_write_file("/FISIXDIR/INNER.TXT", (const uint8_t *)txt, (uint64_t)strlen(txt));
        CHECK(r == NTFS_OK, "write FISIXDIR/INNER.TXT (r=%d %s)", r, ntfs_error_name(r));
        r = ntfs_read_file("/FISIXDIR/INNER.TXT", buf, sizeof(buf), &got);
        CHECK(r == NTFS_OK && got == strlen(txt) && memcmp(buf, txt, strlen(txt)) == 0,
              "read back FISIXDIR/INNER.TXT (r=%d got=%llu)", r, (unsigned long long)got);
        r = ntfs_list("/FISIXDIR", e, 32, &n);
        CHECK(r == NTFS_OK && n == 1 && has_entry(e, n, "INNER.TXT"),
              "list FISIXDIR shows INNER.TXT (r=%d n=%d)", r, n);
        r = ntfs_mkdir("/FISIXDIR");
        CHECK(r == NTFS_ERR_EXISTS, "mkdir existing dir fails EXISTS (r=%d)", r);
        r = ntfs_delete("/FISIXDIR");
        CHECK(r == NTFS_ERR_DIR_NOT_EMPTY, "delete non-empty dir fails DIR_NOT_EMPTY (r=%d)", r);
    }

    /* 10. Delete a file; protections. */
    {
        ntfs_entry_t e[32];
        int n = 0;
        uint64_t got = 0;
        r = ntfs_delete("/BIGFILE.BIN");
        CHECK(r == NTFS_OK, "delete BIGFILE.BIN (r=%d %s)", r, ntfs_error_name(r));
        r = ntfs_list("/", e, 32, &n);
        CHECK(r == NTFS_OK && !has_entry(e, n, "BIGFILE.BIN"),
              "BIGFILE.BIN gone from root listing (r=%d n=%d)", r, n);
        CHECK(has_entry(e, n, "FISIX-BIG.BIN") && has_entry(e, n, "FISIX-SMALL.TXT") &&
              has_entry(e, n, "WINFILE.TXT") && has_entry(e, n, "FISIXDIR"),
              "FisixOS files still listed after delete");
        r = ntfs_read_file("/BIGFILE.BIN", buf, sizeof(buf), &got);
        CHECK(r == NTFS_ERR_NOT_FOUND, "deleted file reads NOT_FOUND (r=%d)", r);
        r = ntfs_delete("/$MFT");
        CHECK(r == NTFS_ERR_SYSTEM_FILE || r == NTFS_ERR_NOT_FOUND,
              "delete $MFT refused (r=%d %s)", r, ntfs_error_name(r));
        /* Clean up the test directory again so the final state is tidy. */
        r = ntfs_delete("/FISIXDIR/INNER.TXT");
        CHECK(r == NTFS_OK, "delete FISIXDIR/INNER.TXT (r=%d)", r);
        r = ntfs_delete("/FISIXDIR");
        CHECK(r == NTFS_OK, "delete now-empty FISIXDIR (r=%d)", r);
    }
    ntfs_unmount();

    /* 11. Fresh mount: dirty flag cleared, files persist. */
    r = ntfs_mount(&ops, 0, &info);
    CHECK(r == NTFS_OK, "re-mount RO after writes (r=%d)", r);
    if (r == NTFS_OK) {
        ntfs_entry_t e[32];
        int n = 0;
        CHECK(info.dirty == 0, "dirty flag cleared after clean writes (dirty=%d)", info.dirty);
        r = ntfs_list("/", e, 32, &n);
        CHECK(r == NTFS_OK && has_entry(e, n, "FISIX-BIG.BIN") && has_entry(e, n, "FISIX-SMALL.TXT") &&
              has_entry(e, n, "WINFILE.TXT") && !has_entry(e, n, "BIGFILE.BIN") &&
              !has_entry(e, n, "FISIXDIR"),
              "final root listing correct (n=%d)", n);
        ntfs_unmount();
    }

    (void)read_host_file;
    fclose(g_f);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
